// SPDX-License-Identifier: GPL-2.0-or-later AND BSD-3-Clause
// Written after the GR2 board of the IRIS emulator
// (https://github.com/techomancer/iris), which is under this licence:
//
// Copyright (c) 2026, Dominik Behr
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice, this
//    list of conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright notice,
//    this list of conditions and the following disclaimer in the documentation
//    and/or other materials provided with the distribution.
//
// 3. Neither the name of the copyright holder nor the names of its
//    contributors may be used to endorse or promote products derived from
//    this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
// DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
// FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
// CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
// OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// GR2 (XZ, Elan, Extreme) graphics tests, driven through the command FIFO.
// The scenes, the recorded command streams in tests/traces and the colours
// expected are those of the IRIS emulator's tests.
#include <bit>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "machine/ip22/gr2.h"
#include "store_port_write.h"
#include "test.h"

using namespace vb;
using namespace vb::ip22;

namespace {

constexpr u32 kData = 0x1DF, kFlush = 0x0A3;
constexpr u32 kWhite = 0xFFFFFF, kBlue = 0xFF0000;  // red in the low byte

struct Rig {
    u64 now = 0;
    Scheduler sched;
    Gr2 gr2;
    explicit Rig(Gr2::Model m = Gr2::kXz, bool threaded = true) : gr2((sched.set_clock([this] { return now; }), sched), 150.0e6, m, threaded) {}

    bool ports = false;  // write as translated code does
    unsigned by_port = 0;
    void w(u32 offset, u32 value) { wr(offset, 4, value); }
    void wr(u32 offset, unsigned size, u64 value) {
        if (ports) by_port += test::port_write(gr2, offset, size, value);
        else CHECK(gr2.write(offset, size, value));
    }
    u32 r(u32 offset) {
        u64 v = 0;
        CHECK(gr2.read(offset, 4, v));
        return static_cast<u32>(v);
    }
    void cmd(u32 index, u32 value = 0) { w(kFifo + index * 4, value); }
    void cmd(u32 index, float value) { cmd(index, std::bit_cast<u32>(value)); }
    void data(std::initializer_list<u32> values) {
        for (u32 v : values) cmd(kData, v);
    }
    void floats(u32 index, std::initializer_list<float> values) {
        for (float v : values) cmd(index, v);
    }

    // A 400 x 300 window at (64, 660), window coordinates as in OpenGL.
    void window() {
        cmd(0x1E5, 64u);
        data({660, 400, 300, 0x10, 0, 1, (463 << 11) | 64, (959 << 10) | 660, 0, 0, 0, 0, 0, 0});
        cmd(0x03B, 1.0f);
        floats(kData, {0, 399, 0, 299, 1073741823.0f, 1073741823.0f});
        cmd(0x03C);
        data({0, 0x7FF, 0x7FF});
        floats(0x038, {2.0f / 400, 0, 0, 0, 0, 2.0f / 300, 0, 0, 0, 0, -1, 0, -1, -1, 0, 1});
        floats(0x037, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
        cmd(0x013);  // flat
    }
    void clear(float red, float green, float blue) {
        cmd(0x104, red);
        floats(kData, {green, blue, 1});
        cmd(kFlush);
    }
    // Counterclockwise; the last vertex is blue.
    void triangle() {
        cmd(0x0F0);
        cmd(0x4F2);
        const float colour[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, at[3][2] = {{80, 60}, {320, 60}, {200, 240}};
        for (int i = 0; i < 3; ++i) {
            floats(0x1982, {colour[i][0], colour[i][1], colour[i][2]});
            floats(0xA63, {at[i][0], at[i][1], 0});
        }
        cmd(0x0F1);
        cmd(0x465);
        cmd(kFlush);
    }
    void replay(const char* name) {
        std::ifstream f(std::string(VB_TEST_TRACES "/gr2_") + name + ".trace");
        CHECK(f.good());
        for (std::string line; std::getline(f, line);) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream words(line);
            u32 index = 0, value = 0;
            words >> std::hex >> index >> value;
            if (index == Gr2Engine::kDmaData) w(kGeDma, value);
            else cmd(index, value);
        }
        CHECK(gr2.engine().unknown().empty());
    }
    u32 at(int x, int y) const {  // on the screen, from the bottom
        return gr2.raster().pixels()[static_cast<std::size_t>(y * Gr2Raster::kWidth + x)] & 0xFFFFFF;
    }
    u32 px(int x, int y) const { return at(64 + x, 660 + y); }

    static constexpr u32 kFifo = 0x40000, kGeDma = 0x6A068;
};

bool near(u32 got, u32 want, int tolerance) {
    for (int shift : {0, 8, 16})
        if (std::abs(static_cast<int>(got >> shift & 0xFF) - static_cast<int>(want >> shift & 0xFF)) > tolerance) return false;
    return true;
}

}  // namespace

TEST(gr2_board_version_tells_the_models_apart) {
    for (const auto& m : {Gr2::kIndigoElan, Gr2::kXz, Gr2::kElan, Gr2::kExtreme}) {
        Rig t(m);
        CHECK_EQ(~t.r(0x6C000) & 0xF, m.board_revision);  // read inverted
        if (m.board_revision < 4) CHECK(~t.r(0x6C008) & 0xC);  // the video part's revision has its own place
    }
}

// As the kernel starts the board: the microcode runs from the unstall on, and
// answers the first word of data by setting a finish flag.
TEST(gr2_microcode_start_is_noticed) {
    for (const bool threaded : {false, true}) {
        Rig t(Gr2::kXz, threaded);
        t.cmd(kData, 0u);
        CHECK_EQ(t.r(0x6A04C), 0u);  // not started
        t.w(0x6A078, 0);
        CHECK_EQ(t.r(0x6A04C), 0u);
        t.w(Rig::kGeDma, 0);  // not by way of the DMA port
        CHECK_EQ(t.r(0x6A04C), 0u);
        t.cmd(kData, 0u);
        CHECK(t.r(0x6A04C) != 0);
    }
}

// The Indigo's PROM writes pixels and reads them back.
TEST(gr2_prom_moves_pixels_by_dma) {
    Rig t(Gr2::kIndigoElan);
    t.cmd(401);  // set up for drawing
    t.cmd(417, 1u), t.data({10, 20, 12, 21});  // 3 by 2
    for (u32 i = 1; i <= 6; ++i) {
        CHECK_EQ(t.r(0x6A048), 0u);
        t.w(Rig::kGeDma, 0x100 | i);
    }
    CHECK_EQ(t.r(0x6A048), 1u);
    t.w(0x6A048, 0);
    CHECK_EQ(t.at(10, 20) & 0xFF, 1u);
    CHECK_EQ(t.at(12, 21) & 0xFF, 6u);
    t.cmd(417, 0u), t.data({11, 20, 13, 21});
    CHECK_EQ(t.r(0x6A048), 1u);
    for (u32 want : {2, 3, 0, 5, 6, 0}) CHECK_EQ(t.r(Rig::kGeDma), want);
}

TEST(gr2_clears_a_window_and_draws_a_flat_triangle) {
    Rig t;
    t.window();
    t.clear(0.5f, 0.75f, 1.0f);
    t.triangle();
    const u32 pink = 0xFFC080;
    CHECK_EQ(t.px(0, 0), pink);
    CHECK_EQ(t.px(399, 299), pink);
    CHECK_EQ(t.px(0, -1), 0u);   // outside of the window
    CHECK_EQ(t.px(-1, 0), 0u);
    CHECK_EQ(t.px(200, 120), kBlue);
    CHECK_EQ(t.px(80, 60), kBlue);
    CHECK_EQ(t.px(79, 60), pink);
    CHECK_EQ(t.px(200, 241), pink);
    CHECK_EQ(t.px(200, 59), pink);
    CHECK(t.gr2.engine().unknown().empty());
}

TEST(gr2_shades_smoothly_between_the_vertices) {
    Rig t;
    t.window();
    t.clear(0, 0, 0);
    t.cmd(0x013, 1u);
    t.triangle();
    CHECK(near(t.px(82, 61), 0x0000FF, 25));
    CHECK(near(t.px(317, 61), 0x00FF00, 25));
    CHECK(near(t.px(200, 120), 0x555555, 15));
}

TEST(gr2_culls_faces) {
    Rig t;
    t.window();
    const auto drawn = [&](u32 front, u32 back) {
        t.clear(0, 0, 0);
        t.cmd(0x01B, front);
        t.cmd(0x01C, back);
        t.triangle();
        return t.px(200, 120) != 0;
    };
    CHECK(drawn(0, 1));
    CHECK(!drawn(1, 0));
    t.cmd(0x108, 0u);  // clockwise is the front
    CHECK(!drawn(0, 1));
}

TEST(gr2_stipples_polygons_by_window_position) {
    Rig t;
    t.window();
    t.clear(0, 0, 0);
    const auto row = [](u32 r) { return r == 0 ? ~0u : 0x80000000u; };  // row 0 solid, else each 32nd pixel
    t.cmd(0x01F, 1u);
    for (u32 i = 0; i < 16; ++i) t.data({(row(30 - 2 * i) & 0xFFFF0000) | row(31 - 2 * i) >> 16});
    for (u32 i = 0; i < 16; ++i) t.data({row(30 - 2 * i) << 16 | (row(31 - 2 * i) & 0xFFFF)});
    t.cmd(0x0F3);
    t.cmd(0x4F5);
    const float corner[4][2] = {{0, 0}, {400, 0}, {400, 300}, {0, 300}};
    for (const auto& c : corner) {
        t.floats(0x1982, {1, 1, 1});
        t.floats(0x1263, {c[0], c[1]});
    }
    t.cmd(0x0F4);
    t.cmd(0x465);
    CHECK_EQ(t.px(5, 0), kWhite);
    CHECK_EQ(t.px(5, 32), kWhite);
    CHECK_EQ(t.px(0, 1), kWhite);
    CHECK_EQ(t.px(32, 1), kWhite);
    CHECK_EQ(t.px(1, 1), 0u);
    CHECK_EQ(t.px(31, 1), 0u);
    // OpenGL's clear leaves the pattern alone, IRIS GL's (in the last colour) is drawn with it.
    t.clear(0, 0, 0);
    CHECK_EQ(t.px(5, 0), 0u);
    CHECK_EQ(t.px(0, 1), 0u);
    t.cmd(0x09E, 0u);
    CHECK_EQ(t.px(5, 0), kWhite);
    CHECK_EQ(t.px(5, 32), kWhite);
    CHECK_EQ(t.px(32, 1), kWhite);
    CHECK_EQ(t.px(31, 1), 0u);
    t.cmd(0x01E, 0u);
    t.cmd(0x09E, 0u);
    CHECK_EQ(t.px(31, 1), kWhite);
}

// What IRIX 6.5.22's OpenGL library sends for four lit or fogged scenes.
TEST(gr2_directional_light) {
    Rig t;
    t.replay("lit");
    CHECK(near(t.at(32 + 200, 692 + 150), 0x8D88F0, 4));
}

TEST(gr2_local_light_and_spotlight) {
    Rig t;
    t.replay("litlocal");
    CHECK(near(t.at(0x40 + 200, 0x294 + 150), 0x4F417D, 6));
    CHECK(near(t.at(0x40 + 318, 0x294 + 150), 0x27260E, 3));  // in the spot
}

TEST(gr2_two_sided_lighting) {
    Rig t;
    t.replay("twoside");
    CHECK(near(t.at(0x60 + 110, 0x274 + 150), 0x2424F0, 3));
    CHECK(near(t.at(0x60 + 290, 0x274 + 150), 0x0A0A0A, 3));
}

TEST(gr2_fog) {
    Rig t;
    t.replay("fog");
    CHECK(near(t.at(0x80 + 41, 0x254 + 150), 0xFFFFFF, 4));
    CHECK(near(t.at(0x80 + 358, 0x254 + 150), 0x00FF00, 4));
    CHECK(near(t.at(0x80 + 200, 0x254 + 150), 0x80FF80, 6));
}

// Underlay planes, as IRIS GL uses them (flight's instruments): a colour index
// polygon in the upper two planes shows where the picture is black only.
TEST(gr2_underlay_shows_where_the_picture_is_black) {
    Rig t;
    constexpr u32 kDac = 0x6C0A0, kXmapAll = 0x6C1A0;
    for (u32 dac = 0; dac < 3; ++dac) {
        t.w(kDac + dac * 0x20, 4);
        t.w(kDac + dac * 0x20 + 8, 0xFF);  // read mask
        t.w(kDac + dac * 0x20, 0);
        for (u32 i = 0; i < 256; ++i) t.w(kDac + dac * 0x20 + 4, i);
    }
    const auto xmap = [&](u32 address, u32 port, u32 value) {
        t.w(kXmapAll + 20, address >> 8);
        t.w(kXmapAll + 16, address & 0xFF);
        t.w(kXmapAll + port, value);
    };
    xmap(0x1C44, 8, 0x32323200);  // underlay colour 1

    t.window();
    t.clear(0, 0, 0);
    t.triangle();
    t.cmd(0x004, 0xBu);  // the overlay visual
    t.cmd(0x005, 0u);
    t.cmd(0x003, 0xCu);  // its upper two planes
    t.cmd(0x7030, 1u);
    t.cmd(0x1A4);
    t.cmd(0x5AE);
    t.floats(0x1263, {0, 0, 399, 0, 399, 299, 0, 299});
    t.cmd(0x041);
    t.cmd(0x465);

    std::vector<u32> screen;
    unsigned width = 0, height = 0;
    const auto shown = [&](int x, int y) {  // in the window
        CHECK(t.gr2.render_full(screen, width, height));
        return screen[static_cast<std::size_t>((1023 - 660 - y) * 1280 + 64 + x)] & 0xFFFFFF;
    };
    xmap(0, 4, 0x07310900);  // 24 bits; the popup planes over it, the others under it
    CHECK_EQ(shown(200, 120), 0x0000FFu);  // the triangle
    CHECK_EQ(shown(10, 10), 0x323232u);
    xmap(0, 4, 0x07F10800);  // all four over it
    CHECK_EQ(shown(200, 120), 0x323232u);
    xmap(0, 4, 0x07310800);  // the popup planes only
    CHECK_EQ(shown(200, 120), 0x0000FFu);
    CHECK_EQ(shown(10, 10), 0u);

    // The cursor as lines across the whole screen.
    const auto vc1 = [&](u32 address, u32 value) {
        t.w(0x6C040 + 20, address >> 8);
        t.w(0x6C040 + 16, address & 0xFF);
        t.w(0x6C040 + 0, value);
    };
    xmap(0x1C01, 8, 0x00FF0000);
    vc1(0x22, 64 + 10), vc1(0x24, 35 + 1023 - 660 - 10), vc1(0x26, 0x0300);
    t.w(0x6C040 + 24, 0x30);
    for (const auto& [x, y] : {std::pair{10, 10}, {-64, 10}, {1215, 10}, {10, -660}, {10, 363}}) CHECK_EQ(shown(x, y), 0x00FF00u);
    CHECK_EQ(shown(11, 11), 0u);
}

// The engines on a thread of their own give the processor every answer, and
// leave every pixel, as when each command is carried out at once.
TEST(gr2_wide_dashed_and_smooth_lines) {
    Rig t;
    t.window();
    t.clear(0, 0, 0);
    const auto line = [&](float x0, float y0, float x1, float y1) {
        t.cmd(0x17C);
        t.cmd(0x4EB);
        t.floats(0x1982, {1, 1, 1});
        for (const auto& [x, y] : {std::pair{x0, y0}, std::pair{x1, y1}}) t.floats(0xA63, {x, y, 0});
        t.cmd(0x057), t.cmd(0x465), t.cmd(kFlush);
    };
    t.cmd(0x017, 4u), t.data({0});
    line(20, 100, 60, 100);
    line(100, 20, 100, 60);
    for (int i = 0; i < 8; ++i) {
        CHECK_EQ(t.px(40, 96 + i), i >= 2 && i < 6 ? kWhite : 0u);
        CHECK_EQ(t.px(96 + i, 40), i >= 2 && i < 6 ? kWhite : 0u);
    }
    t.cmd(0x017, 1u), t.data({0});
    t.cmd(0x018, 2u), t.cmd(0x016, 0x0C3Fu), t.data({0});  // 12 on, 8 off, 4 on, 8 off
    line(20, 150.5f, 120, 150.5f);
    for (int i = 0; i < 100; ++i) CHECK_EQ(t.px(20 + i, 150), (0x0C3F >> (i / 2 % 16) & 1) ? kWhite : 0u);
    t.cmd(0x018, 1u), t.cmd(0x016, 0xFFFFu), t.data({0});
    t.cmd(0x026, 1u), t.cmd(0x025, 1u), t.data({4, 5});
    t.cmd(0x022, 1u);
    line(20, 200, 60, 200);        // between two rows: half of each
    line(20, 220.5f, 60, 220.5f);  // in the middle of one
    CHECK(near(t.px(40, 199), 0x808080, 2));
    CHECK(near(t.px(40, 200), 0x808080, 2));
    CHECK_EQ(t.px(40, 198), 0u);
    CHECK_EQ(t.px(40, 220), kWhite);
    CHECK_EQ(t.px(40, 221), 0u);
}

// IRIS GL leaves its curves to the board.
TEST(gr2_curves) {
    Rig t;
    t.window();
    t.clear(0, 0, 0);
    t.floats(0x1982, {1, 1, 1});
    const auto curve = [&](std::initializer_list<std::array<float, 4>> points, bool rational) {
        t.cmd(0x087, 0u);
        t.cmd(0x088, rational ? 0x51u : 0x4Cu), t.data({4}), t.floats(kData, {-0.5f, 0.5f}), t.data({0, 0, 0});  // places from 1 to 3
        u32 i = 0;
        for (const auto& p : points) {
            t.cmd(rational ? 0x08B : 0x08A, i++), t.floats(kData, {p[0], p[1], p[2]});
            if (rational) t.floats(kData, {p[3]});
        }
        t.cmd(0x08D, 0u), t.cmd(0x09A, 0u);
        t.cmd(0x09B, 1.0f);
        for (int k = 1; k <= 20; ++k) t.cmd(kData, 1.0f + static_cast<float>(k) / 10);
        t.cmd(0x09C, 0u), t.cmd(0x09D, 0u), t.cmd(kFlush);
    };
    curve({{50, 200.5f, 0}, {100, 200.5f, 0}, {150, 200.5f, 0}, {200, 200.5f, 0}}, false);
    for (int x : {52, 100, 125, 197}) CHECK_EQ(t.px(x, 199) | t.px(x, 200), kWhite);
    CHECK_EQ(t.px(48, 200) | t.px(48, 199) | t.px(202, 200) | t.px(202, 199), 0u);
    // As far to the right as up at its middle, twice as heavy at its end
    curve({{50, 20, 0, 1}, {50, 45, 0, 1}, {100, 45, 0, 1}, {200, 40, 0, 2}}, true);
    int height = 0;
    for (int y = 15; y < 45; ++y)
        if (t.px(80, y)) height = y;
    CHECK(height > 28 && height < 38);
    CHECK_EQ(t.px(102, 20) | t.px(102, 19), 0u);
}

// Its surfaces of IRIX 4: a 2 by 2 one, seen from above, twice as far away at
// its right edge. A strip between two rows, then one of single places.
TEST(gr2_surfaces) {
    Rig t(Gr2::kIndigoElan);
    t.window();
    t.clear(0, 0, 0);
    t.floats(0x1982, {1, 1, 1});
    t.cmd(0x087, 0u);
    t.cmd(0x088, 0x51u), t.data({2}), t.floats(kData, {0, 1}), t.data({2}), t.floats(kData, {0, 0.5f});
    const std::array<float, 4> corners[] = {{20, 20, 0, 1}, {20, 60, 0, 1}, {200, 40, 0, 2}, {200, 120, 0, 2}};
    for (u32 i = 0; i < 4; ++i) t.cmd(0x08B, i), t.floats(kData, {corners[i][0], corners[i][1], corners[i][2], corners[i][3]});
    t.cmd(0x08D, 0u);
    t.cmd(0x08E, 0.0f), t.cmd(0x08F, 0u), t.cmd(0x08E, 1.0f);
    t.cmd(0x090, 0u), t.cmd(0x091, 0.0f), t.cmd(0x092, 0.5f), t.cmd(0x092, 1.0f), t.cmd(0x093, 0u);
    t.cmd(0x094, 0u);
    for (const auto& [u, v] : {std::pair{0.0f, 1.0f}, {1.0f, 1.0f}, {0.0f, 2.0f}})
        t.cmd(0x095, u), t.cmd(kData, v);
    t.cmd(0x099, 0u), t.cmd(0x09D, 0u), t.cmd(kFlush);
    for (int y : {22, 38, 42}) CHECK_EQ(t.px(25, y), kWhite);
    for (int y : {25, 38}) CHECK_EQ(t.px(95, y), kWhite);
    CHECK_EQ(t.px(95, 55) | t.px(103, 30) | t.px(25, 17) | t.px(18, 30), 0u);
}

// IRIX 4's own commands, as its login screen, clock and flight simulator send them.
TEST(gr2_iris_gl_of_irix_4) {
    Rig t(Gr2::kIndigoElan);
    t.window();
    t.clear(0, 0, 0);
    t.cmd(0x6831, 0xFF0000FFu);  // red
    t.cmd(0x03F), t.cmd(0x440);
    for (const auto& [x, y] : {std::pair{20.0f, 20.0f}, {60.0f, 20.0f}, {60.0f, 60.0f}, {20.0f, 60.0f}}) {
        t.floats(0x032, {1, 1});  // the place in a texture, which the board does not have
        t.floats(0x1263, {x, y});
    }
    t.cmd(0x041), t.cmd(0x465);
    t.cmd(0x05F), t.cmd(0x460);
    t.floats(0x1263, {100.5f, 40.5f}), t.floats(0x1263, {104.5f, 40.5f});
    t.cmd(0x061), t.cmd(0x465), t.cmd(kFlush);
    CHECK_EQ(t.px(40, 40), 0xFFu);
    CHECK_EQ(t.px(62, 40), 0u);
    CHECK_EQ(t.px(100, 40), 0xFFu);
    CHECK_EQ(t.px(102, 40), 0u);
    // A line from a place, and on from there
    t.cmd(0x05B), t.floats(0x85D, {100.5f, 100.5f, 0});
    for (const auto& [right, up] : {std::pair{10u, 0u}, {0u, 10u}}) {
        t.cmd(0x05E);
        for (u32 v : {right, up, 0u, 0u}) t.cmd(0x405D, v);
    }
    t.cmd(kFlush);
    CHECK_EQ(t.px(105, 100), 0xFFu);
    CHECK_EQ(t.px(110, 105), 0xFFu);
    CHECK_EQ(t.px(105, 105), 0u);
    // A polygon from there to the right and up
    t.cmd(0x044), t.cmd(0x440);
    for (const auto& [right, up] : {std::pair{20.0f, 0.0f}, {20.0f, 0.0f}, {0.0f, 20.0f}, {-20.0f, 0.0f}}) t.floats(0x064, {right, up, 0, 0});
    t.cmd(0x042), t.cmd(0x465), t.cmd(kFlush);
    CHECK_EQ(t.px(140, 120), 0xFFu);
    CHECK_EQ(t.px(128, 120), 0u);
    // A letter of 25 by 32 dots
    t.floats(0x866, {200, 100, 0});
    for (u32 v : {25u << 16 | 32, 0u, 26u << 16, 1u}) t.cmd(0x06E, v);
    for (u32 row = 0; row < 33; ++row) t.cmd(0x06E, row == 0 ? ~0u : row == 31 ? 0x80000000u : 0);
    t.cmd(kFlush);
    CHECK_EQ(t.px(224, 131), 0xFFu);
    CHECK_EQ(t.px(225, 131), 0u);
    CHECK_EQ(t.px(200, 130), 0u);
    CHECK_EQ(t.px(200, 100), 0xFFu);
    // A letter of 34 by 3 dots comes row by row from the bottom; another follows it
    t.floats(0x866, {300, 100, 0}), t.cmd(0x06F, 0u);
    for (const auto& [left, right] : {std::pair{0x80000000u, 0x40000000u}, {0u, 0u}, {0x1u, 0x80000000u}}) {
        t.cmd(0x070, 34u << 16 | 3), t.cmd(0x070, 2u), t.cmd(0x070, 2u);
        t.cmd(0x071, left), t.cmd(0, right), t.cmd(0, 0xDEADBEEF);
        t.cmd(0x072, 0u);
    }
    t.cmd(0x073, 40u << 16), t.cmd(0x073, 34u << 16 | 3);
    for (u32 v : {1u << 16 | 1, 0u, 0u, 1u}) t.cmd(0x069, v);
    for (u32 row = 0; row < 9; ++row) t.cmd(0x069, row ? 0u : 0x8000u);
    t.cmd(kFlush);
    for (const auto& [x, y] : {std::pair{300, 100}, {333, 100}, {331, 102}, {332, 102}, {340, 100}}) CHECK_EQ(t.px(x, y), 0xFFu);
    for (const auto& [x, y] : {std::pair{301, 100}, {334, 100}, {300, 101}, {330, 102}, {333, 102}}) CHECK_EQ(t.px(x, y), 0u);
    CHECK(t.gr2.engine().unknown().empty());
}

// A screen box covers the pixels at both ends (measured with SGI's library on the LG1).
TEST(gr2_iris_gl_boxes) {
    Rig t;
    t.window();
    t.clear(0, 0, 0);
    t.cmd(0x5913, 255u), t.cmd(0x5913, 0u), t.cmd(0x5913, 0u);
    t.cmd(0x4053, 30u);
    for (u32 v : {50u, 10u, 20u}) t.cmd(0x41DF, v);
    t.cmd(kFlush);
    for (const auto& [x, y] : {std::pair{10, 20}, {30, 20}, {10, 50}, {30, 50}}) CHECK_EQ(t.px(x, y), 0xFFu);
    for (const auto& [x, y] : {std::pair{9, 30}, {31, 30}, {20, 19}, {20, 51}}) CHECK_EQ(t.px(x, y), 0u);
}

// A small bitmap after a raster position the library worked out, as Open Inventor's label under IRIX 5.3.
TEST(gr2_bitmap_at_a_given_raster_position) {
    Rig t;
    t.window();
    t.clear(0, 0, 0);
    t.cmd(0x106, 1u);
    for (float v : {6154.0f, 6164.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f}) t.floats(0x1DF, {v});
    t.cmd(0x06C, 3u << 16 | 2), t.cmd(0x06C, 0u), t.cmd(0x06C, 5u << 16), t.cmd(0x06C, 1u);
    for (u32 row = 0; row < 9; ++row) t.cmd(0x1DF, row == 0 ? 0x80000000u : row == 1 ? 0x20000000u : 0);
    t.cmd(kFlush);
    CHECK_EQ(t.px(10, 21), 0xFFu);
    CHECK_EQ(t.px(12, 20), 0xFFu);
    CHECK_EQ(t.px(10, 20), 0u);
    CHECK(t.gr2.engine().unknown().empty());
}

// IRIX 4 lights when there are lights; the last of normal and colour decides, unless the colour goes to the material.
TEST(gr2_lighting_of_irix_4) {
    Rig t(Gr2::kIndigoElan);
    t.window();
    t.clear(0, 0, 0);
    t.w(0x6A078, 0), t.cmd(0, 0u);  // its microcode has started; the flush has another number there
    const auto box = [&](float x) {
        t.cmd(0x03F), t.cmd(0x440);
        for (const auto& [right, up] : {std::pair{0.0f, 0.0f}, {20.0f, 0.0f}, {20.0f, 20.0f}, {0.0f, 20.0f}}) t.floats(0x1263, {x + right, 20 + up});
        t.cmd(0x041), t.cmd(0x465), t.cmd(kFlush + 1);
    };
    t.cmd(0x081, 0u), t.cmd(0x081, 0u);
    t.floats(0x075, {0, 0, 0}), t.floats(0x076, {0, 0, 0}), t.floats(0x078, {0, 0, 0}), t.floats(0x07A, {1, 0, 0, 1}), t.floats(0x07C, {0, 0, 0});
    t.floats(0x080, {5, 0}), t.floats(0x080, {6, -1}), t.floats(0x080, {4, 0});
    t.floats(0x07E, {1, 1, 1}), t.floats(0x07F, {0, 0, 1, 0});
    t.floats(0x080, {10, 1});
    t.cmd(0x6831, 0xFF00FF00u);  // green
    t.floats(0x035, {0, 0, 1}), box(20);
    t.cmd(0x6831, 0xFF00FF00u), box(60);
    t.cmd(0x081, 1u), t.cmd(0x081, 3u);  // the colour to the diffuse light
    t.floats(0x035, {0, 0, 1}), t.cmd(0x6831, 0xFFFF0000u), box(100);
    CHECK_EQ(t.px(30, 30), 0xFFu);
    CHECK_EQ(t.px(70, 30), 0xFF00u);
    CHECK_EQ(t.px(110, 30), 0xFF0000u);
}

// X's drawing, as its server on the Elan (and with commands 355 to 357 on the Extreme) sends it; y counts from the top.
TEST(gr2_x_lines_dashes_points_and_images) {
    Rig t;
    const auto begin = [&](u32 mode, u32 colour, u32 op) {
        t.cmd(300, 0u), t.cmd(331, mode), t.cmd(309, 0u);
        t.cmd(332, colour), t.data({0xFFFFFF, op, 0});
    };
    const auto at = [&](u32 x, u32 y) { return t.at(static_cast<int>(x), static_cast<int>(1023 - y)); };
    const auto box = [&](u32 colour) { begin(0, colour, 3), t.cmd(304, 0u), t.data({100, 100, 160, 160}), t.cmd(490, 0u); };
    box(0x202020);
    begin(0, 0x0000FF, 3);  // two whole lines, their last points too
    t.cmd(356, 0u), t.data({100, 100, 110, 100, 100, 102, 100, 106, 1280, 1024, 1280, 1024}), t.cmd(490, 0u);
    CHECK_EQ(at(110, 100), 0xFFu);
    CHECK_EQ(at(100, 106), 0xFFu);
    CHECK_EQ(at(111, 100), 0x202020u);
    for (const u32 cmd : {301u, 355u}) {  // lines without their last points
        const u32 y = cmd == 301 ? 114 : 116;
        t.cmd(cmd, 0u), t.data({130, y, 135, y, 135, y, 140, y, 1280, 1024, 1280, 1024}), t.cmd(490, 0u);
        CHECK_EQ(at(130, y), 0xFFu);
        CHECK_EQ(at(139, y), 0xFFu);
        CHECK_EQ(at(140, y), 0x202020u);
    }
    t.cmd(303, 0u), t.data({120, 120, 122, 121, 1280, 1024}), t.cmd(490, 0u);
    CHECK_EQ(at(120, 120), 0xFFu);
    CHECK_EQ(at(122, 121), 0xFFu);
    CHECK_EQ(at(121, 120), 0x202020u);
    t.cmd(354, 0u), t.data({0x863F, 100, 110, 120, 110, 0xFFFF, 0, 0, 0, 0}), t.cmd(490, 0u);  // 6 on, 3 off, 2 on, 4 off, 1 on
    for (u32 i = 0; i < 20; ++i) CHECK_EQ(at(100 + i, 110), (0x863F >> i % 16 & 1) ? 0xFFu : 0x202020u);
    CHECK_EQ(at(120, 110), 0x202020u);  // without the last point
    t.cmd(307, 0u), t.data({140, 140, 4, static_cast<u32>(-2), 4, 3}), t.cmd(490, 0u);  // three points of a line left and down
    CHECK_EQ(at(140, 140), 0xFFu);
    CHECK_EQ(at(139, 141), 0xFFu);  // halfway: aside
    CHECK_EQ(at(139, 142), 0xFFu);
    CHECK_EQ(at(138, 143), 0x202020u);
    // A small bitmap with its ground, and a copy that combines
    t.cmd(312, 0x0000FFu), t.cmd(311, 0x00FF00u), t.cmd(313, 1u);
    t.cmd(323, 104u), t.data({130, 4, 1, 0xA0000000, 0, 0, 0, 0, 0, 0, 0}), t.cmd(313, 0u);
    CHECK_EQ(at(104, 130), 0xFFu);
    CHECK_EQ(at(105, 130), 0xFF00u);
    CHECK_EQ(at(108, 130), 0x202020u);
    begin(0, 0, 6);
    t.cmd(340, 0u), t.data({0, 104, 130, 2, 1, 105, 130});
    CHECK_EQ(at(105, 130), 0xFFFFu);
    // 16-bit pixels, the first two bytes unused
    begin(0, 0, 3);
    t.cmd(342, 150u), t.data({150, 2, 1, 2, 1, 2, 0x11112222, 0x33334444});
    CHECK_EQ(at(150, 150), 0x2222u);
    CHECK_EQ(at(151, 150), 0x3333u);
}

TEST(gr2_thread_changes_nothing_the_processor_sees) {
    Rig with(Gr2::kXz, true), without(Gr2::kXz, false);
    with.ports = true;
    u32 random = 1;
    const auto next = [&random] { return random = random * 1103515245u + 12345u, random >> 16; };
    std::vector<std::pair<u32, u32>> words;
    for (const char* name : {"lit", "litlocal", "twoside", "fog"}) {
        std::ifstream f(std::string(VB_TEST_TRACES "/gr2_") + name + ".trace");
        for (std::string line; std::getline(f, line);) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream in(line);
            u32 index = 0, value = 0;
            in >> std::hex >> index >> value;
            words.emplace_back(index == Gr2Engine::kDmaData ? Rig::kGeDma : Rig::kFifo + index * 4, value);
        }
    }
    CHECK(words.size() > 1000);
    // What the kernel and the X server read back: the version with the
    // finish flags, those alone, shared memory, a raster register.
    constexpr u32 kReads[] = {0x6A040, 0x6A048, 0x6A04C, 0x6A100, 0x6B000, 0x00C08, 0x6C200 + 4 * 0x1D, 0x6A068};
    for (unsigned round = 0; round < 12; ++round) {
        const u32 every = round % 3 == 0 ? 20 : round % 3 == 1 ? 700 : 20000;  // reads often, now and then, hardly
        for (const auto& [at, value] : words) {
            if (at % 8 == 0 && next() % 50 == 0) {  // with a second command after it
                const u64 pair = u64{value} << 32 | next();
                with.wr(at, 8, pair), without.wr(at, 8, pair);
            } else {
                with.w(at, value), without.w(at, value);
            }
            if (next() % every) continue;
            const u32 reg = kReads[next() % std::size(kReads)];
            CHECK_EQ(with.r(reg), without.r(reg));
            if (next() % 4 == 0) with.w(0x6B000, 0), without.w(0x6B000, 0);
        }
        CHECK_EQ(with.gr2.pixels_drawn(), without.gr2.pixels_drawn());
        CHECK(with.gr2.raster().pixels() == without.gr2.raster().pixels());
        CHECK(with.gr2.raster().depth() == without.gr2.raster().depth());
    }
    with.cmd(0x0F0);
    CHECK(with.by_port > 10000);
    with.gr2.reset();  // with commands still waiting
    CHECK_EQ(with.r(0x6B000), 0u);
}

// The host's graphics card draws the picture the processor does, but for a
// rounding here and there: the recorded scenes, and a mixture of everything
// in one another's order, with the board's own drawing and reading in
// between. Without a card that can there is nothing to test.
TEST(gr2_gl_on_the_graphics_card_is_the_same) {
    const auto compare = [](const char* what, const auto& draw, int tolerance, double few) {
        Rig cpu, card;
        std::string error;
        if (!card.gr2.use_gpu(error)) {
            std::printf("  (skipped: %s)\n", error.c_str());
            return;
        }
        draw(cpu), draw(card);
        const auto &a = cpu.gr2.raster().pixels(), &b = card.gr2.raster().pixels();
        const auto &za = cpu.gr2.raster().depth(), &zb = card.gr2.raster().depth();
        unsigned drawn = 0, differ = 0, depths = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            drawn += a[i] != 0;
            differ += !near(a[i], b[i], tolerance) || (a[i] ^ b[i]) >> 24;
            depths += std::abs(static_cast<int>(za[i] << 8) / 256 - static_cast<int>(zb[i] << 8) / 256) > 64 || (za[i] ^ zb[i]) >> 24;
        }
        if (differ > drawn * few || depths > drawn * few) std::printf("  %s: of %u pixels %u differ, %u in depth\n", what, drawn, differ, depths);
        CHECK(drawn > 1000);
        CHECK(differ <= drawn * few);
        CHECK(depths <= drawn * few);
    };
    for (const char* name : {"lit", "litlocal", "twoside", "fog"}) compare(name, [&](Rig& t) { t.replay(name); }, 3, 0.001);
    for (const u32 visual : {4u, 2u, 1u, 9u}) {  // 24, 12 and 8 bits, colour indexes
        const auto mixture = [&](Rig& t) {
            t.window();
            t.cmd(0x03B, 1.0f);  // depths of 24 bits
            t.floats(kData, {0, 399, 0, 299, 4194303.0f, 4194303.0f});
            t.cmd(0x004, visual);
            t.cmd(0x011, 1u);
            t.cmd(0x00A, 0xFFFFFFu);
            const auto clear = [&t] {
                t.cmd(0x0A0, 0.2f);
                t.floats(kData, {0.4f, 0.1f, 1});
                t.data({0x7FFFFF, 0});
            };
            clear();
            u32 seed = 11;
            const auto unit = [&] { return seed = seed * 1664525u + 1013904223u, static_cast<float>(seed >> 16) / 65535.0f; };
            for (int k = 0; k < 3000; ++k) {
                if (k % 7 == 0) t.cmd(0x014, u32{k / 7 % 3 != 0}), t.cmd(0x024, 3u);
                if (k % 11 == 0) t.cmd(0x013, u32{k / 11 % 2 != 0});
                if (k % 13 == 0) t.cmd(0x025, u32{k / 13 % 2 != 0}), t.cmd(0x025, 4u), t.cmd(0x025, 5u);
                if (k % 17 == 0) t.cmd(0x022, u32{k / 17 % 2 != 0}), t.cmd(0x017, 1u + static_cast<u32>(k) / 17 % 4), t.cmd(0x017, 0u);
                if (k % 23 == 0) t.cmd(0x016, k / 23 % 2 ? 0xF0F3u : 0xFFFFu), t.cmd(0x016, 0u);
                if (k % 29 == 0) {
                    if (k / 29 % 2) {
                        t.cmd(0x01F, 0u);
                        for (u32 i = 0; i < 32; ++i) t.cmd(kData, 0xF0C3A511u * (i + 1));
                    } else t.cmd(0x01E, 0u);
                }
                if (k % 1100 == 1099) clear();
                if (k % 1450 == 30) t.cmd(0x09E, 0u);  // in the pattern
                if (k % 600 == 599) t.at(k % 400, 700);  // looked at in between
                const float x = unit() * 440 - 20, y = unit() * 340 - 20, size = k % 50 ? 40.0f : 300.0f;
                const u32 kind = k % 5 == 1 ? 0x4EB : k % 5 == 2 ? 0x523 : 0x4F2;  // a line, a point, triangles
                t.cmd(kind);
                for (int i = 0; i < (kind == 0x4F2 ? 3 : kind == 0x4EB ? 2 : 1); ++i) {
                    t.floats(0x2182, {unit(), unit(), unit(), unit()});
                    t.floats(0xA63, {x + (unit() - 0.5f) * size, y + (unit() - 0.5f) * size, unit()});
                }
                t.cmd(0x465);
                t.cmd(0x0F1);
            }
        };
        compare(visual == 4 ? "24 bits" : visual == 2 ? "12 bits" : visual == 1 ? "8 bits" : "indexes", mixture, 3, 0.001);
    }
}
