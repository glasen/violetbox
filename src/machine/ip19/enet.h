// SPDX-License-Identifier: GPL-2.0-or-later
// Ethernet of the Everest IO4 board: the EPC's transmit and receive rings in
// front of a Seeq 80C03.
//
// Each ring is 2 to 256 buffers of 2 KiB in one contiguous piece of memory.
// The EPC works from the ring's index up to its top, which the driver moves.
// A frame starts at byte 2 of its buffer; the last word holds the Seeq's
// status (bits 23:16) and, when received, the length. Before sending, the
// driver leaves the length in bytes 0 (low) and 1 (high).
//
// Interrupts are armed for one at a time, by a bit of the EPC's peripheral
// reset register: the first event after that starts the hold-off timer, whose
// end raises the interrupt. An event that finds it disarmed counts once it is
// armed again.
//
// References: IRIX sys/EVEREST/epc.h, and the use IRIX 6.5's driver (if_ee)
// makes of it.
#pragma once

#include <array>
#include <functional>
#include <vector>

#include "core/scheduler.h"
#include "devices/seeq8003.h"
#include "mem/bus.h"
#include "net/net_backend.h"

namespace vb::ip19 {

class Enet {
public:
    static constexpr u32 kArm = 0x010, kHoldOff = 0x180, kResetSeeq = 0x200;  // of the EPC's peripheral reset register

    Enet(Scheduler& scheduler, double cpu_hz, Bus& bus, std::function<void(bool)> interrupt);

    static bool handles(u32 off) { return (off >= 0x8000 && off < 0x8020) || (off >= 0xA200 && off < 0xA2E0); }
    u32 read(u32 off);
    void write(u32 off, u32 value);
    // The EPC's peripheral reset register: `bits` set or cleared, `now` its value after that.
    void reset_bits(u32 bits, bool set, u32 now);

    void connect(net::NetBackend* backend) { net_ = backend; }
    // 1 Gbit/s instead of the real 10 Mbit/s.
    void set_fast(bool fast) { bits_per_second_ = fast ? 1e9 : 10e6; }
    u64 frames_sent = 0, frames_received = 0;
    // Collects frames that have arrived from outside.
    void service() {
        if (net_ && !receive_timer_.active() && net_->pending()) receive_timer_.schedule_in(cycles(60));
    }

private:
    struct Ring {
        u64 base = 0;
        u32 limit = 0, index = 0, top = 0;
        std::array<u32, 8> regs{};
        u32 mask() const { return (2u << limit) - 1; }
        u64 buffer() const { return base + u64{index} * 2048; }
        void advance() { index = (index + 1) & mask(); }
    };

    u64 cycles(std::size_t bytes) const;  // how long a frame is on the wire
    void start_sending();
    void send_one();
    void collect();
    void take_in(const u8* frame, std::size_t length);
    void event();

    Bus& bus_;
    std::function<void(bool)> interrupt_;
    double cpu_hz_, bits_per_second_ = 10e6;
    Seeq8003 seeq_;
    net::NetBackend* net_ = nullptr;
    Ring tx_, rx_;
    std::vector<u8> sending_;
    Timer send_timer_, receive_timer_, hold_off_timer_;
    u32 reset_ = 0;
    bool armed_ = false, event_ = false, loopback_ = false;
};

}  // namespace vb::ip19
