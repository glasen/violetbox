// SPDX-License-Identifier: GPL-2.0-or-later
// SGI S1: connects up to three SCSI controllers to the IO4 board's bus, with a
// DMA channel for each. Here two channels, each with a WD33C95A, as on the
// IO4's own S1.
#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "devices/wd95a.h"
#include "mem/bus.h"

namespace sg::ip19 {

class S1 {
public:
    static constexpr unsigned kChannels = 2;

    // `interrupt` sends a vector the way the IO4 does.
    S1(Scheduler& scheduler, double cycles_per_us, Bus& bus, std::function<void(u32)> interrupt);

    void attach(unsigned channel, unsigned id, ScsiTarget* target) { ch_[channel].chip->attach(id, target); }
    void set_fast_transfers(bool fast) { for (Channel& c : ch_) c.chip->set_fast_transfers(fast); }
    void set_trace(std::function<void(const std::string&)> cb);

    // `off` is the doubleword within the adapter's 64 KiB window.
    bool read(u32 off, u64& v);
    bool write(u32 off, u64 v);

private:
    struct Channel {
        std::unique_ptr<Wd95a> chip;
        bool active = false, to_memory = false;
        u64 table = 0;   // physical address of the current page table entry
        u32 offset = 0;  // within the page
    };
    u32 dma(Channel& c, const u8* from, u8* to, u32 length);
    void control(u32 v);

    Bus& bus_;
    std::function<void(u32)> interrupt_;
    std::function<void(const std::string&)> trace_;
    std::array<Channel, kChannels> ch_;
    std::map<u32, u32> regs_;
    u32 status_ = 0;
};

}  // namespace sg::ip19
