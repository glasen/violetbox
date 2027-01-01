// SPDX-License-Identifier: GPL-2.0-or-later
// Tests for the Everest IO4 board's devices and RealityEngine2.
#include <algorithm>
#include <bit>
#include <initializer_list>
#include <filesystem>
#include <fstream>
#include <set>
#include <vector>

#include "core/scheduler.h"
#include "machine/ip19/audio_board.h"
#include "machine/ip19/enet.h"
#include "machine/ip19/ip19.h"
#include "devices/serial_keyboard.h"
#include "machine/ip19/roms.h"
#include "machine/ip19/venice.h"
#include "mem/bus.h"
#include "net/net_backend.h"
#include "mips_asm.h"
#include "test.h"

using namespace vb;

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

TEST(ip19_enet_is_a_hundred_times_as_fast_with_fast_io) {
    Rig r;
    r.ram[Rig::kTx + 1] = 1500 >> 8;
    r.ram[Rig::kTx] = 1500 & 0xFF;
    r.enet.set_fast(true);
    r.enet.write(0xA270, 1);
    r.pass(20e-6);  // 1.2 ms at the real rate
    CHECK_EQ(r.wire.sent.size(), 1u);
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
    const bool beside;  // drawing on a thread of its own
    u64 now = 0;
    Scheduler sched;
    std::vector<u8> ram = std::vector<u8>(4u << 20), map_ram = std::vector<u8>(0x10000);
    Bus bus;
    std::vector<u32> interrupts;
    ip19::Venice venice{sched, 60e6, bus, map_ram, [this](u32 v) { interrupts.push_back(v); }, beside};

    explicit Board(bool started = true, bool drawn_beside = true) : beside(drawn_beside) {  // by the driver, or as after power-on
        sched.set_clock([this] { return now; });
        bus.map_ram(0, ram.size(), ram.data());
        constexpr u32 kTable = 0x100000, kEntry = 0xC0000000 | kTable >> 11;
        for (u32 i = 0; i < 4; ++i) map_ram[4 + i] = static_cast<u8>(kEntry >> (24 - 8 * i));
        for (u32 i = 0; i < 512; ++i) bus.write(u64{kTable + 4 * i}, i);
        if (!started) return;
        send(0x320, {0, kMail, 0x400, 4, 0x3F, 0, 1});
        send(0x382, {0, kReturn, 0x1000});
        venice.write(0x9900, 4, 0);  // the driver has read the message that the geometry engines are ready
        interrupts.clear();
    }
    static u32 f(float v) { return std::bit_cast<u32>(v); }
    // A program's context: number 1, with a window at 100, 200 (from the top), 64 wide and 32 high.
    void program(bool indexed = false) {
        send(0x3CA, {1});
        send(0x3C2, {0, 0x60000, 0x1330});
        send(0x318, {0, 0x61000, 0x4000});
        send(0x382, {0, 0x62000, 0x1000});
        send(0x05B, {12, indexed ? 0x1000u : 0u, indexed ? 12u : 0u});
        send(0x11F, {1, 12, 100, 200, 163, 231});
        send(0x3AF, {12 << 16 | 1, 100 << 16 | (1024 - 232), 64 << 16 | 32, 0});
        send(0x035, {0, 0, 64, 32});
    }
    // The pixel of the window, from its lower left corner
    u32 pixel(u32 x, u32 y) {
        std::vector<u32> picture;
        venice.raster().compose(picture);
        return picture.at((231 - y) * 1280 + 100 + x);
    }
    void quad(float x1, float y1, float x2, float y2, float z) {
        send(0x011, {0});
        send(0x002, {f(x1), f(y1), f(z)});
        send(0x002, {f(x2), f(y1), f(z)});
        send(0x002, {f(x2), f(y2), f(z)});
        send(0x002, {f(x1), f(y2), f(z)});
        send(0x007, {0});
    }
    void send(u32 cmd, const std::vector<u32>& words) {
        u32 at = cmd << 5;
        for (const u32 w : words) venice.fifo_write(at, w), at = 0;
        venice.fifo_write(0xFF << 5, 0);
    }
    void data(const std::vector<u32>& words) {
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

TEST(ip19_venice_ready) {
    Board b;
    b.send(0x320, {0, Board::kMail, 0x400, 4, 0x3F, 0, 1});
    CHECK_EQ(b.interrupts.size(), 1u);
    CHECK_EQ(b.word(Board::kMail), 0u);
    CHECK_EQ(b.word(Board::kMail + 12), 12u);  // geometry engines
}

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

TEST(ip19_venice_rm5) {
    for (const bool rm5 : {false, true}) {
        Board b;
        if (rm5) b.venice.use_rm5();
        b.venice.write(0xA800, 4, 3);  // the last raster board's chain, a byte at a time
        b.venice.write(0xA810, 4, 0x12);
        std::vector<u32> data;
        for (unsigned i = 0; i < 0x400; ++i) b.venice.write(0xA808, 4, 0), data.push_back(static_cast<u32>(b.reg(0xA808)));
        CHECK_EQ(data[572] >> 5 & 3, rm5 ? 3u : 0u);
    }
}

// Loads a video format into the display board as the driver does: three kinds of line (blank, picture, the last of the
// picture), each with its signals at places five pixels wide, then how many of which kind follow each other.
static void video_format(Board& b, u32 from, u32 width, u32 height) {
    const auto reg = [&b](u32 at, u32 v) { b.venice.window_write(0x858800 + 8 * at, 4, v); };
    for (u32 kind = 0; kind < 3; ++kind)
        for (u32 place = 0; place < 512; ++place) {
            reg(0, 1), reg(1, place & 255), reg(0, 0x41), reg(1, kind << 1 | place >> 8);
            for (const u32 signal : {0x00u, 0x30u, 0x31u}) {
                const u32 at = signal == 0 ? 0 : signal == 0x30 ? from / 5 : (from + width) / 5;
                reg(6, signal), reg(7, (kind || !signal) && place == at);
            }
        }
    reg(0, 1);
    u32 step = 0;
    const auto lines = [&](u32 kind, u32 n) { reg(1, step++), reg(2, kind), reg(5, n); };
    lines(0, 40);
    for (u32 left = height - 1; left; left -= std::min(left, 255u)) lines(1, std::min(left, 255u));
    lines(2, 1);
    while (step < 64) lines(0, 0);
    reg(0, 0x30);
}

// The monitor shows as much of the raster memory as the format says, from the upper left corner.
TEST(ip19_venice_video_format) {
    Board b;
    b.context(3, 0);
    b.send(0x19D, {90, 200, 103, 201});
    const auto shows = [&b](unsigned w, unsigned h) {
        std::vector<u32> out;
        unsigned width = 0, height = 0;
        b.venice.raster().render_full(out, width, height);
        return width == w && height == h && out.size() == std::size_t{w} * h && out[200 * w + 99] == 0 && out[200 * w + 100] != 0;
    };
    CHECK(shows(1280, 1024));
    video_format(b, 120, 800, 600);
    CHECK(shows(800, 600));
    video_format(b, 300, 1280, 1024);
    CHECK(shows(1280, 1024));
    video_format(b, 300, 1600, 1200);  // more than there is
    CHECK(shows(1280, 1024));
}

// IRIX loads a cursor's shape once and afterwards only names it in the display board's list.
TEST(ip19_venice_cursor) {
    Board b;
    const auto reg = [&b](u32 at, u32 v) { b.venice.window_write(0x800000 + at, 4, v); };
    const auto shape = [&](u32 n, std::initializer_list<u32> row) {
        b.send(0x136, {n * 8});
        b.data(row);
        b.send(0x110, {n});
    };
    const auto show = [&](u32 n) {
        for (const u32 v : {0x22Cu, 0x23E + n * 0x230, 0x284 + n * 0x230, 0x21Au}) reg(0x58500, 0x80000000 | v);
    };
    const auto pixels = [&b] {
        std::vector<u32> out;
        b.venice.raster().compose(out);
        return Pixels(out.begin() + 5 * 1280 + 300, out.begin() + 5 * 1280 + 304);
    };
    video_format(b, 300, 1280, 1024);
    reg(0x1138, 0x76), reg(0x1140, 2), reg(0x1148, 5), reg(0x1150, 0);  // 330 + 300, 5
    reg(0x1188, 0x0000FF), reg(0x1190, 0x00FF00), reg(0x1198, 0x800000);
    shape(3, {0x60A00000, 0, 0, 0});  // the background, the foreground, both, nothing
    CHECK(pixels() == Pixels({0, 0, 0, 0}));
    show(3);
    CHECK(pixels() == Pixels({0xFF0000, 0x00FF00, 0x000080, 0}));
    shape(27, {0x10000000, 0, 0, 0});
    show(27);
    CHECK(pixels() == Pixels({0, 0, 0, 0x00FF00}));
    show(3);
    CHECK(pixels() == Pixels({0xFF0000, 0x00FF00, 0x000080, 0}));
    // A shape has 64 rows; its neighbour, loaded later, must leave all of them alone.
    const auto tall = [&](u32 n, u32 word) {
        std::vector<u32> rows(256, 0);
        for (std::size_t i = 0; i < rows.size(); i += 4) rows[i] = word;
        b.send(0x136, {n * 8, 0x300, 0});
        b.data(rows);
        b.send(0x110, {n});
    };
    tall(30, 0x80000000), tall(29, 0x40000000), tall(31, 0x40000000);
    show(30);
    std::vector<u32> screen;
    b.venice.raster().compose(screen);
    for (std::size_t row = 5; row < 5 + 64; ++row) CHECK(screen[row * 1280 + 300] == 0x00FF00 && screen[row * 1280 + 301] == 0);
    show(3);
    int x = 0, y = 0;
    CHECK(b.venice.raster().cursor_position(x, y) && x == 300 && y == 5);
    reg(0x58500, 0x8000021F);  // lines across the whole screen, in the third colour
    b.venice.raster().compose(screen);
    CHECK(b.venice.raster().cursor_position(x, y) && x == 331 && y == 36);
    CHECK(std::ranges::count(screen, 0x000080u) == 1280 + 1024 - 1 && screen[36 * 1280] == 0x000080 && screen[1023 * 1280 + 331] == 0x000080);
    reg(0x58500, 0x80000215);
    CHECK(!b.venice.raster().cursor_position(x, y));
}

TEST(ip19_venice_boxes_and_clipping) {
    Board b;
    b.context(3, 0);
    b.send(0x19D, {90, 200, 103, 201});  // starts left of the window
    CHECK(b.row(98, 200, 6) == Pixels({0, 0, 5, 5, 5, 0}));
    b.send(0x096, {47u << 16 | 39, 10u << 16 | 10});  // relative to the window, over its corner
    CHECK(b.row(146, 239, 6) == Pixels({0, 5, 5, 5, 0, 0}));
    CHECK(b.row(146, 240, 6) == Pixels({0, 0, 0, 0, 0, 0}));
    CHECK_EQ(b.word(Board::kReturn), 0x8007FCu);  // says that the pixels are there
    b.send(0x15D, {120, 210, 122, 211});
    b.send(0x0D5, {118u << 16 | 210, 9});
    CHECK(b.row(118, 210, 6) == Pixels({0, 0, 5, 5, 0, 0}));
    b.send(0x15D, {0xFFFFFF, 0, 0, 0});
    b.context(6, 0);  // exclusive or
    b.send(0x0D5, {119u << 16 | 210, 2});
    CHECK(b.row(118, 210, 6) == Pixels({0, 5, 0, 5, 0, 0}));
}

TEST(ip19_venice_eight_points) {
    Board b;
    b.context(3, 0);
    std::vector<u32> points;
    for (u32 i = 0; i < 8; ++i) points.push_back((10 + 2 * i) << 16 | 10);  // in the window
    b.send(0x0A2, points);
    CHECK(b.row(109, 210, 17) == Pixels({0, 5, 0, 5, 0, 5, 0, 5, 0, 5, 0, 5, 0, 5, 0, 5, 0}));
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
    // Rows can begin with unused bits, here 24, and are a word longer for it.
    b.send(0x028, {3, 2, 110, 1024 - 222, 4, 0, 0, 0xF180000, 8, 8, 0x3331, 0, 4, 1, 2, 16});
    b.data({0xFFFFFF01, 0x0203FFFF, 0xFFFFFF11, 0x1213FFFF});
    CHECK(b.row(109, 220, 5) == Pixels({0, 1, 2, 3, 0}));
    CHECK(b.row(109, 221, 5) == Pixels({0, 0x11, 0x12, 0x13, 0}));
    // A window has two buffers, and the X server moves both: mode 7 names the one it reads and draws.
    const auto move = [&b] { b.send(0x122, {5, 1, 110, 1024 - 211, 112, 1024 - 211, 0, 4}); };
    b.send(0x095, {7, 0x1000});  // (IRIX 6.5: 5000)
    CHECK(b.row(109, 210, 7) == Pixels({0, 0, 0, 0, 0, 0, 0}));
    b.send(0x19D, {110, 210, 112, 211});
    move();
    CHECK(b.row(109, 210, 7) == Pixels({0, 5, 5, 5, 5, 0, 0}));
    b.send(0x095, {7, 0});
    CHECK(b.row(109, 210, 7) == Pixels({0, 1, 2, 3, 4, 5, 0}));
    move();
    CHECK(b.row(109, 210, 8) == Pixels({0, 1, 2, 1, 2, 3, 4, 5}));
    // A program that draws with X into the one that is not shown (gmemusage): the context names it.
    b.send(0x12D, {2, ~0u, 6, 0, 3, 0, 0, 100, 200, 0, 0, 0, 0, 0, 0, 0, 0, 0x10000010, 0,
                   Board::f(99), Board::f(150), Board::f(1024 - 200), Board::f(1023 - 240), 0, 0, 0, 0});
    b.send(0x111, {2});
    b.send(0x19D, {110, 210, 112, 211});
    CHECK(b.row(109, 210, 5) == Pixels({0, 6, 6, 5, 5}));
    b.context(3, 0);
    CHECK(b.row(109, 210, 8) == Pixels({0, 1, 2, 1, 2, 3, 4, 5}));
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
    b.send(0x1A4, {0, 10, 12, 1, 2, 3, 2, 1, 0});  // three cells of 12, two of them in the first word
    b.data({0x80080000, 0xC0000000});
    const auto line = b.row(100, 210, 37);
    for (u32 x = 0; x < 36; ++x) CHECK_EQ(line[x], x == 0 || x == 12 || x == 24 || x == 25 ? 5u : 9u);
    CHECK_EQ(line[36], 0u);
    // A bitmap wider than a word comes row by row; here the first 30 bits of each are unused.
    b.send(0x1D0, {0x02461111});
    b.send(0x164, {110, 230, 4, 2, 30, 2, 4, 1, 1});
    b.data({0xFFFFFFFE, 0x7FFFFFFF, 0xFFFFFFFD, 0xBFFFFFFF});
    CHECK(b.row(109, 230, 6) == Pixels({0, 5, 0, 0, 5, 0}));
    CHECK(b.row(109, 231, 6) == Pixels({0, 0, 5, 5, 0, 0}));
}

TEST(ip19_venice_spans_with_a_tile) {
    Board b;
    b.context(3, 1);
    b.send(0x1B0, {7});
    std::vector<u32> tile;
    for (u32 y = 0; y < 32; ++y) tile.push_back(y & 1 ? 0xAAAAAAAA : 0x55555555);
    b.data(tile);
    b.send(0x151, {7});
    b.send(0x1B0, {6});  // loading another one does not choose it
    b.data(std::vector<u32>(32, ~0u));
    b.send(0x12D, {1, ~0u, 5, 9, 3, 0, 0, 100, 200, 5, 2, 1, 7, 8, 0, 0, 0, 0, 0, Board::f(99), Board::f(150), Board::f(1024 - 200), Board::f(1023 - 240), 0, 0, 0, 0});
    b.send(0x111, {1});
    b.send(0x095, {1, 1});
    b.send(0x022, {110u << 16 | 210, 110u << 16 | 211, 116u << 16 | 210, 116u << 16 | 211, 4, 3, 1, 0});
    CHECK(b.row(109, 210, 9) == Pixels({0, 7, 8, 7, 8, 0, 0, 7, 0}));
    CHECK(b.row(109, 211, 9) == Pixels({0, 8, 7, 8, 0, 0, 0, 0, 0}));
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
    // The second overlay has its own colours and is below the first.
    b.send(0x05B, {0x20, 0x200, 8});
    b.send(0x0D1, {0x203});
    b.data({0xFFu << 12});
    b.send(0x12D, {2, ~0u, 3, 0, 3, 0, 0x12, 100, 200, 0, 0, 0, 0, 0, 0, 0x300000, 3, 0x40, 0, 0,
                   std::bit_cast<u32>(1280.0f), std::bit_cast<u32>(1024.0f), 0, 0, 0, 0, 0});
    b.send(0x111, {2});
    b.send(0x19D, {100, 200, 101, 201});
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0x00FF00u);
    b.send(0x11F, {0xF8, 1, 0, 0, 1279, 1023});
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0x0000FFu);
    b.send(0x11F, {0xF8, 0, 0, 0, 1279, 1023});
    b.send(0x11F, {0xD2, 0, 0, 0, 1279, 1023});
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0xFF8040u);
    // It has four windows with colours of their own; giving one a place leaves the pixels.
    b.send(0x05B, {0x22, 0x300, 2});
    b.send(0x0D1, {0x303});
    b.data({0xFFu << 22});
    b.send(0x11F, {2, 2, 0, 0, 1279, 1023});
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0xFF8040u);
    b.send(0x111, {2});
    b.send(0x19D, {100, 200, 101, 201});
    b.venice.raster().compose(picture);
    CHECK_EQ(picture.at(200 * 1280 + 100), 0xFF0000u);
}

TEST(ip19_keyboard_and_mouse) {
    u64 now = 0;
    Scheduler sched;
    sched.set_clock([&] { return now; });
    std::vector<u32> keys, mouse;
    SerialKeyboard kb(sched, 1e6, [&](u8 b) { keys.push_back(b); return true; }, [&](u8 b) { mouse.push_back(b); return true; });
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
    kb.repeat(SerialKeyboard::kLeftShift);  // never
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

// The driver takes one program's state off the board and puts another's on it. The
// window arrives before the state that it belongs to.
TEST(ip19_venice_prom_screen) {
    Board b{false};
    // The board's ROM: a mark, and a sum over everything from byte 16
    const auto rom = [&](u32 at) {
        u32 v = 0;
        for (u32 i = 0; i < 4; ++i) {
            u64 byte = 0;
            b.venice.window_read((b.reg(0x8000) & 0xFFFFFF) * 8 + (at + i) * 8, 8, byte);
            v = v << 8 | static_cast<u32>(byte & 0xFF);
        }
        return v;
    };
    CHECK_EQ(rom(0), 0x11EEu);
    u32 sum = 0;
    for (u32 at = 16; at < rom(4); at += 4) {
        const u32 v = rom(at);
        sum += (v >> 24) + (v >> 16 & 255) + (v >> 8 & 255) + (v & 255);
    }
    CHECK_EQ(rom(8), sum);
    // The board answers only when its command processor has a program
    b.send(0x308, {5, 0, 0, 0});
    CHECK_EQ(b.reg(0x9000), 0u);
    b.venice.fifo_write(0x8000 | 0x3F7 << 5, 2);
    b.venice.fifo_write(0, 0);
    b.venice.fifo_write(0, 0);
    b.send(0x308, {5, 0, 0, 0});
    CHECK_EQ(b.reg(0x9000), 5u);
    // Colours, boxes and characters, y from the bottom
    b.send(0x306, {1, 0, 0, 0, 0, 0});
    b.send(0x01D, {7, 255, 0, 0});
    b.send(0x01D, {8, 0, 0, 255});
    b.send(0x170, {7});
    b.send(0x05D, {10, 20, 11, 21});
    b.send(0x170, {8});
    b.send(0x017, {100, 50});
    for (int i = 0; i < 2; ++i) {
        b.send(0x0CE, {0});
        b.send(0x1B7, {0, 3, 2, 1, ~0u});
        b.send(0x1C0, {1, 0x8000A000});
        b.send(0x185, {9, 0});
    }
    // The arrow: a chip with an address, its shape and its registers
    const auto arrow = [&](u32 reg, u32 v) { b.venice.window_write(0x856000 + 8 * reg, 4, v * 0x101); };
    arrow(0, 0), arrow(1, 0), arrow(2, 0x80);
    arrow(0, 0), arrow(1, 0);
    for (const u32 v : {0x48u, 0x2Cu, 1u, 5u, 0u}) arrow(3, v);
    std::vector<u32> out;
    b.venice.raster().compose(out);
    const auto at = [&](u32 x, u32 up) { return out[(1023 - up) * 1280 + x]; };
    CHECK_EQ(at(10, 20), 0xFF0000u);
    CHECK_EQ(at(11, 21), 0xFF0000u);
    CHECK_EQ(at(12, 21), 0u);
    CHECK_EQ(at(101, 49), 0xFFu);
    CHECK_EQ(at(103, 49), 0u);
    CHECK_EQ(at(103, 50), 0xFFu);
    CHECK_EQ(at(110, 49), 0xFFu);
    CHECK_EQ(out[5 * 1280 + 300], 0xFF0000u);
}

// With a VME bus beside the board, IRIX gives the board's memory accesses addresses from 4 GiB on.
TEST(ip19_venice_uses_the_upper_address_bits) {
    Board b(false);
    std::copy_n(b.map_ram.begin(), 8, b.map_ram.begin() + 0x4000);
    std::fill_n(b.map_ram.begin(), 8, u8{0});
    b.send(0x320, {0, Board::kMail, 0x400, 4, 0x3F, 0, 1});
    CHECK(b.interrupts.empty());  // no mailbox there
    b.venice.write(0x8040, 4, 1);
    b.send(0x320, {0, Board::kMail, 0x400, 4, 0x3F, 0, 1});
    CHECK_EQ(b.interrupts.size(), 1u);
}

// The kernel's messages, before IRIX's graphics start, are characters for a program in the board.
TEST(ip19_venice_shows_the_kernels_messages) {
    Board b(false);
    ip19::VeniceRaster& raster = b.venice.raster();
    const auto picture = [&] {
        std::vector<u32> out;
        unsigned w = 0, h = 0;
        CHECK(raster.render_full(out, w, h));
        CHECK_EQ(w, 1280u);
        CHECK_EQ(h, 1024u);
        return out;
    };
    b.send(0x306, {1, 0, 0, 0, 0, 0});
    const auto starts = raster.starts();
    const auto empty = picture();
    b.send(0x01D, {7, 255, 0, 0}), b.send(0x170, {7}), b.send(0x05D, {10, 20, 11, 21});  // the PROM's picture
    CHECK(picture() != empty);
    for (const char c : std::string_view("IRIX\nRelease")) b.send(0x307, {static_cast<u32>(c)});
    CHECK_EQ(raster.starts(), starts + 1);  // the PROM's picture ends
    int x, y;
    CHECK(!raster.cursor_position(x, y));
    firmware::Screen expected;
    expected.open_window();
    for (const char c : std::string_view("IRIX\r\nRelease")) expected.put(static_cast<u8>(c));
    std::vector<u32> text;
    unsigned w, h;
    expected.render_full(text, w, h);
    CHECK(picture() == text);
    raster.end_text_screen();
    CHECK(picture() == empty);
}

// The R10000 board has no addresses for commands: all is words, a command's number before its own. It needs no write
// after the last one.
TEST(ip19_venice_commands_as_words) {
    Board b;
    const auto words = [&](std::initializer_list<u32> list) { for (const u32 w : list) b.venice.fifo_write(0, w); };
    words({0x308, 5, 0, 0, 0});
    CHECK_EQ(b.reg(0x9000), 5u);
    words({0x7F7, 3, 0, 1, 0x306});  // microcode: how many words follow, then those, which are no commands
    words({0x327, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14});  // the geometry engines' loader, and a part of a program
    words({0x32B, 0x1000, 1});
    for (int i = 0; i < 16; ++i) words({0xDEADBEEF});
    words({0x320, 0, Board::kMail, 0x400, 4, 0x3F, 0, 1});
    CHECK_EQ(b.interrupts.size(), 1u);  // they are ready
    words({0x306, 1, 0, 0, 0, 0, 0, 0x01D, 7, 255, 0, 0, 0x170, 7, 0x05D, 10, 20, 11, 21});
    words({0x017, 100, 50, 0x0CE, 0, 0x1B7, 0, 3, 2, 1, ~0u, 0x1C0, 1, 0x8000A000, 0x185, 9, 0});
    std::vector<u32> out;
    b.venice.raster().compose(out);
    const auto at = [&](u32 x, u32 up) { return out[(1023 - up) * 1280 + x]; };
    CHECK_EQ(at(10, 20), 0xFF0000u);
    CHECK_EQ(at(12, 21), 0u);
    CHECK_EQ(at(101, 49), 0xFF0000u);
    CHECK_EQ(at(103, 49), 0u);
}

// What a processor's write gatherer brings, in pieces of any length, does the same as each word on its own: commands by address
// and by number, pairs of words, commands that end early or go on after a flush, and those that are not for the drawing thread.
TEST(ip19_venice_gathered_writes) {
    for (const bool beside : {false, true}) {
        Board one(true, beside), many(true, beside);
        for (Board* b : {&one, &many}) b->program();
        u32 seed = 5;
        const auto next = [&seed] { return seed = seed * 1664525u + 1013904223u, seed >> 16; };
        std::vector<u32> gathered;
        const auto take = [&] { many.venice.fifo_take(gathered), gathered.clear(); };
        for (unsigned round = 0; round < 4000; ++round) {
            std::vector<std::pair<u32, u32>> writes;  // offset, word
            const bool early = next() % 8 == 0;  // a vertex lacks a word: only an address can end it
            const auto command = [&](u32 cmd, std::initializer_list<u32> words) {
                const bool by_number = !(early && cmd == 0x007) && next() % 3 == 0;
                if (by_number) writes.emplace_back(0, cmd);
                bool first = !by_number;
                for (const u32 w : words) writes.emplace_back(first ? cmd << 5 : 0, w), first = false;
            };
            const auto place = [&] { return Board::f(static_cast<float>(next() % 200) / 100 - 1); };
            const auto shade = [&] { return Board::f(static_cast<float>(next() % 256) / 255); };
            command(0x07E, {shade(), shade(), shade()});
            command(0x013, {0});  // a polygon
            for (unsigned i = 0, corners = 3 + next() % 3; i < corners; ++i) command(0x002, {place(), place(), place()});
            if (early) writes.emplace_back(0x001 << 5, place());
            command(0x007, {0});
            if (next() % 16 == 0) command(0x3D2, {next()});  // not for the thread
            for (std::size_t i = 0; i < writes.size();) {
                const auto [at, v] = writes[i];
                if (next() % 32 == 0) {  // an interrupt flushes, at any place
                    take();
                    one.venice.fifo_write(ip19::Venice::kFlush, 0), many.venice.fifo_write(ip19::Venice::kFlush, 0);
                }
                one.venice.fifo_write(at, v);
                if (i + 1 < writes.size() && writes[i + 1].first == 0 && next() % 2) {
                    one.venice.fifo_write(0, writes[i + 1].second);
                    gathered.insert(gathered.end(), {ip19::Venice::kPair | at, v, writes[i + 1].second});
                    i += 2;
                } else {
                    gathered.insert(gathered.end(), {at, v});
                    ++i;
                }
                if (next() % 64 == 0) take();
            }
        }
        take();
        for (Board* b : {&one, &many}) b->venice.fifo_write(ip19::Venice::kFlush, 0);
        std::vector<u32> a, b;
        one.venice.raster().compose(a), many.venice.raster().compose(b);
        CHECK(a == b);
        CHECK(std::set<u32>(a.begin(), a.end()).size() > 10);  // (there is a picture)
    }
}

// A ROM from a file: filled up to the size it names, with the sum it lacks. With a video format the arrow counts the blank
// start of a line, too.
TEST(ip19_venice_rom_file) {
    Board b{false};
    std::vector<u8> rom(0x20);
    rom[2] = 0x11, rom[3] = 0xEE, rom[6] = 0x01, rom[0x10] = 200, rom[0x1F] = 100;
    b.venice.set_rom(rom);
    const auto byte = [&](u32 at) {
        u64 v = 0;
        b.venice.window_read((b.reg(0x8000) & 0xFFFFFF) * 8 + at * 8, 8, v);
        return static_cast<u32>(v);
    };
    CHECK_EQ(byte(3), 0xEEu);
    CHECK_EQ(byte(10) << 8 | byte(11), 300u);
    CHECK_EQ(byte(0xFF), 0u);
    video_format(b, 300, 1280, 1024);
    const auto arrow = [&](u32 reg, u32 v) { b.venice.window_write(0x856000 + 8 * reg, 4, v * 0x101); };
    arrow(0, 0), arrow(1, 0), arrow(2, 0x80);
    arrow(0, 0), arrow(1, 0);
    for (const u32 v : {0x48u, 0x54u, 1u, 5u, 0u}) arrow(3, v);  // 340, 5
    std::vector<u32> screen;
    b.venice.raster().compose(screen);
    CHECK((screen[5 * 1280 + 10] & 0xFFFFFF) != 0);
    CHECK_EQ(screen[5 * 1280 + 340] & 0xFFFFFF, 0u);
    bool refused = false;
    try { b.venice.set_rom(std::vector<u8>(0x100)); } catch (const std::runtime_error&) { refused = true; }
    CHECK(refused);
}

TEST(ip19_venice_switches_contexts) {
    Board b;
    b.program();
    b.send(0x07E, {Board::f(1), 0, 0});
    // The program is interrupted after the first word of a command.
    b.venice.fifo_write(0x002 << 5, Board::f(7));
    b.venice.fifo_write(0xFF << 5, 0);
    b.venice.fifo_write(0, 0x30A);
    b.venice.write(0x8A00, 4, 0xFEE);
    b.send(0x342, {4, 2, 1});
    CHECK_EQ(b.reg(0x8A00) & 0x800, 0u);
    CHECK_EQ(b.word(Board::kMail), 2u);
    CHECK_EQ(b.word(0x60000 + 8), 4u);
    b.venice.write(0x9900, 4, 0);
    // A second program sets a colour of its own.
    b.send(0x3CA, {2});
    b.send(0x3C2, {0, 0x70000, 0x1330});
    b.send(0x318, {0, 0x71000, 0x4000});
    b.send(0x382, {0, 0x72000, 0x1000});
    b.send(0x07E, {0, Board::f(1), 0});
    b.send(0x342, {4, 2, 2});
    b.venice.write(0x9900, 4, 0);
    // Back to the first
    b.interrupts.clear();
    b.send(0x3CA, {1});
    b.send(0x340, {~0u, 0x100, 0x61000});
    b.send(0x040, {0x4000, 0x300, 0});
    CHECK_EQ(b.interrupts.size(), 1u);
    CHECK_EQ(b.word(Board::kMail), 10u);
    b.send(0x380, {0});
    b.send(0x1F3, {0xBABEFEED});
    CHECK(b.word(0x62000) & 0x800000);
    CHECK_EQ(b.word(0x62008), Board::f(1));
    CHECK_EQ(b.word(0x6200C), 0u);
}

TEST(ip19_venice_gl_triangles) {
    Board b;
    b.program();
    b.send(0x01E, {0x4000, 0, 0, Board::f(1), 0});
    b.send(0x131, {0x4100});
    CHECK_EQ(b.pixel(0, 0), 0x0000FFu);
    CHECK_EQ(b.pixel(63, 31), 0x0000FFu);
    CHECK_EQ(b.pixel(64, 0), 0u);
    // The left half, then one behind it that shows only on the right.
    b.send(0x071, {0xB71});
    b.send(0x07E, {Board::f(1), 0, 0});
    b.quad(-1, -1, 0, 1, 0);
    b.send(0x07E, {0, Board::f(1), 0});
    b.quad(-1, -1, 1, 1, 0.5f);
    CHECK_EQ(b.pixel(31, 16), 0xFF0000u);
    CHECK_EQ(b.pixel(32, 16), 0x00FF00u);
    CHECK_EQ(b.pixel(63, 31), 0x00FF00u);
    // Cut off by the scissor
    b.send(0x09D, {10, 10, 1, 1});
    b.send(0x071, {0xC11});
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(10, 10), 0x0000FFu);
    CHECK_EQ(b.pixel(11, 10), 0xFF0000u);
}

TEST(ip19_venice_gl_light_and_blend) {
    Board b;
    b.program();
    // One white light from the viewer on a grey surface; then half of it again on top.
    b.send(0x071, {0xB50});
    b.send(0x071, {0x4000});
    b.send(0x05E, {0xB53, 0, 0, 0, Board::f(1)});
    b.send(0x01F, {0x408, 0x1201, Board::f(0.4f), Board::f(0.4f), Board::f(0.4f), Board::f(0.5f)});
    b.quad(-1, -1, 1, 1, 0);
    CHECK_EQ(b.pixel(5, 5), 0x666666u);
    b.send(0x071, {0xBE2});
    b.send(0x172, {0x302, 1});
    b.quad(-1, -1, 1, 1, 0);
    CHECK_EQ(b.pixel(5, 5), 0x999999u);
    // An exclusive or as the way of blending (GL_EXT_blend_logic_op).
    b.send(0x133, {0xBF1});
    b.send(0x1F6, {0x1506});
    b.quad(-1, -1, 1, 1, 0);
    CHECK_EQ(b.pixel(5, 5), 0xFFFFFFu);
}

// A program's window in the second overlay: its pixels cover the normal ones, and nothing else of the window changes.
TEST(ip19_venice_gl_in_the_overlay) {
    Board b;
    b.program();
    b.send(0x01E, {0x4000, Board::f(1), 0, 0, 0});
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(3, 3), 0xFF0000u);
    b.send(0x05B, {0x22, 0x300, 2});
    b.send(0x0D1, {0x302});
    b.data({0xFFu << 12});
    b.send(0x1D1, {0});
    b.send(0x11F, {2, 2, 100, 200, 131, 231});  // the left half
    b.send(0x3AF, {0x22 << 16 | 1, 100 << 16 | (1024 - 232), 64 << 16 | 32, 0});
    b.send(0x01E, {0x10000000, Board::f(2), 0, 0, 0});
    b.send(0x131, {0x4100});
    CHECK_EQ(b.pixel(3, 3), 0x00FF00u);
    CHECK_EQ(b.pixel(40, 3), 0xFF0000u);
    b.send(0x01E, {0x10000000, 0, 0, 0, 0});  // transparent again
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(3, 3), 0xFF0000u);
    b.send(0x3AF, {12 << 16 | 1, 100 << 16 | (1024 - 232), 64 << 16 | 32, 0});
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(3, 3), 0xFF0000u);
}

TEST(ip19_venice_gl_index_and_bitmap) {
    Board b;
    b.program(true);
    b.send(0x0D1, {0x1007});
    b.data({0xFFu << 22, 0xFFu << 12});
    b.send(0x1D1, {0});
    b.send(0x01E, {0x10000000, Board::f(7), 0, 0, 0});
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(3, 3), 0xFF0000u);
    b.send(0x003, {8});
    b.send(0x1B2, {Board::f(-1), Board::f(-1)});
    b.send(0x1F9, {0});
    b.send(0x1BD, {8, 2, Board::f(2), 0});
    b.data({0x80000000, 0x40000000});
    b.send(0x097, {Board::f(9), 0});
    CHECK_EQ(b.pixel(2, 0), 0x00FF00u);
    CHECK_EQ(b.pixel(3, 0), 0xFF0000u);
    CHECK_EQ(b.pixel(3, 1), 0x00FF00u);
    b.send(0x1F3, {0xBABEFEED});
    CHECK_EQ(b.word(0x62008 + 0x54), Board::f(9));
}

TEST(ip19_venice_gl_double_buffer) {
    Board b;
    b.program();
    b.send(0x12B, {1, 1, 0x10, 1, 0, 0, 8, 0x20, 0, 0, 1, 1, 0, 0, 8, 0x20, 0, 0});
    b.send(0x01E, {0x4000, Board::f(1), 0, 0, 0});
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(1, 1), 0u);
    b.send(0x0B6, {1});  // finish: the program waits for the answer
    CHECK(b.word(0x62000) & 0x800000);
    b.send(0x348, {12, 8, 0, 1});
    CHECK_EQ(b.pixel(1, 1), 0xFF0000u);
    b.send(0x01E, {0x4000, 0, Board::f(1), 0, 0});
    b.send(0x131, {0x4000});
    CHECK_EQ(b.pixel(1, 1), 0xFF0000u);
    b.send(0x348, {12, 0, 0, 1});
    CHECK_EQ(b.pixel(1, 1), 0x00FF00u);
}

// In a display list a command is a word like its values, not an address.
TEST(ip19_venice_gl_display_list) {
    Board b;
    b.program();
    const auto word = [&](u32 v) { b.venice.fifo_write(0, v); };
    b.venice.fifo_write(0x0DA << 5, 0);  // a normal command that the list follows
    word(0), word(0);
    for (const u32 v : {0x011u, 0u, 0x07Eu, Board::f(1), 0u, 0u}) word(v);
    for (const auto& [x, y] : {std::pair{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}) word(0x001), word(Board::f(x)), word(Board::f(y));
    word(0x007), word(0);
    b.venice.fifo_write(0xFF << 5, 0);
    CHECK_EQ(b.pixel(20, 20), 0xFF0000u);

    // Nor need an address come first: here all before it is done.
    for (const u32 v : {0x011u, 0u, 0x07Eu, 0u, Board::f(1), 0u}) word(v);
    for (const auto& [x, y] : {std::pair{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}) word(0x001), word(Board::f(x)), word(Board::f(y));
    word(0x007), word(0);
    b.venice.fifo_write(0xFF << 5, 0);
    CHECK_EQ(b.pixel(20, 20), 0x00FF00u);
}

TEST(ip19_venice_gl_pixels) {
    Board b;
    b.program();
    const auto words = [&](u32 n) {
        std::vector<u32> out;
        for (u32 i = 0; i < n; ++i) out.push_back(b.word(0x62004 + 4 * i));
        return out;
    };
    // Three by two pixels of RGB, a byte each and without gaps, from the lower left; zoomed
    b.send(0x1F2, {0, 0});
    b.send(0x035, {0, 0, 64, 32});
    b.send(0x074, {Board::f(-1), Board::f(-1), 0});
    b.send(0x1D4, {Board::f(2), Board::f(3)});
    b.send(0x114, {0xB, 3});
    b.send(0x114, {0xC, 2});
    const auto draw = [&] {
        b.send(0x028, {3, 2, 0, 0, 3, 0, 0, 0xF00FFFF, 0x18, 0x18, 0, 0, 5, 1, 2, 0});
        // In two bursts, as the library sends long ones
        b.venice.fifo_write(0x1C0 << 5, 5);
        for (const u32 w : {0xFF000000u, 0xFF000000u}) b.venice.fifo_write(0, w);
        b.venice.fifo_write(0xFF << 5, 0);
        for (const u32 w : {0xFFFFFFFFu, 0x80402010u, 0x20300000u}) b.venice.fifo_write(0, w);
        b.venice.fifo_write(0xFF << 5, 0);
    };
    draw();
    CHECK_EQ(b.pixel(0, 0), 0xFF0000u);
    CHECK_EQ(b.pixel(3, 2), 0x00FF00u);
    CHECK_EQ(b.pixel(5, 0), 0x0000FFu);
    CHECK_EQ(b.pixel(0, 3), 0xFFFFFFu);
    CHECK_EQ(b.pixel(3, 5), 0x804020u);
    CHECK_EQ(b.pixel(4, 3), 0x102030u);
    CHECK_EQ(b.pixel(6, 0), 0u);
    // Read as RGB bytes: rows are filled up to whole words
    b.send(0x114, {0xD, 3});
    b.send(0x114, {0xE, 2});
    b.send(0x086, {3, 1, 2, 3, 0, 2});
    CHECK(words(3) == (Pixels{0x80402080, 0x40201020, 0x30000000}));
    // As luminance, in floating point: the sum, at most 1
    b.send(0x114, {0xD, 4});
    b.send(0x114, {0xE, 9});
    b.send(0x0E1, {2, 1, 5, 2, 4, 0, 0, 1});
    CHECK(words(2) == (Pixels{Board::f(1), 0}));
    // Copied with red halved and green raised
    b.send(0x1D4, {Board::f(1), Board::f(1)});
    b.send(0x074, {Board::f(0), Board::f(0), 0});
    b.send(0x094, {1, Board::f(0.5f)});
    b.send(0x094, {4, Board::f(0.2f)});
    b.send(0x122, {1, 1, 0, 0, 0, 0, 0, 0});
    CHECK_EQ(b.pixel(32, 16), 0x803300u);
    b.send(0x094, {1, Board::f(1)});
    b.send(0x094, {4, 0});
    // Many pixels go to an address of the program's; the driver hears how much was left
    b.send(0x358, {0, 0x70000, 8});
    b.send(0x114, {0xD, 2});
    b.send(0x114, {0xE, 2});
    b.send(0x086, {2, 2, 0, 2, 1, 1});
    CHECK_EQ(b.word(0x70000), 0xFF0000FFu);
    CHECK_EQ(b.word(0x70008), 0xFFFFFFFFu);
    CHECK_EQ(b.word(0x70010), 0u);
}

// Drawn twice at the same depth, the second is in front when its offset brings it nearer, by steps of the depth buffer or by a depth.
TEST(ip19_venice_gl_polygon_offset) {
    for (const auto& [bias, steps, seen] : {std::tuple{0.f, 1u, false}, {1.f, 1u, false}, {-1.f, 1u, true}, {-0.01f, 0u, true}}) {
        Board b;
        b.program();
        b.send(0x071, {0xB71});
        b.send(0x0BD, {Board::f(1), 0, 0, Board::f(1)});
        b.quad(-1, -1, 1, 1, 0.5f);
        b.send(0x071, {0x8037});
        b.send(0x17E, {Board::f(bias), Board::f(bias), steps});
        b.send(0x0BD, {0, Board::f(1), 0, Board::f(1)});
        b.quad(-1, -1, 1, 1, 0.5f);
        CHECK_EQ(b.pixel(5, 5), seen ? 0x00FF00u : 0xFF0000u);
    }
}

// The fast clear puts every depth at the farthest and keeps the colours, also while depths are not written.
TEST(ip19_venice_gl_tag_clear) {
    Board b;
    b.program();
    b.send(0x071, {0xB71});
    b.send(0x0BD, {Board::f(1), 0, 0, Board::f(1)});
    b.quad(-1, -1, 1, 1, -0.5f);
    b.send(0x1B1, {0});
    b.send(0x1D2, {0});
    b.send(0x09A, {7, 0, 0});
    CHECK_EQ(b.pixel(5, 5), 0xFF0000u);
    b.send(0x0BD, {0, Board::f(1), 0, Board::f(1)});
    b.quad(-1, -1, 0, 0, 0.5f);
    CHECK_EQ(b.pixel(5, 5), 0x00FF00u);
    CHECK_EQ(b.pixel(50, 25), 0xFF0000u);
}

TEST(ip19_venice_gl_modes) {
    Board b;
    b.program();
    b.send(0x382, {0, 0x62000, 0x1000});
    // Selection: a name, what is in view, and what is not
    b.send(0x0B0, {0x1C02});
    b.send(0x358, {0, 0x70000, 16});
    b.send(0x1CF, {5});
    b.send(0x04F, {7});
    b.quad(-1, -1, 0, 0, 0);
    b.send(0x0F6, {8});
    b.quad(3, 3, 4, 4, 0);
    b.send(0x0F6, {9});
    b.quad(-1, -1, 0, 0, 1);
    b.send(0x0B0, {0x1C00});
    CHECK_EQ(b.word(0x70004), 1u);
    CHECK_EQ(b.word(0x70008) >> 24, 0x7Fu);
    CHECK_EQ(b.word(0x70010), 7u);
    CHECK_EQ(b.word(0x70018), 1u);
    CHECK_EQ(b.word(0x7001C), ~0u);
    CHECK_EQ(b.word(0x70024), 9u);
    CHECK_EQ(b.word(0x70028), 0u);
    CHECK_EQ(b.pixel(5, 5), 0u);  // nothing was drawn
    // Feedback of a point's position
    b.send(0x1B9, {0x600});
    b.send(0x0B0, {0x1C01});
    b.send(0x358, {0, 0x71000, 16});
    b.send(0x00A, {0});
    b.send(0x001, {0, 0});
    b.send(0x007, {0});
    b.send(0x0B0, {0x1C00});
    CHECK_EQ(b.word(0x71000), Board::f(0x701));
    CHECK_EQ(b.word(0x71004), Board::f(32));
    CHECK_EQ(b.word(0x71008), Board::f(16));
    b.send(0x358, {0, 0, 0});
    // Accumulation: half of red and half of what is blue give both
    b.send(0x01E, {0x200, 0, 0, 0, 0});
    b.send(0x131, {0x200});
    for (const u32 red : {1u, 0u}) {
        b.send(0x01E, {0x4000, Board::f(static_cast<float>(red)), 0, Board::f(static_cast<float>(1 - red)), 0});
        b.send(0x131, {0x4000});
        b.send(0x1FB, {0x100, Board::f(0.4f)});
    }
    b.send(0x1FB, {0x102, Board::f(2)});
    CHECK_EQ(b.pixel(5, 5), 0xCC00CCu);
    // A curve of the first order, evaluated as a line across the window
    b.send(0x01E, {0x4000, 0, 0, 0, 0});
    b.send(0x131, {0x4000});
    b.send(0x1F7, {0, 3, 2, 0, Board::f(2)});
    b.send(0x1DA, {Board::f(-1), Board::f(0.03f), 0});
    b.send(0x1DA, {Board::f(1), Board::f(0.03f), 0});
    b.send(0x00B, {0});
    b.send(0x083, {0});
    b.send(0x083, {Board::f(1)});  // half way
    b.send(0x007, {0});
    CHECK_EQ(b.pixel(5, 16), 0xFFFFFFu);
    CHECK_EQ(b.pixel(40, 16), 0u);
    // A smooth line between two rows of pixels gives half to each
    b.send(0x01E, {0x4000, 0, 0, 0, 0});
    b.send(0x131, {0x4000});
    b.send(0x071, {0xB20});
    b.send(0x071, {0xBE2});
    b.send(0x172, {0x302, 0x303});
    b.send(0x00B, {0});
    b.send(0x001, {Board::f(-1), 0});
    b.send(0x001, {Board::f(1), 0});
    b.send(0x007, {0});
    CHECK_EQ(b.pixel(30, 15), 0x808080u);
    CHECK_EQ(b.pixel(30, 16), 0x808080u);
    CHECK_EQ(b.pixel(30, 17), 0u);
}

TEST(ip19_venice_gl_texture) {
    Board b;
    b.program();
    const auto variable = [&](u32 cmd, const std::vector<u32>& words) {
        b.venice.fifo_write(0x8000 | cmd << 5, static_cast<u32>(words.size()));
        for (std::size_t i = 0; i < words.size(); ++i) {
            if (i == 10) b.venice.fifo_write(0xFF << 5, 1);  // an interrupt within the command
            if (i == 20) {                                   // and another program's turn
                b.venice.fifo_write(0xFF << 5, 1);
                b.venice.fifo_write(0, 0x30A);
                b.venice.write(0x8A00, 4, 0xFEE);
                b.send(0x342, {4, 2, 1});
                b.venice.write(0x9900, 4, 0);
                b.send(0x342, {4, 2, 2});
                b.venice.write(0x9900, 4, 0);
                b.send(0x3CA, {1});
                b.send(0x340, {~0u, 0x100, 0x61000});
                b.send(0x040, {0x4000, 0x300, 0});
                b.send(0x380, {0});
            }
            b.venice.fifo_write(0, words[i]);
        }
        b.venice.fifo_write(0xFF << 5, 0);
    };
    // Two by two texels of RGB: red, green; blue, white
    std::vector<u32> load(39);
    load[2] = 0x100000, load[3] = 0x24, load[5] = 3, load[6] = load[7] = 2, load[8] = 1;
    for (u32 i = 14; i < 18; ++i) load[i] = Board::f(1);
    load[23] = 3, load[25] = 2, load[29] = load[30] = 0x80808, load[35] = 3;
    variable(0x139, load);
    b.data({0xFF000000, 0xFF000000, 0xFFFFFFFF});
    b.send(0x126, {9, Board::f(1), Board::f(1), 4, 0x11, 0, 0, 0, 0x60, 0x100024, 8, 1});
    const auto quad = [&](float size) {
        b.send(0x011, {0});
        for (const auto& [x, y] : {std::pair{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}) {
            b.send(0x005, {Board::f(x * size), Board::f(y * size)});
            b.send(0x001, {Board::f(x * 2 - 1), Board::f(y * 2 - 1)});
        }
        b.send(0x007, {0});
    };
    quad(1);
    CHECK_EQ(b.pixel(5, 5), 0xFF0000u);
    CHECK_EQ(b.pixel(60, 5), 0x00FF00u);
    CHECK_EQ(b.pixel(5, 30), 0x0000FFu);
    CHECK_EQ(b.pixel(60, 30), 0xFFFFFFu);
    quad(2);  // repeated
    CHECK_EQ(b.pixel(5, 2), 0xFF0000u);
    CHECK_EQ(b.pixel(37, 2), 0xFF0000u);
    // Off again; the colour alone
    b.send(0x0CC, {0});
    b.send(0x07E, {0, Board::f(1), 0});
    quad(1);
    CHECK_EQ(b.pixel(5, 5), 0x00FF00u);
    // In the board's own form: 128 by 4 texels of 5, 6 and 5 bits, in strips 64 wide, and behind them the level 32 by 1
    b.send(0x166, {0x100000, 0x400, 3, 288, 128, 4, 4, 0, 0, 288, 0, 0});
    for (const u32 strip : {0x001F001Fu, 0xF800F800u})
        for (unsigned i = 0; i < 4; ++i) {
            b.venice.fifo_write(0x1C0 << 5, 32);
            for (unsigned k = 0; k < 32; ++k) b.venice.fifo_write(0, strip);
            b.venice.fifo_write(0xFF << 5, 0);
            for (const u32 w : {0x300u, 0u}) b.venice.fifo_write(0, w);  // the driver's, for the transfer
            b.venice.fifo_write(0xFF << 5, 0);
        }
    b.venice.fifo_write(0x1C0 << 5, 32);
    for (unsigned k = 0; k < 32; ++k) b.venice.fifo_write(0, 0x07E007E0);
    b.venice.fifo_write(0xFF << 5, 0);
    b.send(0x07E, {Board::f(1), Board::f(1), Board::f(1)});
    b.send(0x126, {5, Board::f(1), Board::f(1), 5, 0x27, 0, 0, 0, 0x60, 0x100400, 8, 1});
    quad(1);
    CHECK_EQ(b.pixel(20, 16), 0xFF0000u);
    CHECK_EQ(b.pixel(44, 16), 0x0000FFu);
    b.send(0x126, {5, Board::f(1), Board::f(1), 5, 0x05, 0, 0, 0, 0x60, 0x100400 + 128, 8, 1});
    quad(1);
    CHECK_EQ(b.pixel(20, 16), 0x00FF00u);
    // 64 by 4 texels of two words: strips 32 wide
    b.send(0x166, {0x100000, 0x800, 3, 256, 64, 4, 7, 0, 0, 256, 0, 0});
    for (const auto& [alpha_blue, green_red] : {std::pair{0xFF00FF00u, 0x00FF00FFu}, {0xFFFFFFFFu, 0u}})
        for (unsigned i = 0; i < 4; ++i) {
            b.venice.fifo_write(0x1C0 << 5, 32);
            for (unsigned k = 0; k < 32; ++k) b.venice.fifo_write(0, k & 2 ? green_red : alpha_blue);
            b.venice.fifo_write(0xFF << 5, 0);
        }
    b.send(0x126, {9, Board::f(1), Board::f(1), 4, 0x26, 0, 0, 0, 0x60, 0x100800, 8, 1});
    quad(1);
    CHECK_EQ(b.pixel(20, 16), 0xFF0000u);
    CHECK_EQ(b.pixel(44, 16), 0x0000FFu);
    // Converted only, for the program: blocks of two by two in rows over the whole width, here half of it white
    load[2] = load[3] = 0, load[5] = 3, load[6] = 128, load[7] = 4, load[9] = 0x104, load[23] = 4, load[29] = load[30] = 0x8080808, load[35] = 512;
    b.send(0x358, {0, 0x70000, 256});
    variable(0x139, load);
    for (unsigned i = 0; i < 16; ++i) {
        b.venice.fifo_write(0x1C0 << 5, 32);
        for (unsigned k = 0; k < 32; ++k) b.venice.fifo_write(0, i & 2 ? ~0u : 0xFF);
        b.venice.fifo_write(0xFF << 5, 0);
    }
    for (const u32 i : {0u, 63u, 128u, 191u}) CHECK_EQ(b.word(0x70000 + i * 4), 0u);
    for (const u32 i : {64u, 127u, 192u, 255u}) CHECK_EQ(b.word(0x70000 + i * 4), ~0u);
}

// IRIS GL: its own values for nearly everything
struct IrisBoard : Board {
    explicit IrisBoard(bool indexed = false) {
        program(indexed);
        send(0x05B, {12, 0x1000, 12});
        send(0x348, {12, indexed ? 1u : 0u, 1, 0});  // says whether the pixels are indices
        send(0x08E, {0xDEADBEEF});
        send(0x11C, {0, 0, 63, 31});
        send(0x1A0, {f(1), 0, f(63), 0, f(31), f(2147450880), f(-1)});
        send(0x1E2, {1, 0x10, 1, 0, 0, 0, 0, 0});
        send(0x092, {1});
        send(0x168, {f(2.0f / 64), 0, 0, 0, 0, f(2.0f / 32), 0, 0, 0, 0, f(-1), 0, f(-1), f(-1), 0, f(1)});  // coordinates are pixels
        send(0x092, {2});
        send(0x0C7, {0});
        send(0x09A, {3, 0, 0});
        send(0x09A, {2, 0, 0});
    }
    void box(u32 x1, u32 y1, u32 x2, u32 y2) {
        send(0x1CA, {0});
        for (const auto& [x, y] : {std::pair{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}}) send(0x041, {x, y});
        send(0x007, {0});
    }
};

TEST(ip19_venice_iris_gl_start_and_answers) {
    IrisBoard b;
    CHECK_EQ(b.word(0x62000), 0x8007FDu);  // one word: the room for answers less that
    b.send(0x0C7, {0xFF336699});
    b.send(0x04D, {0xDEADBEEF});
    CHECK_EQ(b.word(0x62004), 0xFF336699u);
    b.send(0x18E, {0xDEADBEEF});
    CHECK_EQ(b.word(0x62000), 0x8007EEu);
    CHECK_EQ(b.word(0x62004), Board::f(2.0f / 64));
    b.send(0x168, {b.f(4), 0, 0, 0, 0, b.f(4), 0, 0, 0, 0, b.f(4), 0, 0, 0, 0, b.f(1)});
    b.send(0x10E, {0xDEADBEEF});  // viewing and projection together
    CHECK_EQ(b.word(0x62004), Board::f(8.0f / 64));
}

TEST(ip19_venice_iris_gl_shapes) {
    IrisBoard b;
    b.send(0x058, {255, 0, 0});
    b.box(2, 2, 10, 10);
    CHECK_EQ(b.pixel(5, 5), 0xFF0000u);
    CHECK_EQ(b.pixel(20, 5), 0u);
    b.send(0x11C, {0, 0, 31, 31});  // the screen mask: left, bottom, right, top, with the last ones
    b.box(28, 2, 40, 10);
    CHECK_EQ(b.pixel(31, 5), 0xFF0000u);
    CHECK_EQ(b.pixel(32, 5), 0u);
    b.send(0x11C, {0, 0, 63, 31});
    // Lines have both of their ends
    b.send(0x118, {2, 20, 0});
    b.send(0x198, {6, 20, 0});
    CHECK_EQ(b.pixel(2, 20), 0xFF0000u);
    CHECK_EQ(b.pixel(6, 20), 0xFF0000u);
    CHECK_EQ(b.pixel(7, 20), 0u);
    // The nearer one wins, as numbers from -2^31 to 2^31
    b.send(0x177, {32, 0, 1, 1, 0});
    b.send(0x09A, {4, 0, static_cast<u32>(-1000)});
    b.send(0x0C7, {0xFF00FF00});
    b.box(2, 2, 10, 10);
    CHECK_EQ(b.pixel(5, 5), 0u);  // (-1 is behind -1000)
    b.send(0x09A, {4, 0, 1000});
    b.box(2, 2, 10, 10);
    CHECK_EQ(b.pixel(5, 5), 0x00FF00u);
}

TEST(ip19_venice_iris_gl_samples) {
    IrisBoard b;
    const auto f = Board::f;
    const auto set = [&](u32 on, u32 alpha, float mask, u32 samples) { b.send(0x0E0, {on, 0, alpha, f(mask), samples, 0x20, 0}); };
    const auto white = [&] {
        b.send(0x0C7, {0xFFFFFFFF});
        b.box(2, 2, 10, 10);
        return b.pixel(5, 5);
    };
    set(1, 2, 0.25f, 4);
    CHECK_EQ(white(), 0x404040u);
    set(1, 2, -0.25f, 4);  // the others
    CHECK_EQ(white(), 0xFFFFFFu);
    set(1, 2, 1, 0);
    CHECK_EQ(white(), 0xFFFFFFu);
}

TEST(ip19_venice_iris_gl_concave_polygon) {
    IrisBoard b;
    b.send(0x093, {1});
    b.send(0x0C7, {0xFF0000FF});
    b.send(0x1CA, {0});  // an L, clockwise
    for (const auto& [x, y] : {std::pair{0u, 0u}, {0u, 30u}, {8u, 30u}, {8u, 8u}, {30u, 8u}, {30u, 0u}}) b.send(0x041, {x, y});
    b.send(0x007, {0});
    CHECK_EQ(b.pixel(3, 25), 0xFF0000u);
    CHECK_EQ(b.pixel(3, 3), 0xFF0000u);
    CHECK_EQ(b.pixel(25, 3), 0xFF0000u);
    CHECK_EQ(b.pixel(10, 10), 0u);
    CHECK_EQ(b.pixel(20, 20), 0u);
}

TEST(ip19_venice_iris_gl_rectangle_as_a_polygon) {
    IrisBoard b;
    b.send(0x0C7, {0xFF00FF00});
    b.send(0x1CA, {0});
    for (const auto& [x, y] : {std::pair{5u, 5u}, {30u, 5u}, {30u, 20u}, {5u, 20u}}) b.send(0x041, {x, y});
    b.send(0x0CA, {0});  // the end after four corners
    CHECK_EQ(b.pixel(6, 6), 0x00FF00u);
    CHECK_EQ(b.pixel(28, 18), 0x00FF00u);
    CHECK_EQ(b.pixel(32, 10), 0u);
}

TEST(ip19_venice_iris_gl_picking) {
    IrisBoard b;
    b.send(0x358, {0, 0x70000, 0x100});
    b.send(0x14B, {2});
    b.send(0x1CF, {0});
    b.send(0x0F6, {5});  // (without a push)
    b.box(2, 2, 10, 10);
    b.send(0x0F6, {6});
    b.box(100, 100, 110, 110);  // outside
    b.send(0x0F6, {7});
    b.box(20, 2, 30, 10);
    b.send(0x14B, {0});
    CHECK_EQ(b.word(0x70000), 0x00010001u);  // one name, the first hit
    CHECK_EQ(b.word(0x70004), 5u << 16);
    CHECK_EQ(b.word(0x70008), 0x00010002u);
    CHECK_EQ(b.word(0x7000C), 7u << 16);
    CHECK_EQ(b.pixel(5, 5), 0u);
}

TEST(ip19_venice_iris_gl_buffers) {
    IrisBoard b;
    b.send(0x1E2, {0, 0x10, 1, 1, 0, 0, 0, 1});
    b.send(0x0C7, {0xFF0000FF});
    b.send(0x09A, {3, 0, 0});
    CHECK_EQ(b.pixel(1, 1), 0u);
    b.send(0x348, {12, 8, 0, 1});
    CHECK_EQ(b.pixel(1, 1), 0xFF0000u);
}

TEST(ip19_venice_iris_gl_draws_in_the_popup_and_underlay_planes) {
    for (const bool card : {false, true}) {
        IrisBoard b;
        if (std::string error; card && !b.venice.use_gpu(error)) {
            std::printf("  (the graphics card skipped: %s)\n", error.c_str());
            return;
        }
        b.send(0x0C7, {0xFF0000FF});  // red, and a black part
        b.send(0x09A, {3, 0, 0});
        b.send(0x0C7, {0xFF000000});
        b.box(40, 0, 60, 30);
        b.send(0x05B, {0x28, 0x10, 2});  // the colour maps of the two
        b.send(0x05B, {0x29, 0x100, 8});
        b.send(0x0D1, {0x11});
        b.send(0x1C0, {1, 1023u << 10});  // green
        b.send(0x0D1, {0x101});
        b.send(0x1C0, {1, 1023u});  // blue
        b.send(0x1D1, {0});
        for (const u32 mode : {0x80u, 0x20u}) {
            b.send(0x1E2, {1, mode, 1, 0, 0, 0, 0, 0});
            b.send(0x192, {3});
            b.send(0x03F, {0});
            b.send(0x09A, {3, 0, 0});
            b.send(0x03F, {1});
            if (mode == 0x80) b.box(20, 2, 60, 10);
            else b.box(2, 2, 10, 10);
        }
        CHECK_EQ(b.pixel(5, 5), 0x00FF00u);    // popup: above everything
        CHECK_EQ(b.pixel(30, 5), 0xFF0000u);   // underlay: only where the picture is black
        CHECK_EQ(b.pixel(50, 5), 0x0000FFu);
        CHECK_EQ(b.pixel(50, 20), 0u);
        b.send(0x1E2, {1, 0x10, 1, 0, 0, 0, 0, 0});
        b.send(0x0C7, {0xFFFFFFFF});
        b.box(20, 2, 30, 10);
        CHECK_EQ(b.pixel(25, 5), 0xFFFFFFu);
    }
}

// A pixel of one of the four colour buffers: front and back of the left eye, then of the right
static u32 buffer_pixel(const Board& b, unsigned buffer, u32 x, u32 y) {
    const auto& planes = b.venice.raster().planes_gl;
    planes.host(buffer, 0, 1024, false);
    return planes.color[buffer][(231 - y) * 1280 + 100 + x] & 0xFFFFFF;
}

TEST(ip19_venice_iris_gl_full_screen_and_stereo) {
    for (const bool card : {false, true}) {
        IrisBoard b;
        if (std::string error; card && !b.venice.use_gpu(error)) return;
        // Pixels of another window, and drawing that does not mind
        b.send(0x11F, {1, 7, 110, 211, 119, 221});
        b.send(0x0C7, {0xFF0000FF});
        b.box(2, 2, 30, 30);
        CHECK_EQ(buffer_pixel(b, 0, 5, 15), 0x0000FFu);
        CHECK_EQ(buffer_pixel(b, 0, 15, 15), 0u);
        b.send(0x1DB, {0x39, 0, 3});
        b.box(2, 2, 30, 30);
        CHECK_EQ(buffer_pixel(b, 0, 15, 15), 0x0000FFu);
        b.send(0x1DB, {0x39, 1, 3});
        b.send(0x0C7, {0xFF00FF00});
        b.box(2, 2, 30, 30);
        CHECK_EQ(buffer_pixel(b, 0, 15, 15), 0x0000FFu);
        CHECK_EQ(buffer_pixel(b, 0, 5, 15), 0x00FF00u);
        // The back buffers of both eyes, then the right one's alone
        b.send(0x1E2, {1, 0x10, 2, 1, 3, 0, 0, 1});
        b.box(40, 2, 50, 10);
        b.send(0x1E2, {1, 0x10, 1, 3, 3, 0, 0, 1});
        b.send(0x0C7, {0xFFFF0000});
        b.box(45, 2, 50, 10);
        CHECK_EQ(buffer_pixel(b, 1, 47, 5), 0x00FF00u);
        CHECK_EQ(buffer_pixel(b, 3, 42, 5), 0x00FF00u);
        CHECK_EQ(buffer_pixel(b, 3, 47, 5), 0xFF0000u);
        CHECK_EQ(buffer_pixel(b, 0, 47, 5) | buffer_pixel(b, 2, 47, 5), 0u);
    }
}

TEST(ip19_venice_gl_stereo) {
    const auto f = Board::f;
    for (const u32 how : {0u, 1u, 2u, 3u}) {
        const u32 stereo = how & 1;
        Board b;
        b.program();
        if (how & 2) b.send(0x1FD, {1, 0x10, 1 | stereo << 1, 0});  // IRIX 5.3
        else b.send(0x12B, {1, 1, 0x10, 1, stereo, 0, 8, 0x20, 12, 2, 1, 1, stereo, 0, 8, 0x20, 12, 2});
        b.send(0x01E, {0x4000, 0, 0, f(1), f(1)});
        b.send(0x131, {0x4000});
        for (unsigned k = 0; k < 4; ++k) CHECK_EQ(buffer_pixel(b, k, 10, 10) != 0, k == 1 || (stereo && k == 3));  // only behind
        // Front left, front right, back left, back right, front, back, left, right, all: a bit for each buffer
        static constexpr std::array<u32, 9> kWith{1, 4, 2, 8, 5, 10, 3, 12, 15};
        for (u32 i = 0; i < 9; ++i) {
            b.send(0x0F0, {0x408});
            b.send(0x01E, {0x4000, 0, 0, 0, f(1)});
            b.send(0x131, {0x4000});
            b.send(0x0F0, {0x400 + i});
            b.send(0x07E, {f(1), 0, 0});
            b.quad(-1, -1, 1, 1, 0);
            u32 drawn = 0;
            for (unsigned k = 0; k < 4; ++k) drawn |= (buffer_pixel(b, k, 10, 10) == 0xFF) << k;
            if (stereo || (kWith[i] & 3)) CHECK_EQ(drawn, kWith[i] & (stereo ? 15u : 3u));
        }
    }
}

TEST(ip19_venice_iris_gl_feedback) {
    IrisBoard b;
    b.send(0x0C7, {0xFF0000FF});
    b.send(0x358, {0, 0x70000, 0x100});
    b.send(0x10B, {1});
    b.send(0x18F, {5});
    b.box(2, 3, 10, 12);
    b.send(0x10B, {0});
    const auto value = [&](u32 i) { return std::bit_cast<float>(b.word(0x70000 + i * 4)); };
    CHECK_EQ(value(0), 176.0f);  // the program's own number
    CHECK_EQ(value(1), 1.0f);
    CHECK_EQ(value(2), 5.0f);
    CHECK_EQ(value(3), 72.0f);  // triangles, eleven values a corner
    CHECK_EQ(value(4), 33.0f);
    CHECK(std::abs(value(5) - 2.5f) < 0.01f);
    CHECK(std::abs(value(6) - 3.5f) < 0.01f);
    CHECK_EQ(value(8), 255.0f);
    CHECK_EQ(value(9), 0.0f);
    CHECK_EQ(value(11), 255.0f);
    CHECK(std::abs(value(16) - 10.5f) < 0.01f);
    CHECK_EQ(value(38), 72.0f);  // the other half of the box
    CHECK_EQ(b.pixel(5, 5), 0u);
    // As the R10000 board sends it: every word to one address, so each command's length must be known.
    for (const u32 v : {0x358u, 0u, 0x71000u, 0x100u, 0x10Bu, 1u, 0x18Fu, 7u, 0x18Fu, 8u, 0x10Bu, 0u}) b.venice.fifo_write(0, v);
    b.venice.fifo_write(0xFF << 5, 0);
    CHECK_EQ(std::bit_cast<float>(b.word(0x71008)), 7.0f);
    CHECK_EQ(std::bit_cast<float>(b.word(0x71014)), 8.0f);
}

TEST(ip19_venice_iris_gl_light) {
    IrisBoard b;
    const auto f = Board::f;
    b.send(0x02B, {0, 0, 0, 0, 0, 0, f(0.4f), f(0.4f), f(0.4f), f(1), 0, 0, 0, f(1), 0, 0, f(1), f(1)});
    b.send(0x12A, {0, 0, 0, 0, f(1), f(1), f(1), 0, 0, f(1), 0, 0, f(180), 0, 0, f(-1), 0xF});
    b.send(0x161, {0, 0, 0, 0, 0, f(1), 0, 0});
    b.send(0x13F, {f(1)});
    b.send(0x0C7, {0xFF0000FF});
    b.send(0x0C2, {0, 0, f(1)});
    b.box(2, 2, 10, 10);
    CHECK_EQ(b.pixel(5, 5), 0x666666u);
    b.send(0x0C7, {0xFF0000FF});  // a colour after the normal: as it is
    b.box(2, 2, 10, 10);
    CHECK_EQ(b.pixel(5, 5), 0xFF0000u);
}

TEST(ip19_venice_iris_gl_text_and_pixels) {
    IrisBoard b(true);
    b.send(0x0D1, {0x1007});
    b.data({0xFFu << 22, 0xFFu << 12});
    b.send(0x03F, {7});
    b.send(0x19C, {Board::f(4), Board::f(4), 0, Board::f(1)});
    b.send(0x0CE, {0});
    b.send(0x1B7, {0, 8, 2, 0, 0});  // rows of 16 bits
    b.data({0x80004000});
    b.send(0x185, {9, 0});
    CHECK_EQ(b.pixel(4, 4), 0xFF0000u);
    CHECK_EQ(b.pixel(5, 5), 0xFF0000u);
    CHECK_EQ(b.pixel(4, 5), 0u);
    b.send(0x0A1, {3, 16, 16, 16, 0x13330, 0x23366, 2, 2});  // three pixels from there, the first in the second half
    b.data({7, 0x00080007});
    CHECK_EQ(b.pixel(13, 4), 0xFF0000u);
    CHECK_EQ(b.pixel(14, 4), 0x00FF00u);
    CHECK_EQ(b.pixel(15, 4), 0xFF0000u);
    b.send(0x122, {3, 1, 13, 4, 20, 10, 2, 0});
    CHECK_EQ(b.pixel(21, 10), 0x00FF00u);
    b.send(0x1C6, {3, 1, 20, 10, 0, 2});
    CHECK_EQ(b.word(0x62004), 0x00070008u);
    CHECK_EQ(b.word(0x62008), 0x00070000u);
    b.send(0x0CD, {0xDEADBEEF});  // on the screen
    CHECK_EQ(b.word(0x62004), 116u);
    CHECK_EQ(b.word(0x62008), 1024u - 232 + 4);
}

// The folder with all ROMs: each file is known by its contents, the newest IO4 PROM wins, and what is missing is named.
TEST(ip19_roms_are_found_by_contents) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "vb_ip19_roms_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto save = [&](const char* name, const std::vector<u8>& d) {
        std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
    };
    const auto put = [](std::vector<u8>& d, std::size_t at, u32 v) { for (unsigned i = 0; i < 4; ++i) d[at + i] = static_cast<u8>(v >> (24 - 8 * i)); };
    const auto text = [](std::vector<u8>& d, std::size_t at, const std::string& t) { std::copy(t.begin(), t.end(), d.begin() + static_cast<std::ptrdiff_t>(at)); };
    const auto io4 = [&](u32 version) {  // as in SGI's file: one segment of three bytes
        std::vector<u8> d(0x18 + 0x308 + 3);
        text(d, 0, "JKSW"), put(d, 0x14, version), text(d, 0x18, "SEG2"), put(d, 0x1C, 1);
        put(d, 0x24, 0x1000), put(d, 0x38, 3), put(d, 0x3C, 0x0102 + 0x0300);
        d[0x320] = 1, d[0x321] = 2, d[0x322] = 3;
        return d;
    };
    const auto error = [&](const std::string& version, bool graphics) -> std::string {
        try { ip19::find_roms(dir.string(), version, graphics); } catch (const std::runtime_error& e) { return e.what(); }
        return "";
    };
    CHECK(error("", false).find("IP19 processor board") != std::string::npos);
    std::vector<u8> cpu(0x20000);
    text(cpu, 0x500, "IP19 PROM (");
    save("a", cpu);
    CHECK(error("", false).find("IO4") != std::string::npos);
    save("b", io4(314)), save("c", io4(421)), save("notes", std::vector<u8>(100, 'x'));
    ip19::Roms r = ip19::find_roms(dir.string(), "", true);
    CHECK_EQ(r.io4_version, 421u);
    CHECK(r.cpu_prom == cpu && r.board_rom.empty());
    CHECK(r.io4_flash[0] == 'J' && r.io4_flash[1] == 'F' && r.io4_flash[0x100] == 'S' && r.io4_flash[0x1002] == 3);
    CHECK_EQ(r.io4_flash.size(), 0x1003u);
    CHECK_EQ(ip19::find_roms(dir.string(), "3.14", false).io4_version, 314u);
    CHECK(error("3.14", true).find("GE10prom.u") != std::string::npos);
    CHECK(error("5.00", false).find("3.14, 4.21") != std::string::npos);
    std::vector<u8> r10000(0x20000);
    text(r10000, 0x500, "EVEREST IP25 PROM ");
    save("e", r10000);
    CHECK(ip19::find_roms(dir.string(), "", true, ip19::Board::IP25).cpu_prom == r10000);
    CHECK(ip19::find_roms(dir.string(), "", true).cpu_prom == cpu);
    CHECK(ip19::board_of(r10000) == ip19::Board::IP25 && ip19::board_of(cpu) == ip19::Board::IP19);
    std::vector<u8> board(0x20);
    put(board, 0, 0x11EE), put(board, 12, 0x3000D);
    save("d", board);
    CHECK(ip19::find_roms(dir.string(), "3.14", true).board_rom == board);
    // A damaged one is left out, and said to be.
    std::vector<u8> bad = io4(421);
    bad.back() ^= 1;
    save("c", bad);
    CHECK_EQ(ip19::find_roms(dir.string(), "", false).io4_version, 314u);
    CHECK(error("4.21", false).find("c is damaged") != std::string::npos);
    fs::remove_all(dir);
}

// The machine without a PROM worth the name: what the front ends use of it.
static ip19::Config empty_machine() {
    ip19::Config c;
    c.cpu_prom.resize(0x20000);
    return c;
}

TEST(ip19_console_setting_goes_into_a_valid_nvram_only) {
    ip19::Config c = empty_machine();
    c.console = 'g';
    ip19::Machine m(c);
    CHECK_EQ(m.nvram_image()[2], 'g');  // blank: made as the PROM would, but with this console
    CHECK_EQ(m.nvram_image()[1], 10);
    CHECK_EQ(m.nvram_image()[0xC6], 'Y');  // AutoLoad
    CHECK(ip19::Machine(empty_machine()).nvram_image() == std::vector<u8>(4096));  // not asked for: left to the PROM
    std::vector<u8> nvram(4096);
    nvram[0] = 0xA5, nvram[1] = 10, nvram[2] = 'd', nvram[0x31B] = 0x77;
    const auto sum = [&] {
        u8 s = 0xA5;
        for (std::size_t i = 0; i < 0xFDA; ++i) s ^= i == 0x31B || i == 0x368 ? 0 : nvram[i], s = static_cast<u8>(s << 1 | s >> 7);
        return s;
    };
    nvram[0x368] = static_cast<u8>(sum() + 1);
    m.load_nvram_image(nvram);
    m.reset();
    CHECK(m.nvram_image() == nvram);  // damaged: left alone
    nvram[0x368] = sum();
    m.load_nvram_image(nvram);
    m.reset();
    nvram[2] = 'g', nvram[0x113] = '1';
    nvram[0x368] = sum();
    // The CPU PROM's sum: over everything, and equal to byte 0.
    u8 all = 0xA5;
    for (u8 b : m.nvram_image()) all ^= b, all = static_cast<u8>(all << 1 | all >> 7);
    CHECK_EQ(all, 0xA5);
    nvram[0xFFF] = m.nvram_image()[0xFFF];
    CHECK(m.nvram_image() == nvram);
}

TEST(ip19_cd_drive_takes_the_discs_of_its_set) {
    const auto dir = std::filesystem::temp_directory_path();
    ip19::Config c = empty_machine();
    c.cdrom_drive = true;
    for (const char* name : {"vb_ip19_a.img", "vb_ip19_b.img"}) {
        c.cdroms.push_back((dir / name).string());
        std::ofstream(c.cdroms.back(), std::ios::binary) << std::string(4096, 'x');
    }
    ip19::Machine m(c);
    CHECK(m.has_cdrom_drive());
    CHECK_EQ(m.disc_in_drive(), 0);
    m.request_next_disc();
    m.run(1000);
    CHECK_EQ(m.disc_in_drive(), 1);
    CHECK(m.eject_disc());
    CHECK_EQ(m.disc_in_drive(), -1);
    CHECK(m.select_disc(0));
    m.reset();  // the disc stays in
    CHECK_EQ(m.disc_in_drive(), 0);
    for (const auto& path : c.cdroms) std::filesystem::remove(path);
    CHECK(!ip19::Machine(empty_machine()).has_cdrom_drive());
}

TEST(ip19_reset_register_restarts_the_machine) {
    ip19::Config c = empty_machine();
    u32 at = 0;
    for (const u32 w : {0x3C08B800u, 0xAD000010u, 0x1000FFFFu, 0u})  // lui t0, 0xB800; sw zero, 0x10(t0); b .; nop
        for (int shift = 24; shift >= 0; shift -= 8) c.cpu_prom[at++] = static_cast<u8>(w >> shift);
    ip19::Machine m(c);
    int resets = 0;
    m.set_trace([&](const std::string& s) { resets += s.starts_with("system reset"); });
    for (int i = 0; i < 3; ++i) m.run(1000);
    CHECK(resets > 1);  // the program ran again
    CHECK(!m.powered_off());
}

// IRIX leaves its request for the PROM in the NVRAM before it resets the machine: 3 after `init 0`, 4 after `init 6`.
TEST(ip19_shutdown_switches_the_machine_off) {
    for (const u8 request : {u8{3}, u8{4}}) {
        ip19::Config c = empty_machine();
        c.nvram.assign(4096, 0);
        c.nvram[0] = 0xA5;
        c.nvram[0x31B] = request;
        u32 at = 0;
        for (const u32 w : {0x3C08B800u, 0xAD000010u, 0x1000FFFFu, 0u})  // lui t0, 0xB800; sw zero, 0x10(t0); b .; nop
            for (int shift = 24; shift >= 0; shift -= 8) c.cpu_prom[at++] = static_cast<u8>(w >> shift);
        ip19::Machine m(c);
        for (int i = 0; i < 3 && !m.powered_off(); ++i) m.run(1000);
        CHECK_EQ(m.powered_off(), request == 3);
        CHECK_EQ(m.nvram()[0x31B], request == 3 ? 0 : 4);  // the next start boots IRIX again
    }
}

TEST(ip19_bus_clock_counter_starts_at_a_reset) {
    ip19::Config c = empty_machine();
    u32 at = 0;
    for (const u32 w : {0x3C08B802u, 0xDD090000u, 0x1000FFFFu, 0u})  // lui t0, 0xB802; ld t1, 0(t0); b .; nop
        for (int shift = 24; shift >= 0; shift -= 8) c.cpu_prom[at++] = static_cast<u8>(w >> shift);
    ip19::Machine m(c);
    m.run(1'000'000);
    m.reset();
    m.run(1000);
    CHECK(m.cpu().gpr[9] < 1000);  // the PROM stops with an error if it goes on counting
}

namespace {

using namespace vb::test::as;

// A program for a machine's processors, all of which start it together: s0 is the processor's number, s1 the address of `shared`, a place in memory.
struct Program {
    static constexpr u32 kShared = 0x1000;
    std::vector<u32> code = {LUI(t0, 0xB800), LD(s0, 8, t0), ANDI(s0, s0, 3), LUI(s1, 0x8000), ORI(s1, s1, kShared)};
    void add(std::initializer_list<u32> words) { code.insert(code.end(), words); }
    s32 to(std::size_t target) const { return static_cast<s32>(target) - static_cast<s32>(code.size()) - 1; }  // offset of a branch added next
    void stop() { add({BEQ(zero, zero, -1), NOP}); }
    ip19::Config config(unsigned processors, bool jit, ip19::Config::Threads threads = ip19::Config::Threads::Never) const {
        ip19::Config c = empty_machine();
        c.processors = processors, c.jit = jit, c.threads = threads;
        u32 at = 0;
        for (const u32 w : code)
            for (int shift = 24; shift >= 0; shift -= 8) c.cpu_prom[at++] = static_cast<u8>(w >> shift);
        return c;
    }
};
// Taking turns on one thread, and each on its own.
constexpr auto kThreads = {ip19::Config::Threads::Never, ip19::Config::Threads::Always};
constexpr u32 LL(unsigned rt, s32 off, unsigned base) { return I(0x30, base, rt, off); }
constexpr u32 SC(unsigned rt, s32 off, unsigned base) { return I(0x38, base, rt, off); }
constexpr u32 SLTU(unsigned rd, unsigned rs, unsigned rt) { return R(0x2B, rs, rt, rd); }
constexpr u32 JALR(unsigned rs) { return R(0x09, rs, 0, ra); }

}  // namespace

TEST(ip19_front_panel_shows_what_the_machine_sends) {
    const auto shown = [](const std::string& commands) {
        Program p;
        for (const char c : commands) p.add({ORI(t1, zero, static_cast<u8>(c)), SD(t1, 0x408, t0)});
        p.stop();
        ip19::Machine m(p.config(1, false));
        m.run(100000);
        return *m.panel_display();
    };
    using D = Machine::PanelDisplay;
    CHECK(shown("K") == (D{}));
    CHECK(shown("\x18SMTesting\n\x18SPB+D\n") == (D{"Testing", "B+D", {}}));
    CHECK(shown("\x18SMReady.\n\x18SPB+\n\x18SH1,16,99,0,3,0,0\n") == (D{"Ready.", "", {1, 16, 16, 0, 3}}));
    CHECK(shown("\x18SH5,5\n\x18SH\n") == (D{}));
}

// The PROM says which board it is for. The R10000 board's kernel wants a later cache controller, also after it set that register's other bits.
TEST(ip19_prom_decides_the_processor_board) {
    for (const bool r10000 : {false, true}) {
        Program p;
        p.add({MFC0(t1, 15), SW(t1, 0, s1), ORI(t2, t0, 0x8900), ORI(t1, zero, 7), SD(t1, 0, t2), LD(t3, 0, t2), SW(t3, 4, s1)});
        p.stop();
        ip19::Config c = p.config(1, false);
        const std::string name = r10000 ? "IP25 PROM" : "IP19 PROM (";
        std::copy(name.begin(), name.end(), c.cpu_prom.begin() + 0x500);
        ip19::Machine m(std::move(c));
        m.run(100000);
        CHECK_EQ(m.ram_word(Program::kShared) >> 8, r10000 ? 9u : 4u);
        CHECK_EQ(m.ram_word(Program::kShared + 4), r10000 ? 0x50000007u : 7u);
        CHECK_EQ(m.cycles_per_second(), r10000 ? 195e6 : 150e6);
    }
}

// Each adds to one counter with LL and SC; then, holding a lock, each compares the bus clock with what the last holder read.
TEST(ip19_processors_share_memory_and_the_clock) {
    Program p;
    p.add({ORI(s2, zero, 20000)});
    const std::size_t count = p.code.size();
    p.add({LL(t1, 0, s1), ADDIU(t1, t1, 1), SC(t1, 0, s1)});
    p.add({BEQ(t1, zero, p.to(count))});
    p.add({NOP, ADDIU(s2, s2, -1)});
    p.add({BNE(s2, zero, p.to(count))});
    p.add({NOP, ORI(s2, zero, 3000), LUI(t2, 0xB802)});
    const std::size_t lock = p.code.size();
    p.add({LL(t1, 8, s1)});
    p.add({BNE(t1, zero, p.to(lock))});
    p.add({ORI(t1, zero, 1), SC(t1, 8, s1)});
    p.add({BEQ(t1, zero, p.to(lock))});
    p.add({NOP, LD(t3, 0, t2), LD(t4, 16, s1), SLTU(t5, t3, t4), LW(t6, 4, s1), ADDU(t6, t6, t5), SW(t6, 4, s1), SD(t3, 16, s1), SW(zero, 8, s1),
           ADDIU(s2, s2, -1)});
    p.add({BNE(s2, zero, p.to(lock))});
    p.add({NOP, LL(t1, 24, s1), ADDIU(t1, t1, 1), SC(t1, 24, s1)});
    p.add({BEQ(t1, zero, -5), NOP});
    p.stop();
    for (const unsigned processors : {1u, 2u, 4u})
        for (const auto& [jit, threads] : {std::pair{false, kThreads.begin()[0]}, {true, kThreads.begin()[0]}, {false, kThreads.begin()[1]}, {true, kThreads.begin()[1]}}) {
            ip19::Machine m(p.config(processors, jit, threads));
            // On threads, the host may stop the one that holds the lock; meanwhile the others get up to kLead ahead.
            const u64 most = 4 * 3000 * ip19::Machine::kLead + 20000000;
            while (m.cpu().cycles() < most && m.ram_word(Program::kShared + 24) < processors) m.run(100000);
            CHECK_EQ(m.ram_word(Program::kShared + 24), processors);  // all are done
            CHECK_EQ(m.ram_word(Program::kShared), processors * 20000);
            CHECK_EQ(m.ram_word(Program::kShared + 4), 0u);  // times the clock went back
        }
}

TEST(ip19_processors_interrupt_each_other) {
    // Processor 0 waits, then sends level 0x21 to processor 2, 0x22 to group 1 (1 and 3 are in it) and 0x23 to all.
    Program p;
    p.add({LUI(t0, 0xB800), ANDI(t1, s0, 1), SLL(t1, t1, 1), SD(t1, 0x838, t0), ORI(t1, zero, 1), SD(t1, 0x840, t0), ORI(t2, zero, 5000), ADDIU(t2, t2, -1), BNE(t2, zero, -2), NOP});
    p.add({BNE(s0, zero, 7), NOP, ORI(t3, zero, 0x2106), SD(t3, 0x100, t0), ORI(t3, zero, 0x2241), SD(t3, 0x100, t0), ORI(t3, zero, 0x237F),
           SD(t3, 0x100, t0)});
    p.add({LD(s3, 0x800, t0), BEQ(zero, zero, -2), NOP});
    for (const auto threads : kThreads) {
        ip19::Machine m(p.config(4, true, threads));
        m.run(200000);
        const u64 want[4] = {u64{8} << 32, u64{12} << 32, u64{10} << 32, u64{12} << 32};
        for (unsigned i = 0; i < 4; ++i) {
            CHECK_EQ(m.processor(i).gpr[s0], i);
            CHECK_EQ(m.processor(i).gpr[s3], want[i]);
            CHECK(m.processor(i).cp0_read(13) & 0x400);  // and the interrupt line reached it
        }
    }
}

// As IRIX starts its processors: one waits by the bus clock, then writes a number the other waits for in memory, gives it
// a microsecond, by the clock again, and here counts the answers that are not there by then.
TEST(ip19_processors_answer_while_another_waits_by_the_clock) {
    Program p;
    p.add({ORI(s2, zero, 0), LUI(t2, 0xB802), ORI(t6, zero, 200)});
    const std::size_t to_other = p.code.size();
    p.add({NOP, NOP});  // a branch, below
    const std::size_t again = p.code.size();
    p.add({LD(t3, 0, t2), ADDIU(t3, t3, 1500), LD(t4, 0, t2), SLTU(t5, t4, t3), BNE(t5, zero, -3), NOP});  // 31 us
    p.add({ORI(t1, zero, 5000), ADDIU(t1, t1, -1), BNE(t1, zero, -2), NOP});  // and does something for a while
    p.add({ADDIU(s2, s2, 1), SW(s2, 0, s1), LD(t3, 0, t2), ADDIU(t3, t3, 48), LD(t4, 0, t2), SLTU(t5, t4, t3), BNE(t5, zero, -3), NOP});
    p.add({LW(t4, 4, s1), BEQ(t4, s2, 2), NOP, ADDIU(s3, s3, 1)});
    p.add({BNE(s2, t6, p.to(again))});
    p.add({NOP, SW(s2, 8, s1)});
    p.stop();
    p.code[to_other] = BNE(s0, zero, static_cast<s32>(p.code.size() - to_other) - 1);
    // The other: waits for a new number and answers with it.
    p.add({LW(t1, 0, s1), BEQ(t1, s2, -2), NOP, SW(t1, 4, s1), BEQ(zero, zero, -5), ADDU(s2, t1, zero)});
    for (const double charge : {1.0, 0.7, 0.3}) {
        ip19::Machine m(p.config(2, true));
        for (unsigned i = 0; i < 2; ++i) m.processor(i).set_cycles_per_instruction(charge);
        for (int i = 0; i < 200 && !m.ram_word(Program::kShared + 8); ++i) m.run(100000);
        CHECK_EQ(m.ram_word(Program::kShared + 8), 200u);
        CHECK_EQ(m.cpu().gpr[s3], 0u);
    }
}

// Processor 0 changes a function that the other has run so often that it is translated.
TEST(ip19_processors_see_code_changed_by_another) {
    Program p;
    p.add({LUI(s4, 0x8000), ORI(s4, s4, 0x2000), LUI(t1, JR(ra) >> 16), ORI(t1, t1, JR(ra) & 0xFFFF), LUI(t2, ORI(v0, zero, 0) >> 16)});
    p.add({BNE(s0, zero, 14), NOP});
    // Processor 0: the function returns 1; once the other has called it 5000 times, 2.
    p.add({SW(t1, 0, s4), ORI(t3, t2, 1), SW(t3, 4, s4), ORI(t3, zero, 1), SW(t3, 0, s1)});
    const std::size_t wait = p.code.size();
    p.add({LW(t4, 4, s1), ORI(t5, zero, 5000), SLTU(t6, t4, t5)});
    p.add({BNE(t6, zero, p.to(wait))});
    p.add({NOP, ORI(t3, t2, 2), SW(t3, 4, s4)});
    p.stop();
    // The other: waits for the function and calls it until it returns 2.
    CHECK_EQ(p.code.size(), 5u + 7 + 12 + 2);
    p.add({LW(t3, 0, s1), BEQ(t3, zero, -2), NOP});
    const std::size_t call = p.code.size();
    p.add({JALR(s4), NOP, LW(t4, 4, s1), ADDIU(t4, t4, 1), SW(t4, 4, s1), ORI(t5, zero, 2)});
    p.add({BNE(v0, t5, p.to(call))});
    p.add({NOP, SW(v0, 8, s1)});
    p.stop();
    for (const auto& [jit, threads] : {std::pair{false, kThreads.begin()[0]}, {true, kThreads.begin()[0]}, {false, kThreads.begin()[1]}, {true, kThreads.begin()[1]}}) {
        ip19::Machine m(p.config(2, jit, threads));
        for (int i = 0; i < 100 && !m.ram_word(Program::kShared + 8); ++i) m.run(100000);
        CHECK_EQ(m.ram_word(Program::kShared + 8), 2u);
        CHECK(m.ram_word(Program::kShared + 4) >= 5000);
    }
}

namespace {

// What a scene of many shapes at random uses besides colours and depth
enum Feature : u32 {
    kTextures = 1, kBlending = 2, kStencils = 4, kFogs = 8, kSmoothEdges = 16, kPatterns = 32, kLogics = 64, kBitmaps = 128, kBothBuffers = 256,
    kLooks = 512, kAlpha = 1024, kMipmaps = 2048, kIndices = 4096,
    kMagnifiers = 8192, kSamples = 16384
};

void random_scene(Board& b, u32 uses, unsigned shapes) {
    constexpr u32 kWide = 500, kHigh = 400;
    const auto f = Board::f;
    b.program(uses & kIndices);
    b.send(0x11F, {1, 12, 100, 200, 100 + kWide - 1, 200 + kHigh - 1});
    b.send(0x11F, {1, 13, 300, 300, 379, 359});  // a window in front of it
    b.send(0x3AF, {12 << 16 | 1, 100 << 16 | (1024 - 200 - kHigh), kWide << 16 | kHigh, 0});
    b.send(0x035, {0, 0, kWide, kHigh});
    b.send(0x348, {12, uses & kIndices ? 1u : 0u, 1, 0});
    u32 seed = 11 + uses;
    const auto next = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 16; };
    const auto unit = [&] { return static_cast<float>(next()) / 65535.0f; };
    const auto enable = [&](bool on, u32 what) { b.send(on ? 0x071 : 0x0B1, {what}); };
    const auto variable = [&](u32 cmd, const std::vector<u32>& words) {
        b.venice.fifo_write(0x8000 | cmd << 5, static_cast<u32>(words.size()));
        for (const u32 w : words) b.venice.fifo_write(0, w);
        b.venice.fifo_write(0xFF << 5, 0);
    };
    if (uses & kSamples) {
        const u32 samples = 4u << next() % 3;
        b.send(0x12B, {1, 0, 0x10, 0, 0, samples, 1, 0x18, 0, 0, 0, 0, 0, samples, 1, 0x18, 0, 0});
    }
    enable(true, 0x0B71);
    b.send(0x131, {0x4500});
    const auto texture = [&](u32 bank, u32 at, u32 size) {
        std::vector<u32> load(39);
        load[2] = bank, load[3] = at, load[5] = 4, load[6] = load[7] = size, load[8] = 1;
        for (u32 i = 14; i < 18; ++i) load[i] = f(1);
        load[23] = 4, load[25] = 2, load[29] = load[30] = 0x8080808, load[35] = size * size;
        variable(0x139, load);
        b.venice.fifo_write(0x1C0 << 5, size * size);
        for (u32 i = 0; i < size * size; ++i) b.venice.fifo_write(0, next() << 16 | next());
        b.venice.fifo_write(0xFF << 5, 0);
    };
    if (uses & kTextures)
        for (u32 l = 0; l < 6; ++l) texture((l & 1) ? 0 : 0x100000, 0x400 * (l + 1), 32 >> l);
    if (uses & kMagnifiers) {
        texture(0, 0x4000, 256);
        for (const u32 cmd : {0x16Fu, 0x1AFu}) {  // curves as the library makes them, then a table
            b.venice.fifo_write(cmd << 5, 0);
            for (u32 i = 1; i < 32; ++i) b.venice.fifo_write(0, cmd == 0x16F ? 0xE01001 + i * 0x20020 : 0x101001 + i * 0x10020);
            b.venice.fifo_write(0xFF << 5, 0);
        }
        for (u32 k = 0; k < 8; ++k) {
            b.venice.fifo_write(0x12F << 5, next());
            for (u32 i = 1; i < 32; ++i) b.venice.fifo_write(0, next() << 16 | next());
            b.venice.fifo_write(0xFF << 5, 0);
        }
        b.send(0x18D, {0x100});
    }
    for (unsigned k = 0; k < shapes; ++k) {
        if (k % 7 == 0) {
            b.send(0x009, {0x200 + next() % 8});
            b.send(0x1D2, {next() % 4 != 0});
            enable(next() % 4 != 0, 0x0B71);
        }
        if (k % 5 == 0) b.send(0x109, {next() % 3 != 0});
        if (uses & kSamples && k % 6 == 0) {
            enable(next() % 4 != 0, 0x809D);
            for (const u32 what : {0x809Eu, 0x809Fu, 0x80A0u}) enable(next() % 3 == 0, what);
            b.send(0x1BE, {next() % 2, f(unit()), 0});
        }
        if (uses & kTextures && k % 6 == 0) {
            static constexpr std::array<u32, 4> kWays{0x60, 0x68, 0x1C, 0x54};
            u32 clamp = next() % 2, filter = next() % 8;
            const u32 way = kWays[next() % 4], table = uses & kMagnifiers && next() % 3 == 0 ? 0x30 : 0;
            if (uses & kMagnifiers) filter = (filter & 7) | std::array<u32, 7>{0x60, 0x10, 0x30, 0x50, 0x08, 0x28, 0x48}[next() % 7] | (next() % 5) << 9;
            for (u32 i = 0; i < 3; ++i) b.send(0x015, {0x2D + i, next() & 0xFFF});
            if (uses & kMipmaps) {
                std::vector<u32> w(30);
                w[0] = 4, w[1] = 7 | table, w[2] = w[3] = f(1), w[5] = 5 << 12 | 0x55, w[8] = clamp, w[9] = next() % 2, w[11] = filter, w[28] = way, w[29] = next() % 2;
                w[26] = 0x4000;  // the detail image
                for (u32 l = 0; l < 6; ++l) w[12 + l] = 0x400 * (l + 1) | (l == 0 ? 0x100000 : 0);
                b.venice.fifo_write(0x12E << 5, w[0]);
                for (u32 i = 1; i < 30; ++i) b.venice.fifo_write(0, w[i]);
                b.venice.fifo_write(0xFF << 5, 0);
            } else b.send(0x126, {4, f(1), f(1), 4, 0x55, clamp, next() % 2, 0, filter, 0x100400, way, next() % 2});
        }
        if (uses & kBlending && k % 4 == 0) {
            static constexpr std::array<u32, 15> kFactors{0, 1, 0x300, 0x301, 0x302, 0x303, 0x304, 0x305, 0x306, 0x307, 0x308, 0x8001, 0x8002, 0x8003, 0x8004};
            static constexpr std::array<u32, 6> kEquations{0x8006, 0x8007, 0x8008, 0x800A, 0x800B, 0x0BF1};
            enable(next() % 4 != 0, 0x0BE2);
            b.send(0x172, {kFactors[next() % 15], kFactors[next() % 15]});
            b.send(0x133, {kEquations[next() % 6]});
            b.send(0x15C, {f(unit()), f(unit()), f(unit()), f(unit())});
            b.send(0x17D, {next() % 4 != 0, next() % 4 != 0, 1, next() % 4 != 0});
        }
        if (uses & kStencils && k % 3 == 0) {
            static constexpr std::array<u32, 6> kOps{0x1E00, 0, 0x1E01, 0x1E02, 0x1E03, 0x150A};
            enable(next() % 4 != 0, 0x0B90);
            b.send(0x13C, {0x200 + next() % 8, next() % 5, next() % 2 ? 0xFFu : 3u});
            b.send(0x134, {kOps[next() % 6], kOps[next() % 6], kOps[next() % 6]});
            b.send(0x1C9, {next() % 2 ? 0xFFu : 0x0Fu});
        }
        if (uses & kFogs && k % 9 == 0) {
            enable(next() % 4 != 0, 0x0B60);
            b.send(0x0DE, {0xB65, f(std::array{2048.0f, 2049.0f, 9729.0f}[next() % 3]), 0, 0, 0});
            b.send(0x0DE, {0xB62, f(unit() * 3), 0, 0, 0});
            b.send(0x0DE, {0xB66, f(unit()), f(unit()), f(unit()), f(1)});
        }
        if (uses & kSmoothEdges && k % 5 == 0) for (const u32 what : {0x0B10u, 0x0B20u, 0x0B41u}) enable(next() % 2, what);
        if (uses & kPatterns && k % 5 == 0) {
            enable(next() % 2, 0x0B24), enable(next() % 2, 0x0B42);
            b.send(0x0D7, {1 + next() % 3, next()});
            b.send(0x039, {0});
            b.venice.fifo_write(0x1C0 << 5, 32);
            for (u32 i = 0; i < 32; ++i) b.venice.fifo_write(0, next() << 16 | next());
            b.venice.fifo_write(0xFF << 5, 0);
        }
        if (uses & kLogics && k % 4 == 0) enable(next() % 2, 0x0BF1), b.send(0x1F6, {0x1500 + next() % 16});
        if (uses & kAlpha && k % 4 == 0) enable(next() % 4 != 0, 0x0BC0), b.send(0x156, {0x200 + next() % 8, f(unit())});
        if (uses & kBothBuffers && k % 8 == 0) b.send(0x0F0, {std::array{0x404u, 0x405u, 0x408u}[next() % 3]});
        if (uses & kBothBuffers && k % 200 == 199) b.send(0x348, {12, next() % 2 << 3, 1, 0});
        if (uses & kIndices && k % 8 == 0) b.send(0x192, {next() | 0xF0});
        if (k % 13 == 0) b.send(0x14C, {f(1 + 4 * unit())}), b.send(0x18C, {f(1 + 9 * unit())});
        if (k % 150 == 149) {
            b.send(0x01E, {0x4000, f(unit()), f(unit()), f(unit()), f(1)});
            b.send(0x1B1, {f(unit())}), b.send(0x171, {next() % 8});
            b.send(0x131, {std::array{0x4000u, 0x100u, 0x4500u, 0x400u}[next() % 4]});
        }
        if (uses & kLooks && k % 40 == 39) {
            b.pixel(3, 3);
            b.context(3, 0);  // X draws into the window
            b.send(0x086, {8, 8, 120, 700, 0, 7});
        }
        const float x = unit() * 2 - 1, y = unit() * 2 - 1, size = k % 50 ? 0.25f : 2.5f;
        if (uses & kBitmaps && k % 6 == 0) {
            b.send(0x1DC, {f(x), f(y), f(unit()), f(1)});
            b.send(0x1F9, {0});
            b.venice.fifo_write(0x1BD << 5, 16);
            for (const u32 w : {13u, f(0), f(0)}) b.venice.fifo_write(0, w);
            b.venice.fifo_write(0xFF << 5, 0);
            b.venice.fifo_write(0x1C0 << 5, 13);
            for (u32 i = 0; i < 13; ++i) b.venice.fifo_write(0, next() << 16);
            b.venice.fifo_write(0xFF << 5, 0);
            continue;
        }
        const u32 kind = k % 5 == 1 ? 1 : k % 5 == 2 ? 0 : k % 5 == 3 ? 9 : 4;  // a line, a point, a polygon, triangles
        b.send(0x00A + kind, {0});
        for (u32 i = 0; i < (kind == 0 ? 1u : kind == 1 ? 2u : kind == 4 ? 3u : 4u); ++i) {
            if (uses & kIndices) b.send(0x043, {f(unit() * 4095)});
            else b.send(0x0BD, {f(unit()), f(unit()), f(unit()), f(unit())});
            if (uses & kTextures) b.send(0x05C, {f(unit() * 3 - 1), f(unit() * 3 - 1), f(0), f(1)});
            const float w = 0.5f + unit();
            const float dx = kind == 9 ? (i == 1 || i == 2 ? 0.5f : -0.5f) : unit() - 0.5f, dy = kind == 9 ? (i >= 2 ? 0.5f : -0.5f) : unit() - 0.5f;
            b.send(0x048, {f((x + dx * size) * w), f((y + dy * size) * w), f((unit() * 2 - 1) * w), f(w)});
        }
        b.send(0x007, {0});
    }
}

}  // namespace

// Drawing on a thread of its own changes nothing at all.
TEST(ip19_venice_gl_on_its_own_thread_is_the_same) {
    for (const u32 uses : {0u, 1u, 2u, 3u, 4u, 0x20u, 0x155u, 0x2AAu, 0xFFFu}) {
        Board alone(true, false), beside(true, true);
        random_scene(alone, uses, 1000), random_scene(beside, uses, 1000);
        const auto &a = alone.venice.raster().planes_gl, &b = beside.venice.raster().planes_gl;
        CHECK(a.color[0] == b.color[0] && a.color[1] == b.color[1] && a.depth == b.depth && a.stencil == b.stencil);
        CHECK_EQ(a.changes, b.changes);
        CHECK(alone.ram == beside.ram);
    }
}

// The host's graphics card draws the picture that the processor does; a card may round a colour the other way now and then.
// Without a card that can there is nothing to test.
// Textures that get finer when they are magnified, and with a table of colours; by the numbers that IRIX 6.5's library sends
TEST(ip19_venice_gl_magnified_textures) {
    Board b;
    b.program();
    const auto f = Board::f;
    const auto block = [&](u32 cmd, const std::vector<u32>& words) {
        b.venice.fifo_write(cmd << 5, words[0]);
        for (std::size_t i = 1; i < words.size(); ++i) b.venice.fifo_write(0, words[i]);
        b.venice.fifo_write(0xFF << 5, 0);
    };
    const auto texture = [&](u32 bank, u32 at, u32 size, auto&& texel) {
        std::vector<u32> load(39);
        load[2] = bank, load[3] = at, load[5] = 3, load[6] = load[7] = size, load[8] = 1;
        for (u32 i = 14; i < 18; ++i) load[i] = f(1);
        load[23] = 4, load[25] = 2, load[29] = load[30] = 0x8080808, load[35] = size * size;
        b.venice.fifo_write(0x8000 | 0x139 << 5, 39);
        for (const u32 w : load) b.venice.fifo_write(0, w);
        b.venice.fifo_write(0xFF << 5, 0);
        std::vector<u32> texels{size * size};
        for (u32 i = 0; i < size * size; ++i) texels.push_back(texel(i % size) * 0x1010100 | 0xFF);
        block(0x1C0, texels);
    };
    const auto quad = [&](u32 filter, u32 format) {  // four texels over 64 pixels: 16 times as large, along x
        std::vector<u32> w(30);
        w[0] = 1, w[1] = format, w[2] = w[3] = f(1), w[4] = 4, w[5] = 0x1022, w[11] = filter, w[12] = 0x100004, w[13] = 0xC, w[26] = 0x40, w[28] = 8;
        block(0x12E, w);
        b.send(0x07E, {f(1), f(1), f(1)});
        b.send(0x013, {0});
        for (const auto& [x, y] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 1}}) b.send(0x005, {f(static_cast<float>(x)), f(static_cast<float>(y) / 2)}), b.send(0x001, {f(static_cast<float>(2 * x - 1)), f(static_cast<float>(2 * y - 1))});
        b.send(0x007, {0});
        return b.pixel(5, 9);
    };
    const auto near = [](u32 is, u32 grey) { return std::abs(static_cast<int>(is & 0xFF) - static_cast<int>(grey)) < 5 && (is & 0xFF) * 0x10101 == is; };
    texture(0x100000, 4, 4, [](u32) { return 0x80u; });
    texture(0, 0xC, 2, [](u32) { return 0x40u; });
    texture(0, 0x40, 256, [](u32 x) { return x & 8 ? 0u : 0xFFu; });
    block(0x16F, {0x1001, 0xE02001, 0x1001, 0xE02001, 0x1001, 0xE02001, 0x1001, 0xE02001, 0x1001, 0xE02001, 0x1001, 0xE02001, 0x1001, 0xE02001, 0x1001, 0xE02001,
                  0xE09F05, 0xC21D11, 0xE29F25, 0xC41D31, 0xE49F45, 0xC61D51, 0xE69F65, 0xC81D71, 0xE89F85, 0xCA1D91, 0xEA9FA5, 0xCC1DB1, 0xEC9FC5, 0xCE1DD1, 0xEE9FE5, 0xD01DF1});
    CHECK(near(quad(0x66, 7), 0x80));
    CHECK(near(quad(0x0A, 7), 0xC0));  // as far from the next level again
    CHECK(near(quad(0x2A, 7), 0xC0));
    CHECK(near(quad(0x4A, 7), 0x80));  // only the alpha part
    block(0x1AF, {0x1001, 0x401001, 0x1001, 0x401001, 0x1001, 0x401001, 0x1001, 0x401001, 0x1001, 0x401001, 0x1001, 0x401001, 0x1001, 0x401001, 0x1001, 0x401001,
                  0x1F90FD, 0x3E12F1, 0x1D90DD, 0x3C12D1, 0x1B90BD, 0x3A12B1, 0x19909D, 0x381291, 0x17907D, 0x361271, 0x15905D, 0x341251, 0x13903D, 0x321231, 0x11901D, 0x301211});
    CHECK(near(quad(0x12, 7), 0xBF));  // half as bright again where the detail is white
    CHECK(near(quad(0x16, 7), 0xFF));
    CHECK(near(b.pixel(12, 9), 0));
    // A table that turns red around, keeps green and halves blue
    for (u32 k = 0; k < 8; ++k) {
        std::vector<u32> w;
        for (u32 i = 0; i < 32; ++i) {
            const u32 low = (k & 3) * 64 + i * 2, high = low + 1;
            w.push_back(k < 4 ? (0xFFFF - high) << 16 | (0xFFFF - low) : (high / 2 << 8 | high) << 16 | (low / 2 << 8 | low));
        }
        block(0x12F, w);
    }
    b.send(0x18D, {0x100});
    CHECK_EQ(quad(0x66, 0x37), 0x7F8040u);
    // An interrupt can part a command from the rest of its words.
    for (u32 k = 0; k < 8; ++k) {
        b.venice.fifo_write(0x12F << 5, 0);
        b.venice.fifo_write(0xFF << 5, 0);
        for (u32 i = 1; i < 32; ++i) b.venice.fifo_write(0, 0);
        b.venice.fifo_write(0xFF << 5, 0);
    }
    b.send(0x18D, {0x100});
    CHECK_EQ(quad(0x66, 0x37), 0u);
    CHECK(near(quad(0x66, 7), 0x80));
}

// Images through a filter, and counted: how many pixels have which value, and the lowest and highest
TEST(ip19_venice_gl_images_of_both_libraries) {
    const auto f = Board::f;
    for (const bool old : {false, true}) {  // IRIX 6.5's, 5.3's
        Board b;
        b.program();
        if (old) b.send(0x1FD, {1, 0x10, 0, 0});
        const auto& planes = b.venice.raster().planes_gl;
        const std::size_t place = std::size_t{231} * planes.kWidth + 100;
        // ABGR as floats: only the format says so on both
        b.send(0x1F2, {0, 0});
        b.send(0x035, {0, 0, 64, 32});
        b.send(0x074, {f(-1), f(-1), 0});
        b.send(0x114, {0xB, 0});
        b.send(0x114, {0xC, 9});
        b.send(0x12C, {1, 1, 0, 0, 4, 9, 0, old ? 0u : 1u, 0x30003F80, 0x20202020, 0x20202020, 0x2461111, 0x2461111, 0x2461111, 0x2461111, 4, 0, 0, 0});
        b.data({f(1), f(1), 0, 0});
        CHECK_EQ(b.pixel(0, 0), 0x0000FFu);
        // A stencil value, shifted by one, and three more
        b.send(0x114, {0, 1});
        b.send(0x114, {6, 3});
        b.send(0x114, {0xB, 8});
        b.send(0x114, {0xC, 2});
        b.send(0x028, {1, 1, 0, 0, 1, 0, 0, 0xF000000, 8, 8, 0x3331, 0, 1, 0, 0, 0});
        b.data({0x05000000});
        CHECK_EQ(planes.stencil[place], 13u);
        // A depth: 5.3 repeats the scale as a whole number, which means nothing
        b.send(0x071, {0xB71});
        b.send(0x009, {7});
        b.send(0x094, {0xD1E, old ? 1u : f(0.5f)});
        b.send(0x094, {0xD1F, old ? 0u : f(0.125f)});
        b.send(0x114, {0xB, 9});
        b.send(0x114, {0xC, 9});
        b.send(0x12C, {1, 1, 0, 0, 1, 9, 0, 0, 0x3F80, 0x20202020, 0x20202020, 0x2461111, 0x2461111, 0x2461111, 0x2461111, 1, 0, 0, 0});
        b.data({f(0.5f)});
        CHECK(std::abs(planes.depth[place] - (old ? 0.5f : 0.375f)) < 0.001f);
    }
}

TEST(ip19_venice_gl_filters_and_counts_images) {
    Board b;
    b.program();
    const auto f = Board::f;
    const u32 third = f(1.0f / 9);
    b.send(0x1F2, {0, 0});
    b.send(0x035, {0, 0, 64, 32});
    b.send(0x074, {f(-1), f(-1), 0});
    const auto draw = [&] {  // six by three pixels, black and white by halves
        b.send(0x12C, {6, 3, 0, 0, 4, 2, 1, 0, 0x3000FFFF, 0x8080808, 0x8080808, 0x1111, 0x1111, 0x1111, 0x1111, 18, 5, 2, 0});
        b.venice.fifo_write(0x1C0 << 5, 18);
        for (u32 i = 0; i < 18; ++i) b.venice.fifo_write(0, i % 6 < 3 ? 0xFF : ~0u);
        b.venice.fifo_write(0xFF << 5, 0);
    };
    b.send(0x114, {0xB, 2});
    const std::vector<u32> filter{0x8011, 1, 3, 3, 9, third, third, third, third, third, third, third, third, third, f(6409)};
    b.venice.fifo_write(0x8000 | 0x1EE << 5, static_cast<u32>(filter.size()));
    for (const u32 w : filter) b.venice.fifo_write(0, w);
    b.venice.fifo_write(0xFF << 5, 0);
    b.send(0x01E, {0x4000, 0, 0, f(1), 0});
    b.send(0x131, {0x4000});
    b.send(0x071, {0x8011});
    draw();
    for (const auto& [x, c] : {std::pair{0u, 0u}, {1u, 0x555555u}, {2u, 0xAAAAAAu}, {3u, 0xFFFFFFu}, {4u, 0x0000FFu}}) CHECK_EQ(b.pixel(x, 0), c);  // smaller by two
    CHECK_EQ(b.pixel(0, 1), 0x0000FFu);
    b.send(0x0B1, {0x8011});
    // A histogram of 16 steps of red and alpha, which is all that happens with the image
    b.send(0x1FD, {16, 0x190A, 1, 0});
    b.send(0x071, {0x8024});
    draw();
    CHECK_EQ(b.pixel(0, 0), 0u);
    b.send(0x115, {0xDEADBEEF, 0xDEADBEEF});
    CHECK_EQ(b.word(0x62004), 9u);
    CHECK_EQ(b.word(0x62004 + 4 * 15), 9u);
    CHECK_EQ(b.word(0x62004 + 4 * 16), 0u);
    CHECK_EQ(b.word(0x62004 + 4 * 31), 18u);
    CHECK_EQ(b.word(0x62004 + 4 * 47), 0u);  // of the second engine
    b.send(0x1FD, {0, 0x190A, 1, 1});
    b.send(0x115, {0xDEADBEEF, 0xDEADBEEF});
    CHECK_EQ(b.word(0x62004), 0u);
    b.send(0x0B1, {0x8024});
    b.send(0x1FE, {0, 0x1907, 0});
    b.send(0x071, {0x802E});
    draw();
    b.send(0x195, {0xDEADBEEF, 0xDEADBEEF});
    for (const u32 engine : {0u, 0x20u, 0x2C0u}) {
        CHECK_EQ(b.word(0x62004 + engine), 0u);
        CHECK_EQ(b.word(0x62008 + engine), f(1));
    }
}

// A window with four samples to a pixel. The board has its colour buffers show the average.
TEST(ip19_venice_gl_samples) {
    Board b;
    b.program();
    const auto f = Board::f;
    b.send(0x12B, {1, 0, 0x10, 0, 0, 4, 1, 0x18, 0, 0, 0, 0, 0, 4, 1, 0x18, 0, 0});
    const auto clear = [&] { b.send(0x131, {0x4500}); };
    const auto white = [&](float x1, float x2, float z = 0) {  // in pixels of the window, which is 64 wide; all of its height
        b.send(0x0BD, {f(1), f(1), f(1), f(0.5f)});
        b.quad(x1 / 32 - 1, -1, x2 / 32 - 1, 1, z);
        return b.pixel(10, 5);
    };
    clear();
    CHECK_EQ(white(10.5f, 20), 0x808080u);  // two of the samples are further right
    CHECK_EQ(b.pixel(11, 5), 0xFFFFFFu);
    CHECK_EQ(b.pixel(9, 5), 0u);
    CHECK_EQ(white(4, 10.5f), 0xFFFFFFu);  // and its neighbour has the others
    // Every sample has a depth of its own: what is behind shows only where nothing was.
    b.send(0x071, {0x0B71});
    clear();
    white(10.5f, 20);
    b.send(0x07E, {f(1), 0, 0});
    b.quad(-1, -1, 1, 1, 0.5f);
    CHECK_EQ(b.pixel(10, 5), 0xFF8080u);
    CHECK_EQ(b.pixel(12, 5), 0xFFFFFFu);
    CHECK_EQ(b.pixel(3, 5), 0xFF0000u);
    b.send(0x0B1, {0x0B71});
    // Alpha, or a value, can choose the samples.
    clear();
    b.send(0x071, {0x809E});
    CHECK_EQ(white(4, 20), 0x808080u);
    b.send(0x0B1, {0x809E});
    clear();
    b.send(0x071, {0x80A0});
    b.send(0x1BE, {0, f(0.25f), 0});
    CHECK_EQ(white(4, 20), 0x404040u);
    b.send(0x1BE, {1, f(0.25f), 0});
    CHECK_EQ(white(4, 20), 0xFFFFFFu);
    b.send(0x0B1, {0x80A0});
    // Other places for them: all in the left half
    b.send(0x16A, {0, 0, 2, 4, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    clear();
    CHECK_EQ(white(10.5f, 20), 0u);
    // Without them a pixel is one again.
    b.send(0x0B1, {0x809D});
    clear();
    CHECK_EQ(white(10.4f, 20), 0xFFFFFFu);
    b.send(0x071, {0x809D});
    // Eight, as IRIS Performer takes
    b.send(0x12B, {1, 0, 0x10, 0, 0, 8, 1, 0x18, 0, 0, 0, 0, 0, 8, 1, 0x18, 0, 0});
    clear();
    CHECK_EQ(white(10.25f, 20), 0xBFBFBFu);
}

TEST(ip19_venice_gl_on_the_graphics_card_is_the_same) {
    static constexpr std::array<u32, 20> kScenes{0, kSamples, kSamples | kTextures | kMipmaps | kAlpha, kSamples | kBlending | kStencils | kFogs, kSamples | kBothBuffers | kLooks | kBitmaps,
                                                 kSamples | kSmoothEdges | kPatterns | kLogics, kTextures, kTextures | kMipmaps, kTextures | kMipmaps | kMagnifiers, kBlending, kStencils, kFogs, kSmoothEdges, kPatterns, kLogics, kBitmaps,
                                                 kBothBuffers | kLooks, kAlpha | kTextures, kIndices | kPatterns | kSmoothEdges, 0xFFF};
    for (const u32 uses : kScenes) {
        Board cpu, card;
        std::string error;
        if (!card.venice.use_gpu(error)) {
            std::printf("  (skipped: %s)\n", error.c_str());
            return;
        }
        random_scene(cpu, uses, 400), random_scene(card, uses, 400);
        const auto &a = cpu.venice.raster().planes_gl, &b = card.venice.raster().planes_gl;
        CHECK(b.gpu && !b.gpu->failed());
        for (unsigned plane = 0; plane < ip19::VeniceGpu::kPlanes; ++plane) b.host(plane, 0, 1024, false);
        unsigned samples = 0;
        for (std::size_t i = 0; i < a.samples.size(); ++i) samples += std::abs(a.samples[i].depth - b.samples[i].depth) > 1e-6f || a.samples[i].stencil != b.samples[i].stencil;
        CHECK((a.samples.empty() == !(uses & kSamples)) && a.samples.size() == b.samples.size());
        unsigned drawn = 0, differ = 0, far = 0, depth = 0, stencil = 0;
        for (std::size_t i = 0; i < a.window.size(); ++i) {
            for (unsigned k = 0; k < 2; ++k) {
                drawn += a.color[k][i] != 0;
                if (a.color[k][i] == b.color[k][i]) continue;
                ++differ;
                for (int s = 0; s < 32; s += 8) far += std::abs(static_cast<int>(a.color[k][i] >> s & 0xFF) - static_cast<int>(b.color[k][i] >> s & 0xFF)) > 2;
            }
            depth += std::abs(a.depth[i] - b.depth[i]) > 1e-6f;
            stencil += a.stencil[i] != b.stencil[i];
        }
        if (far + depth + stencil + samples > 50)
            std::printf("  scene %03x: of %u pixels %u differ, %u by more than a little; depth %u, stencil %u, samples %u\n", uses, drawn, differ, far, depth, stencil, samples);
        CHECK(drawn > 50000);
        CHECK(differ < 100 && far < 60 && depth < 30 && stencil < 30 && samples < 200);
    }
}

// The kernel's fast clock: the clock chip's periodic interrupt at 1024 Hz. The program counts 100 of them and turns it off.
TEST(ip19_clock_chip_interrupts_at_its_rate) {
    Program p;
    p.add({LUI(t0, 0xB800), ORI(t1, t0, 0x9800), ORI(t2, zero, 1), SD(t2, 8, t1)});  // the IO4, in slot 3, is small window 1
    p.add({LUI(s2, 0xB009), ORI(s5, s2, 0xA100)});                                    // and the EPC its adapter 1
    p.add({ORI(t2, zero, 0x2504), SD(t2, 0x30, s5), ORI(t2, zero, 8), SD(t2, 8, s5)});  // level 0x25 to processor 0; enabled
    p.add({ORI(t2, zero, 0x0A), SD(t2, 0x3200, s2), ORI(t2, zero, 0x26), SD(t2, 0x3208, s2)});
    p.add({ORI(t2, zero, 0x0B), SD(t2, 0x3200, s2), ORI(t2, zero, 0x40), SD(t2, 0x3208, s2)});
    p.add({ORI(t4, zero, 0x25), ORI(t5, zero, 100)});
    const std::size_t loop = p.code.size();
    p.add({LD(s3, 0x800, t0)});
    p.add({BEQ(s3, zero, p.to(loop)), NOP, SD(t4, 0x830, t0), ADDIU(s4, s4, 1)});
    p.add({BNE(s4, t5, p.to(loop)), NOP, SD(zero, 0x3208, s2)});
    p.add({BEQ(zero, zero, p.to(loop)), NOP});
    ip19::Machine m(p.config(1, true));
    m.run(static_cast<u64>(ip19::Machine::kCpuHz * 50.5 / 1024));
    CHECK_EQ(m.cpu().gpr[s4], 50u);
    m.run(static_cast<u64>(ip19::Machine::kCpuHz * 100 / 1024));
    CHECK_EQ(m.cpu().gpr[s4], 100u);
}

TEST(ip19_has_an_empty_vme_bus_beside_the_graphics) {
    Program p;
    p.add({LUI(t0, 0xB800), ORI(t1, t0, 0x9800), ORI(t2, zero, 1), SD(t2, 8, t1)});  // the IO4, in slot 3, is small window 1
    p.add({LUI(t0, 0xB00B), LD(s2, 8, t0), LD(s3, 0x1218, t0)});  // its adapter 3
    p.add({ORI(s4, zero, 1), ORI(t1, t0, 0xF400), LW(s4, 0, t1), ORI(s4, zero, 2)});
    p.add({BEQ(zero, zero, p.to(p.code.size())), NOP});
    ip19::Config c = p.config(1, true);
    c.graphics = true;
    ip19::Machine m(c);
    m.run(100000);
    CHECK_EQ(m.cpu().gpr[s2], 0x11u);
    CHECK_EQ(m.cpu().gpr[s3], 0u);
    CHECK_EQ(m.cpu().gpr[s4], 1u);  // a bus error: nobody there
}

namespace {

// The Audio/Serial Option, used as IRIX 5.3's kernel and driver do.
struct SoundRig {
    static constexpr double kHz = 100e6;
    static constexpr u32 kHpc3 = 0x3B80000, kHal2 = kHpc3 + 0x58000, kDma = kHpc3;  // within the large window
    u64 now = 0;
    Scheduler sched;
    std::vector<u8> ram = std::vector<u8>(1u << 20);
    Bus bus;
    ip19::AudioBoard board{sched, kHz, bus};

    SoundRig() {
        sched.set_clock([this] { return now; });
        bus.map_ram(0, ram.size(), ram.data());
        board.write(0x18, 8, 7);  // GIO addresses from 0x1C000000
    }
    void pass(double seconds) {
        const u64 end = now + static_cast<u64>(seconds * kHz);
        while (sched.next_event() <= end) now = sched.next_event(), sched.run_due(now);
        now = end;
    }
    void w(u32 at, u32 v) { board.window_write(at, 4, v); }
    u32 r(u32 at) { return static_cast<u32>(board.window_read(at, 4)); }
    u32 device(u32 at) { return r(at), r(kHal2 + 0x1000); }  // with the empty address the driver reads next
    void hal2(u32 reg, u32 v) { w(kHal2 + 0x40, v & 0xFFFF), w(kHal2 + 0x50, v >> 16), w(kHal2 + 0x30, reg); }
    void ram_word(u32 at, u32 v) {
        for (u32 i = 0; i < 4; ++i) ram[at + i] = static_cast<u8>(v >> (24 - 8 * i));
    }
};

}  // namespace

TEST(ip19_audio_board_is_found) {
    SoundRig t;
    CHECK_EQ(t.board.read(0, 8) >> 8 & 0xF, 2u);  // the chip's version
    // As the kernel looks for graphics boards on the GIO bus: nobody is at 0x1F400000.
    t.board.write(0x20, 8, 0);
    t.board.read(0x8000 | (0x1F400000 >> 22 & 0xF) << 11, 4);
    CHECK_EQ(t.board.read(0x1800, 8), 0x2000u);
    t.board.write(0x70, 8, 0x2000);
    CHECK_EQ(t.board.read(0x1800, 8), 0u);
    // As the driver looks for the HPC3, and the HAL2's revision through both windows.
    t.w(SoundRig::kHpc3 + 0x30004, 0xDEADBEEF);
    CHECK_EQ(t.r(SoundRig::kHpc3 + 0x30004), 3u);
    CHECK_EQ(t.device(SoundRig::kHal2 + 0x20) & 0xFFFF, 0x4010u);
    CHECK_EQ(t.board.read(0x1800, 8), 0u);
    constexpr u32 kRevision = 0x1FBD8020;
    t.board.write(0x20, 8, kRevision >> 11 & 0x7FF);
    t.board.read(0x8000 | (kRevision >> 22 & 0xF) << 11 | (kRevision & 0x7FF), 4);
    CHECK_EQ(t.r(SoundRig::kHal2 + 0x1000) & 0xFFFF, 0x4010u);
}

// A device whose even byte is on the upper half of its bus (the digital receiver's channel) answers with its bytes exchanged.
TEST(ip19_audio_board_byte_lanes) {
    SoundRig t;
    t.w(SoundRig::kHpc3 + 0x5D000, 0);
    t.w(SoundRig::kHpc3 + 0x5D100, 0x80000);
    t.w(SoundRig::kHal2 + 0x40C, 0xAB);
    CHECK_EQ(t.device(SoundRig::kHal2 + 0x40C) & 0xFFFF, 0xAB00u);
    t.w(SoundRig::kHpc3 + 0x5D100, 0);
    CHECK_EQ(t.device(SoundRig::kHal2 + 0x40C) & 0xFFFF, 0xABu);
}

TEST(ip19_audio_board_plays) {
    SoundRig t;
    std::vector<s16> played;
    t.board.hpc3().set_audio_sink([&](const s16* s, std::size_t frames, unsigned voices, double rate) {
        CHECK_EQ(voices, 2u);
        CHECK(rate == 44100.0);
        played.insert(played.end(), s, s + frames * voices);
    });
    constexpr u32 kDesc = 0x1000, kBuf = 0x2000, kFrames = 441;  // 10 ms, a word for each voice
    for (u32 i = 0; i < 2 * kFrames; ++i) t.ram_word(kBuf + 4 * i, static_cast<u32>(static_cast<s32>(i * 30 - 9000)) << 8);
    t.ram_word(kDesc, kBuf), t.ram_word(kDesc + 4, 1u << 31 | 8 * kFrames), t.ram_word(kDesc + 8, 0);
    t.w(SoundRig::kHpc3 + 0x5C000, 0x08248844);
    t.w(SoundRig::kHal2 + 0x10, 0x18);
    t.hal2(0x2104, 1);      // generator 1: 44.1 kHz
    t.hal2(0x2108, 0);
    t.hal2(0x1404, 0x208);  // DAC: PBUS channel 0, clock 1, stereo
    t.hal2(0x9104, 0x08);
    t.w(SoundRig::kHal2 + 0x800, 0xFF);
    t.w(SoundRig::kHal2 + 0x804, 0xFF);
    t.w(SoundRig::kDma + 4, kDesc);
    t.w(SoundRig::kDma + 0x1000, 0x30);
    t.pass(0.009);
    CHECK(played.empty());
    t.pass(0.002);
    CHECK_EQ(played.size(), 2 * kFrames);
    bool same = true;
    for (u32 i = 0; i < played.size(); ++i) same &= played[i] == static_cast<s16>(i * 30 - 9000);
    CHECK(same);
}
