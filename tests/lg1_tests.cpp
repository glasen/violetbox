// SPDX-License-Identifier: GPL-2.0-or-later
// The Indigo's LG1 board, driven through its registers as IRIX does.
#include <vector>

#include "core/scheduler.h"
#include "machine/ip12/lg1.h"
#include "test.h"

using namespace vb;
using ip12::Lg1;

namespace {

constexpr u32 kGo = 0x800, kCommand = 0x00, kAux1 = 0x04, kXState = 0x08, kXStartI = 0x0C, kXStart = 0x14, kYStartI = 0x1C, kYStart = 0x24,
              kSlope = 0x30, kMove = 0x34, kColor = 0x38, kColorRed = 0x3C, kColorGreen = 0x44, kColorBlue = 0x4C, kSlopeRed = 0x50,
              kColorBack = 0x5C, kZPattern = 0x60, kLsPattern = 0x64, kLsMode = 0x68, kHostPixels = 0x70, kMask = 0x78, kSmask1X = 0x7C,
              kSmask1Y = 0x80, kXEndI = 0x84, kYEndI = 0x88, kAux2 = 0x47A8, kClock = 0x47E4, kDac = 0x47E8, kSelect = 0x47EC,
              kVc1 = 0x47F0, kToggle = 0x47F4;
constexpr u32 kFill = 0x30000329, kImage = 0x302000E1, kReadImage = 0x300000A3;

struct Board {
    Scheduler scheduler;
    u64 now = 0;
    Lg1 lg1{scheduler, 33.0e6};
    Board() {
        scheduler.set_clock([this] { return now; });
        lg1.start_picture();
    }
    void write(u32 at, u32 v) { lg1.write(Lg1::kBoard + at, 4, v); }
    u32 read(u32 at) {
        u64 v = 0;
        CHECK(lg1.read(Lg1::kBoard + at, 4, v));
        return static_cast<u32>(v);
    }
    void from(u32 x, u32 y) { write(kXStartI, x), write(kYStartI, y); }
    void to(u32 x, u32 y) { write(kXEndI, x), write(kYEndI, y); }
    void fill(u32 x0, u32 y0, u32 x1, u32 y1, u32 color) {
        write(kCommand, kFill), write(kColor, color);
        from(x0, y0), write(kXEndI, x1), write(kYEndI | kGo, y1);
    }
    // Four pixels, the first in the top byte
    u32 four(u32 x, u32 y) {
        from(x, y), write(kCommand | kGo, 0);
        write(kCommand, kReadImage);
        read(kHostPixels | kGo);
        return read(kHostPixels);
    }
    void vc1(unsigned select, unsigned address, std::vector<u8> bytes) {
        write(kSelect, 5), write(kVc1 | kGo, address >> 8);
        write(kSelect, 4), write(kVc1 | kGo, address & 0xFF);
        write(kSelect, select);
        for (u8 b : bytes) write(kVc1 | kGo, b);
    }
    void dac(unsigned select, std::vector<u8> bytes) {
        write(kSelect, select);
        for (u8 b : bytes) write(kDac | kGo, b);
    }
    std::vector<u32> picture() {
        std::vector<u32> argb;
        unsigned w = 0, h = 0;
        lg1.render(argb, w, h);
        CHECK_EQ(w, 1024u);
        CHECK_EQ(h, 768u);
        return argb;
    }
};

}  // namespace

TEST(lg1_registers_hold_their_bits_and_a_command_takes_the_next_ones) {
    Board b;
    // How software finds the board
    b.write(kXStartI, 0x12345678);
    b.write(kCommand, 0);
    CHECK_EQ(b.read(kXStart), 0u);  // not taken over yet
    b.read(kCommand | kGo);
    CHECK_EQ(b.read(kXStart), 0x033C0000u);
    CHECK_EQ(b.read(kXStartI), 0x678u);
    // A slope as the top of a float, negative and positive
    b.write(kSlope, 0x80000001);
    CHECK_EQ(b.read(kSlope), 0x1FFFFu);
    b.write(kSlopeRed, 0x80000001);
    CHECK_EQ(b.read(kSlopeRed), 0x1FFFFFu);
    b.write(kSlopeRed, 5);
    CHECK_EQ(b.read(kSlopeRed), 5u);
    // One register for fields of several others
    b.write(kCommand, 0x00000329);
    b.write(kXState, 0x23FF1234);
    b.read(kCommand | kGo);
    CHECK_EQ(b.read(kCommand), 0x30080329u);
    CHECK_EQ(b.read(kColorBack), 0x12u);
    CHECK_EQ(b.read(kColor), 0x34u);
    CHECK_EQ(b.read(kXState), 0x23FF1234u);
    // The two sets change places, and back
    b.write(kZPattern, 0x11111111), b.write(kCommand | kGo, 0);
    b.write(kZPattern, 0x22222222);
    b.write(kToggle, 0);
    CHECK_EQ(b.read(kZPattern), 0x22222222u);
    b.write(kToggle, 0);
    CHECK_EQ(b.read(kZPattern), 0x11111111u);
    // Where other boards would be, nothing and no bus error
    for (u32 board : {0x8000u, 0u - 0x10000, 0u - 0x8000}) CHECK_EQ(b.read(board + 0x14), 0u);
}

TEST(lg1_fills_within_its_masks) {
    Board b;
    b.fill(10, 20, 13, 21, 0x5A);
    CHECK_EQ(b.four(9, 20), 0x005A5A5Au);
    CHECK_EQ(b.four(11, 21), 0x5A5A5A00u);
    CHECK_EQ(b.four(10, 22), 0u);
    b.fill(13, 31, 10, 30, 0x77);  // backwards
    CHECK_EQ(b.four(10, 30), 0x77777777u);
    // A triangle's row with nothing in it ends before its start.
    b.write(kCommand, kFill | 1u << 25), b.write(kColor, 0x11), b.from(13, 33), b.write(kXEndI, 12), b.write(kYEndI | kGo, 33);
    CHECK_EQ(b.four(10, 33), 0u);
    b.write(kMask, 0x0F);
    b.fill(10, 20, 11, 20, 0xFF);
    CHECK_EQ(b.four(10, 20), 0x5F5F5A5Au);
    b.write(kMask, 0xFF);
    // Logic: exclusive or
    b.write(kCommand, 0x60000329), b.write(kColor, 0xFF), b.from(10, 20), b.write(kXEndI, 10), b.write(kYEndI | kGo, 20);
    CHECK_EQ(b.four(10, 20), 0xA05F5A5Au);
    // The first screen mask, for all clip IDs
    b.write(kSmask1X, 41u << 16 | 40), b.write(kSmask1Y, 40u << 16 | 40);
    b.write(kAux2, 0x20000F11);
    b.fill(39, 39, 44, 44, 9);
    CHECK_EQ(b.four(39, 40), 0x00090900u);
    CHECK_EQ(b.four(39, 41), 0u);
    // Only where the clip ID is 2
    b.write(kAux2, 0x60000000), b.fill(50, 50, 50, 50, 2);
    b.write(kSmask1X, 1023u << 16), b.write(kSmask1Y, 1023u << 16), b.write(kAux2, 0x20000411);
    b.fill(49, 50, 51, 50, 7);
    CHECK_EQ(b.four(49, 50), 0x00070000u);
    b.write(kAux2, 0x60000000);
    CHECK_EQ(b.four(49, 50), 0x00020000u);
}

TEST(lg1_text_and_copies) {
    Board b;
    // Lines of 9 pixels, one pattern each
    b.write(kCommand, 0x300005B9), b.write(kColor, 1);
    b.from(100, 100), b.to(108, 101);
    b.write(kCommand, 0x30000539);
    b.write(kZPattern | kGo, 0xA0800000);
    b.write(kCommand, 0x300005B9);
    b.write(kZPattern | kGo, 0xFF800000);
    CHECK_EQ(b.four(100, 100), 0x01000100u);
    CHECK_EQ(b.four(106, 100), 0x00000100u);
    CHECK_EQ(b.four(106, 101), 0x01010100u);
    // From the bottom up, in a window whose coordinates start at 2000
    b.write(0x47FC, (2048u - 2000) << 16 | (2048u - 2000)), b.from(2100, 2191), b.to(2103, 0), b.write(kCommand | kGo, 0);
    b.write(kCommand, 0x300005B9);
    b.write(kZPattern | kGo, 0x80000000), b.write(kZPattern | kGo, 0xC0000000);
    b.write(0x47FC, 0x08000800);
    CHECK_EQ(b.four(100, 191), 0x01000000u);
    CHECK_EQ(b.four(100, 190), 0x01010000u);
    // Opaque: the other pixels get the second colour
    b.write(kColorBack, 8), b.from(200, 100), b.to(203, 100), b.write(kCommand, 0x30800539);
    b.write(kZPattern | kGo, 0xA0000000);
    CHECK_EQ(b.four(200, 100), 0x01080108u);
    // A copy onto itself, one pixel to the right
    b.fill(300, 10, 300, 10, 1), b.fill(301, 10, 301, 10, 2), b.fill(302, 10, 302, 10, 3);
    b.write(kCommand, kFill | 1u << 19), b.write(kMove, 0xFFFFu << 16 & 0x07FF0000);
    b.from(303, 10), b.write(kXEndI, 301), b.write(kYEndI | kGo, 10);
    CHECK_EQ(b.four(300, 10), 0x01010203u);
}

TEST(lg1_pixels_from_and_to_the_host) {
    Board b;
    b.from(600, 5), b.to(700, 5);
    b.write(kCommand | kGo, 0);
    b.write(kCommand, kImage);
    b.write(kHostPixels | kGo, 0x01020304);
    b.write(kHostPixels | kGo, 0x05060708);
    CHECK_EQ(b.four(602, 5), 0x03040506u);
    // One at a time: in the top byte, too
    b.from(601, 5), b.write(kCommand | kGo, 3);
    CHECK_EQ(b.read(kHostPixels), 0x02000000u);
    b.from(610, 5), b.write(kCommand, 0x30200001), b.write(kHostPixels | kGo, 0x0E112233);
    CHECK_EQ(b.four(610, 5), 0x0E000000u);
    // A block of one colour
    b.from(620, 5), b.to(622, 6), b.write(kCommand, 0x30200329), b.write(kHostPixels | kGo, 0x0D000000);
    CHECK_EQ(b.four(620, 6), 0x0D0D0D00u);
    // The same with the middle two swapped
    b.from(630, 5), b.to(700, 5), b.write(kCommand | kGo, 0), b.write(kCommand, kImage), b.write(0x74 | kGo, 0x01030204);
    CHECK_EQ(b.four(630, 5), 0x01020304u);
    // Up to an end in x, four pixels repeat
    b.from(500, 5), b.to(508, 5), b.write(kCommand, 0x30200121), b.write(kHostPixels | kGo, 0x0A0B0C0D);
    CHECK_EQ(b.four(503, 5), 0x0D0A0B0Cu);
    CHECK_EQ(b.four(507, 5), 0x0D0A0000u);
    // Reading on: each access gives the last result and fetches the next
    b.from(600, 5), b.write(kCommand | kGo, 0);
    b.write(kCommand, kReadImage);
    b.read(kHostPixels | kGo);
    CHECK_EQ(b.read(kHostPixels | kGo), 0x01020304u);
    CHECK_EQ(b.read(kHostPixels | kGo), 0x05060708u);
}

TEST(lg1_lines) {
    Board b;
    b.write(kColor, 1);
    // Along x, half as steep: y changes with every other pixel
    b.write(kAux1, 2);  // starts at one half
    b.from(10, 10), b.to(14, 12), b.write(kSlope, 0x4000);
    b.write(kCommand | kGo, 0x30040141);
    CHECK_EQ(b.four(10, 10), 0x01000000u);
    CHECK_EQ(b.four(10, 11), 0x00010100u);
    CHECK_EQ(b.four(11, 12), 0x00000101u);
    // Upwards along y
    b.from(50, 50), b.to(50, 48), b.write(kSlope, 0);
    b.write(kCommand | kGo, 0x30000201);
    for (u32 y : {48u, 49u, 50u}) CHECK_EQ(b.four(50, y), 0x01000000u);
    CHECK_EQ(b.four(50, 47), 0u);
    // Stippled: every bit for two pixels, the first bit half used before
    b.write(kLsPattern, 0xAAAAAAAA), b.write(kLsMode, 0xF0102);
    b.from(60, 60), b.to(67, 60);
    b.write(kCommand | kGo, 0x30001941);
    CHECK_EQ(b.four(60, 60), 0x01000001u);
    CHECK_EQ(b.four(64, 60), 0x01000001u);
    CHECK_EQ(b.read(kLsMode), 0xF0102u);
    // Smooth, in index mode: the weight takes the place of the lower 4 bits
    b.write(kColor, 0x40), b.write(0x6C, 0xDB987642);
    b.from(80, 60), b.to(80, 60), b.write(kCommand | kGo, 0x30000144);
    b.from(81, 60), b.to(81, 60), b.write(kCommand | kGo, 0x30000145);
    b.from(82, 60), b.write(kHostPixels, 9), b.write(kCommand | kGo, 0x30000006), b.write(kColor, 1);
    CHECK_EQ(b.four(80, 60), 0x424D4900u);
    // A count of 0 is 1, too
    b.write(kLsMode, 0x70000), b.from(70, 60), b.to(73, 60), b.write(kCommand | kGo, 0x30000921);
    CHECK_EQ(b.four(70, 60), 0x01000100u);
}

TEST(lg1_colours) {
    Board b;
    // 3, 2 and 3 bits; too bright and below zero stay at the ends
    b.write(kColorRed, 0), b.write(kColorGreen, 255u << 11), b.write(kColorBlue, 0x180u << 11);
    b.from(5, 5), b.to(5, 5), b.write(kCommand | kGo, 0x30004121);
    CHECK_EQ(b.four(5, 5), 0x07000000u);
    b.write(kColorRed, 0x110u << 11), b.from(5, 5), b.write(kCommand | kGo, 0x30004121);
    CHECK_EQ(b.four(5, 5), 0xE7000000u);
    // Half way between two levels, dithering gives both equally often
    b.write(kColorRed, 48u << 11), b.write(kColorGreen, 0), b.write(kColorBlue, 0);
    b.from(0, 0), b.to(3, 3), b.write(kCommand | kGo, 0x3000C329);
    unsigned bright = 0;
    for (u32 y = 0; y < 4; ++y)
        for (u32 v = b.four(0, y); v; v <<= 8) {
            CHECK(v >> 24 == 0x20 || v >> 24 == 0x40);
            bright += v >> 24 == 0x40;
        }
    CHECK_EQ(bright, 8u);
    // A run that gets brighter
    b.write(kColor, 1), b.write(kSlopeRed, 1u << 11), b.from(20, 20), b.to(23, 20), b.write(kCommand | kGo, 0x30020121);
    CHECK_EQ(b.four(20, 20), 0x01020304u);
    // With the range bit, half the brightness is the upper of two levels for every other pixel
    b.write(kAux1, 0x200), b.write(kColorRed, 128u << 11), b.write(kColorGreen, 0), b.write(kColorBlue, 0);
    b.write(kAux1, 0x200 | 1u << 5 | 1u << 2), b.from(40, 40), b.to(43, 43), b.write(kCommand | kGo, 0x3000C329), b.write(kAux1, 0);
    bright = 0;
    for (u32 y = 40; y < 44; ++y)
        for (u32 x = 40; x < 44; ++x) bright += (b.four(x, y) >> 24 & 0xF) == 8;
    CHECK_EQ(bright, 8u);
    // Two buffers of 4 bits
    b.write(kAux1, 1u << 5 | 1u << 2), b.fill(30, 30, 30, 30, 5);
    b.write(kAux1, 1u << 5 | 1u << 3), b.fill(30, 30, 30, 30, 9);
    b.write(kAux1, 0);
    CHECK_EQ(b.four(30, 30), 0x95000000u);
}

TEST(lg1_picture) {
    Board b;
    const auto color = [&](u8 bank, u8 index, std::vector<u8> rgb) {
        b.dac(0, {0x82}), b.dac(6, {static_cast<u8>(bank << 4)});
        b.dac(0, {index}), b.dac(1, std::move(rgb));
    };
    color(0, 5, {0x10, 0x20, 0x30});
    color(1, 0x45, {1, 2, 3});
    color(3, 0x12, {4, 5, 6});
    color(3, 0x23, {7, 8, 9});
    b.fill(0, 0, 1023, 767, 5);
    CHECK_EQ(b.picture()[1024 * 767 + 1023], 0xFF102030u);
    const u64 version = b.lg1.display_version();
    b.fill(0, 0, 0, 0, 5);
    CHECK(b.lg1.display_version() != version);
    // A window from pixel 100 on, its lower 4 bits with palette 1 from 0x40 on; the overlay above all
    b.vc1(1, 2 * 3, {0, 0x45});
    b.vc1(2, 0x4800, {0, 2, 0, 0, 0x0C, 0x83});
    b.write(kAux2, 0x40000000), b.fill(200, 0, 200, 0, 2), b.write(kAux2, 0x20000000);
    auto argb = b.picture();
    CHECK_EQ(argb[99], 0xFF102030u);
    CHECK_EQ(argb[100], 0xFF010203u);
    CHECK_EQ(argb[200], 0xFF040506u);
    // The cursor, both of its planes at the left edge
    b.vc1(2, 0x3000, {0x80, 0}), b.vc1(2, 0x3080, {0x80, 0});
    b.vc1(0, 0x22, {0, 140 + 50, 0, 39 + 1});
    b.write(kSelect, 6), b.write(kVc1 | kGo, 0xFC);
    int x = 0, y = 0;
    CHECK(b.lg1.cursor_position(x, y) && x == 50 && y == 1);
    argb = b.picture();
    CHECK_EQ(argb[1024 + 50], 0xFF070809u);
    CHECK_EQ(argb[1024 + 51], 0xFF102030u);
}

TEST(lg1_interrupts_once_per_picture) {
    Board b;
    unsigned count = 0;
    b.lg1.set_irq_callback([&](unsigned, bool level) { count += level; });
    b.now = 33000000 / 60 + 1, b.scheduler.run_due(b.now);
    CHECK_EQ(count, 0u);  // switched off
    b.write(kSelect, 6), b.write(kVc1 | kGo, 0xFC);
    b.now *= 2, b.scheduler.run_due(b.now);
    CHECK_EQ(count, 1u);
    CHECK_EQ(b.lg1.frames(), 2u);
    b.write(kSelect, 4), b.read(kClock | kGo);
    CHECK_EQ(b.read(kClock) & 7, 1u);  // an LG1, not its successor
}
