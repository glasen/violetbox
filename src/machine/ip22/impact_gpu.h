// SPDX-License-Identifier: GPL-2.0-or-later
// IMPACT's GL drawing on the host's graphics card (Vulkan compute, the
// shaders in gpu/). Drawing is collected in batches; the card draws a batch
// tile by tile, a tile's items in their order, so the picture is the one
// impact_gl.cpp draws but for a rounding here and there.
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
#include "machine/ip22/gpu/layout.h"

namespace vb::ip22 {

class ImpactGpu {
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

    const std::string& device() const { return device_; }
    // The card gave up: what it had not handed back is lost, and it must not
    // be used any more.
    bool failed() const { return failed_; }

    // ---- drawing ----
    struct Target {
        unsigned page = 0, tiles = 1;
        bool two = true;
        bool operator==(const Target&) const = default;
    };
    // Makes room for an item in this buffer; the batch it will be in.
    u64 begin(const Target& t);
    // A state for the batch's items (after begin(), which keeps room for one).
    u32 add_state(const gpu::State& s);
    // An item, its box within the framebuffer and not empty; `zst`: it may
    // use depth or stencil, `pixels`: the buffer; `work`: pixels, roughly.
    void add(const gpu::Item& item, bool pixels, bool zst, double work);
    // Sends off what has been collected.
    void flush();

    // ---- memory ----
    void host_page(unsigned page, bool write) {
        if (pages_[page] == Copy::Card) fetch_pages(page);
        if (write) pages_[page] = Copy::Host;
    }
    void host_zst(int fy, bool write) {
        const unsigned c = static_cast<unsigned>(fy) / kZstRows;
        if (zst_[c] == Copy::Card) fetch_zst(c);
        if (write) zst_[c] = Copy::Host;
    }
    bool page_on_card(unsigned page) const { return pages_[page] == Copy::Card; }
    bool zst_on_card(int fy) const { return zst_[static_cast<unsigned>(fy) / kZstRows] == Copy::Card; }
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
    enum class Copy : u8 { Same, Host, Card };  // which is newer

    ImpactGpu(const Memory& memory);
    void fetch_pages(unsigned page);
    void fetch_zst(unsigned chunk);
    void copy_back(const std::vector<unsigned>& pages, const std::vector<unsigned>& chunks);
    void restart();

    Memory memory_;
    u64* pixels_ = nullptr;
    const u8* tram_ = nullptr;
    std::unique_ptr<Card> card_;
    std::string device_;
    bool failed_ = false;
    std::array<Copy, kPages> pages_{};
    std::array<Copy, kFbSize / kZstRows> zst_{};
    std::array<bool, kFbSize / kZstRows> cid_dirty_{};
    std::array<bool, kTramPages> tram_dirty_{};
    // The batch being collected: its framebuffer box, and what the host has
    // newer of what it draws into.
    Target target_;
    u64 serial_ = 1;
    u32 count_ = 0, states_ = 0;
    int x0_ = 0, x1_ = 0, y0_ = 0, y1_ = 0;
    double work_ = 0;
    std::array<u32, 2 * gpu::kItemWords> large_{};
    std::vector<unsigned> pages_up_, zst_up_;
};

}  // namespace vb::ip22
