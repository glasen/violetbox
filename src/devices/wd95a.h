// SPDX-License-Identifier: GPL-2.0-or-later
// Western Digital WD33C95A SCSI controller (initiator role), as on SGI's IO4
// board.
//
// The chip runs a program of up to 128 instructions that the host loads: it
// walks the bus phases, moves bytes between the bus and 32 dual-port registers
// (command, status, messages), and stops at addresses that tell the host's
// driver what happened. No description of the instructions was available. The
// ones implemented are those SGI's initiator program uses, worked out from that
// program and from what its driver expects at each stop; see execute().
//
// Targets never disconnect, so there is no reselection.
#pragma once

#include <array>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "core/types.h"
#include "devices/scsi_disk.h"

namespace sg {

class Wd95a {
public:
    // Moves up to `length` bytes to or from host memory; returns the number moved.
    using DmaToMemory = std::function<u32(const u8* data, u32 length)>;
    using DmaFromMemory = std::function<u32(u8* data, u32 length)>;

    Wd95a(Scheduler& scheduler, double cycles_per_us);

    void attach(unsigned id, ScsiTarget* target) { targets_[id & 15] = target; }
    void set_irq_callback(std::function<void(bool)> cb) { irq_cb_ = std::move(cb); }
    void set_dma(DmaToMemory to_memory, DmaFromMemory from_memory) {
        to_memory_ = std::move(to_memory);
        from_memory_ = std::move(from_memory);
    }
    std::function<void(const std::string&)> on_trace;  // instructions and accesses not implemented

    u8 read(unsigned reg);
    void write(unsigned reg, u8 value);
    void dma_started() { continue_soon(); }  // the host's DMA channel is ready: a waiting transfer goes on
    void bus_reset();                        // RST on the SCSI bus
    bool irq() const { return irq_; }

    // Data as fast as the host allows, not at the bus's rate.
    void set_fast_transfers(bool fast) { bytes_per_us_ = fast ? kFastBytesPerUs : kBytesPerUs; }

private:
    static constexpr double kBytesPerUs = 20, kFastBytesPerUs = 4000;

    enum class Outcome { False, True, Wait, Halt };

    static unsigned group_length(u8 opcode, u8 size1, u8 size2);

    void run();
    void continue_soon(double us = 1);
    Outcome execute(u32 op);
    Outcome control(unsigned function, bool data);
    Outcome select(bool atn);
    Outcome transfer(unsigned phase, unsigned reg, unsigned count);
    Outcome data_phase();
    void halt_unexpectedly(u8 stopu);

    // Bus
    enum : unsigned { kDataOut = 0, kDataIn = 1, kCommand = 2, kStatus = 3, kMessageOut = 6, kMessageIn = 7, kBusFree = 8 };
    unsigned phase() const;
    void message_done();
    void start_command();

    void load_count(bool last, bool clear);
    u8 isr() const;
    void update_irq();

    Scheduler& scheduler_;
    double cycles_per_us_;
    double bytes_per_us_ = kBytesPerUs;
    std::array<ScsiTarget*, 16> targets_{};
    std::function<void(bool)> irq_cb_;
    DmaToMemory to_memory_;
    DmaFromMemory from_memory_;
    Timer timer_;
    bool irq_ = false;

    // Host side
    std::array<u8, 128> setup_{}, normal_{};
    std::array<u32, 128> program_{};
    bool setup_mode_ = true;
    u8 isr_ = 0, stopu_ = 0, uei_ = 0;
    u8 pc_ = 0;
    bool running_ = false;
    std::array<u8, 3> count_holding_{};
    struct Count {
        u32 bytes;
        bool last;
    };
    std::deque<Count> counts_;

    // Bus side
    ScsiTarget* target_ = nullptr;
    bool messages_wanted_ = false;  // ATN was seen: message out until a byte is sent without it
    bool atn_ = false, have_command_ = false, status_sent_ = false, data_out_ = false;
    u8 lun_ = 0, status_ = 0;
    std::vector<u8> message_out_, cdb_, data_;
    std::deque<u8> message_in_;
    std::size_t data_at_ = 0;
};

}  // namespace sg
