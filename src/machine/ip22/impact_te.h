// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// IMPACT's texture engine (TE1) and its texture memory (TRAM).
//
// TRAM has no address/data port: texels arrive through the raster engine's
// transfer path, placed by the texture loader registers (page, level size,
// sub-image origin, components and depth). The driver hands out 256 pages, of
// 16 KB on a board with 4 MB and of 4 KB on one with 1 MB. A level starts at
// its page; levels that take little of one (up to an eighth, as IRIX hands
// them out) share a page. With 4 MB a texel cell is four components of the
// texture's depth (4, 8 or 12 bits), rounded up to a power of two, whatever
// the component count, and textures of one or two components can share cells
// (select slots); with 1 MB it has the texture's own components. A level's
// border texels go to the upper half of its border page (the whole of it if
// they need more): the bottom row, the top row, then the left and right
// columns.
//
// (Where in a shared page each level lies on the board is not known, and
// nothing can tell: here at as many cells as it could have texels, so that
// no two overlap.)
//
// A one-dimensional texture is loaded as the bottom border row and sampled
// there. A volume's slices lie in pairs, the odd one to the right of the even
// one; each pair starts at a page of its own.
//
// A detail texture is always 256 x 256, repeats, and lies twice side by side.
//
// Sampling takes texture coordinates (1.0 across the texture) and a level
// of detail, wraps or clamps them, filters within a level (nearest or
// bilinear) and between mipmap levels, and the texture environment then
// combines the texel with the fragment colour.
#pragma once

#include <array>
#include <utility>
#include <vector>

#include "core/types.h"
#include "machine/ip22/impact_ge.h"

namespace vb::ip22 {

class ImpactTram {
public:
    static constexpr std::size_t kBytes = 4u << 20;
    static constexpr std::size_t kNibbles = kBytes * 2;
    static constexpr std::size_t kPageNibbles = 16384 * 2;
    static constexpr unsigned kDetailSize = 256;

    // The board has 1 MB instead of 4.
    void set_1mb() { page_nibbles_ = kPageNibbles / 4, whole_cells_ = false; }
    // Nibbles a texel takes, of `nc` components of `d` nibbles; the nibble
    // address of a w x h level's texel (0, 0), and of its first border texel.
    unsigned cell_nibbles(unsigned d, unsigned nc) const;
    std::size_t level_base(u32 page, unsigned w, unsigned h, unsigned cell) const;
    static u32 pages(unsigned w, unsigned h, unsigned cell);
    std::size_t border_base(u32 page, unsigned w, unsigned h, unsigned cell) const;
    // Component `c`'s nibble offset in its cell, in select slot `sel`.
    unsigned comp_offset(unsigned sel, unsigned nc, unsigned c, unsigned d) const;
    // One row of a texture load, 4 bytes a texel.
    void load_line(const GeTexLoad& l, unsigned line, const u8* texels, unsigned n);
    // The filtered texel at (s, t) for level of detail `lambda` (log2 of
    // level-0 texels per pixel), components 0..1 in the texture's order.
    // For a volume, `r` picks the slices.
    std::array<float, 4> sample(const GeTexture& t, float s, float tc, float lambda, float r = 0) const;
    // Adds the detail texture to a level 0 texel, for a footprint of `rho`
    // texels: GL_ADD, texel + weight * (2 * detail - 1).
    void add_detail(const GeTexture& t, float* c, float s, float tc, float rho) const;
    // The nibble address of the detail texture's first texel.
    std::size_t detail_base(const GeTexture& t, unsigned cell) const { return level_base(t.detail_page, 2 * kDetailSize, kDetailSize, cell); }
    // The texture environment: fragment colour `f` with texel `tex`.
    static std::array<float, 4> environment(const GeTexture& t, const std::array<float, 4>& f, const std::array<float, 4>& tex);

    // Texel components of the level-`level` texel (i, j), wrapped or
    // clamped (outside the level: the border texel, or the border colour).
    // `k` is the slice of a volume.
    std::array<float, 4> texel(const GeTexture& t, unsigned level, long i, long j, long k = 0) const;

    void set_table(unsigned entry, u8 value) { table_[entry % table_.size()] = value; }

    // Texture readback, row `line`, `w` texels in transfer mode `xfrmode`'s
    // layout: of the level the sampler is aimed at (glGetTexImage: the
    // texture's own components, or RGBA with the class's components where
    // GL puts them), or raw (the texture manager's save of TRAM pages: a
    // view of the pages as a level `w` texels wide, each texel its stored
    // components). 8- or 16-bit components.
    std::vector<u8> read_line(const GeTexture& t, u32 xfrmode, unsigned line, unsigned w) const;
    std::vector<u8> read_raw(const GeTexture& t, u32 xfrmode, unsigned line, unsigned w) const;
    // Bytes a texel takes in a readback (format 9 one component, 0xA two,
    // 7 RGB, else RGBA; type 1 16-bit components, type 8 four of 4 bits in
    // two bytes, the first in the lowest).
    static unsigned read_texel_bytes(u32 xfrmode);
    // Such a texel's first four bytes, or its 4-bit components as bytes: as
    // load_line takes a saved page's texels.
    static void raw_texel(u32 xfrmode, const u8* p, u8* out);

    bool empty() const { return tram_.empty(); }
    const u8* data() const { return tram_.data(); }  // two nibbles a byte, the low one first
    // The parts (of kPageNibbles) loads have written since the last call.
    template <typename Each>
    void take_changed(Each each) {
        if (!std::exchange(any_changed_, false)) return;
        for (unsigned p = 0; p < changed_.size(); ++p)
            if (std::exchange(changed_[p], false)) each(p);
    }

private:
    u32 nibble(std::size_t a) const { return a / 2 < tram_.size() ? (tram_[a / 2] >> (4 * (a & 1))) & 0xF : 0; }
    void set_nibble(std::size_t a, u32 v);
    std::array<float, 4> level(const GeTexture& t, unsigned level, float s, float tc, bool linear, float r) const;
    std::array<float, 4> slice(const GeTexture& t, unsigned level, float s, float tc, bool linear, long k) const;
    std::array<float, 4> filtered(const GeTexture& t, float s, float tc, float lambda, float r) const;
    std::array<float, 4> looked_up(const GeTexture& t, const std::array<float, 4>& texel) const;

    std::vector<u8> tram_;  // made on first load
    std::array<bool, kNibbles / kPageNibbles> changed_{};
    bool any_changed_ = false;
    std::size_t page_nibbles_ = kPageNibbles;
    std::array<u8, 3 * 256> table_{};  // see ImpactRaster::ge_tex_table
    bool whole_cells_ = true;  // of four components
};

}  // namespace vb::ip22
