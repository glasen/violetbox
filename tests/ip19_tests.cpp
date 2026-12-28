// SPDX-License-Identifier: GPL-2.0-or-later
// Tests for the Everest IO4 board's devices.
#include <algorithm>
#include <vector>

#include "core/scheduler.h"
#include "machine/ip19/enet.h"
#include "mem/bus.h"
#include "net/net_backend.h"
#include "test.h"

using namespace sg;

namespace {

struct Wire final : net::NetBackend {
    std::vector<std::vector<u8>> sent;
    void send(const u8* frame, std::size_t length) override { sent.emplace_back(frame, frame + length); }
    void arrive(const std::vector<u8>& frame) { deliver(frame.data(), frame.size()); }
};

// The Ethernet with IRIX's set-up: 256 buffers each way, sending from 1 MiB, receiving at 2 MiB.
struct Rig {
    static constexpr u32 kTx = 0x100000, kRx = 0x200000;
    static constexpr double kHz = 100e6;
    u64 now = 0;
    Scheduler sched;
    std::vector<u8> ram = std::vector<u8>(4u << 20);
    Bus bus;
    Wire wire;
    u32 reset = 0;
    unsigned interrupts = 0;
    ip19::Enet enet{sched, kHz, bus, [this](bool level) { interrupts += level; }};

    Rig() {
        sched.set_clock([this] { return now; });
        bus.map_ram(0, ram.size(), ram.data());
        enet.connect(&wire);
        change(ip19::Enet::kResetSeeq, true);
        change(ip19::Enet::kResetSeeq, false);
        enet.write(0xA260, 7);
        enet.write(0xA2B0, 7);
        enet.write(0xA250, kTx);
        enet.write(0xA2A0, kRx);
        const u8 station[6] = {8, 0, 0x69, 1, 2, 3};
        for (u32 i = 0; i < 6; ++i) enet.write(0xA200 + 8 * i, station[i]);
        enet.write(0xA230, 0x0F);
        enet.write(0xA238, 0xBE);  // own address and broadcast, all interrupts
        enet.write(0xA2C0, (enet.read(0xA2B8) - 1) & 0xFF);
        change(ip19::Enet::kHoldOff, false);
        change(0x080, true);  // 1.5 ms
        arm();
    }
    void change(u32 bits, bool set) {
        reset = set ? reset | bits : reset & ~bits;
        enet.reset_bits(bits, set, reset);
    }
    void arm() {
        change(ip19::Enet::kArm, false);
        change(ip19::Enet::kArm, true);
    }
    void pass(double seconds) {
        const u64 end = now + static_cast<u64>(seconds * kHz);
        enet.service();
        while (sched.next_event() <= end) {
            now = sched.next_event();
            sched.run_due(now);
            enet.service();
        }
        now = end;
    }
    u32 word(u32 at) const { return u32{ram[at]} << 24 | u32{ram[at + 1]} << 16 | u32{ram[at + 2]} << 8 | ram[at + 3]; }
};

std::vector<u8> frame_to(u8 last, std::size_t length) {
    std::vector<u8> f(length, 0x5A);
    const u8 head[6] = {8, 0, 0x69, 1, 2, last};
    std::copy_n(head, 6, f.begin());
    return f;
}

}  // namespace

TEST(ip19_enet_sends_from_index_to_top) {
    Rig r;
    for (u32 i = 0; i < 2; ++i) {
        const u32 at = Rig::kTx + i * 2048, length = i ? 300 : 61;
        r.ram[at] = static_cast<u8>(length);
        r.ram[at + 1] = static_cast<u8>(length >> 8);
        for (u32 b = 0; b < length; ++b) r.ram[at + 2 + b] = static_cast<u8>(b + i);
    }
    r.enet.write(0xA270, 2);
    CHECK_EQ(r.enet.read(0xA268), 0u);  // it takes the wire's time
    r.pass(1e-3);
    CHECK_EQ(r.enet.read(0xA268), 2u);
    CHECK_EQ(r.wire.sent.size(), 2u);
    if (r.wire.sent.size() == 2) {
        CHECK_EQ(r.wire.sent[0].size(), 61u);
        CHECK_EQ(r.wire.sent[1].size(), 300u);
        CHECK_EQ(r.wire.sent[1][299], static_cast<u8>(300));
    }
    CHECK_EQ(r.word(Rig::kTx + 2044), 0x00080000u);  // sent, no underflow
    CHECK_EQ(r.word(Rig::kTx + 2048 + 2044), 0x00080000u);
}

TEST(ip19_enet_receives_what_is_addressed_to_it) {
    Rig r;
    r.wire.arrive(frame_to(9, 100));   // another station's
    r.wire.arrive(frame_to(3, 42));    // short: padded
    r.wire.arrive(frame_to(3, 1514));
    r.pass(5e-3);
    CHECK_EQ(r.enet.read(0xA2B8), 2u);
    CHECK_EQ(r.word(Rig::kRx + 2044), 0x00300000u | 60);
    CHECK_EQ(r.word(Rig::kRx + 2048 + 2044), 0x00300000u | 1514);
    CHECK_EQ(r.ram[Rig::kRx + 2 + 5], 3u);
    CHECK_EQ(r.ram[Rig::kRx + 2 + 41], 0x5Au);
    CHECK_EQ(r.ram[Rig::kRx + 2 + 42], 0u);
}

TEST(ip19_enet_waits_for_a_free_buffer) {
    Rig r;
    r.enet.write(0xA2C0, 1);  // one buffer
    r.wire.arrive(frame_to(3, 100));
    r.wire.arrive(frame_to(3, 200));
    r.pass(5e-3);
    CHECK_EQ(r.enet.read(0xA2B8), 1u);
    CHECK_EQ(r.word(Rig::kRx + 2048 + 2044), 0u);
    r.enet.write(0xA2C0, 2);
    r.pass(5e-3);
    CHECK_EQ(r.enet.read(0xA2B8), 2u);
    CHECK_EQ(r.word(Rig::kRx + 2048 + 2044) & 0x7FF, 200u);
}

TEST(ip19_enet_interrupts_once_each_time_it_is_armed) {
    Rig r;
    r.wire.arrive(frame_to(3, 100));
    r.pass(1e-3);
    CHECK_EQ(r.interrupts, 0u);  // held off
    r.pass(1e-3);
    CHECK_EQ(r.interrupts, 1u);
    r.arm();
    r.pass(5e-3);
    CHECK_EQ(r.interrupts, 1u);  // nothing new
    r.change(ip19::Enet::kArm, false);
    r.wire.arrive(frame_to(3, 100));
    r.pass(5e-3);
    CHECK_EQ(r.interrupts, 1u);
    r.arm();  // what came while it was not armed counts now
    r.pass(5e-3);
    CHECK_EQ(r.interrupts, 2u);
}
