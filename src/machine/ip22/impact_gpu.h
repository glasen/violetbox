// SPDX-License-Identifier: GPL-2.0-or-later
// IMPACT's GL drawing on the host's graphics card (graphics/tile_batch.h, with
// the board's shaders in gpu/). The picture is the one impact_gl.cpp draws but
// for a rounding here and there.
//
// Pixel memory, depth and stencil, clip IDs and texture memory exist twice,
// in the host's memory and on the card. For every page of them it is
// known which copy is the newer: host code asks for a page before it touches
// it (host_page(), host_zst()), which fetches what the card has drawn there,
// and a batch takes along the pages it draws into that the host has changed.
// So only pages both sides use travel, and the host waits for the card only
// to see what it drew. Clip IDs and texture memory are only read by the
// card: before the host changes them, flush() must have sent off the batch
// that still uses them as they are.
//
// Everything here is for the machine's thread only.
#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/types.h"
#include "graphics/tile_batch.h"
#include "machine/ip22/gpu/layout.h"

namespace vb::ip22 {

class ImpactGpu : public TileBatch {
public:
    // The board's memory: by raster engine, a flag for each row of a page of
    // pixels, set as fetched pages change them; depth and stencil; clip IDs.
    struct Memory {
        std::array<u8*, 2> rows{};
        u32* zst = nullptr;
        const u8* cid = nullptr;
    };
    // Null, with the reason in `error`, if there is no card that can do it
    // or this program was built without Vulkan. The memory must be all 0.
    static std::unique_ptr<ImpactGpu> create(const Memory& memory, std::string& error);
    ~ImpactGpu();

    // The board's pixel memory by raster engine, kPages pages: the card
    // writes the pages the host fetches straight into it, as a picture's
    // worth of them comes back for every frame shown.
    u64* pixels(unsigned engine) const { return pixels_ + std::size_t{engine} * kPages * kPageWords; }

    // ---- drawing ----
    struct Target {
        unsigned page = 0, tiles = 1;
        bool two = true;
        bool operator==(const Target&) const = default;
    };
    // Makes room for an item in this buffer; the batch it will be in.
    u64 begin(const Target& t);
    // A state for the batch's items (after begin(), which keeps room for one).
    u32 add_state(const gpu::State& s) { return put_state(s); }
    // An item in the window at (ox, oy), its box within the framebuffer and not empty; `zst`: it may
    // use depth or stencil, `pixels`: the buffer; `work`: pixels, roughly.
    void add(const gpu::Item& item, int ox, int oy, bool pixels, bool zst, double work);
    // A raw triangle in place of an item.
    void add(const gpu::Raw& raw, int ox, int oy, bool zst, double work);
    // Sends off what has been collected.
    void flush();

    // ---- memory ----
    void host_page(unsigned page, bool write) {
        if (pages_.on_card(page)) copy_back(pages_.around(page, 64), {});
        if (write) pages_.host_wrote(page);
    }
    void host_zst(int fy, bool write) {
        const unsigned c = static_cast<unsigned>(fy) / kZstRows;
        if (zst_.on_card(c)) copy_back({}, zst_.around(c, 8));
        if (write) zst_.host_wrote(c);
    }
    bool page_on_card(unsigned page) const { return pages_.on_card(page); }
    bool zst_on_card(int fy) const { return zst_.on_card(static_cast<unsigned>(fy) / kZstRows); }
    void fetch(const std::vector<unsigned>& pages) { copy_back(pages, {}); }
    void cid_changed(int fy) { cid_dirty_[static_cast<unsigned>(fy) / kZstRows] = true; }
    void tram_changed(const u8* tram, unsigned page) { tram_ = tram, tram_dirty_[page] = true; }  // of kTramPage bytes
    // The host has set pixels, depth, stencil and clip IDs to 0.
    void cleared();

    static constexpr unsigned kPages = 1024, kPageWords = 192 * 16, kPageRows = 16, kFbSize = 2048;
    static constexpr unsigned kZstRows = 16;  // framebuffer rows of depth, or of clip IDs, that travel together
    static constexpr unsigned kTramPage = 16384, kTramPages = 256;

private:
    struct Card;  // the Vulkan side

    explicit ImpactGpu(const Memory& memory);
    Card& card();
    void copy_back(const std::vector<unsigned>& pages, const std::vector<unsigned>& chunks);
    void restart();
    void placed(int x0, int x1, int y0, int y1, bool pixels, bool zst, double work);  // the item added last

    Memory memory_;
    u64* pixels_ = nullptr;
    const u8* tram_ = nullptr;
    CopyMap<kPages> pages_;
    CopyMap<kFbSize / kZstRows> zst_;
    std::array<bool, kFbSize / kZstRows> cid_dirty_{};
    std::array<bool, kTramPages> tram_dirty_{};
    Target target_;  // of the batch being collected
};

}  // namespace vb::ip22
