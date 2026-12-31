// SPDX-License-Identifier: GPL-2.0-or-later
// Drawing on the host's graphics card (Vulkan compute), for any board: what
// does not depend on the board's pixels. Items (triangles, lines, ...) are
// collected in batches. The card sorts a batch's items into tiles (gpu/), and
// the board's own shader draws tile by tile, a tile's items in their order.
//
// A board derives from TileBatch, and in its .cpp from TileCard (tile_card.h)
// for the memory it has on the card. Everything here is for one thread only.
#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "core/types.h"
#include "graphics/gpu/corners.h"

namespace vb {

class TileCard;

// Memory that exists twice, in the host's memory and on the card, in `N`
// parts that travel as a whole: which copy of each is the newer.
template <unsigned N>
class CopyMap {
public:
    bool on_card(unsigned part) const { return newer_[part] == Copy::Card; }
    void host_wrote(unsigned part) { newer_[part] = Copy::Host; }
    void same(unsigned part) { newer_[part] = Copy::Same; }
    // The batch being collected draws into it: what the host has newer goes along.
    void drawn(unsigned part) {
        if (newer_[part] == Copy::Host) up_.push_back(part);
        newer_[part] = Copy::Card;
    }
    const std::vector<unsigned>& going_up() const { return up_; }
    void sent() { up_.clear(); }
    void all_same() { newer_.fill(Copy::Same), up_.clear(); }
    void all_host() { newer_.fill(Copy::Host), up_.clear(); }
    // Where the host wants one part it likely wants others: those the card has newer of the `together` around it.
    std::vector<unsigned> around(unsigned part, unsigned together) const {
        std::vector<unsigned> parts;
        const unsigned first = part / together * together;
        for (unsigned p = first; p < std::min(first + together, N); ++p) if (on_card(p)) parts.push_back(p);
        return parts;
    }

private:
    enum class Copy : u8 { Same, Host, Card };
    std::array<Copy, N> newer_{};
    std::vector<unsigned> up_;
};

class TileBatch {
public:
    const std::string& device() const { return device_; }
    // The card gave up: what it had not handed back is lost, and it must not be used any more.
    bool failed() const { return failed_; }

    // For the raw triangles of the batch being collected (the board's begin() keeps room for one with all it needs): their
    // places in it.
    u32 add_corner(const gpu::Corner& c);
    u32 add_lighting(const gpu::Lighting& l);

protected:
    // `states`: to a batch, at most.
    TileBatch(std::unique_ptr<TileCard> card, u32 states);
    ~TileBatch();
    TileBatch(const TileBatch&) = delete;
    TileBatch& operator=(const TileBatch&) = delete;

    // The batch being collected has to go before anything is added.
    bool full() const;
    u64 serial() const { return serial_; }  // its number, from 1
    u32 count() const { return count_; }    // its items
    bool empty() const { return !count_ && !states_; }
    template <typename State>
    u32 put_state(const State& s) { return put_state(&s, sizeof s); }
    template <typename Item>
    void put_item(const Item& item) { put_item(&item, sizeof item); }
    // A raw triangle in place of an item; it gets its number here.
    void put_raw(gpu::Raw raw) { raw.item = count_, raws_.push_back(raw); }
    // Counts the next item, after put_item() or put_raw(): its box on the screen, and pixels, roughly.
    void place(int x0, int x1, int y0, int y1, double work);
    // For the board's Batch, just before it is sent.
    gpu::Tiles tiles();
    void restart();  // a new batch, with nothing in it

    // Runs what talks to the card; if it fails, so has the card.
    template <typename Work>
    void guarded(Work work);

    std::unique_ptr<TileCard> tile_card_;

private:
    u32 put_state(const void* s, std::size_t size);
    void put_item(const void* item, std::size_t size);

    std::string device_;
    bool failed_ = false;
    const u32 most_states_;
    u64 serial_ = 1;
    u32 count_ = 0, states_ = 0;
    int x0_ = 0, x1_ = 0, y0_ = 0, y1_ = 0;
    double work_ = 0;
    std::array<u32, 2 * gpu::kItemWords> large_{};
    // (Collected here, and copied as a whole: many small writes to the card's memory are slow.)
    std::vector<gpu::Corner> corners_;
    std::vector<gpu::Lighting> lightings_;
    std::vector<gpu::Raw> raws_;
};

}  // namespace vb
