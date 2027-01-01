// SPDX-License-Identifier: GPL-2.0-or-later
// The Indigo's Ethernet: HPC1's two DMA channels for it and the Seeq 80C03.
//
// A frame to send may lie in several buffers; the count word of the last one
// has the end mark. A received frame takes one buffer: two bytes of padding,
// the frame, then the Seeq's status byte. The count word's top bit hands the
// buffer over; the HPC clears it and leaves the number of unused bytes.
#pragma once

#include <array>
#include <functional>
#include <vector>

#include "core/scheduler.h"
#include "core/types.h"
#include "devices/seeq8003.h"
#include "mem/bus.h"
#include "net/net_backend.h"

namespace vb::ip12 {

class Ethernet {
public:
    // Registers (the others only keep their value)
    static constexpr u32 kTxNext = 0x10, kTxCurrent = 0x20, kTxFrame = 0x24, kTxPreviousFrame = 0x28;
    static constexpr u32 kTxStatus = 0x34, kRxStatus = 0x38, kControl = 0x3C, kRxNext = 0x50, kRxCurrent = 0x54;
    static constexpr u32 kDmaSize = 0x80;
    static constexpr u32 kSeeq = 0x100, kSeeqSize = 0x20;
    // In the status registers, above the Seeq's status
    static constexpr u32 kTxActive = 1u << 22, kRxActive = 1u << 14;
    static constexpr u32 kReset = 0x01, kInterrupt = 0x02, kTooBig = 0x08;  // in kControl

    using IrqCallback = std::function<void(bool level)>;

    Ethernet(Bus& bus, Scheduler& scheduler, double cpu_hz, IrqCallback irq);

    void reset();
    // Word registers: `offset` is below kDmaSize, or the Seeq's from kSeeq on
    u32 read(u32 offset);
    void write(u32 offset, u32 value);

    void set_network(net::NetBackend* network);
    void set_fast_io(bool fast) { fast_io_ = fast; }
    // Looks for frames from the host; to be called often.
    void poll_network();
    u64 frames_sent() const { return frames_sent_; }
    u64 frames_received() const { return frames_received_; }

private:
    u32& reg(u32 offset) { return regs_[offset / 4]; }
    void transmit();
    void receive(const std::vector<u8>& frame);
    void receive_waiting();
    void interrupt();
    u64 wire_cycles(std::size_t bytes) const;

    Bus& bus_;
    Scheduler& scheduler_;
    double cpu_hz_;
    IrqCallback on_irq_;
    Seeq8003 seeq_;
    net::NetBackend* network_ = nullptr;
    std::array<u32, kDmaSize / 4> regs_{};
    Timer tx_timer_, rx_timer_;
    u64 wire_free_ = 0;  // when the frame being sent is off the wire
    bool fast_io_ = false;
    u64 frames_sent_ = 0, frames_received_ = 0;
};

}  // namespace vb::ip12
