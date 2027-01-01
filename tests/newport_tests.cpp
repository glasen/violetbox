// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Newport graphics tests, driven through the REX3 register window.
#include <cmath>
#include <vector>

#include "core/scheduler.h"
#include "machine/ip22/newport.h"
#include "store_port_write.h"
#include "test.h"

using namespace vb;
using namespace vb::ip22;

namespace {

constexpr u32 kGo = 0x800;
constexpr u32 kDrawMode1 = 0x000, kDrawMode0 = 0x004, kXStart = 0x100, kWrMask = 0x220, kColorI = 0x224;
constexpr u32 kHostRw0 = 0x230, kDcbMode = 0x238, kDcbData0 = 0x240, kXStartI = 0x148, kXYStartI = 0x150;
constexpr u32 kXYEndI = 0x154, kTopScan = 0x1320, kUStatus = 0x133C, kXYWin = 0x1324;

// DCBMODE fields
constexpr u32 width(u32 n) { return n & 3; }
constexpr u32 kCrsInc = 1u << 3;
constexpr u32 crs(u32 c) { return c << 4; }
constexpr u32 slave(u32 a) { return a << 7; }
constexpr u32 kSwapEndian = 1u << 28;

struct Rig {
    u64 now = 0;
    Scheduler sched;
    Newport np;
    // CLIPMODE resets with no CID codes selected: allow them all, as drivers do.
    explicit Rig(Newport::Options o = {}, bool threaded = true) : np((sched.set_clock([this] { return now; }), sched), 150.0e6, o, threaded) { w(0x1328, 0x1E00); }
    bool ports = false;  // write as translated code does
    unsigned by_port = 0;
    void w(u32 off, u32 v) { wr(off, 4, v); }
    void wr(u32 off, unsigned size, u64 v) {
        if (ports) by_port += test::port_write(np.slot_device(), 0xF0000 + off, size, v);
        else CHECK(np.write(off, size, v));
    }
    u32 r(u32 off) {
        u64 v = 0;
        CHECK(np.read(off, 4, v));
        return static_cast<u32>(v);
    }
    void vc2_reg(u32 index, u32 value) {
        w(kDcbMode, width(3) | kCrsInc | crs(0) | slave(0));
        w(kDcbData0, (index << 24) | (value << 8));
    }
    void vc2_ram(u32 addr, std::initializer_list<u16> words) {
        vc2_reg(7, addr);
        w(kDcbMode, width(2) | crs(3) | slave(0));
        for (u16 v : words) w(kDcbData0, u32{v} << 16);
    }
    void xmap_mode(u32 index, u32 mode) {
        w(kDcbMode, width(0) | crs(5) | slave(4));
        w(kDcbData0, (index << 24) | mode);
    }
    void cmap_entry(u32 index, u32 rgb) {
        w(kDcbMode, width(2) | kCrsInc | crs(0) | slave(1) | kSwapEndian);
        w(kDcbData0, index << 16);
        w(kDcbMode, width(3) | crs(2) | slave(1));
        w(kDcbData0, rgb << 8);
    }
    // 8-bit colour-index block fill of the inclusive rectangle.
    void fill(int x0, int y0, int x1, int y1, u32 ci) {
        w(kDrawMode1, (3u << 28) | (1u << 3) | 1u | 0x7000u);  // logicop SRC, 8bpp, RGB/CI planes
        w(kWrMask, 0xFF);
        w(kColorI, ci);
        w(kXYStartI, (static_cast<u32>(x0) << 16) | static_cast<u32>(y0));
        w(kXYEndI, (static_cast<u32>(x1) << 16) | static_cast<u32>(y1));
        w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9));  // DRAW BLOCK DOSETUP STOPX STOPY
    }
};

}  // namespace

TEST(newport_probe_and_status) {
    Rig t;
    t.w(kXStartI, 0x12345678);
    CHECK_EQ(t.r(kXStart), 0x02B3C000u);
    CHECK_EQ(t.r(kUStatus) & 7, 3u);
    u64 v;
    CHECK(!t.np.read(0x2000, 4, v));  // outside the register window: no response
}

TEST(newport_dcb_vc2_ram_and_cmap_revision) {
    Rig t;
    t.vc2_ram(0x100, {0x1234, 0xBEEF});
    t.vc2_reg(7, 0x100);
    t.w(kDcbMode, width(2) | crs(3) | slave(0));
    CHECK_EQ(t.r(kDcbData0) >> 16, 0x1234u);
    CHECK_EQ(t.r(kDcbData0) >> 16, 0xBEEFu);
    // CMAP1 revision carries the monitor sense in bits 7:4.
    t.w(kDcbMode, width(1) | crs(6) | slave(3));
    CHECK_EQ(t.r(kDcbData0) >> 24, 0xA2u);
    u64 b = 0;
    CHECK(t.np.read(kDcbData0 + 3, 1, b));  // byte access sees the same value
    CHECK_EQ(b, 0xA2ull);
}

TEST(newport_block_fill_and_host_read) {
    Rig t;
    t.fill(10, 20, 13, 21, 0x42);
    // Read back four 8-bit pixels of the first row (packed).
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 7) | (1u << 3) | 1u | 0x7000u);
    t.w(kXYStartI, (10u << 16) | 20u);
    t.w(kXYEndI, (13u << 16) | 20u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x42424242u);
    // The fill stops after the rectangle; the next row is still 0x42, outside is 0.
    t.w(kXYStartI, (12u << 16) | 21u);
    t.w(kXYEndI, (15u << 16) | 21u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x42420000u);
}

// The 8-bit XL says so in CMAP0's revision register, and has only the lowest
// 8 of the 24 colour planes.
TEST(newport_8_bit_board) {
    for (const bool eight_bit : {false, true}) {
        Newport::Options o;
        o.eight_bit = eight_bit;
        Rig t(o);
        t.w(kDcbMode, width(1) | crs(6) | slave(2));
        CHECK_EQ(t.r(kDcbData0) >> 31, eight_bit ? 1u : 0u);
        t.w(kDrawMode1, (3u << 28) | (1u << 15) | (3u << 3) | 1u | 0x7000u);  // RGB, 24 bits a pixel
        t.w(kWrMask, 0xFFFFFF);
        t.w(kColorI, 0x563412);
        t.w(kXYStartI, 0);
        t.w(kXYEndI, 0);
        t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9));
        t.w(kDrawMode1, (3u << 28) | (1u << 15) | (3u << 8) | (1u << 7) | (3u << 3) | 1u | 0x7000u);
        t.w(kXYStartI, 0);
        t.w(kXYEndI, 0);
        t.w(kDrawMode0 | kGo, 1u);
        CHECK_EQ(t.r(kHostRw0) & 0xFFFFFF, eight_bit ? 0x12u : 0x563412u);
    }
}

TEST(newport_scanout_through_vc2_xmap_cmap) {
    Rig t;
    // 4x2 visible screen: frame table at 0x400 -> line sequence at 0 for 2
    // lines of 6 active pixel clocks, the first two of which fill the
    // display pipeline (so the screen starts at frame buffer column 2).
    t.vc2_ram(0x000, {0x8380});        // EOL, 6 pixels visible, no second word
    t.vc2_ram(0x400, {0x000, 2, 0, 0});
    t.vc2_reg(0x1F, 1);                // release soft reset
    t.vc2_reg(0x00, 0x400);            // video entry
    t.vc2_reg(0x10, 0x0006);           // display + video timing
    t.xmap_mode(0, 0x000404);          // 8bpp CI, gamma bypass
    t.cmap_entry(0x42, 0x123456);
    t.w(kTopScan, 0x3FF);              // first displayed line is frame buffer row 0
    t.w(kXYWin, 0x10001000);
    t.fill(0, 0, 1, 1, 0x17);          // the columns hidden by the pipeline
    t.w(kXYWin, 0x10021000);           // as IRIX and the PROM set it
    t.fill(0, 0, 3, 1, 0x42);
    std::vector<u32> px;
    unsigned w = 0, h = 0;
    CHECK(t.np.render(px, w, h));
    CHECK_EQ(w, 4u);
    CHECK_EQ(h, 2u);
    if (px.size() == 8) {
        CHECK_EQ(px[0], 0xFF123456u);
        CHECK_EQ(px[7], 0xFF123456u);
    }
}

TEST(newport_host_pixels_advance_per_go) {
    Rig t;
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 3) | 1u | 0x7000u);  // 8bpp host and draw depth
    t.w(kWrMask, 0xFF);
    t.w(kXYStartI, (100u << 16) | 50u);
    t.w(kXYEndI, (103u << 16) | 50u);
    t.w(kDrawMode0, 2u | (1u << 6));  // DRAW SPAN, COLORHOST, one pixel per GO
    for (u32 c : {0x11u, 0x22u, 0x33u}) t.w(kHostRw0 | kGo, c << 24);
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 7) | (1u << 3) | 1u | 0x7000u);
    t.w(kXYStartI, (100u << 16) | 50u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x11223300u);
}

// IRIX probes for an Indy Presenter adapter on DCB slave 12: with nothing
// there, an acknowledged access leaves the bus busy until it is reset or
// times out.
TEST(newport_dcb_access_to_an_absent_slave_stays_busy_until_reset_or_timeout) {
    Rig t;
    constexpr u32 kBackBusy = 1u << 4, kSyncAck = 1u << 11, kDcbReset = 0x1340;
    t.w(kDcbMode, width(1) | slave(0) | kSyncAck);
    t.w(kDcbData0, 0);  // VC2 answers
    CHECK(!(t.r(kUStatus) & kBackBusy));
    t.w(kDcbMode, 0x0099b601);  // the probe's mode: slave 12, acknowledge awaited
    t.w(kDcbData0, 0);
    CHECK(t.r(kUStatus) & kBackBusy);
    CHECK(t.r(kUStatus) & kBackBusy);
    t.w(kDcbReset, 0);  // also returns DCBMODE to its reset value
    CHECK(!(t.r(kUStatus) & kBackBusy));
    CHECK_EQ(t.r(kDcbMode), 0x780u);
    t.w(kDcbMode, 0x0099b601);
    t.w(kDcbData0, 0);
    CHECK(t.r(kUStatus) & kBackBusy);
    t.now += 150 * 20;  // 20 us at 150 MHz
    CHECK(!(t.r(kUStatus) & kBackBusy));
}

// A text glyph as NetBSD draws it: one block-mode row per ZPATTERN write
// with GO, opaque, so clear bits take the background colour.
TEST(newport_zpattern_rows_draw_opaque_glyph) {
    Rig t;
    constexpr u32 kZPattern = 0x014, kColorBack = 0x018;
    t.w(kDrawMode0, 2u | (1u << 2) | (1u << 8) | (1u << 12) | (1u << 16));  // DRAW BLOCK STOPX ZPATTERN OPAQUE
    t.w(kDrawMode1, 0x30000000u | 0x7000u | 0x100u | 0x80u | 0x8u | 1u);
    t.w(kXYStartI, (8u << 16) | 16u);
    t.w(kXYEndI, 11u << 16);
    t.w(kColorI, 0xFF);
    t.w(kColorBack, 0x11);
    t.w(kWrMask, 0xFF);
    t.w(kZPattern | kGo, 0xA0000000u);
    t.w(kZPattern | kGo, 0x50000000u);
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 7) | (1u << 3) | 1u | 0x7000u);
    t.w(kXYStartI, (8u << 16) | 16u);
    t.w(kXYEndI, (11u << 16) | 16u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0xFF11FF11u);
    t.w(kXYStartI, (8u << 16) | 17u);
    t.w(kXYEndI, (11u << 16) | 17u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x11FF11FFu);
}

// Host pixels in block mode: each GO draws one data word's pixels, and the
// word that ends a row moves on to the next row without drawing it.
TEST(newport_host_pixels_fill_a_block_row_by_row) {
    Rig t;
    t.w(kDrawMode1, 0x30000000u | 0x400u | 0x100u | 0x80u | 0x8u | 1u | 0x7000u);
    t.w(kWrMask, 0xFF);
    t.w(kXYStartI, 0);
    t.w(kXYEndI, (7u << 16) | 1u);
    t.w(kDrawMode0, 2u | (1u << 2) | (1u << 6) | (1u << 8) | (1u << 9));
    CHECK(t.np.write(kHostRw0 | kGo, 8, 0x1011121314151617ull));
    CHECK(t.np.write(kHostRw0 | kGo, 8, 0x18191a1b1c1d1e1full));
    t.w(kDrawMode1, 0x30000000u | 0x100u | 0x80u | 0x8u | 1u | 0x7000u);
    t.w(kXYStartI, (0u << 16) | 1u);
    t.w(kXYEndI, (3u << 16) | 1u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x18191a1bu);
}

// The display version moves when the picture can change, and not when a
// drawing operation leaves the frame buffer as it was.
TEST(newport_display_version_tracks_visible_changes) {
    Rig t;
    const u64 v0 = t.np.display_version();
    t.fill(0, 0, 3, 3, 0x42);
    const u64 v1 = t.np.display_version();
    CHECK(v1 != v0);
    t.fill(0, 0, 3, 3, 0x42);  // the same pixels again
    CHECK_EQ(t.np.display_version(), v1);
    t.w(kTopScan, 0x3FF);
    const u64 v2 = t.np.display_version();
    CHECK(v2 != v1);
    t.cmap_entry(0x42, 0x123456);
    CHECK(t.np.display_version() != v2);
}

// The incremental, table-driven render() gives exactly what the plain
// conversion (render_full()) gives: random display modes per DID, random
// DID layouts, maps and gamma, drawing in every plane, a moving cursor, and
// changes between pictures.
TEST(newport_render_matches_the_reference_conversion) {
    u32 seed = 12345;
    auto rnd = [&](u32 n) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % n;
    };
    for (int round = 0; round < 60; ++round) {
        Rig t;
        constexpr unsigned kW = 60, kH = 40;  // visible size (the pipeline adds 2 clocks)
        t.vc2_ram(0x000, {static_cast<u16>(0x8080 | ((kW + 2) << 7))});
        t.vc2_ram(0x400, {0x000, kH, 0, 0});
        // DID table: a pointer per line, then 0-3 runs per line
        std::vector<u16> ptrs;
        for (unsigned y = 0; y < kH; ++y) {
            const u16 at = static_cast<u16>(0x800 + y * 8);
            ptrs.push_back(at);
            std::vector<u16> recs;
            unsigned x = 0;
            for (unsigned n = rnd(4); n > 0; --n) {
                x += rnd(30);
                recs.push_back(static_cast<u16>((x << 5) | rnd(32)));
            }
            recs.push_back(0xFFE0);
            for (std::size_t k = 0; k < recs.size(); ++k) t.vc2_ram(static_cast<u16>(at + k), {recs[k]});
        }
        for (unsigned y = 0; y < kH; ++y) t.vc2_ram(0x600 + y, {ptrs[y]});
        for (u32 d = 0; d < 32; ++d) t.xmap_mode(d, rnd(0x1000000) & 0x07FFFF);
        for (int i = 0; i < 300; ++i) t.cmap_entry(rnd(0x2000), rnd(0x1000000));
        auto gamma = [&] {
            for (int i = 0; i < 20; ++i) {
                t.w(kDcbMode, width(1) | crs(0) | slave(7));
                t.w(kDcbData0, rnd(256) << 24);
                t.w(kDcbMode, width(3) | crs(1) | slave(7));
                t.w(kDcbData0, rnd(0x1000000) << 8);
            }
        };
        gamma();
        // cursor glyph and position
        for (u16 a = 0; a < 256; ++a) t.vc2_ram(static_cast<u16>(0x3000 + a), {static_cast<u16>(rnd(0x10000))});
        t.vc2_reg(0x01, 0x3000);
        auto move_cursor = [&] {
            t.vc2_reg(0x02, rnd(kW + 40));
            t.vc2_reg(0x03, rnd(kH + 40));
        };
        move_cursor();
        t.vc2_reg(0x05, 0x600);  // DID entry
        t.vc2_reg(0x1F, 1);
        t.vc2_reg(0x00, 0x400);
        // display, timing, DID, cursor; large or crosshair in some rounds
        t.vc2_reg(0x10, 0x0006 | 0x0008 | 0x0010 | 0x0080 | (round % 2 ? 0x0200 : 0) | (round % 3 == 2 ? 0x0100 : 0));
        t.w(kTopScan, 0x3FF);
        t.w(kXYWin, 0x10001000);
        auto retrace = [&] {  // the VC2 takes cursor and DID pointers then
            t.now += 150000000 / 60 + 1;
            t.sched.run_due(t.now);
        };
        retrace();
        auto draw = [&](int n) {
            for (int i = 0; i < n; ++i) {
                static constexpr u32 kPlanes[] = {1, 1, 1, 4, 5, 6};
                const u32 planes = kPlanes[rnd(6)], depth = rnd(4);
                t.w(kDrawMode1, (3u << 28) | (depth << 3) | planes | 0x7000u);
                t.w(kWrMask, 0xFFFFFF);
                t.w(kColorI, rnd(0x1000000));
                const u32 x0 = rnd(kW + 4), y0 = rnd(kH), x1 = x0 + rnd(20), y1 = y0 + rnd(10);
                t.w(kXYStartI, (x0 << 16) | y0);
                t.w(kXYEndI, (x1 << 16) | y1);
                t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9));
            }
        };
        draw(40);
        std::vector<u32> fast, ref;
        unsigned fw = 0, fh = 0, rw = 0, rh = 0;
        auto compare = [&] {
            CHECK(t.np.render(fast, fw, fh));
            CHECK(t.np.render_full(ref, rw, rh));
            CHECK_EQ(fw, rw);
            CHECK_EQ(fh, rh);
            CHECK(fast == ref);
        };
        compare();
        for (int step = 0; step < 12; ++step) {
            switch (rnd(7)) {
                case 0: draw(1 + static_cast<int>(rnd(5))); break;
                case 1:
                    move_cursor();
                    retrace();
                    break;
                case 2: t.cmap_entry(rnd(0x2000), rnd(0x1000000)); break;
                case 3: gamma(); break;
                case 4:  // a buffer swap
                    for (u32 n = 1 + rnd(3); n > 0; --n) t.xmap_mode(rnd(32), rnd(0x1000000) & 0x07FFFF);
                    break;
                case 5: t.xmap_mode(rnd(32), rnd(2) | 0x000500); break;
                default: t.w(kTopScan, (0x3FF + rnd(8)) & 0x3FF); break;
            }
            compare();
        }
    }
}

namespace {

// 24-bit RGB pixels on an XL24: one point per GO, and reading one back.
constexpr u32 kRgb24 = (3u << 28) | 0x7000u | (1u << 15) | (3u << 3) | 1u;  // logicop SRC, compare always, RGBMODE, 24bpp, RGB planes
void point24(Rig& t, int x, int y, u32 bgr, u32 dm1 = kRgb24, u32 dm0_extra = 0) {
    t.w(kDrawMode1, dm1);
    t.w(kWrMask, 0xFFFFFF);
    t.w(kColorI, bgr);
    t.w(kXYStartI, (static_cast<u32>(x) << 16) | static_cast<u32>(y));
    t.w(kXYEndI, (static_cast<u32>(x) << 16) | static_cast<u32>(y));
    t.w(kDrawMode0 | kGo, 2u | (1u << 5) | dm0_extra);  // DRAW SPAN DOSETUP: one pixel
}
u32 read24(Rig& t, int x, int y) {
    t.w(kDrawMode1, kRgb24 | (3u << 8));  // 32-bit host pixels
    t.w(kXYStartI, (static_cast<u32>(x) << 16) | static_cast<u32>(y));
    t.w(kXYEndI, (static_cast<u32>(x) << 16) | static_cast<u32>(y));
    t.w(kDrawMode0 | kGo, 1u);
    return t.r(kHostRw0) & 0xFFFFFF;
}
constexpr u32 kBlend = 1u << 18, kBackBlend = 1u << 25;
constexpr u32 factors(u32 s, u32 d) { return (s << 19) | (d << 22); }
constexpr u32 kSa = 4, kMsa = 5;

}  // namespace

// Cb = Cs*Fs + Cd*Fd, factors normalised as (v + msb)/256.
// A 24-bit RGB fast clear fills with COLORVRAM as an 8-8-8 colour, as IRIX
// writes it.
TEST(newport_rgb24_fast_clear_takes_an_rgb_colour) {
    Rig t;
    t.w(kDrawMode1, kRgb24 | (1u << 17));  // FASTCLEAR
    t.w(kWrMask, 0xFFFFFF);
    t.w(0x01C, 0xC06030);  // COLORVRAM
    t.w(kXYStartI, (20u << 16) | 20u);
    t.w(kXYEndI, (23u << 16) | 21u);
    t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9));  // DRAW BLOCK
    CHECK_EQ(read24(t, 20, 20), 0xC06030u);
    CHECK_EQ(read24(t, 23, 21), 0xC06030u);
    // At the smaller depths the upper bits of each colour are what is stored
    // (glClear without dithering on the 8-bit board: 4 bits a pixel).
    const u32 want[3] = {0xA, 0xD9, 0xC63};  // 1-2-1, 2-3-3 and 4-4-4 bits of B-G-R
    for (u32 depth = 0; depth < 3; ++depth) {
        t.w(kDrawMode1, (kRgb24 & ~(3u << 3)) | (depth << 3) | (1u << 17));
        t.w(0x01C, 0xC06030);
        t.w(kXYStartI, (20u << 16) | 20u);
        t.w(kXYEndI, (23u << 16) | 21u);
        t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9));
        const u32 mask = depth == 0 ? 0xF : depth == 1 ? 0xFF : 0xFFF;
        CHECK_EQ(read24(t, 20, 20) & mask, want[depth]);
    }
}

TEST(newport_blend_source_alpha_over_frame_buffer_and_colorback) {
    Rig t;
    point24(t, 10, 10, 0x0000FF);  // red
    t.w(0x204, 0x80u << 11);       // COLORALPHA 128
    point24(t, 10, 10, 0xFF0000, kRgb24 | kBlend | factors(kSa, kMsa));  // blue at alpha 128
    CHECK_EQ(read24(t, 10, 10), (128u << 16) | 126u);
    // BACKBLEND: the destination is COLORBACK (green) whatever is stored.
    t.w(0x018, 0x00FF00);
    point24(t, 11, 10, 0xFF0000, kRgb24 | kBlend | kBackBlend | factors(kSa, kMsa));
    CHECK_EQ(read24(t, 11, 10), (128u << 16) | (126u << 8));
    // ONE, ONE adds and clamps.
    point24(t, 12, 10, 0x8080FF);
    point24(t, 12, 10, 0x80C001, kRgb24 | kBlend | factors(1, 1));
    CHECK_EQ(read24(t, 12, 10), 0xFFFFFFu);
}

// Below 24 bits an RGB colour is rounded to the nearest stored value, after
// blending on 8-bit channels; COLORBACK is 8-8-8 in RGB mode.
TEST(newport_rgb_rounding_blend_and_colorback) {
    Rig t;
    constexpr u32 kRgb12 = (kRgb24 & ~(3u << 3)) | (2u << 3);
    point24(t, 10, 10, 0x080808, kRgb12);  // half a step rounds up
    CHECK_EQ(read24(t, 10, 10), 0x111111u);
    point24(t, 11, 10, 0x070707, kRgb12);  // less rounds down
    CHECK_EQ(read24(t, 11, 10), 0u);
    t.w(0x204, 0xFFu << 11);  // COLORALPHA 1.0
    point24(t, 12, 10, 0x7F7F7F, kRgb12 | kBlend | factors(kSa, kMsa));  // 0x7F blended, then rounded
    CHECK_EQ(read24(t, 12, 10), 0x888888u);
    t.w(0x018, 0x0000FF);  // COLORBACK red
    t.w(0x014, 0);         // ZPATTERN: background everywhere
    point24(t, 13, 10, 0xFFFFFF, kRgb12, (1u << 12) | (1u << 16));  // ENZPATTERN ZPOPAQUE
    CHECK_EQ(read24(t, 13, 10), 0x00F00Fu);
}

// A slope written as minus zero leaves the iterator where it is.
TEST(newport_minus_zero_slope_keeps_alpha) {
    Rig t;
    for (int x = 20; x < 24; ++x) point24(t, x, 5, 0x0000FF);
    t.w(0x204, 0x80u << 11);  // COLORALPHA 128
    t.w(0x214, 0x80000000u);  // SLOPEALPHA -0
    t.w(kDrawMode1, kRgb24 | kBlend | factors(kSa, kMsa));
    t.w(kColorI, 0xFF0000);
    t.w(kXYStartI, (20u << 16) | 5u);
    t.w(kXYEndI, (23u << 16) | 5u);
    t.w(kDrawMode0 | kGo, 2u | (1u << 5) | (1u << 8) | (1u << 18));  // DRAW SPAN DOSETUP STOPX SHADE
    for (int x = 20; x < 24; ++x) CHECK_EQ(read24(t, x, 5), (128u << 16) | 126u);
}

// IRIX's GL writes colours as floats of 4096 + 512 + the value: the colour is
// in the low 20 bits, for red as for the others (red's register has 24, for
// colour indices), and shading that clamps must not see the rest.
TEST(newport_shades_colours_written_as_floats) {
    for (const u32 clamp : {0u, 1u << 21}) {
        Rig t;
        t.w(kDrawMode1, kRgb24);
        t.w(kWrMask, 0xFFFFFF);
        t.w(0x210, 0xC5800000u);  // slopes: -0
        t.w(0x218, 0xC5800000u);
        t.w(0x21C, 0xC5800000u);
        t.w(0x200, 0x45943D40u);
        t.w(0x208, 0x45943D40u);
        t.w(0x20C, 0x4595D04Au);
        t.w(kXYStartI, (20u << 16) | 5u);
        t.w(kXYEndI, (23u << 16) | 5u);
        t.w(kDrawMode0 | kGo, 2u | (1u << 5) | (1u << 8) | (1u << 18) | clamp);  // DRAW SPAN DOSETUP STOPX SHADE
        for (int x = 20; x < 24; ++x) CHECK_EQ(read24(t, x, 5), 0xBA8787u);
    }
}

// A_LINE: the two pixels across the exact line, weighted from AWEIGHT and
// blended by coverage.
TEST(newport_antialiased_line_coverage) {
    Rig t;
    auto line = [&](double x1, double y1, double x2, double y2) {
        auto fixed = [](double v) { return static_cast<u32>(static_cast<s32>(v * 16)) << 7; };
        t.w(kDrawMode1, kRgb24 | kBlend | factors(kSa, kMsa));
        t.w(kWrMask, 0xFFFFFF);
        t.w(kColorI, 0xFFFFFF);
        t.w(0x130, 0xFEDCBA98);  // AWEIGHT: entry i = i
        t.w(0x134, 0x76543210);
        t.w(0x100, fixed(x1));
        t.w(0x104, fixed(y1));
        t.w(0x108, fixed(x2));
        t.w(0x10C, fixed(y2));
        t.w(kDrawMode0 | kGo, 2u | (4u << 2) | (1u << 5) | (1u << 8));  // DRAW A_LINE DOSETUP STOPX
    };
    line(10, 20.5, 20, 20.5);  // through the row's centres: all there, none above
    CHECK_EQ(read24(t, 15, 20), 0xFFFFFFu);
    CHECK_EQ(read24(t, 15, 21), 0u);
    line(10, 41, 20, 41);  // between two rows: S takes entry 7 (0x77 blends to 0x76), T entry 8
    CHECK_EQ(t.r(0x100) >> 11, 20u);  // XSTART rests at the end point
    CHECK_EQ(read24(t, 15, 40), 0x767676u);
    CHECK_EQ(read24(t, 15, 41), 0x888888u);
    line(30, 61, 30, 51);  // y major, falling: the same pair across the columns
    CHECK_EQ(read24(t, 29, 55), 0x767676u);
    CHECK_EQ(read24(t, 30, 55), 0x888888u);
    line(40.5, 71, 40.5, 61);
    CHECK_EQ(read24(t, 40, 65), 0xFFFFFFu);
    CHECK_EQ(read24(t, 39, 65), 0u);
    CHECK_EQ(read24(t, 41, 65), 0u);
}

// LENGTH32 lines draw 32 pixels a GO, each GO carrying on from the next
// pixel: with XOR every pixel of the line ends up drawn exactly once.
TEST(newport_length32_line_draws_each_pixel_once) {
    Rig t;
    t.w(kDrawMode1, (6u << 28) | (1u << 3) | 1u | 0x7000u);  // logicop XOR, 8bpp, RGB/CI planes
    t.w(kWrMask, 0xFF);
    t.w(kColorI, 1);
    t.w(kXYStartI, (0u << 16) | 5u);
    t.w(kXYEndI, (99u << 16) | 5u);
    const u32 line = 2u | (2u << 2) | (1u << 8) | (1u << 15);  // DRAW I_LINE STOPX LENGTH32
    t.w(kDrawMode0 | kGo, line | (1u << 5));                  // DOSETUP on the first GO
    for (int go = 1; go < 4; ++go) t.w(kDrawMode0 | kGo, line);
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 7) | (1u << 3) | 1u | 0x7000u);  // read back
    for (u32 x = 0; x < 104; x += 4) {
        t.w(kXYStartI, (x << 16) | 5u);
        t.w(kXYEndI, ((x + 3) << 16) | 5u);
        t.w(kDrawMode0 | kGo, 1u);
        CHECK_EQ(t.r(kHostRw0), x < 100 ? 0x01010101u : 0u);
    }
}

// The register select stepped by ENCRSINC carries on into the next access
// until DCBMODE is written; the VC2 decodes CRS bits 1:0, and CRS 2 reads the
// low byte a CRS 1 read fetched.
TEST(newport_dcb_crs_increment_persists) {
    Rig t;
    t.vc2_reg(0x05, 0x1234);  // DID entry
    t.w(kDcbMode, width(1) | kCrsInc | crs(0) | slave(0));
    t.w(kDcbData0, 0x05u << 24);  // index 5; CRS now 1
    CHECK_EQ((t.r(kDcbMode) >> 4) & 7, 1u);
    CHECK_EQ(t.r(kDcbData0) >> 24, 0x12u);  // CRS 1: high byte (and the low one latched)
    CHECK_EQ(t.r(kDcbData0) >> 24, 0x34u);  // CRS 2: the latched low byte
    t.w(kDcbMode, width(1) | crs(5) | slave(0));  // CRS 5 = CRS 1 on the VC2
    CHECK_EQ(t.r(kDcbData0) >> 24, 0x12u);
}

// The XMAP9 picks among the layers: a non-zero overlay over the pixel, the
// pixel over the underlay, the underlay behind zero pixels.
TEST(newport_overlay_and_underlay_layers) {
    Rig t;  // the XL24: 8 overlay bits per buffer
    t.vc2_ram(0x000, {0x8380});
    t.vc2_ram(0x400, {0x000, 1, 0, 0});
    t.vc2_reg(0x1F, 1);
    t.vc2_reg(0x00, 0x400);
    t.vc2_reg(0x10, 0x0006);
    t.w(kDcbMode, width(1) | crs(0) | slave(4));
    t.w(kDcbData0, 0x00);  // XMAP config: 24-bit system, pop-ups off
    // Mode 0: 8bpp CI over an 8-bit underlay with AUX_MSB_CMAP 1 (0x100 up).
    t.xmap_mode(0, (1u << 19) | (1u << 16) | 0x000404);
    t.cmap_entry(0x42, 0x123456);   // the pixel
    t.cmap_entry(0x105, 0x00FF00);  // underlay value 5
    t.cmap_entry(0x0, 0x000000);
    t.w(kTopScan, 0x3FF);
    t.w(kXYWin, 0x10021000);
    t.fill(0, 0, 0, 0, 0x42);       // screen column 0: a pixel; 1-3 stay 0
    // Underlay value 5 in every column (overlay planes, 8 bits).
    t.w(kDrawMode1, (3u << 28) | (1u << 3) | 4u | 0x7000u);  // SRC, 8bpp, overlay planes
    t.w(kWrMask, 0xFFFFFF);
    t.w(kColorI, 5);
    t.w(kXYStartI, 0);
    t.w(kXYEndI, 3u << 16);
    t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9));
    std::vector<u32> px;
    unsigned w = 0, h = 0;
    CHECK(t.np.render(px, w, h));
    if (px.size() == 4) {
        CHECK_EQ(px[0], 0xFF123456u);  // the pixel is non-zero: it shows
        CHECK_EQ(px[1], 0xFF00FF00u);  // zero pixel: the underlay
    }
    // As an overlay instead (mode 2), the non-zero overlay covers the pixel.
    t.xmap_mode(0, (1u << 19) | (2u << 16) | 0x000404);
    CHECK(t.np.render(px, w, h));
    if (px.size() == 4) CHECK_EQ(px[0], 0xFF00FF00u);
}

// Without RWPACKED a read returns one pixel, in the leftmost 8-bit field;
// 4-bit pixels use 8-bit fields too.
TEST(newport_host_read_fields) {
    Rig t;
    t.fill(10, 20, 13, 20, 0x42);
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 3) | 1u | 0x7000u);  // 8-bit host, not packed
    t.w(kXYStartI, (10u << 16) | 20u);
    t.w(kXYEndI, (13u << 16) | 20u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x42000000u);
    t.w(kDrawMode1, (3u << 28) | (0u << 8) | (1u << 7) | (1u << 3) | 1u | 0x7000u);  // 4-bit host, packed
    t.w(kXYStartI, (10u << 16) | 20u);
    t.w(kDrawMode0 | kGo, 1u);
    CHECK_EQ(t.r(kHostRw0), 0x02020202u);  // the low 4 bits of each pixel, a byte each
}

namespace {
u32 pixel8(Rig& t, int x, int y) {
    t.w(kDrawMode1, (3u << 28) | (1u << 8) | (1u << 3) | 1u | 0x7000u);  // 8-bit host, one pixel
    t.w(kXYStartI, (static_cast<u32>(x) << 16) | static_cast<u32>(y));
    t.w(kXYEndI, (static_cast<u32>(x) << 16) | static_cast<u32>(y));
    t.w(kDrawMode0 | kGo, 1u);
    return t.r(kHostRw0) >> 24;
}
void line_mode(Rig& t, u32 ci) {
    t.w(kDrawMode1, (3u << 28) | (1u << 3) | 1u | 0x7000u);
    t.w(kWrMask, 0xFF);
    t.w(kColorI, ci);
}
}  // namespace

// A line drawn a point per GO (after one SETUP) follows the same pixels as
// the line drawn whole: the Bresenham error term carries from GO to GO.
TEST(newport_line_points_follow_the_whole_line) {
    Rig a, b;
    for (Rig* t : {&a, &b}) {
        line_mode(*t, 7);
        t->w(kXYStartI, (3u << 16) | 2u);
        t->w(kXYEndI, (40u << 16) | 13u);
    }
    a.w(kDrawMode0 | kGo, 2u | (2u << 2) | (1u << 5) | (1u << 8) | (1u << 9));  // I_LINE, DOSETUP, whole
    b.w(kDrawMode0 | 0, 2u | (2u << 2));
    b.w(0x030, 0);                                                           // SETUP
    for (int i = 0; i < 38; ++i) b.w(kDrawMode0 | kGo, 2u | (2u << 2));     // a point per GO
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 44; ++x) CHECK_EQ(pixel8(a, x, y), pixel8(b, x, y));
    CHECK_EQ(pixel8(a, 40, 13), 7u);
    CHECK_EQ(pixel8(a, 3, 2), 7u);
}

// A line with fractional end points has its last pixel too, unless SKIPLAST
// is set: IRIS GL's lines, always from left to right, meet at their ends.
TEST(newport_fractional_line_ends) {
    for (const u32 skip_last : {0u, 1u << 11}) {
        Rig t;
        line_mode(t, 9);
        t.w(0x100, 164u << 7);  // from 10.25, 20.5 (sixteenths)
        t.w(0x104, 328u << 7);
        t.w(0x108, 220u << 7);  // to 13.75, 20.5
        t.w(0x10C, 328u << 7);
        t.w(kDrawMode0 | kGo, 2u | (3u << 2) | (1u << 5) | (1u << 8) | (1u << 9) | skip_last);  // F_LINE, DOSETUP, whole
        for (int x = 9; x < 16; ++x) CHECK_EQ(pixel8(t, x, 20), x >= 10 && x < (skip_last ? 13 : 14) ? 9u : 0u);
    }
}

// The line stipple shows each bit LSREPEAT + 1 times (SGI's OpenGL writes a
// factor less one) and wraps after LSLENGTH bits (17 here), most significant first.
TEST(newport_line_stipple_repeat_and_length) {
    Rig t;
    line_mode(t, 9);
    t.w(0x008, (0u << 24) | (1u << 8) | 1u);  // LSMODE: length 17, each bit twice
    t.w(0x00C, 0xA0000000u);                  // LSPATTERN: 1 0 1 0 0 ...
    t.w(kXYStartI, (0u << 16) | 4u);
    t.w(kXYEndI, (39u << 16) | 4u);
    t.w(kDrawMode0 | kGo, 2u | (2u << 2) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 13));  // ENLSPATTERN
    const char* expect = "1100110000000000000000000000000000110011";  // 2 x 17 = 34 pixels per cycle
    for (int x = 0; x < 40; ++x) CHECK_EQ(pixel8(t, x, 4), expect[x] == '1' ? 9u : 0u);
}

// XYOFFSET adds XYMOVE to drawn coordinates; YSTRIDE steps block rows by 2.
TEST(newport_xyoffset_and_ystride) {
    Rig t;
    t.w(0x114, (5u << 16) | 3u);  // XYMOVE
    t.w(kDrawMode1, (3u << 28) | 0x7000u | (1u << 3) | 1u);
    t.w(kWrMask, 0xFF);
    t.w(kColorI, 0x33);
    t.w(kXYStartI, (1u << 16) | 1u);
    t.w(kXYEndI, (1u << 16) | 1u);
    t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 20));  // block, XYOFFSET
    CHECK_EQ(pixel8(t, 6, 4), 0x33u);
    CHECK_EQ(pixel8(t, 1, 1), 0u);
    t.w(kXYStartI, (20u << 16) | 10u);
    t.w(kXYEndI, (20u << 16) | 15u);
    t.w(kDrawMode0 | kGo, 2u | (1u << 2) | (1u << 5) | (1u << 8) | (1u << 9) | (1u << 23));  // block, YSTRIDE
    for (int y = 10; y <= 16; ++y) CHECK_EQ(pixel8(t, 20, y), (y % 2 == 0 && y <= 15) ? 0x33u : 0u);
}

// A colour index with a fraction of a half or more rounds up.
TEST(newport_ci_rounding) {
    Rig t;
    t.w(kDrawMode1, (3u << 28) | (1u << 3) | 1u | 0x7000u);
    t.w(kWrMask, 0xFF);
    t.w(0x200, (5u << 11) | (8u << 7));  // COLORRED index 5.5
    t.w(kXYStartI, (3u << 16) | 3u);
    t.w(kXYEndI, (3u << 16) | 3u);
    t.w(kDrawMode0 | kGo, 2u | (1u << 5));
    CHECK_EQ(pixel8(t, 3, 3), 6u);
}

// A double-buffered logic op takes its destination from the DBLSRC buffer.
TEST(newport_logic_op_destination_from_dblsrc) {
    Rig t;
    auto point = [&](u32 dm1, u32 mask, u32 ci) {
        t.w(kDrawMode1, dm1);
        t.w(kWrMask, mask);
        t.w(kColorI, ci);
        t.w(kXYStartI, (4u << 16) | 4u);
        t.w(kXYEndI, (4u << 16) | 4u);
        t.w(kDrawMode0 | kGo, 2u | (1u << 5));
    };
    constexpr u32 k8 = (1u << 3) | 1u | 0x7000u;  // 8bpp, RGB/CI planes, compare always
    point((3u << 28) | k8, 0xFFFF, 0x00);        // both buffers 0
    point((3u << 28) | k8, 0xFF00, 0x0F);        // buffer 1 0x0F
    point((6u << 28) | k8 | (1u << 5), 0xFF, 0xF0);  // XOR into buffer 0 against buffer 1
    CHECK_EQ(pixel8(t, 4, 4), 0xFFu);
}

// CMAP0 reports the board revision in bits 6:4, with the 8-bit flag clear.
TEST(newport_board_revision) {
    auto revision = [](Newport::Options o) {
        Rig t(o);
        t.w(kDcbMode, width(0) | crs(6) | slave(1));
        return t.r(kDcbData0) >> 24;
    };
    CHECK_EQ(revision({}), 0x02u);
    CHECK_EQ(revision({0xA, 4}), 0x42u);
}

// The cursor's origin and the first column scanned out follow the timing
// table: HPOS ahead of the visible part (36 pixels in SGI's tables, the
// glyph then at CURX - 29), the display enable against it, and the lines
// from VPOS to the first visible one (32: CURY - 31).
TEST(newport_cursor_origin_and_scan_column_follow_the_timing_table) {
    // A state: duration in pixel clock pairs, channels as active-low bits
    // (SA: VT<20:14>; VIS 14, HPOS 15, DISPLAY ENABLE 16; SB holds VPOS, 13).
    auto table = [](Rig& t, unsigned hpos_ahead, unsigned enable_ahead, unsigned vpos_lines) {
        constexpr u16 kAllOff = 0x7F, kVis = 1u << 0, kHpos = 1u << 1, kEnable = 1u << 2;
        auto state = [](unsigned cycles, u16 sa, bool eol) {
            return static_cast<u16>((eol ? 0x8000 : 0) | (cycles << 8) | 0x80 | sa);  // SB/SC unchanged
        };
        // Line 0 (VPOS): two words, the second setting SB with VPOS active.
        t.vc2_ram(0x000, {static_cast<u16>(0x8000 | (10u << 8) | kAllOff), static_cast<u16>(0x8000 | ((0x7Fu & ~0x40u) << 8) | 0x80 | 0x7F), 0x000});
        // Blank line, VPOS off again.
        t.vc2_ram(0x010, {static_cast<u16>(0x8000 | (10u << 8) | kAllOff), static_cast<u16>(0x8000 | (0x7Fu << 8) | 0x80 | 0x7F), 0x010});
        // Visible line: blank, HPOS (and the enable) ahead, then 62 visible pixels.
        const unsigned lead = 20;
        const u16 vis = static_cast<u16>(kAllOff & ~(kVis | kHpos | kEnable));
        const u16 ahead_both = static_cast<u16>(kAllOff & ~(kHpos | kEnable)), ahead_hpos = static_cast<u16>(kAllOff & ~kHpos);
        std::vector<u16> line = {state(lead, kAllOff, false)};
        const unsigned h = hpos_ahead / 2, e = enable_ahead / 2;
        if (h > e) line.push_back(state(h - e, ahead_hpos, false));
        if (e) line.push_back(state(e, ahead_both, false));
        line.push_back(state(31, vis, true));
        line.push_back(0x020);
        for (std::size_t i = 0; i < line.size(); ++i) t.vc2_ram(static_cast<u16>(0x020 + i), {line[i]});
        t.vc2_ram(0x400, {0x000, 1, 0x010, static_cast<u16>(vpos_lines - 1), 0x020, 40, 0, 0});
    };
    auto origin = [&](unsigned hpos_ahead, unsigned enable_ahead, unsigned vpos_lines, int& x, int& y) {
        Rig t;
        table(t, hpos_ahead, enable_ahead, vpos_lines);
        t.vc2_reg(0x1F, 1);
        t.vc2_reg(0x00, 0x400);
        t.vc2_reg(0x10, 0x0006 | 0x0008 | 0x0010 | 0x0080);
        t.vc2_reg(0x02, 100);
        t.vc2_reg(0x03, 100);
        CHECK(t.np.cursor_position(x, y));
        std::vector<u32> px;
        unsigned w = 0, h = 0;
        CHECK(t.np.render(px, w, h));
        CHECK_EQ(w, 60u);  // 62 visible clocks less the 2-pixel data pipeline
        CHECK_EQ(h, 40u);
    };
    int x = 0, y = 0;
    origin(36, 0, 32, x, y);  // as SGI's tables
    CHECK_EQ(x, 100 - 29);
    CHECK_EQ(y, 100 - 31);
    origin(44, 0, 36, x, y);  // HPOS 8 pixels earlier, VPOS 4 lines earlier
    CHECK_EQ(x, 100 - 37);
    CHECK_EQ(y, 100 - 35);
    // The display enable 4 pixels ahead of the visible part: screen column 0
    // shows frame buffer column 6 rather than 2.
    for (unsigned enable : {0u, 4u}) {
        Rig t;
        table(t, 36, enable, 32);
        t.vc2_reg(0x1F, 1);
        t.vc2_reg(0x00, 0x400);
        t.vc2_reg(0x10, 0x0006 | 0x0008 | 0x0010);
        t.w(kTopScan, 0x3FF);
        t.cmap_entry(0x1E01, 0xFF0000);
        t.cmap_entry(0x1E02, 0x00FF00);
        t.fill(2, 0, 2, 0, 1);
        t.fill(6, 0, 6, 0, 2);
        t.xmap_mode(0, 0xF0 | (1u << 10));  // 8-bit colour index, MSB_CMAP 0x1E (0x1E00)
        std::vector<u32> px;
        unsigned w = 0, h = 0;
        CHECK(t.np.render(px, w, h));
        CHECK_EQ(px[0] & 0xFFFFFF, enable ? 0x00FF00u : 0xFF0000u);
    }
}

// A DID record's X is the frame buffer column where its mode starts (IRIX
// places a window's DID and its pixels at the same column): with the
// screen 2 columns into the frame buffer, at screen column X - 2.
TEST(newport_did_columns_are_frame_buffer_columns) {
    Rig t;
    constexpr unsigned kW = 60, kH = 4;
    t.vc2_ram(0x000, {static_cast<u16>(0x8080 | ((kW + 2) << 7))});
    t.vc2_ram(0x400, {0x000, kH, 0, 0});
    t.vc2_ram(0x800, {static_cast<u16>((0u << 5) | 1), static_cast<u16>((20u << 5) | 2), 0xFFE0});  // mode 1, mode 2 from 20
    for (unsigned y = 0; y < kH; ++y) t.vc2_ram(static_cast<u16>(0x600 + y), {0x800});
    t.xmap_mode(1, 0xF0 | (1u << 10));  // 8-bit colour index, map 0x1E00
    t.xmap_mode(2, 0xE8 | (1u << 10));  // 8-bit colour index, map 0x1D00
    t.cmap_entry(0x1E07, 0xFF0000);
    t.cmap_entry(0x1D07, 0x00FF00);
    t.fill(0, 0, kW + 4, kH, 7);
    t.vc2_reg(0x05, 0x600);
    t.vc2_reg(0x1F, 1);
    t.vc2_reg(0x00, 0x400);
    t.vc2_reg(0x10, 0x0006 | 0x0008 | 0x0010);
    t.w(kTopScan, 0x3FF);
    t.now += 150000000 / 60 + 1;  // the DID pointer is taken at retrace
    t.sched.run_due(t.now);
    std::vector<u32> px, ref;
    unsigned w = 0, h = 0;
    CHECK(t.np.render(px, w, h));
    CHECK_EQ(px[17] & 0xFFFFFF, 0xFF0000u);  // frame buffer column 19: mode 1
    CHECK_EQ(px[18] & 0xFFFFFF, 0x00FF00u);  // column 20: mode 2
    CHECK(t.np.render_full(ref, w, h));
    CHECK(px == ref);
}

// The VC2 takes a new cursor position, and DID table, at vertical retrace.
TEST(newport_cursor_and_did_latched_at_retrace) {
    Rig t;
    t.vc2_ram(0x000, {static_cast<u16>(0x8080 | (62u << 7))});  // 60 x 40
    t.vc2_ram(0x400, {0x000, 40, 0, 0});
    for (u16 a = 0; a < 128; ++a) t.vc2_ram(static_cast<u16>(0x3000 + a), {0xFFFF});  // solid glyph
    for (u32 i = 0; i < 0x2000; i += 0x100) t.cmap_entry(i, 0xFFFFFF);  // a white screen; the cursor is black
    t.vc2_reg(0x01, 0x3000);
    t.vc2_reg(0x1F, 1);
    t.vc2_reg(0x00, 0x400);
    t.vc2_reg(0x10, 0x0006 | 0x0008 | 0x0010 | 0x0080);  // display, timing, cursor
    auto retrace = [&] {
        t.now += 150000000 / 60 + 1;
        t.sched.run_due(t.now);
    };
    retrace();
    std::vector<u32> before, after;
    unsigned w = 0, h = 0;
    CHECK(t.np.render(before, w, h));
    t.vc2_reg(0x02, 40);  // CURSX, then CURSY: on screen
    t.vc2_reg(0x03, 40);
    int x = 0, y = 0;
    CHECK(t.np.cursor_position(x, y));
    CHECK_EQ(x, 40 - 29);
    CHECK_EQ(y, 40 - 31);
    after = before;
    CHECK(t.np.render(after, w, h));
    CHECK(after == before);  // not shown before the retrace
    retrace();
    CHECK(t.np.render(after, w, h));
    CHECK(after != before);
    // The crosshair is a pointer too, or the mouse could not move it.
    const u32 shape = t.np.cursor_shape();
    t.vc2_reg(0x10, 0x0006 | 0x0008 | 0x0010 | 0x0080 | 0x0100);
    CHECK(t.np.cursor_position(x, y) && x == 40 - 29 && y == 40 - 31 && t.np.cursor_shape() != shape);
}

// Spans, blocks, lines and copies are drawn in simpler loops where that is
// possible: the same commands on a board that draws everything by the pixel must leave the
// same frame buffer and registers behind.
TEST(newport_rows_match_the_pixels) {
    u32 seed = 4711;
    auto rnd = [&](u32 n) {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<u32>((u64{seed >> 4} * n) >> 28);
    };
    auto any = [&] { return (rnd(0x10000) << 16) | rnd(0x10000); };
    auto pick = [&](std::initializer_list<u32> l) { return l.begin()[rnd(static_cast<u32>(l.size()))]; };
    Newport::Options pixels;
    pixels.by_pixel = true;
    Rig a, b(pixels);
    auto w = [&](u32 reg, u32 v) {
        a.w(reg, v);
        b.w(reg, v);
    };
    auto pair = [](int hi, int lo) { return (static_cast<u32>(static_cast<u16>(hi)) << 16) | static_cast<u16>(lo); };
    int drawn = 0, copied = 0, untouched = 0;
    for (int i = 0; i < 40000; ++i) {
        const u32 planes = pick({1, 1, 1, 1, 2, 4, 5, 6, 0, 3, 7}), depth = rnd(4);
        const bool copy = rnd(4) == 0, block = rnd(4) != 0, line = !copy && rnd(4) == 0, wide = !line && rnd(8) == 0;
        u32 dm1 = planes | (depth << 3) | (rnd(4) << 8) | (pick({7, 7, 7, 7, 7, 7, 7, 3}) << 12) | (pick({3, 3, 3, rnd(16)}) << 28);
        for (u32 bit : {5, 6, 7, 10, 11, 15, 16, 17}) dm1 |= rnd(2) << bit;
        if (rnd(8) == 0) dm1 |= (1u << 18) | (rnd(6) << 19) | (rnd(6) << 22) | (rnd(2) << 25);
        u32 dm0 = (copy ? 3u : 2u) | (line ? 8u | (rnd(2) << 2) : block ? 4u : 0u) | (1u << 5) | (rnd(8) ? 1u << 8 : 0) | (rnd(8) ? 1u << 9 : 0);
        for (u32 bit : {12, 13, 16, 17, 18, 20, 21}) dm0 |= (rnd(3) == 0) << bit;
        for (u32 bit : {7, 10, 11, 14, 15, 19, 23}) dm0 |= (rnd(16) == 0) << bit;
        dm0 |= (rnd(5) == 0) << 6;
        // Anywhere near the frame buffer, with masks of about the same size.
        const int x = static_cast<int>(rnd(1500)) - 80, y = static_cast<int>(rnd(1100)) - 40;
        auto side = [&](int n) { return static_cast<int>(rnd(static_cast<u32>(2 * n))) - n; };
        const int width = side(wide ? 1400 : 40), height = side(wide ? 3 : 12);
        const int wx = rnd(2) ? 0 : side(60), wy = rnd(2) ? 0 : side(60);
        w(kDrawMode1, dm1);
        w(0x1324, pair(0x1000 + wx, (dm1 & (1u << 6)) ? 0x2000 + wy + 1023 : 0x1000 + wy));
        w(0x1328, 0x1E00 | (rnd(2) ? rnd(32) : 0));
        w(0x028, pair(x - wx + side(30), x - wx + side(30) + 20));
        w(0x02C, pair(y - wy + side(10), y - wy + side(10) + 8));
        for (u32 m = 0; m < 4; ++m) {
            w(0x1300 + 8 * m, pair(0x1000 + x + side(40), 0x1000 + x + side(40) + 25));
            w(0x1304 + 8 * m, pair(0x1000 + y + side(12), 0x1000 + y + side(12) + 10));
        }
        w(0x114, rnd(4) ? pair(side(30), rnd(3) ? side(8) : 0) : 0);  // XYMOVE
        w(kWrMask, rnd(2) ? 0xFFFFFF : any());
        w(0x008, any());
        w(0x00C, any());
        w(0x014, rnd(4) ? any() : ~0u);
        w(0x018, any());
        w(0x01C, any());
        w(0x020, rnd(256));
        for (u32 c = 0; c < 4; ++c) w(0x200 + 4 * c, any());
        for (u32 c = 0; c < 4; ++c) w(0x210 + 4 * c, (rnd(2) << 31) | rnd(rnd(3) ? 0x3000 : 0x7FFFF));
        if (rnd(2)) w(kColorI, any());
        w(kHostRw0, any());
        w(kXYStartI, pair(x - wx, y - wy));
        w(kXYEndI, pair(x - wx + width, y - wy + height));
        if (rnd(32) == 0) w(0x034, 0);  // STEPZ
        const u64 av = a.np.display_version(), bv = b.np.display_version(), before = b.np.pixels_drawn();
        w(kDrawMode0 | kGo, dm0);
        if (rnd(4) == 0) w((rnd(2) ? kDrawMode0 : kHostRw0) | kGo, dm0 & ~(1u << 5));  // carry on from there
        CHECK_EQ(a.np.display_version() != av, b.np.display_version() != bv);
        CHECK_EQ(a.np.pixels_drawn(), b.np.pixels_drawn());
        for (u32 reg : {0x100, 0x104, 0x008, 0x00C, 0x118, 0x200, 0x204, 0x208, 0x20C, 0x230, 0x234}) CHECK_EQ(a.r(reg), b.r(reg));
        if (b.np.pixels_drawn() == before) ++untouched;
        else ++(copy ? copied : drawn);
        if (i % 50 == 0 || i == 39999) {
            CHECK(a.np.pixel_planes() == b.np.pixel_planes());
            CHECK(a.np.aux_planes() == b.np.aux_planes());
        }
    }
    CHECK(drawn > 10000);
    CHECK(copied > 2000);
    CHECK(untouched > 1000);
}

// The REX3 on a thread of its own gives the processor every answer, and shows
// every picture, as when each access is carried out at once.
TEST(newport_thread_changes_nothing_the_processor_sees) {
    Rig with({}, true), without({}, false);
    with.ports = true;
    u32 random = 11;
    const auto next = [&random](u32 n) { return random = random * 1103515245u + 12345u, (random >> 16) % n; };
    const auto both = [&](auto&& f) { f(with), f(without); };
    const auto wr = [&](u32 off, u32 v) { both([&](Rig& t) { t.w(off, v); }); };
    const auto same = [&](u32 off, unsigned size) {
        u64 a = 0, b = 0;
        CHECK_EQ(with.np.read(off, size, a), without.np.read(off, size, b));
        CHECK_EQ(a, b);
    };
    both([](Rig& t) {  // a picture 60 pixels wide, high enough to be shared out
        t.vc2_ram(0x000, {static_cast<u16>(0x8080 | (62 << 7))});
        t.vc2_ram(0x400, {0x000, 500, 0, 0});
        t.vc2_reg(0x1F, 1);
        t.vc2_reg(0x00, 0x400);
        t.vc2_reg(0x10, 0x0007);           // interrupt, display and video timing
        t.xmap_mode(0, 0x000404);          // 8bpp CI, gamma bypass
        for (u32 i = 0; i < 256; ++i) t.cmap_entry(i, i * 0x010203);
    });
    std::vector<u32> pa, pb, full;
    unsigned width = 0, height = 0, pictures = 0, interrupts = 0;
    for (unsigned round = 0; round < 60000; ++round) {
        const u32 what = next(round < 30000 ? 1000 : 60);  // long stretches of drawing, then short ones
        const auto place = [&] { const u32 x = next(next(2) ? 80 : 1200); return x << 16 | next(1000); };
        switch (what) {
            case 0: same(0x1338, 4); break;                              // STATUS, which acknowledges the interrupt
            case 1: same(0x133C, 4); break;
            case 2: same(std::array<u32, 6>{0x100, 0x104, 0x200, 0x208, 0x230, 0x1324}[next(6)], 4); break;
            case 3: same(0x230 + 4 * next(2), next(2) ? 1 : 2); break;
            case 4: same(0x1320, 8); break;
            case 5: both([c = next(256), v = random](Rig& t) { t.cmap_entry(c, v & 0xFFFFFF); }); break;
            case 6: wr(0x1320, next(0x400)); break;                      // TOPSCAN
            case 7: both([](Rig& t) { t.now += 2500001, t.sched.run_due(t.now); }); break;  // a retrace
            case 8: wr(kDcbMode | kGo, 0x780); break;  // a register of each side at once
            case 9: both([v = random](Rig& t) { t.wr(0x1320, 8, u64{v & 0x3FF} << 32 | 0x10001000 | (v >> 8 & 0x3F003F)); }); break;
            case 10: {  // a picture, and as it is from scratch
                const bool shown = with.np.render(pa, width, height);
                CHECK_EQ(shown, without.np.render(pb, width, height));
                CHECK(pa == pb);
                if (shown && ++pictures % 8 == 0) CHECK(with.np.render_full(full, width, height) && full == pa);
                break;
            }
            case 11: CHECK_EQ(with.np.pixels_drawn(), without.np.pixels_drawn()); break;
            case 12: CHECK_EQ(with.np.display_version(), without.np.display_version()); break;
            case 13: {  // pixels read back
                const u32 at = place();
                wr(kDrawMode1, 3u << 28 | 1u << 3 | 1u | 0x7000u), wr(kXYStartI, at), wr(kXYEndI, at + 0x70000);
                wr(kDrawMode0 | kGo, 1u | 1u << 5 | 1u << 8);
                same(kHostRw0, 8);
                break;
            }
            case 14: both([at = place(), v = random](Rig& t) {  // host pixels, in doublewords and bytes
                t.w(kDrawMode1, 3u << 28 | 1u << 3 | 1u | 0x7000u | 1u << 7 | 1u << 10);
                t.w(kDrawMode0, 2u | 1u << 2 | 1u << 6 | 1u << 5 | 1u << 8);
                t.w(kXYStartI, at), t.w(kXYEndI, at + 0x1F0003);
                t.wr(kHostRw0 | kGo, 8, u64{v} << 32 | ~v);
                t.np.write(kHostRw0 + 1, 1, v & 0xFF), t.np.write(kHostRw0 + 2, 2, v & 0xFFFF);
                t.wr(kHostRw0 | kGo, 8, u64{v} * 77);
            }); same(kHostRw0, 8); break;
            default: both([&, a = place(), w = next(40), h = next(6), c = next(256)](Rig& t) {
                t.fill(static_cast<int>(a >> 16), static_cast<int>(a & 0xFFFF), static_cast<int>((a >> 16) + w), static_cast<int>((a & 0xFFFF) + h), c);
            });
        }
        interrupts += what == 7;
        if (round % 200 == 0) CHECK(with.np.pixel_planes() == without.np.pixel_planes());
    }
    CHECK(pictures > 200);
    CHECK(interrupts > 200);
    CHECK(with.by_port > 100000);
    for (const u32 display : {0x238u, 0x240u, 0x244u, 0x1320u, 0x1330u, 0x1338u, 0x133Cu, 0x1340u})
        CHECK(with.np.slot_device().store_port(0xF0000 + (display & ~0xFFFu))->not_queued[(display & 0xFFF) / 8]);
    CHECK(with.np.pixel_planes() == without.np.pixel_planes());
    CHECK(with.np.aux_planes() == without.np.aux_planes());
    both([](Rig& t) { t.fill(0, 0, 900, 900, 3), t.np.reset(); });
    CHECK(with.np.pixel_planes() == without.np.pixel_planes());
}

// At the real speed: how long the drawing takes, by the chip's own table,
// and when the processor has to wait for it.
TEST(newport_real_speed_takes_the_chips_time) {
    Rig r;
    u64 stalled = 0;
    r.np.set_stall_callback([&](u64 until) { stalled = until; });
    r.np.set_real_speed(true);
    const auto busy = [&](u64 at) { r.now = at; return r.r(kUStatus) & 0x8; };
    // Cycles until the chip is idle, for one drawing command after the set-up.
    const auto took = [&](u32 mode0, u32 mode1, u32 from, u32 to) {
        r.now += 100'000'000;
        r.w(kDrawMode1, mode1);
        r.w(kWrMask, 0xFFFFFF);
        r.w(kDrawMode0, mode0);
        r.w(kXYStartI, from);
        const u64 start = r.now;
        r.w(kXYEndI | kGo, to);
        u64 low = 0, high = 50'000'000;
        while (low < high) {
            const u64 middle = (low + high) / 2;
            if (busy(start + middle)) low = middle + 1;
            else high = middle;
        }
        r.now = start + low;
        return static_cast<double>(low) / 0.15;  // ns at 150 MHz
    };
    constexpr u32 kBlock = 0x326, kRgb24 = 0x3000F319;  // DRAW, block, set-up, stop at the ends
    const auto near = [](double ns, double want) { return std::abs(ns - want) < want * 0.01 + 7; };
    CHECK(near(took(kBlock, kRgb24, 0, 99 << 16 | 99), 10000 * 10));                    // flat: 100 million a second
    CHECK(near(took(kBlock | 1u << 18, kRgb24, 0, 99 << 16 | 99), 10000 * 20));         // shaded: 50
    CHECK(near(took(kBlock, kRgb24 | 1u << 17, 0, 99 << 16 | 99), 10000 * 2.5));        // fast clear: 400
    CHECK(near(took(kBlock | 1, kRgb24, 0, 99 << 16 | 99), 10000 * 25));                // copy: 40
    CHECK(near(took(kBlock, kRgb24, 5 << 16 | 5, 5 << 16 | 5), 167));                   // a point: 6
    CHECK(near(took(0xB2A, kRgb24, 0, 10 << 16 | 3), 150 + 10 * 50));                   // ten pixels, the last left out

    // The queue takes 16 writes; the next one waits until the first is done.
    r.now += 100'000'000;
    r.w(kDrawMode0, kBlock);
    r.now += 1000;
    stalled = 0;
    const u64 start = r.now;
    const u64 one = 15000;  // 100 us
    for (int i = 0; i < 8; ++i) {
        r.w(kXYStartI, 0);
        r.w(kXYEndI | kGo, 99 << 16 | 99);
    }
    CHECK_EQ((r.r(kUStatus) >> 7) & 0x3F, 15u);  // the first had nothing before it
    CHECK_EQ(stalled, 0u);
    r.w(kXYStartI, 0);
    CHECK_EQ(stalled, start + one);
    // Reading what the drawing leaves behind waits for all of it.
    r.r(kDrawMode0);
    CHECK_EQ(stalled, start + 8 * one);
    r.now = stalled;
    CHECK_EQ(r.r(kUStatus) & 0x1FF8, 0u);

    // Back to as fast as possible: never busy, nothing to wait for.
    r.np.set_real_speed(false);
    stalled = 0;
    for (int i = 0; i < 100; ++i) r.w(kXYStartI, 0), r.w(kXYEndI | kGo, 99 << 16 | 99);
    CHECK_EQ(r.r(kUStatus) & 0x1FF8, 0u);
    CHECK_EQ(stalled, 0u);
    r.np.set_real_speed(true);  // and nothing of that is made up for
    r.w(kXYStartI, 0);
    CHECK_EQ(r.r(kUStatus) & 0x1FF8, 0u);
}
