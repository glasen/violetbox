// SPDX-License-Identifier: GPL-2.0-or-later
// GR2's GL drawing on the host's graphics card (graphics/tile_batch.h, with the
// board's shaders in gr2_gpu/). The picture is the one that gr2_raster.cpp
// draws but for a rounding here and there.
//
// Pixels and depth exist twice, in Gr2Raster and on the card. For every few
// rows of both it is known which copy is the newer: host code asks for rows
// before it touches them (Gr2Raster::own()), which fetches what the card has
// drawn there, and a batch takes along what the host has changed of the rows
// it draws into.
//
// Everything here is for the thread that has the raster engine.
#pragma once

#include <array>
#include <memory>
#include <string>

#include "core/types.h"
#include "graphics/tile_batch.h"
#include "machine/ip22/gr2_gpu/layout.h"

namespace vb::ip22 {

class Gr2Gpu : public TileBatch {
public:
    enum Plane : unsigned { kPixels, kDepth, kPlanes };
    using Memory = std::array<u32*, kPlanes>;

    // Null, with the reason in `error`, if there is no card that can do it.
    static std::unique_ptr<Gr2Gpu> create(const Memory& memory, std::string& error);
    ~Gr2Gpu();

    // Makes room for an item; the number of the batch it will be in.
    u64 begin();
    // A state for the batch's items (after begin(), which keeps room for one).
    u32 add_state(const gr2gpu::State& s) { return put_state(s); }
    // Items, their boxes within the screen and not empty; `pixels`, `depth`: whether they may use those; `work`: pixels, roughly.
    void add(const gr2gpu::Item& item, bool pixels, bool depth, double work);
    void add(const gpu::Raw& raw, bool depth, double work);
    void flush();

    // The host is about to read, or write, these rows.
    void host(Plane plane, int y0, int y1, bool write) {
        const unsigned c0 = static_cast<unsigned>(y0) / kRows, c1 = static_cast<unsigned>(y1) / kRows;
        for (unsigned c = c0; c <= c1; ++c) {
            if (copies_[plane].on_card(c)) fetch(plane, c0, c1);
            if (write) copies_[plane].host_wrote(c);
        }
    }
    // The host has written everything anew, whatever is there or on its way.
    void all_new();
    bool on_card(int y) const { return copies_[kPixels].on_card(static_cast<unsigned>(y) / kRows); }

private:
    struct Card;  // the Vulkan side
    static constexpr unsigned kRows = 16, kChunks = gr2gpu::kHeight / kRows;  // rows that travel together

    explicit Gr2Gpu(const Memory& memory);
    Card& card();
    void fetch(Plane plane, unsigned c0, unsigned c1);
    void restart();
    void placed(int x0, int x1, int y0, int y1, bool pixels, bool depth, double work);

    const Memory memory_;
    std::array<CopyMap<kChunks>, kPlanes> copies_;
};

}  // namespace vb::ip22
