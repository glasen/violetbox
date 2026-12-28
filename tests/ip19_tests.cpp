// SPDX-License-Identifier: GPL-2.0-or-later
// Tests for the Everest IO4 board's devices and RealityEngine2.
#include <algorithm>
#include <bit>
#include <initializer_list>
#include <vector>

#include "core/scheduler.h"
#include "machine/ip19/enet.h"
#include "machine/ip19/keyboard.h"
#include "machine/ip19/venice.h"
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

namespace {

// RealityEngine2 with the first 2 MiB of DMA addresses leading to the same memory addresses.
struct Board {
    static constexpr u32 kMail = 0x40000, kReturn = 0x50000;
    u64 now = 0;
    Scheduler sched;
    std::vector<u8> ram = std::vector<u8>(4u << 20), map_ram = std::vector<u8>(0x10000);
    Bus bus;
    std::vector<u32> interrupts;
    ip19::Venice venice{sched, 60e6, bus, map_ram, [this](u32 v) { interrupts.push_back(v); }};

    Board() {
        sched.set_clock([this] { return now; });
        bus.map_ram(0, ram.size(), ram.data());
        constexpr u32 kTable = 0x100000, kEntry = 0xC0000000 | kTable >> 11;
        for (u32 i = 0; i < 4; ++i) map_ram[4 + i] = static_cast<u8>(kEntry >> (24 - 8 * i));
        for (u32 i = 0; i < 512; ++i) bus.write(u64{kTable + 4 * i}, i);
        send(0x320, {0, kMail, 0x400, 4, 0x3F, 0, 1});
        send(0x382, {0, kReturn, 0x1000});
    }
    void send(u32 cmd, std::initializer_list<u32> words) {
        u32 at = cmd << 5;
        for (const u32 w : words) venice.fifo_write(at, w), at = 0;
        venice.fifo_write(0xFF << 5, 0);
    }
    void data(std::initializer_list<u32> words) {
        venice.fifo_write(0x1C0 << 5, static_cast<u32>(words.size()));
        for (const u32 w : words) venice.fifo_write(0, w);
        venice.fifo_write(0xFF << 5, 0);
    }
    u32 word(u32 at) {
        u32 v = 0;
        bus.read(u64{at}, v);
        return v;
    }
    u32 reg(u32 at) {
        u64 v = 0;
        venice.read(at, 4, v);
        return static_cast<u32>(v);
    }
    // Context 1: colours 5 on 9, the window at 100, 200, 50 wide and 40 high.
    void context(u32 function, u32 fill) {
        const auto f = [](float v) { return std::bit_cast<u32>(v); };
        send(0x12D, {1, ~0u, 5, 9, function, 0, 0, 100, 200, 0, 0, fill, 0, 0, 0, 0, 0, 0, 0,
                     f(99), f(150), f(1024 - 200), f(1023 - 240), 0, 0, 0, 0});
        send(0x111, {1});
    }
    // Pixels as the driver reads them back, eight bits each.
    std::vector<u32> row(u32 x, u32 y, u32 count) {
        send(0x114, {5, 8});
        send(0x086, {count, 1, x, 1023 - y, 0, count - 1});
        std::vector<u32> out;
        for (u32 i = 0; i < count; ++i) out.push_back(ram[kReturn + 4 + i]);
        return out;
    }
};
using Pixels = std::vector<u32>;

}  // namespace

TEST(ip19_venice_messages) {
    Board b;
    b.send(0x342, {4, 6, 1});
    b.send(0x342, {4, 10, 77});
    CHECK_EQ(b.interrupts.size(), 1u);
    CHECK_EQ(b.interrupts.at(0), 0x3F04u);
    CHECK_EQ(b.word(Board::kMail), 6u);
    CHECK_EQ(b.word(Board::kMail + 4), 1u);
    b.venice.write(0x9900, 4, 0);  // taken: the next one comes
    CHECK_EQ(b.interrupts.size(), 2u);
    CHECK_EQ(b.word(Board::kMail), 10u);
    CHECK_EQ(b.word(Board::kMail + 4), 77u);
}

TEST(ip19_venice_retrace) {
    Board b;
    b.venice.power_on();
    b.venice.write(0x9800, 4, 2);
    b.venice.write(0x98A0, 4, 0xBD);
    b.send(0x3D2, {7});
    CHECK_EQ(b.reg(0x8010), 0u);
    b.now = 1'100'000;  // a sixtieth of a second is a million cycles
    b.sched.run_due(b.now);
    CHECK_EQ(b.reg(0x8010), 7u);
    CHECK_EQ(b.interrupts.size(), 1u);
    CHECK_EQ(b.interrupts.at(0), 0x3D02u);
}

TEST(ip19_venice_chip_number) {
    Board b;
    b.venice.write(0xA800, 4, 0x14);  // chain 4, single bits
    b.venice.write(0xA810, 4, 0x12);
    u32 id = 0;
    for (unsigned i = 0; i < 32; ++i) {
        b.venice.write(0xA808, 4, 0);
        id |= (b.reg(0xA808) >> 7 & 1) << i;
    }
    CHECK_EQ(id, 0x01808057u);
}

TEST(ip19_venice_raster_boards) {
    Board b;
    u64 present = 1, terminated = 0;
    b.venice.window_read(0x850980, 4, present);  // (a bit is 0 for each board)
    b.venice.window_read(0x851180, 4, terminated);
    CHECK_EQ(present & 15, 0u);
    CHECK_EQ(terminated & 15, 15u);
}

TEST(ip19_venice_boxes_and_clipping) {
    Board b;
    b.context(3, 0);
    b.send(0x19D, {90, 200, 103, 201});  // starts left of the window
    CHECK(b.row(98, 200, 6) == Pixels({0, 0, 5, 5, 5, 0}));
    b.send(0x096, {47u << 16 | 39, 10u << 16 | 10});  // relative to the window, over its corner
    CHECK(b.row(146, 239, 6) == Pixels({0, 5, 5, 5, 0, 0}));
    CHECK(b.row(146, 240, 6) == Pixels({0, 0, 0, 0, 0, 0}));
    CHECK_EQ(b.word(Board::kReturn), 1u);  // says that the pixels are there
    b.send(0x15D, {120, 210, 122, 211});
    b.send(0x0D5, {118u << 16 | 210, 9});
    CHECK(b.row(118, 210, 6) == Pixels({0, 0, 5, 5, 0, 0}));
    b.send(0x15D, {0xFFFFFF, 0, 0, 0});
    b.context(6, 0);  // exclusive or
    b.send(0x0D5, {119u << 16 | 210, 1});
    CHECK(b.row(118, 210, 6) == Pixels({0, 5, 0, 5, 0, 0}));
}

TEST(ip19_venice_copies_and_images) {
    Board b;
    b.context(3, 0);
    b.send(0x114, {5, 8});
    b.send(0x028, {5, 2, 110, 1024 - 212, 4, 0, 0, 0, 8, 0, 0, 0, 4, 0, 0, 0});
    b.send(0x1C0, {2, 0x01020304, 0x05000000, 0x300, 0});  // in two parts, with words for the FCG after the first
    b.data({0x11121314, 0x15000000});
    CHECK(b.row(109, 210, 7) == Pixels({0, 1, 2, 3, 4, 5, 0}));
    CHECK(b.row(109, 211, 7) == Pixels({0, 0x11, 0x12, 0x13, 0x14, 0x15, 0}));
    b.send(0x122, {5, 2, 110, 1024 - 212, 111, 1024 - 213, 1, 4});  // overlaps itself
    CHECK(b.row(109, 210, 7) == Pixels({0, 1, 2, 3, 4, 5, 0}));
    CHECK(b.row(109, 211, 7) == Pixels({0, 0x11, 1, 2, 3, 4, 5}));
    CHECK(b.row(109, 212, 7) == Pixels({0, 0, 0x11, 0x12, 0x13, 0x14, 0x15}));
}

TEST(ip19_venice_text) {
    Board b;
    b.context(3, 0);
    b.send(0x050, {0x02461111});
    b.send(0x1E0, {4, 2, 3, 3, 1, 2, 2});  // two rows in a word
    b.data({0xA0004000, 0xE0000000});
    CHECK(b.row(103, 202, 5) == Pixels({0, 5, 0, 5, 0}));
    CHECK(b.row(103, 203, 5) == Pixels({0, 0, 5, 0, 0}));
    CHECK(b.row(103, 204, 5) == Pixels({0, 5, 5, 5, 0}));
    b.send(0x13A, {0x02461111});
    b.send(0x1A4, {0, 10, 12, 1, 0, 2, 2, 0, 1});  // three cells of 12, two of them in the first word
    b.data({0x80080000, 0xC0000000});
    const auto line = b.row(100, 210, 37);
    for (u32 x = 0; x < 36; ++x) CHECK_EQ(line[x], x == 0 || x == 12 || x == 24 || x == 25 ? 5u : 9u);
    CHECK_EQ(line[36], 0u);
}

TEST(ip19_venice_picture) {
    Board b;
    b.context(3, 0);
    b.send(0x19D, {100, 200, 101, 201});
    b.send(0x05B, {3, 0x500, 8});
    b.send(0x11F, {1, 3, 100, 200, 100, 200});
    b.send(0x0D1, {0x500});
    b.send(0x130, {0x505});
    b.data({0xFFu << 22 | 0x80u << 12 | 0x40u << 2});
    b.send(0x1D1, {0});
    std::vector<u32> picture;
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0xFF8040u);
    CHECK_EQ(picture.at(200 * 1280 + 101), 0u);
    // The overlay hides it, until it is cleared again.
    b.send(0x05B, {0x28, 0x10, 2});
    b.send(0x0D1, {0x11});
    b.data({0xFFu << 2});
    for (const u32 v : {1u, 0u, 1u}) {
        b.send(0x12D, {2, ~0u, v, 0, 3, 0, 0x18, 100, 200, 0, 0, 0, 0, 0, 0xC0000, 0, 3, 0x20, 0,
                       0, std::bit_cast<u32>(1280.0f), std::bit_cast<u32>(1024.0f), 0, 0, 0, 0, 0});
        b.send(0x111, {2});
        b.send(0x19D, {100, 200, 101, 201});
        b.venice.raster().compose(picture);
        CHECK_EQ(picture.at(200 * 1280 + 100), v ? 0x0000FFu : 0xFF8040u);
    }
    b.send(0x11F, {0xF8, 0, 0, 0, 1279, 1023});
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0xFF8040u);
}

TEST(ip19_keyboard_and_mouse) {
    u64 now = 0;
    Scheduler sched;
    sched.set_clock([&] { return now; });
    std::vector<u32> keys, mouse;
    ip19::Keyboard kb(sched, 1e6, [&](u8 b) { keys.push_back(b); return true; }, [&](u8 b) { mouse.push_back(b); return true; });
    const auto pass = [&](u64 us) {
        for (const u64 end = now + us; now < end; now += 1000) sched.run_due(now);
    };
    kb.control(0x10);  // which keyboard?
    kb.key(10, true);
    kb.key(10, false);
    pass(20'000);
    CHECK(keys == Pixels({110}));  // 600 baud: one character takes 18 ms
    pass(80'000);
    CHECK(keys == Pixels({110, 0, 10, 10 | 0x80}));
    kb.repeat(10);  // not switched on
    kb.control(0x80);
    kb.repeat(10);
    kb.repeat(ip19::Keyboard::kLeftShift);  // never
    pass(80'000);
    CHECK_EQ(keys.size(), 5u);

    kb.move(-300, -2);
    pass(100'000);
    CHECK(mouse == Pixels({0x87, 0x88, 0xFE, 0x88, 0, 0x87, 0xC4, 0, 0, 0}));
    mouse.clear();
    kb.button(0, true);
    kb.button(0, false);
    pass(100'000);
    CHECK(mouse == Pixels({0x83, 0, 0, 0, 0, 0x87, 0, 0, 0, 0}));
}
