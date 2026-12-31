// SPDX-License-Identifier: GPL-2.0-or-later
// RealityEngine2's drawing on the host's graphics card (Vulkan compute, the
// shaders in gpu/). Drawing is collected in batches; the card draws a batch
// tile by tile, a tile's items in their order, so the picture is the one
// that venice_gl.cpp draws but for a rounding here and there.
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
#include "machine/ip19/gpu/layout.h"

namespace vb::ip19 {

struct VenicePlanes;
struct VeniceTexels;

class VeniceGpu {
public:
    static constexpr unsigned kChunkRows = 16, kChunks = gpu::kHeight / kChunkRows;
    static constexpr unsigned kColors = 4, kDepths = 4, kStencils = 5, kSamplesAt = 6, kPlanes = 7;  // the numbers of the planes; the colour buffers come first

    // Null, with the reason in `error`, if there is no card that can do it or this program was built without Vulkan.
    static std::unique_ptr<VeniceGpu> create(VenicePlanes& planes, std::string& error);
    ~VeniceGpu();

    const std::string& device() const { return device_; }
    // The card gave up: what it had not handed back is lost, and it must not be used any more.
    bool failed() const { return failed_; }

    // ---- drawing ----
    // Makes room for an item with this many pixels of its own; the number of the batch it will be in.
    u64 begin(unsigned span = 0);
    // A state for the batch's items (after begin(), which keeps room for one).
    u32 add_state(const gpu::State& s);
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
        Copy& c = copies_[plane][chunk];
        if (c == Copy::Card) fetch(plane, chunk);
        if (write) c = Copy::Host;
    }
    bool on_card(unsigned plane, unsigned chunk) const { return copies_[plane][chunk] == Copy::Card; }
    void fetch(const std::vector<std::pair<unsigned, unsigned>>& chunks);  // planes and chunks that are on the card
    void windows_changing(unsigned chunk);

private:
    struct Card;  // the Vulkan side
    enum class Copy : u8 { Same, Host, Card };  // which is newer

    explicit VeniceGpu(VenicePlanes& planes);
    void fetch(unsigned plane, unsigned chunk);
    void restart();
    void placed(int xa, int xb, int ya, int yb, u32 planes, double work);  // what an item needs beside its description

    VenicePlanes& planes_;
    std::unique_ptr<Card> card_;
    std::string device_;
    bool failed_ = false;
    std::array<std::array<Copy, kChunks>, kPlanes> copies_{};
    std::array<bool, kChunks> windows_{};  // changed
    std::unordered_map<const VeniceTexels*, std::pair<std::shared_ptr<const VeniceTexels>, u32>> textures_;
    u32 texels_ = 0;  // in use
    u64 forgotten_ = 0;
    // The batch being collected
    u64 serial_ = 1;
    u32 count_ = 0, states_ = 0, spans_ = 0;
    // (Collected here, and copied as a whole: many small writes to the card's memory are slow.)
    std::vector<gpu::Raw> raws_;
    std::vector<gpu::Corner> corners_;
    std::vector<gpu::Lighting> lightings_;
    int x0_ = 0, x1_ = 0, y0_ = 0, y1_ = 0;
    double work_ = 0;
    bool right_eye_ = false;  // something is drawn for it
    std::array<u32, 2 * gpu::kItemWords> large_{};
    std::vector<std::pair<unsigned, unsigned>> up_;
    std::vector<std::pair<const VeniceTexels*, u32>> textures_up_;
};

}  // namespace vb::ip19
