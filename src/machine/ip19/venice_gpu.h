// SPDX-License-Identifier: GPL-2.0-or-later
// RealityEngine2's drawing on the host's graphics card (graphics/tile_batch.h,
// with the board's shaders in gpu/). The picture is the one that venice_gl.cpp
// draws but for a rounding here and there.
//
// The pixels exist twice, in VenicePlanes and on the card. For every few rows
// of every plane it is known which copy is the newer: host code asks for rows
// before it touches them (VenicePlanes::host()), which fetches what the card
// has drawn there, and a batch takes along what the host has changed of the
// rows it draws into. Textures never change once they are there; the card
// gets each when it is first drawn with.
//
// Everything here is for the machine's thread only.
#pragma once

#include <array>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/types.h"
#include "graphics/tile_batch.h"
#include "machine/ip19/gpu/layout.h"

namespace vb::ip19 {

struct VenicePlanes;
struct VeniceTexels;

class VeniceGpu : public TileBatch {
public:
    static constexpr unsigned kChunkRows = 16, kChunks = gpu::kHeight / kChunkRows;
    static constexpr unsigned kColors = 4, kDepths = 4, kStencils = 5, kSamplesAt = 6, kPlanes = 7;  // the numbers of the planes; the colour buffers come first

    // Null, with the reason in `error`, if there is no card that can do it or this program was built without Vulkan.
    static std::unique_ptr<VeniceGpu> create(VenicePlanes& planes, std::string& error);
    ~VeniceGpu();

    // ---- drawing ----
    // Makes room for an item with this many pixels of its own; the number of the batch it will be in.
    u64 begin(unsigned span = 0);
    // A state for the batch's items (after begin(), which keeps room for one).
    u32 add_state(const gpu::State& s) { return put_state(s); }
    // The first texels of a texture's images (null: none) on the card; false if they do not fit. It can end the batch, so it comes before begin().
    bool textures(std::span<const std::shared_ptr<const VeniceTexels>> images, u32* at);
    u64 forgotten() const { return forgotten_; }  // goes up when textures() has new places for all
    // Room for the pixels of a span (after begin()), and where that is.
    float* span(unsigned pixels, int& at);
    // An item, its box within the screen and not empty; `planes`: a bit for each it may use; `work`: pixels, roughly.
    void add(const gpu::Item& item, u32 planes, double work);
    // A raw triangle in place of an item; it gets its number here.
    void add(gpu::Raw raw, u32 planes, double work);
    // For it (after begin(), which keeps room for its three corners and a lighting): their places in the batch.
    u32 add_corner(const gpu::Corner& c);
    u32 add_lighting(const gpu::Lighting& l);
    void flush();

    // ---- the planes ----
    void sample_room(unsigned room);  // that VenicePlanes::samples now has to a pixel; what was there is gone
    void host(unsigned plane, unsigned chunk, bool write) {
        if (copies_[plane].on_card(chunk)) fetch(plane, chunk);
        if (write) copies_[plane].host_wrote(chunk);
    }
    bool on_card(unsigned plane, unsigned chunk) const { return copies_[plane].on_card(chunk); }
    void fetch(const std::vector<std::pair<unsigned, unsigned>>& chunks);  // planes and chunks that are on the card
    void windows_changing(unsigned chunk);

private:
    struct Card;  // the Vulkan side

    explicit VeniceGpu(VenicePlanes& planes);
    Card& card();
    void fetch(unsigned plane, unsigned chunk);
    void restart();
    void drawn(int ya, int yb, u32 planes);  // an item in these rows

    VenicePlanes& planes_;
    std::array<CopyMap<kChunks>, kPlanes> copies_;
    std::array<bool, kChunks> windows_{};  // changed
    std::unordered_map<const VeniceTexels*, std::pair<std::shared_ptr<const VeniceTexels>, u32>> textures_;
    u32 texels_ = 0;  // in use
    u64 forgotten_ = 0;
    // Of the batch being collected
    u32 spans_ = 0;
    // (Collected here, and copied as a whole: many small writes to the card's memory are slow.)
    std::vector<gpu::Raw> raws_;
    std::vector<gpu::Corner> corners_;
    std::vector<gpu::Lighting> lightings_;
    bool right_eye_ = false;  // something is drawn for it
    std::vector<std::pair<const VeniceTexels*, u32>> textures_up_;
};

}  // namespace vb::ip19
