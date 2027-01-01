// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// IMPACT graphics tests, driven through the board's register window as a
// console driver does.
#include <bit>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "core/endian.h"
#include "core/scheduler.h"
#include "machine/ip22/impact.h"
#include "machine/ip22/impact_sampler.h"
#include "machine/ip22/smooth_line.h"
#include "mem/bus.h"
#include "store_port_write.h"
#include "test.h"

using namespace vb;
using namespace vb::ip22;

namespace {

constexpr u32 kFifo = 0x70080, kStatus = 0x70000, kFifoStatus = 0x70004, kFlagSet = 0x70008, kFlagClear = 0x7000C;
constexpr u32 kIntEnSet = 0x50018, kCfifoLow = 0x50024;
// Raster registers
constexpr u32 kIrAlias = 0x045, kXlineStart = 0x040, kXlineEnd = 0x041, kBlockStart = 0x046, kBlockEnd = 0x047;
constexpr u32 kPackedColor = 0x05B, kCharH = 0x070, kFillMode = 0x110, kConfig = 0x112, kXyWin = 0x115;
constexpr u32 kBkgrdRg = 0x140, kBkgrdBa = 0x141, kLsPat = 0x15A, kPp1FillMode = 0x161, kMaskMsbs = 0x162;
constexpr u32 kMaskA = 0x163, kDrbPointers = 0x16D;
// DCB: device window + CRS + width
constexpr u32 dcb(unsigned dev, unsigned crs, unsigned width) { return 0x60000 + dev * 0x400 + crs * 0x80 + (width & 3) * 8; }

struct Rig {
    u64 now = 0;
    Scheduler sched;
    Impact board;
    std::vector<std::pair<unsigned, bool>> irqs;
    explicit Rig(Impact::Model model = Impact::kMaximum4, bool threaded = true)
        : board((sched.set_clock([this] { return now; }), sched), 150.0e6, model, threaded) {
        board.set_irq_callback([this](unsigned line, bool level) { irqs.emplace_back(line, level); });
    }
    bool ports = false;  // write as translated code does
    unsigned by_port = 0;
    void wr(u32 off, unsigned size, u64 v) {
        if (ports) by_port += test::port_write(board, off, size, v);
        else CHECK(board.write(off, size, v));
    }
    void w(u32 off, u32 v) { wr(off, 4, v); }
    void w8(u32 off, u8 v) { CHECK(board.write(off, 1, v)); }
    void w64(u32 off, u64 v) { wr(off, 8, v); }
    u32 r(u32 off) {
        u64 v = 0;
        CHECK(board.read(off, 4, v));
        return static_cast<u32>(v);
    }
    // A raster register through the command FIFO, as one doubleword.
    void reg(u32 r_, u32 v, bool go = false) {
        w64(kFifo, (u64{((0x1800u | r_ | (go ? 0x400u : 0)) << 8) | 4} << 32) | v);
    }
    // OpenBSD's console set-up: 24-bit buffer A, Y flipped from the top row.
    void console_setup() {
        w(0x62038, 0x1D000100);  // VC3: cursor off
        reg(0x163, 0xFFFFFF);
        reg(0x164, 0xFFFFFF);
        reg(kMaskMsbs, 0);
        reg(0x156, 0xFFFFFF);
        reg(0x157, 0xFFFFFF);
        reg(kDrbPointers, 0xC8240);
        reg(kConfig, 0xCAC);
        reg(kXyWin, 0x03FF0000);
        w8(0x61C08, 1);          // XMAP PP1SELECT
        w8(0x61C88, 0);          // INDEX
        w(0x61E00, 0x7A4);       // MAIN_MODE[0]: 24-bit
    }
    void fill(int x, int y, int w_, int h, u32 bgr, unsigned op = 3) {
        reg(kPp1FillMode, (op << 26) | 0x6300 | (op != 3 ? 4 : 0));
        reg(kFillMode, 0);
        reg(kPackedColor, bgr);
        reg(kBlockStart, static_cast<u32>(x) << 16 | static_cast<u32>(y));
        reg(kBlockEnd, static_cast<u32>(x + w_ - 1) << 16 | static_cast<u32>(y + h - 1));
        reg(kIrAlias, 0x18, true);
    }
    u32 pixel(int x, int y) { return static_cast<u32>(board.pixel_word(0x240, x, 1023 - y)) & 0xFFFFFF; }
    u32 shown(int x, int y) {
        std::vector<u32> argb;
        unsigned width = 0, height = 0;
        CHECK(board.render_full(argb, width, height));
        return argb[static_cast<std::size_t>(y) * width + x];
    }
};

}  // namespace

TEST(impact_identifies_itself) {
    Rig t;
    CHECK_EQ(t.r(0), 0x00050190u);  // GIO ID: product 0x10, GIO64
    CHECK_EQ(t.r(dcb(9, 0, 1)) >> 24, 0x0Au);  // board version: second raster board, 4 TRAMs on each
    CHECK_EQ(t.r(dcb(9, 1, 1)) >> 24, 0x02u);  // two geometry engines
}

// IRIX 5.3's X server uses the board from the second megabyte of its slot.
TEST(impact_repeats_every_megabyte) {
    Rig t;
    const Device& slot = t.board;
    for (const u32 at : {0x100000u, 0x200000u, 0x300000u}) {
        CHECK_EQ(t.r(at), t.r(0));
        u64 v = 0;
        CHECK(t.board.read(at + 0x61208, 1, v));  // the colour map is ready for writes
        CHECK_EQ(v, 8u);
        t.w(at + 0x50040, at | 5);
        CHECK_EQ(t.r(0x50040), t.r(at + 0x50040));
        CHECK(slot.store_port(at + 0x70000) == slot.store_port(0x70000));
        CHECK(slot.store_port(at + 0x70000) != nullptr);
    }
    t.console_setup();
    t.w64(0x100000 + kFifo, (u64{(0x1800u | kConfig) << 8 | 4} << 32) | 0xCAD);
    CHECK_EQ(t.r(0x7C000 + 4 * kConfig), 0xCADu);
}

// The PROM's and IRIX's way to tell the boards apart (see Impact::reset).
TEST(impact_boards_say_which_they_are) {
    struct Want {
        Impact::Model model;
        unsigned ges, rasters, tram_mb;
    };
    for (const Want& want : {Want{Impact::kSolid, 1, 1, 0}, Want{Impact::kHigh1, 1, 1, 1}, Want{Impact::kHigh4, 1, 1, 4},
                             Want{Impact::kHighAa, 2, 1, 1}, Want{Impact::kMaximum1, 2, 2, 1}, Want{Impact::kMaximum4, 2, 2, 4}}) {
        Rig t(want.model);
        const u32 v0 = t.r(dcb(9, 0, 1)) >> 24, v1 = t.r(dcb(9, 1, 1)) >> 24;
        const bool solid = ((v1 >> 5) & 3) == 1;
        CHECK_EQ(v1 & 3, want.ges);
        CHECK_EQ(solid || ((v0 >> 4) & 7) == 7 ? 1u : 2u, want.rasters);
        CHECK_EQ(solid ? 0u : 1u << (v0 & 3), want.tram_mb);
        if (want.rasters == 2) CHECK_EQ((v0 >> 2) & 3, v0 & 3);
    }
}

TEST(impact_reports_idle_and_ready) {
    Rig t;
    t.w(0x50020, 0x20);
    CHECK_EQ(t.r(kFifoStatus) & 0x7F, 0u);   // the command FIFO is empty
    CHECK_EQ(t.r(kFifoStatus) >> 22, 0x20u);  // the high-water mark
    CHECK((t.r(kStatus) & 3) == 3);           // HQ3 and board idle
    CHECK_EQ(t.r(dcb(4, 4, 1)) >> 24, 0x08u);  // colour map ready for writes
    t.w8(0x61C88, 8);
    CHECK(t.r(dcb(7, 2, 1)) >> 24 != 0);  // XMAP has room for a mode update
    CHECK_EQ(t.r(dcb(7, 7, 0)), 0x00010101u);  // links in sync
}

// XMAP BUF_SELECT holds two words, at INDEX 0 and 4: the kernel's retrace
// handler writes both at every swap.
TEST(impact_xmap_buf_select_has_two_words) {
    Rig t;
    t.w(dcb(7, 1, 1), 4u << 24);
    t.w(dcb(7, 3, 0), 0x12345678);
    t.w(dcb(7, 1, 1), 0u << 24);
    t.w(dcb(7, 3, 0), 0x00000005);
    CHECK_EQ(t.r(dcb(7, 3, 0)), 0x5u);
    t.w(dcb(7, 1, 1), 4u << 24);
    CHECK_EQ(t.r(dcb(7, 3, 0)), 0x12345678u);
}

// The kernel's start-up: the RE link sync writes RE_RAC control words and
// waits for the status to show the links in sync; nothing on screen changes.
// The flat panel probe writes 0x55 to the I2C data register and finds no
// panel when it does not read back.
TEST(impact_screen_is_black_while_the_board_starts) {
    // As the PROM and IRIX start it: the RAMDAC's reset, its registers, one
    // raster engine for a while, and at the end the pixel read mask.
    Rig t;
    t.console_setup();
    std::vector<u32> argb;
    unsigned width = 0, height = 0;
    auto dac = [&t](u16 at, u8 v) { t.wr(dcb(6, 0, 2), 2, at), t.wr(dcb(6, 2, 1), 1, v); };
    auto black = [&] {
        CHECK(t.board.render(argb, width, height));
        return std::all_of(argb.begin(), argb.end(), [](u32 p) { return p == 0xFF000000u; });
    };
    t.fill(10, 20, 4, 3, 0x0000FF);
    CHECK(!black());
    for (u8 mode : {3, 2, 3}) t.w8(dcb(6, 3, 1), mode);
    CHECK(black());
    dac(0x0400, 0xFF), dac(0x0500, 0x89), dac(0x0402, 1);
    CHECK(black());
    dac(0x0004, 0xFF);
    CHECK(!black());
    dac(0x0004, 0);
    CHECK(black());
}

TEST(impact_start_up_link_sync_and_flat_panel_probe) {
    Rig t;
    const u64 v = t.board.display_version();
    t.w(dcb(7, 1, 1), 0u << 24);
    t.w(dcb(7, 7, 0), 0x50214);
    t.w(dcb(7, 1, 1), 28u << 24);
    t.w(dcb(7, 7, 0), 0x653);
    t.w(dcb(7, 1, 1), 0u << 24);
    t.w(dcb(7, 7, 0), 0x414);
    t.w(dcb(7, 7, 0), 0x514);
    t.w(dcb(7, 1, 1), 7u << 24);
    const u32 s = t.r(dcb(7, 7, 0));
    CHECK_EQ(s & 0xF, (s >> 8) & 0xF);
    CHECK_EQ((s >> 16) & 0xF, 1u);
    CHECK_EQ(t.board.display_version(), v);
    t.w(dcb(11, 0, 1), 0x55u << 24);
    t.w(dcb(11, 1, 1), 0x40u << 24);
    CHECK(t.r(dcb(11, 0, 1)) >> 24 != 0x55u);
}

TEST(impact_block_fill_lands_in_buffer_a_and_is_displayed) {
    Rig t;
    t.console_setup();
    t.fill(10, 20, 4, 3, 0x0000FF);  // red, as 0x00BBGGRR
    CHECK_EQ(t.pixel(10, 20), 0x0000FFu);
    CHECK_EQ(t.pixel(13, 22), 0x0000FFu);
    CHECK_EQ(t.pixel(14, 22), 0u);
    CHECK_EQ(t.pixel(13, 23), 0u);
    CHECK_EQ(t.shown(10, 20), 0xFFFF0000u);  // window row 20 from the top
    CHECK_EQ(t.shown(9, 20), 0xFF000000u);
    // Tiles: x 192 starts the next page of the row.
    t.fill(190, 0, 4, 1, 0x00FF00);
    CHECK_EQ(t.pixel(191, 0), 0x00FF00u);
    CHECK_EQ(t.pixel(192, 0), 0x00FF00u);
    CHECK_EQ(t.shown(193, 0), 0xFF00FF00u);
}

TEST(impact_logic_op_xor_and_plane_masks) {
    Rig t;
    t.console_setup();
    t.fill(0, 0, 2, 1, 0x123456);
    t.fill(0, 0, 1, 1, 0xFFFFFF, 6);  // XOR
    CHECK_EQ(t.pixel(0, 0), 0xEDCBA9u);
    CHECK_EQ(t.pixel(1, 0), 0x123456u);
    t.reg(kMaskA, 0x0000FF);  // only red
    t.fill(1, 0, 1, 1, 0x000000);
    CHECK_EQ(t.pixel(1, 0), 0x123400u);
}

TEST(impact_opaque_char_stipple_draws_glyph_rows) {
    Rig t;
    t.console_setup();
    t.reg(kPp1FillMode, (3u << 26) | 0x6300);
    t.reg(kFillMode, 0x00400018);  // char block, opaque
    t.reg(kPackedColor, 0xFFFFFF);
    t.reg(kBkgrdRg, 0x00F00);       // background red 0xF0 (12-bit field >> 4)
    t.reg(kBkgrdBa, 0);
    t.reg(kBlockStart, 100u << 16 | 50u);
    t.reg(kBlockEnd, 107u << 16 | 51u);  // 8 x 2
    t.reg(kIrAlias, 0x18, true);
    t.reg(kCharH, 0x81u << 24, true);  // row 0: first and last pixel
    t.reg(kCharH, 0x3Cu << 24, true);  // row 1
    CHECK_EQ(t.pixel(100, 50), 0xFFFFFFu);
    CHECK_EQ(t.pixel(101, 50), 0x0000F0u);
    CHECK_EQ(t.pixel(107, 50), 0xFFFFFFu);
    CHECK_EQ(t.pixel(101, 51), 0x0000F0u);
    CHECK_EQ(t.pixel(102, 51), 0xFFFFFFu);
    CHECK_EQ(t.pixel(105, 51), 0xFFFFFFu);
    CHECK_EQ(t.pixel(106, 51), 0x0000F0u);
    CHECK_EQ(t.pixel(100, 52), 0u);  // nothing past the block
}

TEST(impact_x_line_and_stipple) {
    Rig t;
    t.console_setup();
    t.reg(kPp1FillMode, (3u << 26) | 0x6300);
    t.reg(kFillMode, 0);
    t.reg(kPackedColor, 0x00FF00);
    t.reg(kXlineStart, 0u << 16 | 5u);
    t.reg(kXlineEnd, 4u << 16 | 5u);
    t.reg(kIrAlias, 0x15, true);
    for (int x = 0; x <= 4; ++x) CHECK_EQ(t.pixel(x, 5), 0x00FF00u);
    t.reg(kFillMode, 0x20 | (1u << 10));  // stippled, last pixel left out
    t.reg(kLsPat, 0xA0000000u);           // on, off, on, off...
    t.reg(kPackedColor, 0x0000FF);
    t.reg(kXlineStart, 0u << 16 | 6u);
    t.reg(kXlineEnd, 3u << 16 | 6u);
    t.reg(kIrAlias, 0x15, true);
    CHECK_EQ(t.pixel(0, 6), 0x0000FFu);
    CHECK_EQ(t.pixel(1, 6), 0u);
    CHECK_EQ(t.pixel(2, 6), 0x0000FFu);
    CHECK_EQ(t.pixel(3, 6), 0u);  // the last pixel
    // Of the pattern 17 bits and as many more as LSMODE says repeat.
    t.reg(0x15B, 3u << 16);
    t.reg(kLsPat, 0x9CE739CEu);  // 10011 again and again
    t.reg(kXlineStart, 0u << 16 | 7u);
    t.reg(kXlineEnd, 60u << 16 | 7u);
    t.reg(kIrAlias, 0x15, true);
    for (int x = 0; x < 60; ++x) CHECK_EQ(t.pixel(x, 7), 0x13u >> (4 - x % 5) & 1 ? 0xFFu : 0u);
    // Write masks name bit planes, in which red, green and blue take turns.
    auto fill = [&](u32 mask, u32 colour) {
        t.reg(0x163, mask);
        t.reg(0x164, mask);
        t.reg(kFillMode, 0);
        t.reg(kPackedColor, colour);
        t.reg(kXlineStart, 0u << 16 | 8u);
        t.reg(kXlineEnd, 4u << 16 | 8u);
        t.reg(kIrAlias, 0x15, true);
    };
    t.reg(kPp1FillMode, (3u << 26) | 0x6200);
    fill(0xFFFFFF, 0xFF0000);
    fill(0x9246DB, 0x123456);
    CHECK_EQ(t.pixel(2, 8), 0xF23050u);
}

TEST(impact_direct_window_and_execute_alias) {
    Rig t;
    t.console_setup();
    t.w(0x7C000 + 4 * kPp1FillMode, (3u << 26) | 0x6300);
    t.w(0x7C000 + 4 * kFillMode, 0);
    t.w(0x7C000 + 4 * kPackedColor, 0xABCDEF);
    t.w64(0x7C000 + 4 * kBlockStart, (u64{7u << 16 | 8u} << 32) | (7u << 16 | 8u));
    CHECK_EQ(t.r(0x7C000 + 4 * kPackedColor), 0xABCDEFu);
    t.w(0x7D000 + 4 * kIrAlias, 0x18);  // written and executed
    CHECK_EQ(t.pixel(7, 8), 0xABCDEFu);
}

TEST(impact_fifo_parses_pairs_pixel_data_and_done_flag) {
    Rig t;
    t.console_setup();
    t.reg(kPp1FillMode, (3u << 26) | 0x6300);
    t.reg(kFillMode, 0);
    t.reg(kPackedColor, 0x445566);
    // A pixel data header and its doublewords pass by without being taken as commands.
    t.w(kFifo, 0x80000000u | 5);  // 5 bytes: one doubleword
    t.w(kFifo, 0x0018FFFF);
    t.w(kFifo, 0xFFFFFFFF);
    // Both block corners in one command (8 data bytes), executed after the second.
    t.w(kFifo, ((0x1800u | 0x400u | kBlockStart) << 8) | 8);
    t.w(kFifo, 3u << 16 | 4u);
    t.w(kFifo, 3u << 16 | 4u);
    t.reg(kIrAlias, 0x18);
    t.w(kFifo, ((0x1800u | 0x400u | kBlockStart) << 8) | 8);
    t.w(kFifo, 3u << 16 | 4u);
    t.w(kFifo, 3u << 16 | 4u);
    CHECK_EQ(t.pixel(3, 4), 0x445566u);
    // SET_DONE_FLAG raises flag 16, and the graphics interrupt when enabled.
    t.w(kIntEnSet, 1u << 16);
    t.w(kFifo, 0xE04u << 8);
    CHECK(t.r(kFlagSet) & (1u << 16));
    CHECK(!t.irqs.empty() && t.irqs.back() == std::make_pair(1u, true));
    t.w(kFlagClear, 1u << 16);
    CHECK(t.irqs.back() == std::make_pair(1u, false));
    // The FIFO's low-water interrupt holds while the FIFO is below the mark.
    t.w(kCfifoLow, 0x14);
    t.w(kIntEnSet, 1u << 27);
    CHECK(t.irqs.back() == std::make_pair(0u, true));
}

TEST(impact_window_ids_choose_colour_index_mode) {
    Rig t;
    t.console_setup();
    // Colour map entry 0x105 (block 1, index 5) = green.
    t.w(dcb(3, 0, 2), 0x0501u << 16);  // address, low byte first
    t.w(dcb(3, 2, 3), 0x00FF00u << 8);
    t.w(dcb(4, 0, 2), 0x0501u << 16);  // (the address moved on past the entry)
    CHECK_EQ(t.r(dcb(4, 2, 3)) >> 8, 0x00FF00u);
    // XMAP mode for DID 2: CI8 (format 1), colour map block 1.
    t.w8(0x61C88, 8);
    t.w(0x61E00, (1u << 5) | 1u);
    // VC3 DID tables: one line table, DID 0 from x 0, DID 2 from x 16, used by every line.
    const u16 line_table = 0x100, frame_table = 0x200;
    auto vc3_reg = [&](unsigned i, u16 v) { t.w(dcb(8, 0, 3), (i << 24) | (u32{v} << 8)); };
    auto sram = [&](u16 addr, std::initializer_list<u16> words) {
        vc3_reg(7, addr);
        for (u16 v : words) t.w(dcb(8, 3, 2), u32{v} << 16);
    };
    sram(line_table, {0 << 5 | 0, 16 << 5 | 2, 0x7FF << 5});
    std::vector<u16> frame(1024, line_table);
    vc3_reg(7, frame_table);
    for (u16 v : frame) t.w(dcb(8, 3, 2), u32{v} << 16);
    sram(static_cast<u16>(frame_table + 1024), {0xFFFF});
    vc3_reg(4, frame_table);
    // Index 5 in buffer A's colour index field.
    t.reg(kPp1FillMode, (3u << 26) | (5u << 8) | (1u << 14));  // CI8, buffer A
    t.reg(0x05C, 5u << 12);                                    // red iterator = the index
    t.reg(kFillMode, 0);
    t.reg(kBlockStart, 16u << 16 | 0u);
    t.reg(kBlockEnd, 16u << 16 | 0u);
    t.reg(kIrAlias, 0x18, true);
    CHECK_EQ(t.shown(16, 0), 0xFF00FF00u);
    CHECK_EQ(t.shown(15, 0), 0xFF000000u);  // DID 0: 24-bit black
}

TEST(impact_cursor_draws_over_the_picture) {
    Rig t;
    t.console_setup();
    t.w(dcb(3, 0, 2), 0x0100u << 16);  // colour map entry 1 = blue
    t.w(dcb(3, 2, 3), 0x0000FFu << 8);
    auto vc3_reg = [&](unsigned i, u16 v) { t.w(dcb(8, 0, 3), (i << 24) | (u32{v} << 8)); };
    vc3_reg(1, 0x4000);  // glyph
    vc3_reg(7, 0x4000);
    t.w(dcb(8, 3, 2), 0x8000u << 16);  // plane 0, row 0, first pixel
    vc3_reg(2, 31 + 40);
    vc3_reg(3, 31 + 30);
    vc3_reg(0x1D, 3);  // enabled and displayed, 32 x 32
    int x = 0, y = 0;
    CHECK(t.board.cursor_position(x, y));
    CHECK_EQ(x, 40);
    CHECK_EQ(y, 30);
    CHECK_EQ(t.shown(40, 30), 0xFF0000FFu);
    CHECK_EQ(t.shown(41, 30), 0xFF000000u);
    vc3_reg(0x1D, 7);  // lines across the whole screen
    for (const auto& [px, py] : {std::pair{0, 30}, {1279, 30}, {40, 0}, {40, 1023}, {40, 30}}) CHECK_EQ(t.shown(px, py), 0xFF0000FFu);
    CHECK_EQ(t.shown(41, 31), 0xFF000000u);
    std::vector<u32> some, all;
    unsigned w = 0, h = 0;
    CHECK(t.board.render(some, w, h));
    vc3_reg(2, 31 + 50);
    CHECK(t.board.render(some, w, h) && t.board.render_full(all, w, h) && some == all);
    CHECK_EQ(t.shown(40, 0), 0xFF000000u);  // moved on
    CHECK_EQ(t.shown(50, 0), 0xFF0000FFu);
}

TEST(impact_max_has_two_engines_on_alternate_rows) {
    Rig t;
    t.console_setup();
    t.fill(0, 0, 1, 4, 0x0000FF);
    for (int y = 0; y < 4; ++y) CHECK_EQ(t.pixel(0, y), 0x0000FFu);
    CHECK_EQ(t.shown(0, 3), 0xFFFF0000u);
}

TEST(impact_retrace_interrupt_when_enabled) {
    Rig t;
    t.w(dcb(8, 0, 3), (0x1Eu << 24) | (1u << 8));  // VC3 display control: retrace interrupt
    t.now = static_cast<u64>(150.0e6 / 60) + 1;
    t.sched.run_due(t.now);
    CHECK(!t.irqs.empty() && t.irqs.back() == std::make_pair(2u, true));
    CHECK(t.r(kStatus) & 4);  // vertical blank
}

// GE11 diagnostic ports: microcode written three words a line reads back in
// the verifier's order; starting the engine answers revision 1 with flag 17.
TEST(impact_ge_microcode_download_readback_and_start) {
    Rig t;
    t.w(0x50044, 0x200000);  // GE0: microcode line 0
    for (u32 i = 0; i < 4 * 3; ++i) t.w(0x50040, 0x1000 + i);  // lines 0-3
    t.w(0x50044, 0x200000);
    t.w(0x50044, 0x80000004);  // read 4 lines
    CHECK(t.r(0x50008) & (1u << 18));
    const u32 want[] = {0x1000, 0x1002 & 0xFF, 0x1004, 0x1006, 0x1008 & 0xFF, 0x100A};
    for (u32 w_ : want) CHECK_EQ(t.r(0x5022C), w_);
    CHECK(!(t.r(0x50008) & (1u << 18)));
    t.w(0x50044, 0x200001);  // from an odd line: two empty words first
    t.w(0x50044, 0x80000002);
    CHECK_EQ(t.r(0x5022C), 0u);
    CHECK_EQ(t.r(0x5022C), 0u);
    CHECK_EQ(t.r(0x5022C), 0x1003u);
    t.w(0x50044, 0x40038);  // the kernel's other control registers do not start it
    t.w(0x50040, 0xD1);
    CHECK(!(t.r(0x70008) & (1u << 17)));
    t.w(0x50044, 0x40000);  // execution control: start
    t.w(0x50040, 1);
    CHECK(t.r(0x70008) & (1u << 17));
    CHECK_EQ(t.r(0x70010), 0u);
    CHECK_EQ(t.r(0x70014), 1u);
}

// A context switch: the save completes at once (flag 19); the next 63 FIFO
// words are the incoming context's image, not commands (flag 6 after the
// last). A context switched out midway through a command finishes it when
// it is switched back in.
TEST(impact_context_switch_takes_the_image_and_resumes_commands) {
    Rig t;
    t.console_setup();
    auto switch_to = [&](u32 slot, bool first) {
        t.w(0x7000C, (1u << 19) | (1u << 6));
        t.w(0x50050, 0x100);
        CHECK(t.r(0x70008) & (1u << 19));
        for (u32 i = 0; i < 63; ++i) {
            CHECK(!(t.r(0x70008) & (1u << 6)));
            t.w(kFifo, i == 0 ? slot : i == 1 ? (first ? 0x80000000u : 0) : 0xFFFFFFFFu);
        }
        CHECK(t.r(0x70008) & (1u << 6));
    };
    switch_to(0x1000, true);
    // Context A starts a block fill's packed colour: the command word only.
    t.reg(kPp1FillMode, 0x0C006300);
    t.reg(kFillMode, 0);
    t.w(kFifo, ((0x1800u | kPackedColor) << 8) | 4);
    switch_to(0x1000 + 0x17C7, true);  // B, in the next slot: its words are its own commands
    t.reg(kPackedColor, 0x00FF00);
    switch_to(0x1000, false);  // A again: its colour word arrives now
    t.w(kFifo, 0x0000FF);
    t.reg(kBlockStart, 0);
    t.reg(kBlockEnd, (3u << 16) | 3);
    t.reg(kIrAlias, 0x18, true);
    CHECK_EQ(t.pixel(1, 1), 0x0000FFu);
}

// The DMA engine's and raster interface's registers, set through the
// command FIFO, read back from their context RAM (the kernel's sync).
TEST(impact_dma_and_reif_registers_read_back_from_context_ram) {
    Rig t;
    t.w64(kFifo, (u64{(0x827u << 8) | 4} << 32) | 0x5);   // DMA register 0x27
    t.w64(kFifo, (u64{(0xA06u << 8) | 4} << 32) | 0xC);   // REIF register 6
    CHECK_EQ(t.r(0x5039C), 0x5u);
    CHECK_EQ(t.r(0x50218), 0xCu);
}

// Overlay drawing (draw field 0x4N) lands in the 9-bit overlay planes at
// DRBpointers' page, through the overlay plane mask; clip-ID drawing (0x50)
// in the clip-ID planes, which the CID match then tests; screen masks keep
// drawing inside (or outside) their rectangles.
TEST(impact_overlay_clip_ids_and_screen_masks) {
    Rig t;
    t.console_setup();
    t.reg(kDrbPointers, 0x1C0);  // the overlay's pages
    t.reg(kMaskMsbs, 0xFF);
    t.reg(kPp1FillMode, (3u << 26) | (0x4Fu << 14) | 0x500);
    t.reg(kFillMode, 0);
    t.reg(0x05C, 0x2A << 12);  // red iterator: CI 0x2A
    t.reg(kBlockStart, (10u << 16) | 10);
    t.reg(kBlockEnd, (12u << 16) | 12);
    t.reg(kIrAlias, 0x18, true);
    CHECK_EQ(t.board.overlay_pixel(0x1C0, 11, 1023 - 11), 0x2Au);
    CHECK_EQ(t.board.overlay_pixel(0x1C0, 13, 1023 - 11), 0u);

    // Clip ID 2 over x 0-4, then draw with CIDmatch for ID 2 only.
    t.reg(kDrbPointers, 0xC8240);
    t.reg(0x17B, 0xC00);
    t.reg(kPp1FillMode, (3u << 26) | (0x50u << 14) | 0x500);
    t.reg(0x05C, 2 << 12);
    t.reg(kBlockStart, 0);
    t.reg(kBlockEnd, (4u << 16) | 4);
    t.reg(kIrAlias, 0x18, true);
    t.reg(0x17B, 1u << (4 + 2));
    t.fill(0, 0, 8, 1, 0x00FF00);
    CHECK_EQ(t.pixel(2, 0), 0x00FF00u);
    CHECK_EQ(t.pixel(6, 0), 0u);  // clip ID 0 there: not drawn
    t.reg(0x17B, 0);

    // Screen mask 1 enabled, keep inside: x 20-21, y (framebuffer) 1018-1023.
    t.reg(0x147, (20u << 16) | 21);
    t.reg(0x148, (1018u << 16) | 1023);
    t.reg(0x14F, 0x11);
    t.fill(18, 0, 6, 1, 0x0000FF);
    CHECK_EQ(t.pixel(20, 0), 0x0000FFu);
    CHECK_EQ(t.pixel(21, 0), 0x0000FFu);
    CHECK_EQ(t.pixel(19, 0), 0u);
    CHECK_EQ(t.pixel(22, 0), 0u);
    t.reg(0x14F, 0x01);  // keep outside
    t.fill(18, 1, 6, 1, 0xFF0000);
    CHECK_EQ(t.pixel(19, 1), 0xFF0000u);
    CHECK_EQ(t.pixel(20, 1), 0u);
}

namespace {
// A DMA register through the command FIFO (0x800 + n, one word).
void dma_reg(Rig& t, unsigned n, u32 v) { t.w64(kFifo, (u64{((0x800u + n) << 8) | 4} << 32) | v); }
// Arms a 24-bit transfer of a w x h block at (x, y): block type `type`, host format `xfrmode`.
void arm(Rig& t, int x, int y, int w, int h, unsigned type, u32 xfrmode) {
    t.reg(kPp1FillMode, (3u << 26) | 0x6300);
    t.reg(0x159, xfrmode);
    t.reg(0x153, (static_cast<u32>(h) << 16) | static_cast<u32>(w));
    t.reg(kFillMode, type << 22);
    t.reg(kBlockStart, static_cast<u32>(x) << 16 | static_cast<u32>(y));
    t.reg(kBlockEnd, static_cast<u32>(x + w - 1) << 16 | static_cast<u32>(y + h - 1));
    t.reg(kIrAlias, 0x18, true);
}
}  // namespace

// The upper half of the window is the user's command port again; a
// doubleword, or a word with bit 6 set, starts the command the address names.
TEST(impact_command_addresses) {
    for (bool ports : {false, true}) {
        Rig t;
        t.ports = ports;
        auto answer = [&] {
            CHECK(t.r(kFlagSet) & (1u << 17));
            t.w(kFlagClear, 1u << 17);
            return t.r(0x70014);
        };
        const u32 one = 0x3F800000;
        t.w(0xD1050, 0x4A);  // command A2 with three words: the projection matrix's first element
        CHECK(!(t.r(kFlagSet) & (1u << 17)));
        t.w(kFifo, 1);
        t.w(kFifo, 1);
        CHECK_EQ(answer(), one);
        t.w64(0xD1010, 0x4B00000001ull);  // the first two in one store
        t.w(kFifo, 1);
        CHECK_EQ(answer(), 0u);
        t.w(0xD1050, 0x4A);
        t.w(0xF0148, 1);  // data the command still waits for, wherever it is stored
        t.w(kFifo, 1);
        CHECK_EQ(answer(), one);
        // Two 16-bit integers for the colour's red and green in one word,
        // three floats, a scale by three 32-bit integers.
        auto state = [&](u32 address) {
            t.w(0xD1050, address);
            t.w(kFifo, 1);
            t.w(kFifo, 1);
            return answer();
        };
        t.w(0x81CA0, 0x0005FFFE);
        CHECK_EQ(state(4), std::bit_cast<u32>(5.0f));
        CHECK_EQ(state(5), std::bit_cast<u32>(-2.0f));
        t.w64(0x81010, u64{std::bit_cast<u32>(0.5f)} << 32 | std::bit_cast<u32>(0.25f));
        t.w(kFifo, std::bit_cast<u32>(0.125f));
        CHECK_EQ(state(4), std::bit_cast<u32>(0.5f));
        CHECK_EQ(state(6), std::bit_cast<u32>(0.125f));
        t.w64(0x81C10, 0x0000000700000008ull);
        t.w(kFifo, 9);
        CHECK_EQ(state(6), std::bit_cast<u32>(9.0f));
        // No data: PUSH_MATRIX moves the matrix pointer; the word is nothing.
        const u32 before = state(0x83);
        t.w(0x97008, 0xE0100);
        CHECK_EQ(state(0x83), before + 16);
    }
}

// PIO: a write transfer takes doublewords through char_h:char_l (each line
// in a fresh doubleword); a read gives them back through char_h's execute
// alias (high half) and char_l.
TEST(impact_pio_pixel_transfers) {
    Rig t;
    t.console_setup();
    arm(t, 4, 4, 2, 2, 3, 0x80);  // RGBA bytes, ABGR order
    for (u64 dw : {0xFF0000FFFF00FF00ull, 0xFFFF0000FF808080ull}) t.w64(0x7D1C0, dw);  // char_h:char_l, execute
    CHECK_EQ(t.pixel(4, 4), 0x0000FFu);  // A=FF B=00 G=00 R=FF
    CHECK_EQ(t.pixel(5, 4), 0x00FF00u);
    CHECK_EQ(t.pixel(4, 5), 0xFF0000u);
    CHECK_EQ(t.pixel(5, 5), 0x808080u);
    for (u32 mode : {0x80u, 0x40080u}) {  // read back as written: IRIX 5.3's X server, 6.5's
        arm(t, 4, 4, 2, 2, 2, mode);
        CHECK_EQ(t.r(0x7D1C0), 0x000000FFu);
        CHECK_EQ(t.r(0x7C1C4), 0x0000FF00u);
        CHECK_EQ(t.r(0x7D1C0), 0x00FF0000u);
        CHECK_EQ(t.r(0x7C1C4), 0x00808080u);
    }
}

// DMA through a pool's page table: host to board into a write transfer,
// board to host out of a read transfer once both sides have started.
TEST(impact_dma_pixel_transfers) {
    Rig t;
    std::vector<u8> ram(1u << 20);
    Bus bus;
    bus.map_ram(0, ram.size(), ram.data());
    t.board.set_bus(&bus);
    t.console_setup();
    // Pool 1's table at 0x10000: logical page 0 -> frame 0x20 (0x20000), page 1 -> 0x30.
    store_be<u32>(&ram[0x10000], 0x20);
    store_be<u32>(&ram[0x10004], 0x30);
    for (u32 i = 0; i < 3; ++i) store_be<u32>(&ram[0x20000 + 4 * i], 0x00FF0000u >> (8 * i) | 0xFF000000u);  // ABGR words
    dma_reg(t, 0x22, 0);
    dma_reg(t, 0x23, 0x10000);
    dma_reg(t, 0x00, 0x80000000);  // page list: normal mode
    dma_reg(t, 0x04, 0x100);       // stride
    dma_reg(t, 0x05, 0);
    dma_reg(t, 0x06, 0);
    dma_reg(t, 0x07, 1);           // one line
    dma_reg(t, 0x08, 12);          // of 12 bytes
    arm(t, 0, 0, 3, 1, 5, 0x80);
    dma_reg(t, 0x0B, 0x3);         // run, pool 1, host to board
    CHECK_EQ(t.pixel(0, 0), 0xFF0000u);
    CHECK_EQ(t.pixel(1, 0), 0x00FF00u);
    CHECK_EQ(t.pixel(2, 0), 0x0000FFu);
    // Read the three pixels back to logical 0x1000 (frame 0x30).
    dma_reg(t, 0x06, 0x1000);
    arm(t, 0, 0, 3, 1, 4, 0x80);
    dma_reg(t, 0x0B, 0xB);         // run, pool 1, board to host: waits
    CHECK_EQ(load_be<u32>(&ram[0x30000]), 0u);
    t.reg(0x102, 9);               // the raster side starts
    CHECK_EQ(load_be<u32>(&ram[0x30000]) & 0xFFFFFF, 0xFF0000u);
    CHECK_EQ(load_be<u32>(&ram[0x30008]) & 0xFFFFFF, 0x0000FFu);
    // The X server moves a window with both its buffers: draw field 4 writes
    // buffer B, read select 2 reads it, 0 buffer A.
    t.reg(kFillMode, 0);
    t.reg(kPp1FillMode, 0xC012204);
    t.reg(kPackedColor, 0x123456);
    t.reg(kBlockStart, 0);
    t.reg(kBlockEnd, 3u << 16);
    t.reg(kIrAlias, 0x18, true);
    CHECK_EQ(t.pixel(0, 0), 0xFF0000u);
    for (const auto& [pp1, colour] : {std::pair{0x402200u, 0x123456u}, {0x202200u, 0x123456u}, {0x2200u, 0xFF0000u}}) {
        t.reg(0x102, 0);
        dma_reg(t, 0x06, 0x1000);
        arm(t, 0, 0, 3, 1, 4, 0x80);
        t.reg(kPp1FillMode, pp1);
        dma_reg(t, 0x0B, 0xB);
        t.reg(0x102, 9);
        CHECK_EQ(load_be<u32>(&ram[0x30000]) & 0xFFFFFF, colour);
    }
}

// A page-list entry names a slot of the pool's table, 1 << PAGE_SHIFT
// pages (0x2B + pool); ROW_START is an offset within it, as the kernel's
// TRAM backing store uses with 4 MB slots (shift 10).
TEST(impact_dma_page_list_windows) {
    Rig t;
    std::vector<u8> ram(1u << 20);
    Bus bus;
    bus.map_ram(0, ram.size(), ram.data());
    t.board.set_bus(&bus);
    t.console_setup();
    // Pool 1's table at 0x10000: window 0 page 1 -> frame 0x30, window 1 page 1 -> frame 0x40.
    store_be<u32>(&ram[0x10000 + 4 * 1], 0x30);
    store_be<u32>(&ram[0x10000 + 4 * (1024 + 1)], 0x40);
    for (u32 i = 0; i < 3; ++i) {
        store_be<u32>(&ram[0x30000 + 4 * i], 0xFF000000u);                          // black in window 0
        store_be<u32>(&ram[0x40000 + 4 * i], 0x00FF0000u >> (8 * i) | 0xFF000000u);  // colours in window 1
    }
    dma_reg(t, 0x22, 0);
    dma_reg(t, 0x23, 0x10000);
    dma_reg(t, 0x2C, 10);          // pool 1: 1024 pages to an entry
    dma_reg(t, 0x00, 0x80010000);  // page list: window 1, the last entry
    dma_reg(t, 0x04, 0x100);
    dma_reg(t, 0x05, 0);
    dma_reg(t, 0x06, 0x1000);      // offset 0x1000 within the window
    dma_reg(t, 0x07, 1);
    dma_reg(t, 0x08, 12);
    arm(t, 0, 0, 3, 1, 5, 0x80);
    dma_reg(t, 0x0B, 0x3);
    CHECK_EQ(t.pixel(0, 0), 0xFF0000u);
    CHECK_EQ(t.pixel(1, 0), 0x00FF00u);
    CHECK_EQ(t.pixel(2, 0), 0x0000FFu);
}

// Several entries (libGLcore's pixel tiles, a tile to a slot): each line
// takes LINE_BYTES from ROW_OFFSET in the first tile, STRIDE bytes of each
// middle one and LAST_BYTES of the last, from ROW_START + line * STRIDE.
TEST(impact_dma_page_list_tiles) {
    Rig t;
    std::vector<u8> ram(1u << 20);
    Bus bus;
    bus.map_ram(0, ram.size(), ram.data());
    t.board.set_bus(&bus);
    t.console_setup();
    // Pool 1, four pages to an entry: tiles in slots 1, 3 and 0, rows of
    // two pixels; word k of tile n reads n << 16 | k.
    const u32 frame[] = {0x60, 0x40, 0, 0x50};
    for (u32 slot : {0u, 1u, 3u}) {
        store_be<u32>(&ram[0x10000 + 4 * (slot * 4)], frame[slot]);
        for (u32 k = 0; k < 16; ++k) store_be<u32>(&ram[(frame[slot] << 12) + 4 * k], 0xFF000000u | slot << 16 | k);
    }
    dma_reg(t, 0x22, 0);
    dma_reg(t, 0x23, 0x10000);
    dma_reg(t, 0x2C, 2);
    dma_reg(t, 0x00, 0x00010003);  // page list: slots 1, 3,
    dma_reg(t, 0x01, 0x80000000);  // and 0, the last
    dma_reg(t, 0x04, 8);           // tile rows of 8 bytes
    dma_reg(t, 0x05, 4);           // from the second pixel of the first tile
    dma_reg(t, 0x06, 8);           // from tile row 1
    dma_reg(t, 0x07, 2);           // two lines
    dma_reg(t, 0x08, 4);           // first tile: 4 bytes
    dma_reg(t, 0x09, 4);           // last tile: 4 bytes
    arm(t, 0, 0, 4, 2, 5, 0x80);
    dma_reg(t, 0x0B, 0x3);
    CHECK_EQ(t.pixel(0, 0), 0x10003u);
    CHECK_EQ(t.pixel(1, 0), 0x30002u);
    CHECK_EQ(t.pixel(2, 0), 0x30003u);
    CHECK_EQ(t.pixel(3, 0), 0x00002u);
    CHECK_EQ(t.pixel(0, 1), 0x10005u);
    CHECK_EQ(t.pixel(1, 1), 0x30004u);
    CHECK_EQ(t.pixel(2, 1), 0x30005u);
    CHECK_EQ(t.pixel(3, 1), 0x00004u);
}

namespace {

u32 fbits(float f) {
    u32 w;
    std::memcpy(&w, &f, 4);
    return w;
}

// A GE token through the command FIFO: command word, then its data words.
void tok(Rig& t, u32 cmd, std::initializer_list<u32> data = {}) {
    t.w(kFifo, (cmd << 8) | static_cast<u32>(4 * data.size()));
    for (u32 d : data) t.w(kFifo, d);
}

// A context switch to `slot` whose window has its lower left at framebuffer
// (ox, oy) and is w x h (screen mask 1 its rectangle), drawing 24-bit
// buffer A at page 0x240.
void gl_context(Rig& t, u32 slot, bool first, int ox = 100, int oy = 200, int w = 64, int h = 64) {
    t.w(0x7000C, (1u << 19) | (1u << 6));
    t.w(0x50050, 0x100);
    std::array<u32, 63> img{};
    img[0] = slot;
    img[1] = first ? 0x80000000u : 0;
    img[2] = static_cast<u32>(ox) | static_cast<u32>(oy) << 16;
    img[11] = static_cast<u32>(ox) << 16 | static_cast<u32>(ox + w - 1);  // mask 1 (words 11-12)
    img[12] = static_cast<u32>(oy) << 16 | static_cast<u32>(oy + h - 1);
    img[13] = 0x240;
    img[16] = img[17] = 1;
    for (u32 v : img) t.w(kFifo, v);
    CHECK(t.r(0x70008) & (1u << 6));
}

void gl_rgb24(Rig& t, int w = 64, int h = 64) {
    tok(t, 0x009);                           // INIT_RGB
    tok(t, 0x09A, {0x2200});                 // INIT_FORMAT_VALUES: 24-bit
    tok(t, 0x049, {1, 1, 0});                // DRAW_BUFFER: A
    tok(t, 0x033, {0, 0, static_cast<u32>(w), static_cast<u32>(h)});  // VIEWPORT
}

void vertex(Rig& t, float x, float y, float z = 0) { tok(t, 0x000, {fbits(x), fbits(y), fbits(z), fbits(1)}); }
void colour(Rig& t, float r, float g, float b) { tok(t, 0x002, {fbits(r), fbits(g), fbits(b), fbits(1)}); }

u32 gl_pixel(Rig& t, int x, int y) { return static_cast<u32>(t.board.pixel_word(0x240, 100 + x, 200 + y)) & 0xFFFFFF; }

}  // namespace

// libGLcore's triangle: colour and vertex tokens between BEGIN and END,
// transformed through the (identity) matrices to the viewport, drawn into
// the context's window with the colours interpolated.
TEST(impact_gl_triangle_lands_in_the_window_smooth_shaded) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x01A);  // BEGIN_TRIANGLES
    colour(t, 1, 0, 0), vertex(t, -1, -1);
    colour(t, 0, 1, 0), vertex(t, 1, -1);
    colour(t, 0, 0, 1), vertex(t, -1, 1);
    tok(t, 0x024);  // END_TRIANGLES
    const u32 corner = gl_pixel(t, 0, 0);  // nearly all red at the first corner (R in bits 7:0)
    CHECK((corner & 0xFF) >= 0xF0 && ((corner >> 8) & 0xFF) < 0x10 && (corner >> 16) < 0x10);
    const u32 mid = gl_pixel(t, 20, 20);
    CHECK((mid & 0xFF) > 0x20 && ((mid >> 8) & 0xFF) > 0x20 && ((mid >> 16) & 0xFF) > 0x20);
    CHECK_EQ(gl_pixel(t, 60, 60), 0u);  // outside the triangle
    CHECK_EQ(t.board.pixel_word(0x240, 99, 200) & 0xFFFFFF, 0u);  // left of the window
}

// A triangle far larger than its window: what lies in the window is drawn,
// up to its long edge (x + y = 64 in window pixels), and nothing outside.
TEST(impact_gl_large_triangle_keeps_to_the_window) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x01A);
    colour(t, 1, 1, 1), vertex(t, -3, -3);
    colour(t, 1, 1, 1), vertex(t, 3, -3);
    colour(t, 1, 1, 1), vertex(t, -3, 3);
    tok(t, 0x024);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            if (x + y + 1 == 64) continue;  // on the edge
            CHECK_EQ(gl_pixel(t, x, y), x + y + 1 < 64 ? 0xFFFFFFu : 0u);
        }
    for (int k = -1; k <= 64; ++k) {
        CHECK_EQ(gl_pixel(t, -1, k), 0u);
        CHECK_EQ(gl_pixel(t, k, -1), 0u);
    }
}

// Large triangles have their rows shared among threads: the picture is the
// one the same triangles leave drawn a few rows at a time, through windows
// too small to be worth sharing.
TEST(impact_gl_large_triangles_are_the_same_drawn_in_strips) {
    constexpr int kSize = 256, kStrip = 8;
    auto draw = [&](Rig& t, int y, int h) {
        gl_context(t, 0x1000, true, 100, 200 + y, kSize, h);
        gl_rgb24(t, kSize, kSize);
        tok(t, 0x033, {0, static_cast<u32>(-y), kSize, kSize});  // the whole picture's viewport
        tok(t, 0x0BC, {0xFFFFFF});
        tok(t, 0x04A);  // clear the depth buffer
        tok(t, 0x066, {1});
        tok(t, 0x01A);
        for (int k = 0; k < 2; ++k) {  // two that cut through each other
            const float z = k ? 0.6f : -0.6f;
            colour(t, 1, 0, 0.2f), vertex(t, -1, -0.95f, z);
            colour(t, 0, 1, 0.4f), vertex(t, 0.97f, -1, -z);
            colour(t, 0.3f, 0, 1), vertex(t, 0.1f, 0.98f, z / 2);
        }
        tok(t, 0x024);
    };
    Rig whole;
    draw(whole, 0, kSize);
    unsigned drawn = 0, wrong = 0;
    for (int y = 0; y < kSize; y += kStrip) {
        Rig strip;
        draw(strip, y, kStrip);
        for (int r = y; r < y + kStrip; ++r)
            for (int x = 0; x < kSize; ++x) {
                const u32 v = gl_pixel(whole, x, r);
                drawn += v != 0;
                wrong += v != gl_pixel(strip, x, r);
            }
    }
    CHECK(drawn > kSize * kSize / 3);
    CHECK_EQ(wrong, 0u);
}

// Small triangles are collected and drawn many at a time: the picture is the
// one they leave drawn one by one (looking at a pixel draws what waits),
// with the state changing between them.
TEST(impact_gl_triangles_drawn_in_batches_keep_their_order_and_state) {
    constexpr int kSize = 256;
    auto draw = [&](Rig& t, bool one_by_one) {
        gl_context(t, 0x1000, true, 100, 200, kSize, kSize);
        gl_rgb24(t, kSize, kSize);
        tok(t, 0x0BC, {0xFFFFFF});
        tok(t, 0x04A);
        tok(t, 0x03F, {0x302, 0x303});  // plain transparency
        u32 seed = 7;
        auto unit = [&] { return seed = seed * 1664525u + 1013904223u, static_cast<float>(seed >> 16) / 65535.0f; };
        for (int k = 0; k < 3000; ++k) {
            if (k % 7 == 0) tok(t, 0x066, {k / 7 % 3 != 0});  // depth test
            if (k % 11 == 0) tok(t, 0x065, {k / 11 % 2 != 0});  // blending
            if (k % 13 == 0) tok(t, 0x03B, {k / 13 % 2 ? 1u : 0u, 1, 1, 1});  // colour mask
            if (k % 1100 == 1099) tok(t, 0x04A);  // a clear in between
            const float x = unit() * 2 - 1, y = unit() * 2 - 1, size = k % 50 ? 0.08f : 0.9f;
            tok(t, 0x01A);
            for (int i = 0; i < 3; ++i) {
                tok(t, 0x002, {fbits(unit()), fbits(unit()), fbits(unit()), fbits(unit())});
                vertex(t, x + (unit() - 0.5f) * size, y + (unit() - 0.5f) * size, unit() * 2 - 1);
            }
            tok(t, 0x024);
            if (one_by_one) gl_pixel(t, 0, 0);
        }
    };
    Rig batched, single;
    draw(batched, false);
    draw(single, true);
    unsigned drawn = 0, wrong = 0;
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            const u32 v = gl_pixel(single, x, y);
            drawn += v != 0;
            wrong += v != gl_pixel(batched, x, y);
        }
    CHECK(drawn > kSize * kSize / 4);
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(batched.board.pixels_drawn(), single.board.pixels_drawn());
}

// State set between triangles takes hold for the next one, though nothing
// has been drawn yet.
TEST(impact_gl_state_between_batched_triangles_takes_hold) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    auto quad = [&](float r, float g, float b) {
        tok(t, 0x01D);
        colour(t, r, g, b);
        vertex(t, -1, -1), vertex(t, 1, -1), vertex(t, 1, 1), vertex(t, -1, 1);
        tok(t, 0x027);
    };
    quad(1, 0, 0);
    tok(t, 0x039, {0, 31, 0, 63});  // scissor: the left half
    tok(t, 0x06E, {1});
    quad(0, 1, 0);
    tok(t, 0x06E, {0});
    tok(t, 0x065, {1});
    tok(t, 0x03F, {1, 1});  // added
    quad(0, 0, 1);
    CHECK_EQ(gl_pixel(t, 10, 10), 0xFFFF00u);
    CHECK_EQ(gl_pixel(t, 50, 10), 0xFF00FFu);
}

// Depth: with the test on (LESS), the nearer of two overlapping triangles
// wins whatever the order; the clear sets the buffer to its value.
TEST(impact_gl_depth_test_keeps_the_nearer_surface) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x0BC, {0xFFFFFF});  // CLEAR_DEPTH
    tok(t, 0x04A);              // clear the depth buffer
    tok(t, 0x066, {1});         // depth test on
    auto quad = [&](float z, float r, float g) {
        tok(t, 0x01D);  // BEGIN_QUADS
        colour(t, r, g, 0);
        vertex(t, -1, -1, z), vertex(t, 1, -1, z), vertex(t, 1, 1, z), vertex(t, -1, 1, z);
        tok(t, 0x027);
    };
    quad(-0.5f, 1, 0);  // near, red
    quad(0.5f, 0, 1);   // far, green: hidden
    CHECK_EQ(gl_pixel(t, 30, 30), 0x0000FFu);
    tok(t, 0x0BA, {fbits(0), fbits(0), fbits(1), fbits(1)});  // CLEAR_COLOR blue
    tok(t, 0x015);                                            // glClear's colour part
    CHECK_EQ(gl_pixel(t, 30, 30), 0xFF0000u);
    CHECK_EQ(t.board.pixel_word(0x240, 100 + 64, 200) & 0xFFFFFF, 0u);  // the clear keeps to the window
}

// The greatest depth is the farthest there is, not the nearest: what lies
// there hides nothing that comes after; with the stencil test on, which takes
// another way, too.
TEST(impact_gl_greatest_depth_is_the_farthest) {
    for (const u32 stencil : {0u, 1u}) {
        Rig t;
        gl_context(t, 0x1000, true);
        gl_rgb24(t);
        tok(t, 0x0BC, {0xFFFFFF});
        tok(t, 0x04A);
        tok(t, 0x066, {1});
        tok(t, 0x06F, {stencil});
        auto quad = [&](float z, float r, float g, float b) {
            tok(t, 0x01D);
            colour(t, r, g, b);
            vertex(t, -1, -1, z), vertex(t, 1, -1, z), vertex(t, 1, 1, z), vertex(t, -1, 1, z);
            tok(t, 0x027);
        };
        tok(t, 0x043, {3});  // LEQUAL
        quad(1, 0, 1, 0);
        CHECK_EQ(gl_pixel(t, 30, 30), 0x00FF00u);
        quad(0.5f, 0, 0, 1);
        unsigned hidden = 0;
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) hidden += gl_pixel(t, x, y) != 0xFF0000u;
        CHECK_EQ(hidden, 0u);
    }
}

// The host's graphics card draws the picture the processor does (a card may
// round a colour the other way now and then), with triangles, lines, points
// and clears in one another's order, and the board's own drawing and reading
// in between. Without a card that can there is nothing to test.
TEST(impact_gl_on_the_graphics_card_is_the_same) {
    constexpr int kSize = 256;
    Rig cpu, card;
    std::string error;
    if (!card.board.use_gpu(error)) {
        std::printf("  (skipped: %s)\n", error.c_str());
        return;
    }
    auto draw = [&](Rig& t) {
        t.console_setup();
        t.fill(90, 600, 300, 300, 0x203040);  // where the window will be
        gl_context(t, 0x1000, true, 100, 200, kSize, kSize);
        gl_rgb24(t, kSize, kSize);
        tok(t, 0x0BC, {0xFFFFFF});
        tok(t, 0x04A);
        tok(t, 0x03F, {0x302, 0x303});
        u32 seed = 11;
        auto unit = [&] { return seed = seed * 1664525u + 1013904223u, static_cast<float>(seed >> 16) / 65535.0f; };
        for (int k = 0; k < 2500; ++k) {
            if (k % 7 == 0) tok(t, 0x066, {k / 7 % 3 != 0});
            if (k % 11 == 0) tok(t, 0x065, {k / 11 % 2 != 0});
            if (k % 17 == 0) tok(t, 0x069, {k / 17 % 2 != 0}), tok(t, 0x06C, {k / 17 % 2 != 0});  // smooth lines, points
            if (k % 19 == 0) tok(t, 0x045, {fbits(1 + 4 * unit())}), tok(t, 0x04D, {fbits(1 + 9 * unit())});
            if (k % 1100 == 1099) tok(t, 0x04A);
            if (k == 700) tok(t, 0x0BA, {fbits(0.2f), fbits(0.4f), fbits(0), fbits(1)}), tok(t, 0x015);
            if (k % 600 == 599) gl_pixel(t, k % kSize, 100);  // looked at in between
            const float x = unit() * 2 - 1, y = unit() * 2 - 1, size = k % 50 ? 0.12f : 1.2f;
            const u32 kind = k % 5 == 1 ? 1 : k % 5 == 2 ? 0 : 4;  // a line, a point, triangles
            tok(t, 0x016 + kind);
            for (u32 i = 0; i < (kind == 4 ? 3 : kind + 1); ++i) {
                tok(t, 0x002, {fbits(unit()), fbits(unit()), fbits(unit()), fbits(unit())});
                vertex(t, x + (unit() - 0.5f) * size, y + (unit() - 0.5f) * size, unit() * 2 - 1);
            }
            tok(t, 0x020 + kind);
        }
        t.console_setup();
        t.fill(200, 700, 50, 40, 0x00FFFF);  // the X server draws over it
    };
    draw(cpu), draw(card);
    CHECK(card.board.gpu_in_use());
    std::vector<u32> a, b;
    unsigned width = 0, height = 0;
    CHECK(cpu.board.render(a, width, height));
    CHECK(card.board.render(b, width, height));
    unsigned drawn = 0, differ = 0, far = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        drawn += (a[i] & 0xFFFFFF) != 0;
        if (a[i] == b[i]) continue;
        ++differ;
        for (int s = 0; s < 24; s += 8) far += std::abs(static_cast<int>(a[i] >> s & 0xFF) - static_cast<int>(b[i] >> s & 0xFF)) > 2;
    }
    CHECK(drawn > kSize * kSize);
    CHECK(differ < 60);
    CHECK(far < 20);
    // Nothing drawn since: the same again, and so after a reset.
    CHECK(card.board.render(b, width, height));
    card.board.reset(), cpu.board.reset();
    CHECK(card.board.render(b, width, height) && cpu.board.render(a, width, height));
    CHECK(a == b);
}

// SCHEDULE_SWAP raises command-processor flag 0 (bit 10); a state readback
// (0xA2) answers in GE readback low and raises flag 17.
// glPolygonOffset (0xE7: factor, units, 1.1) with GL_POLYGON_OFFSET_FILL
// (bit 0 of 0xE8): a second quad at the same depth passes LESS once pulled
// nearer, and fails without the offset.
TEST(impact_gl_polygon_offset_pulls_a_coplanar_quad_nearer) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x0BC, {0xFFFFFF});
    tok(t, 0x04A);
    tok(t, 0x066, {1});
    auto quad = [&](float r, float g, float b) {
        tok(t, 0x01D);
        colour(t, r, g, b);
        vertex(t, -1, -1, 0), vertex(t, 1, -1, 0), vertex(t, 1, 1, 0), vertex(t, -1, 1, 0);
        tok(t, 0x027);
    };
    quad(1, 0, 0);
    tok(t, 0x0E7, {fbits(0), fbits(-2), fbits(1.1f)});
    quad(0, 1, 0);  // offset off: hidden
    CHECK_EQ(gl_pixel(t, 30, 30), 0x0000FFu);
    tok(t, 0x0E8, {2});  // lines only
    quad(0, 1, 0);
    CHECK_EQ(gl_pixel(t, 30, 30), 0x0000FFu);
    tok(t, 0x0E8, {1});  // fill
    quad(0, 1, 0);
    CHECK_EQ(gl_pixel(t, 30, 30), 0x00FF00u);
    tok(t, 0x0E7, {fbits(0), fbits(2), fbits(1.1f)});  // pushed away again
    quad(0, 0, 1);
    CHECK_EQ(gl_pixel(t, 30, 30), 0x00FF00u);
}

// Edge flags (0x0F true, 0x10 false): in line and point polygon modes a
// separate triangle's edge is drawn only when the vertex starting it was
// flagged; strips draw every edge.
TEST(impact_gl_edge_flags_hide_polygon_edges) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    auto lit = [&](int x, int y) {  // anything drawn at (x, y) or next to it
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (gl_pixel(t, x + dx, y + dy)) return true;
        return false;
    };
    auto diagonal = [&] {  // the edge from (48, 16) to (16, 48)
        for (int x = 22; x <= 42; ++x)
            if (lit(x, 64 - x)) return true;
        return false;
    };
    auto triangle = [&](u32 begin, u32 end) {
        tok(t, begin);
        colour(t, 1, 1, 1);
        tok(t, 0x00F), vertex(t, -0.5f, -0.5f);
        tok(t, 0x010), vertex(t, 0.5f, -0.5f);
        tok(t, 0x00F), vertex(t, -0.5f, 0.5f);
        tok(t, end);
    };
    tok(t, 0x0A8, {0x408, 0x1B01});  // POLYGON_MODE: both faces, lines
    triangle(0x01A, 0x024);          // triangles
    CHECK(lit(32, 16));               // from the first vertex
    CHECK(lit(16, 32));               // from the third
    CHECK(!diagonal());               // from the second, unflagged
    triangle(0x01B, 0x025);          // a strip
    CHECK(diagonal());
    tok(t, 0x0BA, {fbits(0), fbits(0), fbits(0), fbits(0)});
    tok(t, 0x015);
    CHECK(!lit(48, 16));
    tok(t, 0x04D, {fbits(3)});
    tok(t, 0x0A8, {0x408, 0x1B00});  // points
    triangle(0x01A, 0x024);
    CHECK(lit(16, 16));
    CHECK(lit(16, 48));
    CHECK(!lit(48, 16));
}

// Antialiased points and lines: coverage scales alpha, so with
// SRC_ALPHA / ONE_MINUS_SRC_ALPHA blending the inside is solid and the
// edges partly drawn; aliased ones stay square and hard.
TEST(impact_gl_smooth_points_and_lines_blend_their_edges) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x03F, {0x302, 0x303});
    tok(t, 0x065, {1});
    tok(t, 0x04D, {fbits(8)});  // point size 8
    tok(t, 0x06C, {1});         // GL_POINT_SMOOTH
    tok(t, 0x016);
    colour(t, 1, 1, 1);
    vertex(t, -0.5f, -0.5f);    // window (16, 16)
    tok(t, 0x020);
    CHECK_EQ(gl_pixel(t, 15, 15), 0xFFFFFFu);
    CHECK_EQ(gl_pixel(t, 12, 12), 0u);  // the square's corner is outside the disc
    const u32 edge = gl_pixel(t, 12, 13) & 0xFF;
    CHECK(edge > 0 && edge < 0xFF);
    tok(t, 0x06C, {0});
    tok(t, 0x016);
    vertex(t, 0.5f, -0.5f);     // window (48, 16): a hard 8 x 8 square
    tok(t, 0x020);
    CHECK_EQ(gl_pixel(t, 44, 12), 0xFFFFFFu);
    CHECK_EQ(gl_pixel(t, 51, 19), 0xFFFFFFu);
    CHECK_EQ(gl_pixel(t, 52, 19), 0u);
    tok(t, 0x069, {1});         // GL_LINE_SMOOTH
    tok(t, 0x045, {fbits(3)});  // width 3
    tok(t, 0x017);
    vertex(t, -1, 0.5f), vertex(t, 1, 0.5f);  // along y = 48
    tok(t, 0x021);
    CHECK_EQ(gl_pixel(t, 30, 48), 0xFFFFFFu);
    CHECK_EQ(gl_pixel(t, 30, 47), 0xFFFFFFu);
    const u32 side = gl_pixel(t, 30, 49) & 0xFF;  // centre 48.0 + 1.5: half of row 49
    CHECK(side > 0x40 && side < 0xC0);
    CHECK_EQ(gl_pixel(t, 30, 50), 0u);
}

TEST(impact_gl_swap_flag_and_state_readback) {
    Rig t;
    gl_context(t, 0x1000, true);
    t.w(kFlagClear, ~0u);
    tok(t, 0x037);
    CHECK(t.r(kFlagSet) & (1u << 10));
    colour(t, 0.25f, 0.5f, 0.75f);
    tok(t, 0x0A2, {5, 1, 1});  // the current colour's green
    CHECK(t.r(kFlagSet) & (1u << 17));
    CHECK_EQ(t.r(0x70014), fbits(0.5f));
    tok(t, 0x0A2, {0x1FC, 1, 1});  // dither on by default (glFinish reads it)
    CHECK_EQ(t.r(0x70014) & 1u, 1u);
}

// Each context keeps its GL state across switches (the GE saves it into the
// context's ERAM slot), and a first load starts from OpenGL's initial state.
TEST(impact_gl_state_follows_its_context) {
    Rig t;
    gl_context(t, 0x1000, true);
    colour(t, 0.25f, 0, 0);
    gl_context(t, 0x3000, true);
    tok(t, 0x0A2, {4, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(1.0f));  // B's colour: the initial white
    colour(t, 0.75f, 0, 0);
    gl_context(t, 0x1000, false);
    tok(t, 0x0A2, {4, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(0.25f));
    gl_context(t, 0x3000, false);
    tok(t, 0x0A2, {4, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(0.75f));
}

// ERAM pass-through: words the kernel writes into a slot (restoring an
// evicted context) are what that slot loads.
TEST(impact_gl_eram_write_restores_a_context_record) {
    Rig t;
    gl_context(t, 0x1000, true);
    colour(t, 0.5f, 0, 0);
    gl_context(t, 0x3000, true);  // A's record is now in its slot
    gl_context(t, 0x1000, false);
    tok(t, 0x0A2, {4, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(0.5f));
    // An ERAM write of zeros over slot 0x1000 leaves a record that starts
    // afresh when the slot is next loaded.
    gl_context(t, 0x3000, false);
    tok(t, 0x0FD, {16});
    t.w(kFifo, 0x80000000u | 64);  // 64 bytes of pixel data: 16 zero words
    for (unsigned i = 0; i < 16; ++i) t.w(kFifo, 0);
    tok(t, 0x0FB, {0x1000, 16});
    tok(t, 0x0FA);
    gl_context(t, 0x1000, false);
    tok(t, 0x0A2, {4, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(1.0f));
}

// glBitmap: set bits drawn in the raster colour at the raster position,
// rows bottom first, then the raster position moves.
TEST(impact_gl_bitmap_draws_at_the_raster_position) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    colour(t, 0, 1, 0);
    tok(t, 0x038, {fbits(-1), fbits(-1), fbits(0), fbits(1)});  // RASTER_POS4F: the window's corner
    tok(t, 0x094, {0, 8, 2, fbits(0), fbits(0), fbits(8), fbits(0), 1});  // 8 x 2, move 8 right, one data word
    t.w(kFifo, 0x80000000u | 2);  // the rows: 11110000, 00001111
    t.w(kFifo, 0xF00F0000u);
    t.w(kFifo, 0);
    CHECK_EQ(gl_pixel(t, 0, 0), 0x00FF00u);
    CHECK_EQ(gl_pixel(t, 4, 0), 0u);
    CHECK_EQ(gl_pixel(t, 4, 1), 0x00FF00u);
    CHECK_EQ(gl_pixel(t, 0, 1), 0u);
    tok(t, 0x0A2, {0x2CD, 1, 1});  // the raster position moved 8 right
    CHECK_EQ(t.r(0x70014), fbits(8 + 49151.5f));
}

// glDrawPixels(GL_RGBA, GL_UNSIGNED_BYTE) as IRIX 6.5's libGLcore sends it:
// the transfer mode in a register list, the GE pixel pipeline (int to float,
// colour matrix, clamp, pipe control: entry points from this release's
// microcode, its ERAM state 0x20 below 6.5.22's), the image rectangle, then
// SEND_PIXELS and the rows.
TEST(impact_gl_draw_pixels_through_the_pipeline) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x038, {fbits(0), fbits(0), fbits(0), fbits(1)});  // raster position: the window's centre (32, 32)
    auto block = [&](u32 token, u32 addr, std::initializer_list<u32> v) {
        std::vector<u32> d = {1, 2, static_cast<u32>(4 * v.size()), addr, 0, 2, static_cast<u32>(v.size())};
        d.insert(d.end(), v);
        t.w(kFifo, (token << 8) | static_cast<u32>(4 * d.size()));
        for (u32 x : d) t.w(kFifo, x);
    };
    tok(t, 0x07F, {1, 2});  // RSS_REG_SET (one pair), the pairs as pixel data
    t.w(kFifo, 0x80000000u | 8);
    t.w(kFifo, 0x159), t.w(kFifo, 0xC00080);  // XFRMODE: RGBA bytes, red first
    block(0x080, 0x13B, {0x1F43, 0, 0x3E5D, 0xCE5, 0x1569, 0x1B4, 0x3525, 0xD47});  // the program
    block(0x0CD, 0xCE5, {0x34, 0x4064, 0x50C, 2, 4, fbits(1.0f / 255)});
    block(0x080, 0x1B4, {6, 4, 0, 0x50C, 0x50C});
    block(0x0CD, 0xD47, {0x50C, 0x1A000, 0x50C, 2, 4, fbits(255), fbits(255), fbits(255), fbits(255), fbits(255), fbits(255),
                         fbits(255), fbits(255), fbits(255), fbits(255), fbits(255), fbits(255)});
    block(0x0CD, 0xD88, {0, 0, 1, 0, 0x10002});  // the rectangle: 2 x 1 from the raster position
    block(0x0CD, 0xD97, {0, 0, 0, 0, 1, 0});     // host elements: unsigned bytes
    tok(t, 0x08D, {2, 0, 0, 1, 0, 1, 0x49C0, 0});  // SEND_PIXELS: one row of two words, drawn
    t.w(kFifo, 0x80000000u | 8);
    t.w(kFifo, 0x11223344u);  // RGBA
    t.w(kFifo, 0xAABBCCFFu);
    CHECK_EQ(gl_pixel(t, 32, 32), 0x332211u);
    CHECK_EQ(gl_pixel(t, 33, 32), 0xCCBBAAu);
}

// The same from IRIX 5.3, whose shorter microcode has its routines, its
// pixel state and its state words at other addresses: the image rectangle is
// a command of its own and SEND_PIXELS brings the element type. Buffers are
// named one at a time, and the colour mask is a word for each component.
TEST(impact_gl_as_irix53_sends_it) {
    Rig t;
    t.w(0x50044, 0x200003);  // the fourth line of the engine's microcode: its jump tells whose it is
    for (u32 v : {0x80F823CBu, 0xF20007C8u, 0x77u}) t.w(0x50040, v);
    t.w(0x50044, 0x40000);  // execution control: start
    t.w(0x50040, 1);
    if (t.r(kFlagSet) & (1u << 17)) t.w(kFlagClear, 1u << 17), t.r(0x70014);
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    auto block = [&](u32 token, u32 addr, std::initializer_list<u32> v) {
        std::vector<u32> d = {1, 2, static_cast<u32>(4 * v.size()), addr, 0, 0, static_cast<u32>(v.size())};
        d.insert(d.end(), v);
        t.w(kFifo, (token << 8) | static_cast<u32>(4 * d.size()));
        for (u32 x : d) t.w(kFifo, x);
    };
    auto image = [&](bool from_raster) {
        tok(t, 0x07F, {1, 2});
        t.w(kFifo, 0x80000000u | 8);
        t.w(kFifo, 0x159), t.w(kFifo, 0xC00081);  // XFRMODE: RGBA, 16 bits each, red first
        block(0x0CD, 0xCC5, {0x44, 0x4064, 0x50C, 1, 8, fbits(1.0f / 65535)});
        block(0x080, 0x1BC, {0, 0x50C, 0x50C, 4, 0});
        block(0x0CD, 0xD27, {0x50C, 0x1A000, 0x50C, 1, 8, fbits(65535), fbits(65535), fbits(65535), fbits(65535),
                             fbits(65535), fbits(65535), fbits(65535), fbits(65535), fbits(65535), fbits(65535),
                             fbits(65535), fbits(65535)});
        block(0x080, 0x13B, {0x1E86, 0, 0x1259, 0xCC5, 0x156E, 0x1BC, 0x31CD, 0xD27});  // the program
        tok(t, 0x087, {0, 0, 1, 0, 0x18, 0x4001, 2, 1, from_raster ? 1u : 0u, 0, 0});   // 2 x 1
        tok(t, 0x08D, {0, 0, 0, 0, 3, 0, 4, 0, 0, 1, 0, 0x18});
        t.w(kFifo, 0x80000000u | 16);
        for (u32 v : {0x11112222u, 0x33334444u, 0xAAAABBBBu, 0xCCCCFFFFu}) t.w(kFifo, v);
    };
    tok(t, 0x038, {fbits(0), fbits(0), fbits(0), fbits(1)});  // raster position: the window's centre (32, 32)
    image(true);
    CHECK_EQ(gl_pixel(t, 32, 32), 0x332211u);
    CHECK_EQ(gl_pixel(t, 33, 32), 0xCCBBAAu);
    image(false);  // (an image read or copied counts from the window's corner)
    CHECK_EQ(gl_pixel(t, 0, 0), 0x332211u);
    CHECK_EQ(gl_pixel(t, 1, 0), 0xCCBBAAu);

    auto state = [&](u32 address) {
        t.w(kFlagClear, 1u << 17);
        tok(t, 0x0A2, {address, 1, 1});
        return t.r(0x70014);
    };
    CHECK_EQ(state(0x291), 0u);                    // no error
    CHECK_EQ(state(0x2B9), fbits(32 + 49151.5f));  // the raster position
    tok(t, 0x03B, {0xFFFFFFFF, 0, 0xFFFFFFFF, 0});  // COLOR_MASK: red and blue
    CHECK_EQ(state(0x236), 0x492492u | 0x924924u);

    tok(t, 0x03B, {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF});
    // glCopyPixels: two pixels from the corner to the raster position and one on.
    tok(t, 0x08E, {0, 0, 0, 0, 1, 0, 2, 0, 0, 1, 0x22, 0, 0x99, 0, 0, 0, 0, 5, 0x18, 0xC10080, 0x4009, 1, 0, 1, 1, 0, 0, 2, 0x18, 0xC10080, 0x4001, 1, 0, 1});
    CHECK_EQ(gl_pixel(t, 33, 32), 0x332211u);
    CHECK_EQ(gl_pixel(t, 34, 32), 0xCCBBAAu);

    // The same with two GEs, each with one of the two words.
    tok(t, 0x08E, {0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0x22, 0, 0x99, 0, 0, 0, 0, 5, 0x18, 0xC10080, 0x4009, 1, 0, 1, 0, 0, 0, 2, 0x18, 0xC10080, 0x4001, 1, 0, 1});
    CHECK_EQ(gl_pixel(t, 32, 32), 0x332211u);
    CHECK_EQ(gl_pixel(t, 33, 32), 0xCCBBAAu);

    // The library names the window's pages: front and back stay apart.
    tok(t, 0x07C, {2, 7});
    t.w(kFifo, 0x80000000u | 28);  // (the fill mode draws into B and reads it)
    for (u32 v : {0x0C000161u, 0x0C412203u, 0x1FAu, 0x0C00016Du, 0xC8240u, 0x248u, 0x111u}) t.w(kFifo, v);
    colour(t, 1, 0, 0);
    tok(t, 0x0BA, {fbits(1), fbits(0), fbits(0), fbits(1)});
    tok(t, 0x04C, {});
    tok(t, 0x049, {1, 0});
    CHECK_EQ(gl_pixel(t, 32, 32), 0x332211u);
}

// An image by DMA whose rows end within a word: one pixel of three bytes a
// row, each row filling a whole word.
TEST(impact_gl_image_dma_rows_fill_whole_words) {
    Rig t;
    std::vector<u8> ram(1u << 20);
    Bus bus;
    bus.map_ram(0, ram.size(), ram.data());
    t.board.set_bus(&bus);
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x038, {fbits(0), fbits(0), fbits(0), fbits(1)});  // raster position: the window's centre (32, 32)
    tok(t, 0x07F, {1, 2});
    t.w(kFifo, 0x80000000u | 8);
    t.w(kFifo, 0x159), t.w(kFifo, 0xC00070);  // XFRMODE: RGB bytes, red first
    tok(t, 0x0CD, {1, 2, 20, 0xD88, 0, 2, 5, 0, 0, 1, 0, 0x30001});  // the rectangle: 1 x 3
    store_be<u32>(&ram[0x10000], 0x20);  // pool 1's page 0 -> frame 0x20
    const u8 rows[3][3] = {{0x11, 0x22, 0x33}, {0x44, 0x55, 0x66}, {0x77, 0x88, 0x99}};
    for (unsigned r = 0; r < 3; ++r) std::copy(rows[r], rows[r] + 3, &ram[0x20000 + 0x102 * r]);
    dma_reg(t, 0x22, 0), dma_reg(t, 0x23, 0x10000);
    dma_reg(t, 0x00, 0x80000000);
    dma_reg(t, 0x04, 0x102);  // stride
    dma_reg(t, 0x05, 0), dma_reg(t, 0x06, 0);
    dma_reg(t, 0x07, 3);  // three lines
    dma_reg(t, 0x08, 3);  // of three bytes
    tok(t, 0x08D, {1, 0, 0, 3, 0, 1, 0x49C0, 0});  // SEND_PIXELS: three rows of a word, drawn
    dma_reg(t, 0x0B, 0x3);
    CHECK_EQ(gl_pixel(t, 32, 32), 0x332211u);
    CHECK_EQ(gl_pixel(t, 32, 33), 0x665544u);
    CHECK_EQ(gl_pixel(t, 32, 34), 0x998877u);
}

// A display list: a jump from the FIFO runs segments from host memory
// through the display-list page table; a segment's link (a push of a
// return segment and a jump to a called one; a return) runs after its
// body, and the FIFO resumes when no segment is left.
TEST(impact_display_list_runs_segments_and_returns) {
    Rig t;
    std::vector<u8> ram(1u << 20);
    Bus bus;
    bus.map_ram(0, ram.size(), ram.data());
    t.board.set_bus(&bus);
    gl_context(t, 0x1000, true);
    store_be<u32>(&ram[0x10000], 0x20);  // display-list page 0 -> frame 0x20
    std::size_t at = 0x20000;
    auto put = [&](u32 w) { store_be<u32>(&ram[at], w), at += 4; };
    // Segment A at 0: link (push C at 0x200, jump to B at 0x100), then COLOR4F 0.25.
    put((0x837u << 8) | 8), put(0x200), put(5);
    put((0x80Cu << 8) | 8), put(0x100), put(8);
    put((0x002u << 8) | 16), put(fbits(0.25f)), put(0), put(0), put(fbits(1));
    // Segment B: link (return: to the pushed segment), a COLOR4F 0.5.
    at = 0x20100;
    put((0x839u << 8) | 8), put(0), put(0);
    put((0x002u << 8) | 16), put(fbits(0.5f)), put(fbits(0.75f)), put(0), put(fbits(1));
    // Segment C: green 0.125.
    at = 0x20200;
    put((0x002u << 8) | 16), put(fbits(0.5f)), put(fbits(0.125f)), put(0), put(fbits(1));
    auto dma8 = [&](u32 reg, u32 hi, u32 lo) {
        t.w(kFifo, ((0x800u | reg) << 8) | 8);
        t.w(kFifo, hi);
        t.w(kFifo, lo);
    };
    dma8(0x28, 0, 0x10000);  // the display-list page table
    dma8(0x0C, 0, 11);       // jump to A (11 words)
    tok(t, 0x0A2, {5, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(0.125f));  // C ran last
    tok(t, 0x0A2, {4, 1, 1});
    CHECK_EQ(t.r(0x70014), fbits(0.5f));
}

// A texture image through the texture loader, then a quad drawn with it:
// texture registers from a register list and the indexed shadow token,
// the destination page and the sub-image from the GE pixel state, the
// texels by SEND_PIXELS with a texture-load routine; nearest sampling
// modulates the (white) fragment colour. Pages are relative to the
// context's TRAM base.
TEST(impact_gl_texture_load_and_textured_quad) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    auto block = [&](u32 addr, std::initializer_list<u32> v) {
        std::vector<u32> d = {1, 2, static_cast<u32>(4 * v.size()), addr, 0, 2, static_cast<u32>(v.size())};
        d.insert(d.end(), v);
        t.w(kFifo, (0x0CDu << 8) | static_cast<u32>(4 * d.size()));
        for (u32 x : d) t.w(kFifo, x);
    };
    auto triples = [&](std::initializer_list<u32> v) {  // RSS_REG_SHADOW: (register, value, shadow) as pixel data
        tok(t, 0x07C, {1, 4});
        std::vector<u32> d(v);
        if (d.size() & 1) d.push_back(0);
        t.w(kFifo, 0x80000000u | static_cast<u32>(4 * d.size()));
        for (u32 x : d) t.w(kFifo, x);
    };
    // TL_MODE: four 8-bit components; TL_SPEC: 2 x 2; TEXMODE1: on,
    // modulate, RGBA; TEXMODE2: 8-bit, nearest; TXSIZE 2 x 2; TXADDR 0.
    triples({0x1A1, 0x34E26, 0x27E, 0x1A2, 0x110, 0x280, 0x111, 0x819, 0x1F8, 0x180, 0x4, 0x262, 0x181, 0x11, 0x264,
             0x190, 0, 0xBA6});
    tok(t, 0x0EC, {0xBA6, 0xBA7, 0x191, 3});  // TXMIPMAP[0]: page 3
    tok(t, 0x07F, {1, 2});
    t.w(kFifo, 0x80000000u | 8);
    t.w(kFifo, 0x159), t.w(kFifo, 0xC00080);  // XFRMODE: RGBA bytes
    block(0xD88, {0, 0, 2, 2, 0x20002});          // the sub-image: 2 x 2 at (0, 0)
    block(0xD91, {2, 0, 0, 3, 4, 0});             // level 0 at page 3, border page 4
    block(0xCEA, {fbits(1.0f / 255)});            // 8-bit components
    tok(t, 0x08D, {2, 0, 0, 2, 0, 1, 0x5114, 0});  // SEND_PIXELS: two rows of two texels, a texture load
    t.w(kFifo, 0x80000000u | 16);
    for (u32 x : {0xFF0000FFu, 0x00FF00FFu, 0x0000FFFFu, 0xFFFFFFFFu}) t.w(kFifo, x);
    tok(t, 0x00B);  // TEX_ON
    tok(t, 0x01D);  // BEGIN_QUADS
    colour(t, 1, 1, 1);
    auto tc = [&](float s, float u) { tok(t, 0x008, {fbits(s), fbits(u)}); };
    tc(0, 0), vertex(t, -1, -1);
    tc(1, 0), vertex(t, 1, -1);
    tc(1, 1), vertex(t, 1, 1);
    tc(0, 1), vertex(t, -1, 1);
    tok(t, 0x027);
    CHECK_EQ(gl_pixel(t, 10, 10), 0x0000FFu);  // red (R in bits 7:0)
    CHECK_EQ(gl_pixel(t, 50, 10), 0x00FF00u);
    CHECK_EQ(gl_pixel(t, 10, 50), 0xFF0000u);
    CHECK_EQ(gl_pixel(t, 50, 50), 0xFFFFFFu);
    // TEX_BASE (0xEB): the context moved to TRAM page 0x20. The same
    // relative page now holds other texels, and the first ones are still
    // there at base 0.
    tok(t, 0x0EB, {0x20});
    tok(t, 0x08D, {2, 0, 0, 2, 0, 1, 0x5114, 0});
    t.w(kFifo, 0x80000000u | 16);
    for (int k = 0; k < 4; ++k) t.w(kFifo, 0x808080FFu);
    // Notes with no texture base in them leave it where it is.
    for (u32 c : {0x001u, 0x006u, 0x096u, 0x097u, 0x0F2u, 0x102u}) tok(t, c);
    tok(t, 0x08C, {1});
    tok(t, 0x01D);
    colour(t, 1, 1, 1);
    tc(0, 0), vertex(t, -1, -1), tc(1, 0), vertex(t, 1, -1), tc(1, 1), vertex(t, 1, 1), tc(0, 1), vertex(t, -1, 1);
    tok(t, 0x027);
    CHECK_EQ(gl_pixel(t, 10, 10), 0x808080u);
    tok(t, 0x0EB, {0});
    tok(t, 0x01D);
    tc(0, 0), vertex(t, -1, -1), tc(1, 0), vertex(t, 1, -1), tc(1, 1), vertex(t, 1, 1), tc(0, 1), vertex(t, -1, 1);
    tok(t, 0x027);
    CHECK_EQ(gl_pixel(t, 10, 10), 0x0000FFu);
    tok(t, 0x00C);  // TEX_OFF: untextured again
    tok(t, 0x01D);
    colour(t, 0, 1, 0);
    vertex(t, -1, -1), vertex(t, 1, -1), vertex(t, 1, 1), vertex(t, -1, 1);
    tok(t, 0x027);
    CHECK_EQ(gl_pixel(t, 10, 10), 0x00FF00u);
}

// libGLcore's restore of saved TRAM: XFRCONTROL to the texture side (5:
// DMA, texture) arms the loader, and host DMA bytes become texels of the
// level TL_SPEC describes, as one stream (here 2 x 2 in one DMA line), at
// TL_MIPMAP's page past the context's TRAM base. The save reads them back.
TEST(impact_texture_load_by_host_dma) {
    Rig t;
    std::vector<u8> ram(1u << 20);
    Bus bus;
    bus.map_ram(0, ram.size(), ram.data());
    t.board.set_bus(&bus);
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x0EB, {0x10});  // TEX_BASE
    store_be<u32>(&ram[0x10000], 0x20);
    const u32 texels[4] = {0xFF0000FFu, 0x00FF00FFu, 0x0000FFFFu, 0xFFFFFFFFu};
    for (u32 i = 0; i < 4; ++i) store_be<u32>(&ram[0x20000 + 4 * i], texels[i]);
    t.reg(0x1A1, 0x34E26);  // TL_MODE: RGBA, 8-bit
    t.reg(0x1A2, 0x110);    // TL_SPEC: 2 x 2
    t.reg(0x1A4, 3);        // TL_MIPMAP: page 3 (TRAM page 0x13)
    t.reg(0x1A5, 4);
    t.reg(0x1AB, 0);
    t.reg(0x1AC, 0);
    t.reg(0x159, 0xC00080);  // XFRMODE: RGBA bytes
    t.reg(0x102, 5);         // XFRCONTROL: DMA to the texture side
    dma_reg(t, 0x22, 0);
    dma_reg(t, 0x23, 0x10000);
    dma_reg(t, 0x00, 0x80000000);
    dma_reg(t, 0x04, 16);
    dma_reg(t, 0x05, 0);
    dma_reg(t, 0x06, 0);
    dma_reg(t, 0x07, 1);
    dma_reg(t, 0x08, 16);
    dma_reg(t, 0x0B, 0x3);  // run, pool 1, host to board
    t.reg(0x102, 0);
    // Sample it: TEXMODE1 on, modulate, RGBA; TEXMODE2 8-bit nearest; TXSIZE 2 x 2; TXMIPMAP[0] page 3.
    tok(t, 0x07C, {1, 4});
    const u32 regs[] = {0x111, 0x819, 0x1F8, 0x180, 0x4, 0x262, 0x181, 0x11, 0x264, 0x190, 0, 0xBA6};
    t.w(kFifo, 0x80000000u | static_cast<u32>(sizeof regs));
    for (u32 x : regs) t.w(kFifo, x);
    tok(t, 0x0EC, {0xBA6, 0xBA7, 0x191, 3});
    tok(t, 0x00B);
    tok(t, 0x01D);
    colour(t, 1, 1, 1);
    auto tc = [&](float s, float u) { tok(t, 0x008, {fbits(s), fbits(u)}); };
    tc(0, 0), vertex(t, -1, -1), tc(1, 0), vertex(t, 1, -1), tc(1, 1), vertex(t, 1, 1), tc(0, 1), vertex(t, -1, 1);
    tok(t, 0x027);
    CHECK_EQ(gl_pixel(t, 10, 10), 0x0000FFu);
    CHECK_EQ(gl_pixel(t, 50, 10), 0x00FF00u);
    CHECK_EQ(gl_pixel(t, 10, 50), 0xFF0000u);
    CHECK_EQ(gl_pixel(t, 50, 50), 0xFFFFFFu);
    // Save and restore go through a view of whole pages as a level 64
    // texels wide (TL_SPEC / TXSIZE 64 x 8192): restore four texels to page
    // 7, then save them: a raw read of the sampler's pages (READ_TEXTURE_RAW:
    // rows, transfer mode, its raster start word) and the host's DMA read,
    // which runs at once with the texels waiting.
    t.reg(0x1A2, 0xD60);
    t.reg(0x1A4, 7);
    t.reg(0x102, 5);
    dma_reg(t, 0x0B, 0x3);
    t.reg(0x102, 0);
    tok(t, 0x07C, {1, 4});
    t.w(kFifo, 0x80000000u | 24);
    for (u32 x : {0x181u, 0xD6u, 0x264u, 0x190u, 0u, 0xBA6u}) t.w(kFifo, x);  // TXSIZE 64 x 8192, TXADDR 0
    tok(t, 0x0EC, {0xBA6, 0xBA7, 0x191, 7});
    tok(t, 0x0E5, {1, 0xC00080, 0x400D});
    dma_reg(t, 0x06, 0x100);
    dma_reg(t, 0x0B, 0xB);  // run, pool 1, board to host
    for (u32 i = 0; i < 4; ++i) CHECK_EQ(load_be<u32>(&ram[0x20100 + 4 * i]), texels[i]);
    // The kernel's restore (MgrasRestoreTexData): the loader registers by
    // RSS_REG_SET, then 0xD8 with the word count in 9-bit parts (4 words),
    // and the texels by host DMA into the GE; here to page 9.
    const u32 more[4] = {0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u};
    for (u32 i = 0; i < 4; ++i) store_be<u32>(&ram[0x20200 + 4 * i], more[i]);
    tok(t, 0x07F, {1, 2});
    t.w(kFifo, 0x80000000u | 32);
    for (u32 x : {0x1A1u, 0x34E26u, 0x1A2u, 0xD60u, 0x1A4u, 9u, 0x159u, 0xC00080u}) t.w(kFifo, x);
    tok(t, 0x0E3);
    tok(t, 0x0D8, {0, 0, 4});
    dma_reg(t, 0x06, 0x200);
    dma_reg(t, 0x0B, 0x3);
    tok(t, 0x07C, {1, 4});
    t.w(kFifo, 0x80000000u | 24);
    for (u32 x : {0x190u, 0u, 0xBA6u, 0x191u, 9u, 0xBA7u}) t.w(kFifo, x);  // TXADDR 0, TXMIPMAP[0] page 9
    tok(t, 0x0E5, {1, 0xC00080, 0x400D});
    dma_reg(t, 0x06, 0x300);
    dma_reg(t, 0x0B, 0xB);
    for (u32 i = 0; i < 4; ++i) CHECK_EQ(load_be<u32>(&ram[0x20300 + 4 * i]), more[i]);
}

// TRAM: small levels share a page without overlapping; clamped sampling
// outside a borderless texture reads the border colour; bilinear filtering
// at a texel corner averages its four neighbours; the environment's decal
// mode keeps the fragment's alpha.
TEST(impact_tram_levels_borders_and_filtering) {
    ImpactTram tram;
    GeTexLoad l;
    l.mode = 0x34E26;  // RGBA, 8-bit
    l.page = 2;
    auto load = [&](unsigned lg, u8 v) {
        l.spec = lg << 8 | lg << 4;
        const unsigned n = 1u << lg;
        std::vector<u8> row(4 * n, v);
        for (unsigned r = 0; r < n; ++r) tram.load_line(l, r, row.data(), n);
    };
    load(2, 0x40);  // 4 x 4
    load(1, 0x80);  // 2 x 2, same page
    GeTexture tx;
    tx.mode1 = 0x819;
    tx.mode2 = 0x4 | 1u << 11 | 1u << 12 | 1u << 16;  // 8-bit, clamp S and T, no border
    tx.bcolour_rg = 0xFFF;                            // border red 1
    tx.size = 0x22;
    tx.pages[0] = 2;
    CHECK(std::abs(tram.sample(tx, 0.5f, 0.5f, 0)[0] - 0x40 / 255.0f) < 1e-4f);
    tx.size = 0x11;
    CHECK(std::abs(tram.sample(tx, 0.5f, 0.5f, 0)[0] - 0x80 / 255.0f) < 1e-4f);
    CHECK_EQ(tram.texel(tx, 0, -1, 0)[0], 1.0f);  // outside: the border colour
    CHECK_EQ(tram.texel(tx, 0, -1, 0)[1], 0.0f);
    // A 2 x 2 checker of 0 and 1, sampled bilinearly at its centre.
    l.spec = 0x110;
    const u8 r0[8] = {0, 0, 0, 0, 255, 255, 255, 255}, r1[8] = {255, 255, 255, 255, 0, 0, 0, 0};
    tram.load_line(l, 0, r0, 2);
    tram.load_line(l, 1, r1, 2);
    tx.mode2 = 0x4 | 1u << 7;  // magnification linear, repeat
    CHECK(std::abs(tram.sample(tx, 0.5f, 0.5f, -1)[0] - 0.5f) < 1e-3f);
    // Read back: RGBA bytes, then the raw page view (64-texel rows).
    const auto row = tram.read_line(tx, 0x80, 1, 2);
    CHECK(row.size() == 8 && row[0] == 0xFF && row[3] == 0xFF && row[4] == 0);
    l.spec = 0x6D60;  // a 64 x 8192 view of the pages, as the texture manager restores them
    std::vector<u8> raw(64 * 4);
    for (unsigned k = 0; k < raw.size(); ++k) raw[k] = static_cast<u8>(k);
    l.page = 9;
    tram.load_line(l, 0, raw.data(), 64);
    tx.pages[0] = 9;
    CHECK(tram.read_raw(tx, 0x80, 0, 64) == raw);
    tx.mode1 = 0x819 | 1u << 1;  // decal
    const auto o = ImpactTram::environment(tx, {0.2f, 0.2f, 0.2f, 0.3f}, {1, 0, 0, 1});
    CHECK_EQ(o[0], 1.0f);
    CHECK_EQ(o[3], 0.3f);
}

// Mipmap levels in the pages IRIX gives them, on boards with 4 MB (16 KB
// pages) and 1 MB (4 KB): none may overwrite another, in a shared page or
// the next one. A saved page comes back as it was.
TEST(impact_tram_levels_keep_apart_as_irix_places_them) {
    struct Level {
        unsigned w, h, page, border_page;
    };
    struct Chain {
        bool small;
        u32 load, mode1, mode2;  // TL_MODE; TEXMODE1's and 2's components and depth
        std::vector<Level> levels;
    };
    const u32 rgba4 = 0x34E06, rgba8 = 0x34E26, one8 = 0x34E20;
    const std::vector<Chain> chains = {
        {false, rgba4, 0x819, 0, {{128, 128, 0, 2}, {64, 64, 3, 3}, {32, 32, 4, 4}, {16, 16, 4, 4}, {8, 8, 4, 4}, {4, 4, 4, 4}, {2, 2, 4, 4}, {1, 1, 4, 4}}},
        {false, rgba4, 0x819, 0, {{256, 64, 0, 2}, {128, 32, 3, 4}, {64, 16, 5, 5}, {32, 8, 6, 6}, {16, 4, 6, 6}, {8, 2, 6, 6}, {4, 1, 6, 6}}},
        {false, rgba8, 0x819, 4, {{128, 128, 0, 4}, {64, 64, 5, 6}, {32, 32, 7, 7}, {16, 16, 8, 8}, {8, 8, 8, 8}, {4, 4, 8, 8}, {2, 2, 8, 8}, {1, 1, 8, 8}}},
        {true, rgba4, 0x819, 0, {{256, 256, 0, 32}, {128, 128, 33, 41}, {64, 64, 42, 44}, {32, 32, 45, 45}, {16, 16, 46, 46}, {8, 8, 46, 46}, {4, 4, 46, 46}, {2, 2, 46, 46}, {1, 1, 46, 46}}},
        {true, rgba4, 0x819, 0, {{128, 64, 0, 4}, {64, 32, 5, 6}, {32, 16, 7, 7}, {16, 8, 8, 8}, {8, 4, 8, 8}, {4, 2, 8, 8}, {2, 1, 8, 8}, {1, 1, 8, 8}}},
        {true, one8, 0x401, 4, {{128, 128, 0, 4}, {64, 64, 5, 6}, {32, 32, 7, 7}, {16, 16, 8, 8}, {8, 8, 8, 8}, {4, 4, 8, 8}, {2, 2, 8, 8}, {1, 1, 8, 8}}},
    };
    for (const Chain& chain : chains) {
        ImpactTram tram;
        if (chain.small) tram.set_1mb();
        auto value = [](unsigned level, bool border) { return static_cast<u8>((level * 2 + border + 1) % 16 * 0x11); };
        for (unsigned v = 0; v < chain.levels.size(); ++v) {
            const Level& at = chain.levels[v];
            GeTexLoad l;
            l.mode = chain.load;
            l.spec = static_cast<u32>(std::countr_zero(at.h)) << 8 | static_cast<u32>(std::countr_zero(at.w)) << 4;
            l.page = at.page, l.border_page = at.border_page, l.s0 = l.t0 = -1;
            for (unsigned r = 0; r < at.h + 2; ++r) {
                std::vector<u8> row(4 * std::size_t{at.w + 2}, value(v, true));
                if (r > 0 && r <= at.h) std::fill(row.begin() + 4, row.end() - 4, value(v, false));
                tram.load_line(l, r, row.data(), at.w + 2);
            }
        }
        auto check = [&] {
            bool good = true;
            for (unsigned v = 0; v < chain.levels.size(); ++v) {
                const Level& at = chain.levels[v];
                GeTexture tx;
                tx.mode1 = chain.mode1, tx.mode2 = chain.mode2 | 1u << 11 | 1u << 12;  // clamp to border
                tx.size = static_cast<u32>(std::countr_zero(at.h)) << 4 | static_cast<u32>(std::countr_zero(at.w));
                tx.pages[0] = at.page, tx.border_pages[0] = at.border_page;
                for (long t = -1; t <= static_cast<long>(at.h); ++t)
                    for (long s = -1; s <= static_cast<long>(at.w); ++s) {
                        const bool border = s < 0 || t < 0 || s == static_cast<long>(at.w) || t == static_cast<long>(at.h);
                        good &= std::abs(tram.texel(tx, 0, s, t)[0] - value(v, border) / 255.0f) < 1e-4f;
                    }
            }
            return good;
        };
        CHECK(check());
        // IRIX saves and restores the pages of either board as 64-texel rows
        // of RGBA: 8 bits each with 4 MB, 4 bits packed with 1 MB.
        const u32 xfr = chain.small ? 0x400088 : 0x400080;
        const unsigned rows = chain.small ? 32 : 64, pages = chain.levels.back().page + 1;
        CHECK_EQ(ImpactTram::read_texel_bytes(xfr) * 64 * rows, chain.small ? 4096u : 16384u);
        GeTexture view;
        view.mode1 = 0x18, view.mode2 = chain.small ? 0x11800 : 0x11804;
        GeTexLoad l;
        l.mode = chain.small ? 0x4006 : 0x4026, l.spec = 0xD60;
        std::vector<std::vector<u8>> saved;
        for (unsigned r = 0; r < rows * pages; ++r) saved.push_back(tram.read_raw(view, xfr, r, 64));
        const std::vector<u8> junk(256, 0x5A);
        for (unsigned r = 0; r < rows * pages; ++r) tram.load_line(l, r, junk.data(), 64);
        CHECK(!check());
        for (unsigned r = 0; r < rows * pages; ++r) {
            std::vector<u8> texels(256);
            for (unsigned k = 0; k < 64; ++k) ImpactTram::raw_texel(xfr, &saved[r][k * ImpactTram::read_texel_bytes(xfr)], &texels[4 * k]);
            tram.load_line(l, r, texels.data(), 64);
        }
        CHECK(check());
    }
}

// The sampler prepared for a primitive gives what the reference does, to the
// bit, whatever the texture's layout, filters, wrapping and environment.
TEST(impact_sampler_matches_the_reference) {
    u32 seed = 12345;
    auto rnd = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    auto unit = [&](float lo, float hi) { return lo + (hi - lo) * static_cast<float>(rnd() & 0xFFFF) / 65535.0f; };
    for (const bool small : {false, true}) {
        ImpactTram tram;
        if (small) tram.set_1mb();
        GeTexLoad l;
        l.mode = 0x34E26;
        l.spec = 0x660;  // noise, 64 texels a side
        for (l.page = 0; l.page < 12; ++l.page)
            for (unsigned r = 0; r < 64; ++r) {
                std::vector<u8> row(4 * 64);
                for (u8& b : row) b = static_cast<u8>(rnd());
                tram.load_line(l, r, row.data(), 64);
            }
        unsigned wrong = 0;
        for (unsigned n = 0; n < 4000; ++n) {
            GeTexture tx;
            tx.mode1 = rnd() & 0xFFE;
            tx.mode2 = rnd() & 0x1FFFF;
            tx.size = (rnd() % 7) | (rnd() % 7) << 4;
            tx.lod = rnd() % 7;
            for (unsigned k = 0; k < 7; ++k) tx.pages[k] = rnd() % 10;
            tx.bcolour_rg = rnd() & 0xFFFFFF;
            tx.env_rg = rnd() & 0xFFFFFF, tx.env_b = rnd() & 0xFFFFFF;
            const ImpactSampler sampler(tram, tx);
            for (unsigned k = 0; k < 16; ++k) {
                const float s = unit(-3, 3), t = unit(-3, 3), rho = unit(0, 1) < 0.5f ? unit(0.1f, 1) : unit(1, 40);
                const auto want = tram.sample(tx, s, t, std::log2(rho));
                float got[4];
                sampler.sample(got, s, t, rho);
                const std::array<float, 4> f = {unit(0, 1), unit(0, 1), unit(0, 1), unit(0, 1)};
                const auto env = ImpactTram::environment(tx, f, want);
                std::array<float, 4> c = f;
                sampler.environment(c.data(), got);
                wrong += std::memcmp(got, want.data(), sizeof got) != 0 || std::memcmp(c.data(), env.data(), sizeof got) != 0;
            }
        }
        CHECK_EQ(wrong, 0u);
    }
}

// SET_DATA: a GE memory word libGLcore sets reads back through the state
// readback (0xA2: address in the low answer).
TEST(impact_gl_set_data_reads_back) {
    Rig t;
    gl_context(t, 0x1000, true);
    gl_rgb24(t);
    tok(t, 0x0ED, {0xB6A, 0x405});
    tok(t, 0x0A2, {0xB6A, 1, 1});
    CHECK_EQ(t.r(0x70014), 0x405u);
}

// Only display-control writes that change what is shown make the picture out
// of date: the X server sets the XMAP's index every frame to poll it.
TEST(impact_display_changes_only_with_shown_state) {
    Rig t;
    u64 v = t.board.display_version();
    t.w(dcb(7, 1, 1), 8u << 24);  // XMAP index
    CHECK_EQ(t.board.display_version(), v);
    t.w(dcb(7, 1, 1), 0u << 24);
    t.w(dcb(7, 4, 1), 0x05u << 24);  // main mode byte 0
    CHECK(t.board.display_version() != v);
    v = t.board.display_version();
    t.w(dcb(7, 1, 1), 0u << 24);
    t.w(dcb(7, 4, 1), 0x05u << 24);  // the same again
    CHECK_EQ(t.board.display_version(), v);
    auto vc3_reg = [&](unsigned i, u16 value) { t.w(dcb(8, 0, 3), (i << 24) | (u32{value} << 8)); };
    vc3_reg(2, 100);  // cursor X
    CHECK(t.board.display_version() != v);
    v = t.board.display_version();
    vc3_reg(2, 100);
    CHECK_EQ(t.board.display_version(), v);
}

TEST(impact_render_converts_only_what_changed) {
    Rig t;
    t.console_setup();
    std::vector<u32> argb, full;
    unsigned width = 0, height = 0, fw = 0, fh = 0;
    auto same = [&] {
        CHECK(t.board.render(argb, width, height));
        CHECK(t.board.render_full(full, fw, fh));
        CHECK_EQ(width, fw);
        CHECK_EQ(height, fh);
        CHECK(argb == full);
    };
    same();
    // Rows not written keep the last picture: poison one and see it stay.
    argb[0] = 0x12345678u;
    t.fill(10, 20, 4, 3, 0x0000FF);
    CHECK(t.board.render(argb, width, height));
    CHECK_EQ(argb[0], 0x12345678u);
    CHECK_EQ(argb[20 * width + 10], 0xFFFF0000u);
    argb[0] = 0xFF000000u;
    same();
    t.fill(1000, 1000, 8, 24, 0x00FF00);  // across a page row boundary, both engines
    t.fill(180, 500, 30, 1, 0xFF0000);    // across a tile boundary
    same();
    // The cursor: its old and new rows.
    t.w(dcb(3, 0, 2), 0x0100u << 16);
    t.w(dcb(3, 2, 3), 0x0000FFu << 8);
    auto vc3_reg = [&](unsigned i, u16 v) { t.w(dcb(8, 0, 3), (i << 24) | (u32{v} << 8)); };
    vc3_reg(1, 0x4000);
    vc3_reg(7, 0x4000);
    t.w(dcb(8, 3, 2), 0x8000u << 16);
    vc3_reg(2, 31 + 40);
    vc3_reg(3, 31 + 30);
    vc3_reg(0x1D, 3);
    same();
    vc3_reg(3, 31 + 300);
    same();
    vc3_reg(2, 31 + 41);
    same();
    t.w(dcb(3, 0, 2), 0x0005u << 16);  // its colours: from entry 4 on (config bits 10:0, times 4)
    t.w(dcb(3, 2, 3), 0x00FF00u << 8);
    t.w(dcb(7, 1, 1), 3u << 24);
    t.w(dcb(7, 2, 1), 1u << 24);
    same();
    vc3_reg(0x1D, 0);
    same();
    // A colour map change redraws everything.
    t.w(0x61E00, 0x7A0);  // main mode 0: colour index
    same();
    t.w(dcb(3, 0, 2), 0x00FFu << 16);
    t.w(dcb(3, 2, 3), 0x00FF00u << 8);
    same();
}

// The pixels looked at for an antialiased line, and their coverage, against
// all of the rectangle around it, sample by sample.
TEST(impact_smooth_line_misses_no_pixel) {
    u32 seed = 5;
    auto unit = [&] { return seed = seed * 1664525u + 1013904223u, static_cast<float>(seed >> 16) / 65535.0f; };
    u64 covered = 0, looked_at = 0, around = 0;
    unsigned missed = 0, differ = 0;
    for (int k = 0; k < 6000; ++k) {
        // Short and long, all directions; a third along an axis or nearly;
        // some at half pixels, some far out.
        const float size = k % 3 ? 12.0f : 90.0f, off = k % 10 ? 0.0f : 4000.0f, width = k % 2 ? 1.0f : 0.5f + 5 * unit();
        const float ax = off + unit() * 50 - 10, ay = off + unit() * 50 - 10;
        float bx = ax + (unit() - 0.5f) * size, by = ay + (unit() - 0.5f) * size;
        if (k % 9 == 0) bx = ax + (k % 2 ? 0.0f : 0.01f * unit());
        if (k % 9 == 3) by = ay + (k % 2 ? 0.0f : 0.01f * unit());
        float x = k % 4 ? ax : std::round(ax) + 0.5f, y = k % 4 ? ay : std::round(ay) + 0.5f;
        if (k % 12 == 5) {  // samples exactly on its ends and sides
            x = std::round(ax) + 0.125f, y = std::round(ay) + 0.375f, bx = x, by = y;
            (k % 24 == 5 ? bx : by) += (k % 48 < 24 ? 0.25f : -0.25f) * static_cast<float>(1 + k % 37);
        }
        const float dx = bx - x, dy = by - y, len2 = dx * dx + dy * dy;
        if (len2 == 0) continue;
        const float len = std::sqrt(len2), hw = std::max(width, 1.0f) / 2, ux = dx / len, uy = dy / len;
        const ip22::SmoothLine line(x, y, bx, by, width);
        const int r = static_cast<int>(hw) + 3;
        const int x0 = static_cast<int>(std::min(x, bx)) - r, x1 = static_cast<int>(std::max(x, bx)) + r;
        const int y0 = static_cast<int>(std::min(y, by)) - r, y1 = static_cast<int>(std::max(y, by)) + r;
        for (int py = y0; py <= y1; ++py) {
            int first = 0, end = 0;
            if (py >= line.first_row() && py < line.end_row()) line.row(py, first, end);
            if (end > first) looked_at += static_cast<u64>(end - first);
            for (int px = x0; px <= x1; ++px, ++around) {
                unsigned n = 0;
                for (unsigned i = 0; i < 16; ++i) {
                    const float rx = static_cast<float>(px) + (static_cast<float>(i % 4) + 0.5f) / 4 - x;
                    const float ry = static_cast<float>(py) + (static_cast<float>(i / 4) + 0.5f) / 4 - y;
                    const float along = rx * ux + ry * uy, across = rx * uy - ry * ux;
                    n += along >= 0 && along < len && std::abs(across) <= hw;
                }
                covered += n != 0;
                missed += n && (px < first || px >= end);
                differ += line.coverage(px, py) != n;
            }
        }
    }
    CHECK_EQ(missed, 0u);
    CHECK_EQ(differ, 0u);
    CHECK(covered > 100000);
    CHECK(looked_at < 3 * covered);
    CHECK(looked_at < around / 3);
}

// The command stream is the same however it is stored: word by word, in
// doublewords (which begin and end anywhere in the commands), or mixed, at
// any of the port's addresses. It holds commands of all lengths, pixel
// data and a change of context.
TEST(impact_command_port_takes_words_and_doublewords) {
    constexpr int kSize = 200;
    std::array<std::vector<u32>, 2> streams;  // one for each context
    u32 seed = 77;
    auto unit = [&] { return seed = seed * 1664525u + 1013904223u, static_cast<float>(seed >> 16) / 65535.0f; };
    for (std::vector<u32>& s : streams) {
        auto put = [&s](u32 cmd, std::initializer_list<u32> d = {}) {
            s.push_back((cmd << 8) | static_cast<u32>(4 * d.size()));
            s.insert(s.end(), d);
        };
        put(0x009), put(0x09A, {0x2200}), put(0x049, {1, 1, 0}), put(0x033, {0, 0, kSize, kSize});
        for (int k = 0; k < 300; ++k) {
            const u32 kind = k % 3 ? 4 : 1;
            const float x = unit() * 2 - 1, y = unit() * 2 - 1;
            put(0x016 + kind);
            for (u32 i = 0; i < (kind == 4 ? 3 : 2); ++i) {
                if (i || k % 2) put(0x002, {fbits(unit()), fbits(unit()), fbits(unit()), fbits(1)});
                put(0x000, {fbits(x + unit() * 0.4f), fbits(y + unit() * 0.4f), fbits(0), fbits(1)});
            }
            put(0x020 + kind);
            if (k % 20 == 0) {  // a bitmap: its rows follow as pixel data
                put(0x038, {fbits(x), fbits(y), fbits(0), fbits(1)});
                put(0x094, {0, 8, 2, fbits(0), fbits(0), fbits(8), fbits(0), 1});
                s.insert(s.end(), {0x80000000u | 2, 0xF05A0000u | static_cast<u32>(k), 0});
            }
        }
        // It ends in the middle of a command: the next context's image
        // must not be taken for the rest of it.
        s.insert(s.end(), {(0x002u << 8) | 16, fbits(1), fbits(1)});
    }
    constexpr std::array<u32, 4> kPorts{0x70080, 0x70084, 0x74080, 0x74084};
    std::vector<u32> pictures[8];
    for (unsigned round = 0; round < 8; ++round) {
        const unsigned way = round % 4;
        Rig t;
        t.ports = round >= 4;
        t.console_setup();
        for (unsigned c = 0; c < 2; ++c) {
            gl_context(t, 0x1000 + 0x1000 * c, true, 100 + 250 * static_cast<int>(c), 200, kSize, kSize);
            const std::vector<u32>& s = streams[c];
            for (std::size_t i = 0; i < s.size();) {
                const bool pair = i + 1 < s.size() && (way == 1 || (way == 2 && i) || (way == 3 && i % 7 < 3));
                if (pair) t.w64(kPorts[i % 5 < 2 ? 0 : 2], u64{s[i]} << 32 | s[i + 1]), i += 2;
                else t.w(kPorts[way ? i % 4 : 0], s[i]), ++i;
            }
        }
        unsigned width = 0, height = 0;
        CHECK(t.board.render(pictures[round], width, height));
        for (int y = 0; y < kSize; ++y)
            for (int x = 0; x < 250 + kSize; ++x) pictures[round].push_back(gl_pixel(t, x, y));
    }
    unsigned drawn = 0;
    for (std::size_t i = pictures[0].size() - kSize * (250 + kSize); i < pictures[0].size(); ++i) drawn += pictures[0][i] != 0;
    CHECK(drawn > 10000);
    for (const auto& p : pictures) CHECK(p == pictures[0]);
}

namespace {

// Keeps the triangles and points the geometry stage draws, and what it answers.
struct TriangleList final : ImpactRaster {
    std::vector<GeVertex> v, points;
    std::vector<u32> data;
    std::pair<u32, u32> read;
    void ge_triangle(const GeDraw&, const GeVertex& a, const GeVertex& b, const GeVertex& c) override { v.insert(v.end(), {a, b, c}); }
    void ge_line(const GeDraw&, const GeVertex&, const GeVertex&, float, bool, u32, u32, u32&) override {}
    void ge_point(const GeDraw&, const GeVertex& a, float) override { points.push_back(a); }
    void ge_zst_put(const GeDraw&, int x, int y, bool, u32 raw) override { zst.push_back({x, y, static_cast<int>(raw)}); }
    std::vector<std::array<int, 3>> zst;  // depth and stencil written: x, y, value
    void ge_fragment(const GeDraw&, int, int, const std::array<float, 4>&, float) override {}
    unsigned ge_host_bpp(u32) const override { return 4; }
    u32 ge_host_pixel(const u8*, u32) const override { return 0; }
    void ge_bracket(bool, const GeDraw*) override {}
    void ge_rss_write(u32, u32) override {}
    void ge_read_pixels(const GeDraw&, u32, u32, u32, bool, u32 pages, u32 field, unsigned) override { read = {pages, field}; }
    std::vector<u32> ge_read_words() override { return {}; }
    void ge_clear_colour(const GeDraw&, u32) override {}
    void ge_clear_zst(const GeDraw&, bool, u32, u32) override {}
    void ge_tex_load(const GeTexLoad&, unsigned, const u8*, unsigned) override {}
    void ge_tex_table(unsigned, u8) override {}
    void ge_read_data(const u32* w, unsigned n) override { data.assign(w, w + n); }
    unsigned ge_count() const override { return 1; }
    void ge_tex_read(const GeTexture&, u32, bool, unsigned, unsigned) override {}
};

using Vec3 = std::array<float, 3>;
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 unit_length(const Vec3& v) {
    const float l = std::sqrt(dot(v, v));
    return l > 1e-20f ? Vec3{v[0] / l, v[1] / l, v[2] / l} : v;
}

// OpenGL 1.1's lighting equation (2.13.1) term by term, for a modelview
// that is the identity.
std::array<float, 4> lit_colour(const ImpactGe::State& s, const Vec3& p, Vec3 n) {
    const ImpactGe::Material& m = s.mat[0];
    if (s.normalize) n = unit_length(n);
    Vec3 c{};
    for (unsigned k = 0; k < 3; ++k) c[k] = m.emission[k] + m.ambient[k] * s.lmodel_ambient[k];
    for (unsigned i = 0; i < ImpactGe::kLights; ++i) {
        if (!(s.lights_on >> i & 1)) continue;
        const ImpactGe::Light& l = s.lights[i];
        Vec3 to{l.position[0], l.position[1], l.position[2]};
        float att = 1;
        if (l.position[3] != 0) {
            for (unsigned k = 0; k < 3; ++k) to[k] = l.position[k] / l.position[3] - p[k];
            const float dist = std::sqrt(dot(to, to)), den = l.attenuation[0] + l.attenuation[1] * dist + l.attenuation[2] * dist * dist;
            att = den > 0 ? 1 / den : 1;
        }
        to = unit_length(to);
        const Vec3 eye = s.local_viewer ? unit_length({-p[0], -p[1], -p[2]}) : Vec3{0, 0, 1};
        const Vec3 half = unit_length({to[0] + eye[0], to[1] + eye[1], to[2] + eye[2]});
        const float nl = dot(n, to), nh = dot(n, half);
        const float shine = nl > 0 && (nh > 0 || m.shininess == 0) ? std::pow(std::max(nh, 0.0f), m.shininess) : 0.0f;
        for (unsigned k = 0; k < 3; ++k) {
            float t = m.ambient[k] * l.ambient[k];
            if (nl > 0) t += nl * m.diffuse[k] * l.diffuse[k];
            if (nl > 0) t += shine * m.specular[k] * l.specular[k];
            c[k] += att * t;
        }
    }
    return {std::clamp(c[0], 0.0f, 1.0f), std::clamp(c[1], 0.0f, 1.0f), std::clamp(c[2], 0.0f, 1.0f), std::clamp(m.diffuse[3], 0.0f, 1.0f)};
}

}  // namespace

// A vertex's lit colour is that of the state it is drawn with, whatever was
// kept from the ones before: the same as from a GE that has seen nothing
// else, and (without a modelview) as the equation written out.
TEST(impact_ge_lighting_follows_every_change) {
    u32 seed = 3;
    auto unit = [&] { return seed = seed * 1664525u + 1013904223u, static_cast<float>(seed >> 16) / 65535.0f; };
    auto side = [&] { return unit() * 2 - 1; };
    TriangleList out;
    ImpactGe ge(out);
    const u32 rgb = 0;
    ge.token(0x009, &rgb, 0);  // INIT_RGB
    std::array<u32, 4> port{0, 0, 200, 200};
    ge.token(0x033, port.data(), 4);
    ge.state().lighting = 1;
    unsigned wrong = 0, stale = 0, vertices = 0, plain = 0, bright = 0;
    for (int k = 0; k < 20000; ++k) {
        ImpactGe::State& s = ge.state();
        // One thing at a time, so that what stayed is still in use.
        const unsigned i = static_cast<unsigned>(unit() * 2.99f);
        ImpactGe::Light& l = s.lights[i];
        ImpactGe::Material& m = s.mat[0];
        switch (k % 11) {
            case 0: l.position[static_cast<unsigned>(unit() * 2.99f)] = side(); break;
            case 1: l.position[3] = unit() < 0.6f ? 0.0f : 0.2f + unit(); break;
            case 2: s.lights_on ^= 1u << i; break;
            case 3: l.diffuse = {unit(), unit(), unit(), 1}, l.ambient = {unit() * 0.2f, 0, unit() * 0.2f, 1}; break;
            case 4: l.specular = {unit(), unit(), unit(), 1}; break;
            case 5: m.shininess = unit() < 0.2f ? 0.0f : unit() * 128; break;
            case 6: s.local_viewer = unit() < 0.5f, s.normalize = unit() < 0.7f; break;
            case 7: m.specular = {unit(), unit(), unit(), 1}, m.diffuse = {unit(), unit(), unit(), unit()}; break;
            case 8: s.lmodel_ambient = {unit() * 0.3f, unit() * 0.3f, unit() * 0.3f, 1}, l.attenuation = {0.5f + unit(), unit(), unit()}; break;
            case 9: s.mv.m[0][unit() < 0.5f ? 0 : 6] = 0.3f + unit() * 0.6f; break;
            default:
                if (unit() < 0.7f) s.mv.m[0] = gl::kIdentity;
        }
        const bool no_modelview = s.mv.m[0] == gl::kIdentity;
        TriangleList out2;
        std::unique_ptr<ImpactGe> fresh = std::make_unique<ImpactGe>(out2);
        fresh->state() = s;
        std::array<Vec3, 3> at, normal;
        for (Vec3& p : at) p = {side() * 0.3f, side() * 0.3f, side() * 0.3f};
        for (Vec3& n : normal) n = {side(), side(), side()};
        out.v.clear();
        for (ImpactGe* g : {&ge, fresh.get()}) {
            g->token(0x01A, &rgb, 0);
            for (unsigned j = 0; j < 3; ++j) {
                const std::array<u32, 3> n{fbits(normal[j][0]), fbits(normal[j][1]), fbits(normal[j][2])};
                const std::array<u32, 4> p{fbits(at[j][0]), fbits(at[j][1]), fbits(at[j][2]), fbits(1)};
                g->token(0x007, n.data(), 3), g->token(0x000, p.data(), 4);
            }
            g->token(0x024, &rgb, 0);
        }
        CHECK_EQ(out.v.size(), out2.v.size());
        for (std::size_t j = 0; j < out.v.size() && j < 3; ++j) {
            ++vertices;
            stale += out.v[j].c != out2.v[j].c;
            bright += out.v[j].c[0] > 0.1f && out.v[j].c[0] < 1;
            if (no_modelview) ++plain, wrong += out.v[j].c != lit_colour(s, at[j], normal[j]);
        }
    }
    CHECK_EQ(stale, 0u);
    CHECK_EQ(wrong, 0u);
    CHECK(vertices > 50000);
    CHECK(plain > 10000);
    CHECK(bright > 10000);
}

// Colour index mode: the lights' brightness picks an index between the
// material's three (OpenGL 1.1, 2.13.5).
TEST(impact_ge_lights_colour_indexes) {
    TriangleList out;
    ImpactGe ge(out);
    const u32 none = 0;
    ge.token(0x00A, &none, 0);  // INIT_CI
    const std::array<u32, 4> port{0, 0, 200, 200};
    ge.token(0x033, port.data(), 4);
    const std::array<u32, 6> indexes{0x408, 0x1603, fbits(100), fbits(150), fbits(200), 0}, shininess{0x408, 0x1601, fbits(10), 0, 0, 0};
    ge.token(0x011, indexes.data(), 6), ge.token(0x011, shininess.data(), 6);
    ge.state().lighting = 1, ge.state().lights_on = 1;
    ge.state().lights[0].position = {0, 0, 1, 0};
    auto index = [&](const Vec3& normal) {
        out.v.clear();
        ge.token(0x01A, &none, 0);
        for (float x : {0.0f, 0.5f, 0.25f}) {
            const std::array<u32, 3> n{fbits(normal[0]), fbits(normal[1]), fbits(normal[2])};
            const std::array<u32, 4> p{fbits(x), fbits(x * x), 0, fbits(1)};
            ge.token(0x007, n.data(), 3), ge.token(0x000, p.data(), 4);
        }
        ge.token(0x024, &none, 0);
        return out.v.empty() ? -1.0f : out.v[0].c[0] * 4095;
    };
    CHECK(std::abs(index({1, 0, 0}) - 100) < 0.01f);  // from the side: the ambient index
    CHECK(std::abs(index({0, 0, 1}) - 200) < 0.01f);  // straight: the specular one
    // At 60 degrees, light and eye along z: half the diffuse part, 0.5 to the tenth of the specular.
    const float shine = std::pow(0.5f, 10.0f);
    CHECK(std::abs(index({std::sqrt(0.75f), 0, 0.5f}) - (100 + 0.5f * (1 - shine) * 50 + shine * 100)) < 0.05f);
}

// What is read: a buffer of the window, or its overlay.
TEST(impact_ge_reads_the_buffer_named) {
    TriangleList out;
    ImpactGe ge(out);
    const u32 none = 0;
    ge.token(0x009, &none, 0);
    ge.set_window(0, 0, 0, {}, 0xC8240);
    auto read = [&](u32 buffer) {
        const std::array<u32, 2> d{buffer, 0x404};
        ge.token(0x044, d.data(), 2);
        ge.token(0x0DB, &none, 1);  // GET_PIXELS
        return out.read;
    };
    CHECK(read(0) == std::pair(0xC8240u, 0u));
    CHECK(read(2) == std::pair(0xC8320u, 0u));
    CHECK_EQ(read(4).second, 4u);
}

TEST(impact_ge_power_is_exact) {
    unsigned differ = 0, zero = 0, tiny = 0;
    auto check = [&](float x, float y) {
        const float p = gl::power(x, y), q = std::pow(x, y);
        differ += p != q, zero += q == 0, tiny += q > 0 && q < 1e-37f;
    };
    for (int e = 0; e < 40; ++e)
        for (int m = 0; m < 400; ++m)
            for (int k = 1; k <= 512; k += 3) check(std::ldexp(1.0f + static_cast<float>(m) / 400, -e), static_cast<float>(k) / 4);
    // Where the results turn to 0.
    for (int k = 1; k <= 1280; ++k)
        for (int j = -200; j <= 200; ++j) check(static_cast<float>(std::exp2(-(150 + j / 100.0) / (k / 10.0))), static_cast<float>(k) / 10);
    CHECK_EQ(differ, 0u);
    CHECK(zero > 100000);
    CHECK(tiny > 10000);
    CHECK_EQ(gl::power(1.0f, 128.0f), 1.0f);
}

// The geometry engines on a thread of their own give the processor every
// answer, flag and interrupt, and leave every pixel, as when each command is
// carried out at once.
TEST(impact_ge_thread_changes_nothing_the_processor_sees) {
    Rig with(Impact::kMaximum4, true), without(Impact::kMaximum4, false);
    with.ports = true;
    u32 random = 7;
    const auto next = [&random](u32 n) { return random = random * 1103515245u + 12345u, (random >> 16) % n; };
    const auto both = [&](auto&& f) { f(with), f(without); };
    both([](Rig& t) {
        t.w(0x50018, 1u << 10 | 1u << 17);  // interrupts at a swap and an answer
        gl_context(t, 0x1000, true);
        gl_rgb24(t);
    });
    unsigned answers = 0;
    for (unsigned round = 0; round < 6000; ++round) {
        const u32 what = next(round < 3000 ? 400 : 40);  // long stretches of drawing, then short ones
        if (what == 0) {  // a state readback
            const u32 word = 4 + next(3);
            both([&](Rig& t) { tok(t, 0x0A2, {word, 1, 1}); });
            CHECK_EQ(with.r(0x70014), without.r(0x70014));
            ++answers;
        } else if (what == 1) {
            both([](Rig& t) { tok(t, 0x037); });
        } else if (what == 2) {
            both([](Rig& t) { t.w(kFlagClear, ~0u); });
        } else if (what == 6) {  // the user's flags in the middle of a command
            both([v = 1u << next(16)](Rig& t) {
                t.w(kFifo, 0x002u << 8 | 16);
                t.w(kFifo, fbits(0.5f)), t.w(kFlagSet, v), t.w(kFifo, fbits(0.25f)), t.w(kFlagClear, v ^ 0xFF);
                t.w(kFifo, fbits(1)), t.w(kFifo, fbits(1));
            });
        } else if (what == 3) {  // the X server's kind of drawing between
            const int x = static_cast<int>(next(900)), y = static_cast<int>(next(900));
            const u32 c = next(0x10000) * 251;
            both([&](Rig& t) { t.fill(x, y, 60, 50, c); });
        } else if (what == 4) {
            const int x = 90 + static_cast<int>(next(80)), y = 190 + static_cast<int>(next(80));
            CHECK_EQ(with.board.pixel_word(0x240, x, y), without.board.pixel_word(0x240, x, y));
        } else if (what == 5) {  // another context, and back
            const u32 slot = 0x1000 + 0x17C7 * next(3);
            both([&](Rig& t) { gl_context(t, slot, false); });
        } else {
            std::array<float, 18> v;
            for (float& f : v) f = static_cast<float>(next(2001)) / 1000.0f - 1.0f;
            both([&](Rig& t) {
                tok(t, 0x01A);
                for (unsigned k = 0; k < 18; k += 6) colour(t, std::abs(v[k]), std::abs(v[k + 1]), std::abs(v[k + 2])), vertex(t, v[k + 3], v[k + 4], v[k + 5]);
                tok(t, 0x024);
            });
        }
        CHECK_EQ(with.r(kFlagSet), without.r(kFlagSet));
        CHECK_EQ(with.irqs.size(), without.irqs.size());
    }
    CHECK(answers > 20);
    CHECK(with.by_port > 50000);
    CHECK(with.irqs == without.irqs);
    CHECK_EQ(with.board.pixels_drawn(), without.board.pixels_drawn());
    std::vector<u32> a, b;
    unsigned width = 0, height = 0;
    both([&](Rig& t) { CHECK(t.board.render_full(&t == &with ? a : b, width, height)); });
    CHECK(a == b);
    both([](Rig& t) { tok(t, 0x01A), t.board.reset(); });
    CHECK_EQ(with.r(kFlagSet), without.r(kFlagSet));
}

namespace {

// The geometry stage by itself, with a 200 x 200 viewport.
struct Stage {
    TriangleList out;
    std::unique_ptr<ImpactGe> ge = std::make_unique<ImpactGe>(out);
    Stage() { send(0x009), send(0x033, {0, 0, 200, 200}); }
    void send(u32 cmd, const std::vector<u32>& d = {}) {
        static constexpr u32 kNone = 0;
        CHECK(ge->token(cmd, d.empty() ? &kNone : d.data(), static_cast<unsigned>(d.size())));
    }
    void triangle(float z, float x = 0) {
        send(0x01A);
        for (const auto& [a, b] : {std::pair{x, 0.0f}, {x + 0.5f, 0.0f}, {x, 0.5f}}) send(0x000, {fbits(a), fbits(b), fbits(z), fbits(1)});
        send(0x024);
    }
    // Pixel state memory at `addr`.
    void memory(u32 addr, std::initializer_list<u32> v) {
        std::vector<u32> d{0, 0, 0, addr, 0, 2, static_cast<u32>(v.size())};
        d.insert(d.end(), v);
        ge->pixel_state_block(d.data(), static_cast<unsigned>(d.size()));
    }
    // An image of `w` pixels in one row, RGBA floats, whose program ends
    // before the raster engine.
    void image(unsigned out_w, const std::vector<float>& rgba) {
        memory(0xDA8, {0, 0, 0, 0, 1u << 16 | out_w});
        ImpactGe::State& s = ge->state();
        s.xfrmode = 0x80;
        s.send_pixels = {static_cast<u32>(rgba.size()), 0, 0, 1, 0, 0, 0x62B9, 0};
        s.send_pixels_pending = 1;
        std::vector<u32> d;
        for (float f : rgba) d.push_back(fbits(f));
        CHECK_EQ(ge->pixel_words_needed(), d.size());
        ge->pixel_data(d.data(), static_cast<unsigned>(d.size()));
    }
};

}  // namespace

// Selection draws nothing: each change of the names closes a record of what
// would have been drawn since the one before.
TEST(impact_ge_selection_lists_hits_with_names_and_depths) {
    Stage t;
    t.send(0x0CB), t.send(0x0C4), t.send(0x0C7, {5});
    t.triangle(0);
    t.send(0x0C7, {7});
    t.triangle(-1), t.triangle(1);
    t.send(0x0C5, {8});
    t.triangle(0, 3);  // out of view
    t.send(0x0C6);
    t.triangle(1);
    t.send(0x0C9);
    CHECK(t.out.v.empty());
    const std::vector<u32> want{0, 1, fbits(0.5f), fbits(0.5f), 5, 1, 2, fbits(0), fbits(1), 5, 7, 2, 1, fbits(1), fbits(1), 5};
    CHECK_EQ(t.ge->state_word(0xC60).value_or(0), want.size());
    for (u32 i = 0; i < want.size(); ++i)
        if (i % 16 != 2 && i != 3) CHECK_EQ(t.ge->result_word(i), want[i]);
        else CHECK(std::abs(std::bit_cast<float>(t.ge->result_word(i)) - 0.5f) < 1e-6f);
    t.triangle(0);
    CHECK_EQ(t.out.v.size(), 3u);  // drawing again
}

// As IRIX 5.3 with patch 1332 asks for it: what would be drawn comes back as
// tokens and vertices.
TEST(impact_ge_feedback_lists_what_would_be_drawn) {
    Stage t;
    t.send(0x0CA, {0x601, 0});  // GL_3D
    t.send(0x05D, {fbits(5)});  // glPassThrough
    t.triangle(0);
    t.triangle(0, 3);  // out of view
    t.send(0x094, {0x705});  // glDrawPixels
    t.send(0x0C8);
    CHECK(t.out.v.empty());
    const u32 n = t.ge->state_word(0xC62).value_or(0);
    CHECK_EQ(n, 2u + 2 + 9 + 4);
    const auto value = [&](u32 i) { return std::bit_cast<float>(t.ge->result_word(i)); };
    CHECK_EQ(value(0), 1792.0f);
    CHECK_EQ(value(1), 5.0f);
    CHECK_EQ(value(2), 1795.0f);
    CHECK_EQ(value(3), 3.0f);
    for (u32 i = 0; i < 3; ++i) CHECK(std::abs(value(6 + 3 * i) - 0.5f) < 1e-6f);
    CHECK_EQ(value(13), 1797.0f);
    t.triangle(0);
    CHECK_EQ(t.out.v.size(), 3u);  // drawing again
}

// Patch 1332's microcode keeps the state in its own places.
TEST(impact_ge_state_addresses_of_patch_1332) {
    Stage t;
    t.send(0x0BE, {5});  // glClearStencil
    u32 stencil = 0;
    for (u32 a = 0xB40; a < 0xBA0 && !stencil; ++a)
        if (t.ge->state_word(a) == 5u) stencil = a;
    CHECK(stencil != 0);
    CHECK_EQ(t.ge->state_word(0x83).value_or(0), 0x899u);
    t.ge->microcode(0x23CB);
    CHECK_EQ(t.ge->state_word(stencil - 0x34).value_or(0), 5u);
    CHECK_EQ(t.ge->state_word(0x83).value_or(0), 0x885u);
    t.ge->microcode(0x2865);
    CHECK_EQ(t.ge->state_word(stencil - 0x33).value_or(0), 5u);
    CHECK_EQ(t.ge->state_word(0x83).value_or(0), 0x886u);
}

// glCopyPixels of stencil with SGI's patch 1332 sends the rows by a count
// alone, each filled up to 8 bytes: here 2 rows of 3 pixels, 4 bytes each. Outside an image
// operation the same count is a texture restore's.
TEST(impact_ge_image_announced_by_its_count) {
    Stage t;
    t.ge->microcode(0x2865);
    ImpactGe::State& s = t.ge->state();
    s.raster_valid = 1, s.raster = {10, 20, 0};
    t.send(0x0D2, {0x1E03929, 0x1400000, 0x1FC0FF, 0x180000, 3});
    s.xfrmode = 0xC10013;
    t.memory(0x13B, {0x1A3D, 0, 0x366C, 0x1D6});  // the values as they are
    t.send(0x087, {0, 0, 2, 1, 24, 0x4001, 3, 2, 1, 0, 0});
    t.send(0x0D8, {0, 0, 8});
    CHECK_EQ(t.ge->image_row_words(), 4u);
    CHECK_EQ(t.ge->pixel_words_needed(), 8u);
    const u32 rows[8] = {1, 2, 3, 0, 4, 5, 6, 0};
    t.ge->pixel_data(rows, 8);
    CHECK_EQ(t.out.zst.size(), 6u);
    for (int i = 0; i < static_cast<int>(t.out.zst.size()); ++i) {
        const std::array<int, 3> want{10 + i % 3, 20 + i / 3, i + 1};
        CHECK(t.out.zst[static_cast<std::size_t>(i)] == want);
    }
    t.send(0x0D3);
    t.send(0x0D8, {0, 0, 4});
    CHECK(!t.ge->wants_image() && t.ge->pixel_words_needed() == 4);
}

TEST(impact_ge_evaluates_curves_and_surfaces) {
    Stage t;
    // A parabola through (-1, -1) and (1, -1), its middle control point (0, 1).
    t.send(0x0B0, {3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    t.send(0x0B2, {0, fbits(0), fbits(1), fbits(1), 9, 0});
    const std::vector<float> curve{-1, 0, 1, -1, 1, -1, 0, 0, 0};
    std::vector<u32> d;
    for (float f : curve) d.push_back(fbits(f));
    CHECK_EQ(t.ge->pixel_words_needed(), 9u);
    t.ge->pixel_data(d.data(), 9);
    t.send(0x0AE, {4, fbits(0), fbits(1), fbits(0.25f)});
    t.send(0x0A9, {0, 0, 5});
    CHECK_EQ(t.out.points.size(), 5u);
    for (std::size_t i = 0; i < t.out.points.size(); ++i) {
        const float u = static_cast<float>(i) / 4, x = 2 * u - 1, y = -(1 - u) * (1 - u) + 2 * u * (1 - u) - u * u;
        CHECK(std::abs(t.out.points[i].x - (x + 1) * 100) < 0.01f && std::abs(t.out.points[i].y - (y + 1) * 100) < 0.01f);
    }
    // A flat surface over the whole view, 2 x 2 control points, as faces.
    t.send(0x0B1, {0, 2, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    t.send(0x0B3, {0, fbits(0), fbits(1), fbits(1), fbits(0), fbits(1), fbits(1), 12, 0});
    d.clear();
    for (float f : {-1, 1, -1, 1, -1, -1, 1, 1, 0, 0, 0, 0}) d.push_back(fbits(f));
    t.ge->pixel_data(d.data(), 12);
    t.send(0x0AF, {2, fbits(0), fbits(1), fbits(0.5f), 2, fbits(0), fbits(1), fbits(0.5f)});
    t.send(0x0AA, {2, 0, 0, 3, 0, 3});
    float area = 0;
    for (std::size_t i = 0; i + 2 < t.out.v.size(); i += 3) {
        const GeVertex &a = t.out.v[i], &b = t.out.v[i + 1], &c = t.out.v[i + 2];
        area += std::abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) / 2;
    }
    CHECK(std::abs(area - 200 * 200) < 1);
}

TEST(impact_ge_filters_and_counts_images) {
    Stage t;
    // A histogram of 256 entries for each component, then nowhere.
    t.memory(0x13B, {0x12EB, 0, 0x62B9, 0x1C0});
    t.memory(0x1C0, {0xC0F, 4, 256, fbits(255), fbits(255)});
    t.send(0x083);
    t.image(3, {0, 1, 0.2f, 1, 0, 1, 2, 1, 1, 1, -1, 0});
    t.send(0x08A, {0, 0, 1024});
    CHECK_EQ(t.out.data.size(), 1024u);
    CHECK_EQ(t.out.data[0], 2u);
    CHECK_EQ(t.out.data[255], 1u);  // red
    CHECK_EQ(t.out.data[256 + 255], 3u);                                                         // green
    CHECK_EQ(t.out.data[512], 1u);
    CHECK_EQ(t.out.data[512 + 51], 1u);
    CHECK_EQ(t.out.data[512 + 255], 1u);  // blue
    CHECK_EQ(t.out.data[768], 1u);
    CHECK_EQ(t.out.data[768 + 255], 2u);  // alpha
    t.send(0x083), t.send(0x08A, {0, 0, 1024});
    CHECK(t.out.data == std::vector<u32>(1024));
    // The least and greatest of each component.
    t.memory(0x13B, {0x1375, 0, 0x62B9, 0x1C0});
    t.memory(0x1AC, {fbits(9), fbits(9), fbits(9), fbits(9), fbits(-9), fbits(-9), fbits(-9), fbits(-9)});
    t.image(2, {0.5f, 1, -3, 0, 0.25f, 1, 4, 0});
    t.send(0x0F3, {0x1AC, 8});
    CHECK(t.out.data == (std::vector<u32>{fbits(0.25f), fbits(1), fbits(-3), fbits(0), fbits(0.5f), fbits(1), fbits(4), fbits(0)}));
    // A filter of two columns, its own for each component, before the histogram.
    t.memory(0x13B, {0x1FDA, 0, 0x12EB, 0, 0x62B9, 0x1C0});
    t.memory(0xF2, {fbits(1), fbits(0), fbits(0), fbits(1), fbits(0.5f), fbits(0.5f), fbits(0), fbits(0)});
    t.send(0x083);
    t.image(2, {0, 0, 0, 1, 0.4f, 0.4f, 1, 1, 1, 1, 0, 1});
    t.send(0x08A, {0, 0, 1024});
    CHECK_EQ(t.out.data[0], 1u);
    CHECK_EQ(t.out.data[102], 1u);  // red: the first of two
    CHECK_EQ(t.out.data[256 + 102], 1u);
    CHECK_EQ(t.out.data[256 + 255], 1u);  // green: the second
    CHECK_EQ(t.out.data[512 + 128], 2u);                                      // blue: both, halved
    CHECK_EQ(t.out.data[768], 2u);                                            // alpha: neither
}

TEST(impact_ge_answers_where_its_window_is) {
    Stage t;
    t.ge->set_window(200u << 16 | 100, 0, 0, {{{100u << 16 | 163, 200u << 16 | 263}, {}, {}, {}}}, 0x240);
    CHECK_EQ(t.ge->state_word(0x293).value_or(0), 200u << 16 | 100);
    CHECK_EQ(t.ge->state_word(0xB9D).value_or(0), 100u << 16 | 163);
    CHECK_EQ(t.ge->state_word(0xB9E).value_or(0), 200u << 16 | 263);
}

TEST(impact_te_samples_lines_volumes_and_tables) {
    ImpactTram tram;
    constexpr u32 kFour8 = 3u << 1 | 1u << 5;  // four components of 8 bits
    GeTexture t;
    t.on = true, t.mode1 = 1 | 3u << 3 | 4u << 9;
    t.pages[0] = 8, t.border_pages[0] = 9;
    // A line of 8 texels lies in the bottom border row.
    t.mode2 = 1u << 2 | 1u << 24, t.size = 3;
    std::array<u8, 40> row{};
    for (unsigned k = 0; k < 10; ++k) row[4 * k] = static_cast<u8>(20 * k);
    tram.load_line({kFour8, 3u << 4, 8, 9, -1, -1}, 0, row.data(), 10);
    for (unsigned k = 0; k < 8; ++k)
        for (float across : {0.0f, 0.5f, 0.9f}) CHECK_EQ(std::lround(tram.sample(t, (static_cast<float>(k) + 0.5f) / 8, across, 0)[0] * 255), 20 * (k + 1));
    // A volume of 4 x 8 x 4, two slices side by side on a page.
    t.mode2 = 1u << 2 | 1u << 23, t.size = 3 | 3u << 4 | 2u << 8 | 3u << 12 | 2u << 19;
    t.pages[0] = 16;
    for (unsigned k = 0; k < 4; ++k)
        for (unsigned y = 0; y < 8; ++y) {
            for (unsigned x = 0; x < 4; ++x) row[4 * x] = static_cast<u8>(x * 10), row[4 * x + 1] = static_cast<u8>(y * 10), row[4 * x + 2] = static_cast<u8>(k * 60);
            tram.load_line({kFour8, 3u << 4 | 3u << 8, 16 + k / 2 * ImpactTram::pages(8, 8, 8), 9, static_cast<s32>(4 * (k % 2)), 0}, y, row.data(), 4);
        }
    unsigned wrong = 0;
    for (unsigned k = 0; k < 4; ++k)
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 4; ++x) {
                const auto c = tram.sample(t, (static_cast<float>(x) + 0.5f) / 4, (static_cast<float>(y) + 0.5f) / 8, 0, (static_cast<float>(k) + 0.5f) / 4);
                wrong += std::lround(c[0] * 255) != 10 * x || std::lround(c[1] * 255) != 10 * y || std::lround(c[2] * 255) != 60 * k;
            }
    CHECK_EQ(wrong, 0u);
    t.mode2 |= 1u << 7;  // between slices
    CHECK_EQ(std::lround(tram.sample(t, 0.625f, 0.5f, 0, 0.5f)[2] * 255), 90);
    t.mode2 &= ~(1u << 7);
    // The same through a table for each of red, green and blue.
    for (unsigned k = 0; k < 256; ++k) tram.set_table(k, static_cast<u8>(255 - k)), tram.set_table(256 + k, static_cast<u8>(k / 2)), tram.set_table(512 + k, 7);
    t.mode1 |= 0xE000;
    const auto c = tram.sample(t, 0.625f, 0.5f, 0, 0);
    CHECK_EQ(std::lround(c[0] * 255), 235);
    CHECK_EQ(std::lround(c[1] * 255), 20);
    CHECK_EQ(std::lround(c[2] * 255), 7);
}

// A detail texture with the column in red and the row in green, over a grey one
// of 8 x 8 texels that a pixel sees a 16th of.
TEST(impact_te_adds_detail_to_magnified_textures) {
    ImpactTram tram;
    constexpr u32 kFour8 = 3u << 1 | 1u << 5;
    GeTexture t;
    t.on = true, t.mode1 = 1 | 3u << 3 | 4u << 9, t.mode2 = 1u << 2 | 1u << 7 | 1u << 8 | 1u << 9;
    t.pages[0] = 0, t.detail_page = 1;
    std::vector<u8> row(4 * 512);
    for (unsigned k = 0; k < 8; ++k) std::fill_n(row.data() + 4 * k, 4, u8{100});
    for (unsigned y = 0; y < 8; ++y) tram.load_line({kFour8, 3u << 4 | 3u << 8, 0, 0, 0, 0}, y, row.data(), 8);
    for (unsigned y = 0; y < 256; ++y) {
        for (unsigned x = 0; x < 512; ++x) row[4 * x] = static_cast<u8>(x), row[4 * x + 1] = static_cast<u8>(y), row[4 * x + 2] = 255, row[4 * x + 3] = 0;
        tram.load_line({kFour8, 9u << 4 | 8u << 8, 1, 1, 0, 0}, y, row.data(), 512);
    }
    t.detail_weights.fill(0), t.detail_weights[2] = 31;
    auto expect = [](int texel) { return std::clamp(100 + 2 * texel - 255, 0, 255); };
    for (unsigned code = 1; code <= 4; ++code) {  // 32, 16, 8 and 4 detail texels to one
        t.size = 0x33 | code << 16;
        const int finer = 64 >> code;
        const ImpactSampler sampler(tram, t);
        CHECK(sampler.needs_footprint());
        unsigned wrong = 0;
        for (int at = 0; at < 8 * finer; at += 7) {  // the middle of a detail texel
            const float s = (static_cast<float>(at) + 0.5f) / static_cast<float>(8 * finer);
            const auto c = tram.sample(t, s, 1 - s, -4);
            wrong += std::abs(std::lround(c[0] * 255) - expect(at & 255)) > 1;
            wrong += std::abs(std::lround(c[1] * 255) - expect((8 * finer - 1 - at) & 255)) > 1;
            wrong += std::lround(c[2] * 255) != 255 || c[3] != 0;
            float f[4] = {1, 1, 1, 1};
            sampler.shade(f, s, 1 - s, 1.0f / 16, 1);
            for (unsigned k = 0; k < 4; ++k) wrong += std::abs(f[k] - c[k]) > 1e-5f;
        }
        CHECK_EQ(wrong, 0u);
    }
    // Half of it, and none for another footprint or a pixel of a whole texel.
    t.detail_weights[2] = 15;
    CHECK_EQ(std::lround(tram.sample(t, 0.5f, 0.5f, -4)[2] * 255), 223);
    for (float lambda : {-3.0f, 0.0f, 1.0f}) CHECK_EQ(std::lround(tram.sample(t, 0.5f, 0.5f, lambda)[2] * 255), 100);
}

// Points on pixel borders, as in a window of any size.
TEST(impact_ge_points_on_borders_do_not_slip) {
    TriangleList out;
    std::unique_ptr<ImpactGe> ge = std::make_unique<ImpactGe>(out);
    const u32 none = 0;
    ge->token(0x009, &none, 0);
    unsigned wrong = 0;
    for (unsigned size : {700u, 720u, 980u}) {
        const std::array<u32, 4> port{0, 0, size, size};
        ge->token(0x033, port.data(), 4);
        out.points.clear();
        ge->token(0x016, &none, 0);  // BEGIN_POINTS
        for (unsigned k = 0; k < size; ++k) {
            const float at = static_cast<float>(k) * (2.0f / static_cast<float>(size)) - 1.0f;
            const std::array<u32, 4> v{fbits(at), fbits(at), fbits(0), fbits(1)};
            ge->token(0x000, v.data(), 4);
        }
        ge->token(0x020, &none, 0);
        CHECK_EQ(out.points.size(), size);
        for (unsigned k = 0; k < out.points.size(); ++k) wrong += std::floor(out.points[k].x) != static_cast<float>(k) || std::floor(out.points[k].y) != static_cast<float>(k);
    }
    CHECK_EQ(wrong, 0u);
}
