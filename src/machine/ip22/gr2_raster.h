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
// The GR2's raster engine (RE3): its registers, frame buffer and depth
// buffer. A write to the instruction register draws at once.
#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "core/types.h"
#include "machine/ip22/gr2_gpu.h"

namespace vb::ip22 {

class Gr2Raster {
public:
    static constexpr int kWidth = 1280, kHeight = 1024;

    enum Reg : unsigned {
        kEnabRgb = 0x04, kFunc = 0x06, kNoPup = 0x08, kXyFrac = 0x09, kRgb = 0x0A, kYx = 0x0B, kPupData = 0x0C,
        kPatLow = 0x0D, kPatHigh = 0x0E, kDzi = 0x0F, kDzf = 0x10, kDr = 0x11, kDg = 0x12, kDb = 0x13, kZ = 0x14,
        kR = 0x15, kG = 0x16, kB = 0x17, kDx = 0x1A, kDy = 0x1B, kNumPix = 0x1C, kX = 0x1D, kY = 0x1E, kIr = 0x1F,
        kRwData = 0x20, kPixMask = 0x21, kAuxMask = 0x22, kWidData = 0x23, kAuxData = 0x24, kRwMode = 0x25,
        kAlignPat = 0x29, kEnabPat = 0x2A, kEnabDith = 0x2C, kEnabWid = 0x2D, kCurWid = 0x2E, kDepthFn = 0x2F,
        kEnabLwid = 0x31, kFbOption = 0x32, kUpacMode = 0x38, kYMin = 0x39, kYMax = 0x3A, kXMin = 0x3B, kXMax = 0x3C,
    };
    enum Instruction : u32 { kShaded = 1, kFlat = 2, kFlat4 = 3, kTopLine = 4, kBotLine = 5, kReadBuf = 6, kWriteBuf = 7 };
    enum RwMode : u32 { kFb = 0, kPup = 1, kUaux = 2, kZb = 3, kWid = 4, kFbPacked = 6, kZbPacked = 7 };
    static constexpr u32 kCopy = 3;  // FUNC: the source alone

    // How a pixel's colour is laid out in the frame buffer. The geometry
    // engines send 8 bits a channel (or an index in red); smaller pixels go
    // into both buffers and the plane mask picks one.
    enum Format : u32 { kRgb24 = 0, kRgb12 = 1, kCi12 = 2, kCi8 = 3, kRgb8 = 4, kRgb4 = 5 };

    Gr2Raster();
    void reset();

    void reg(unsigned r, u32 value);
    u32 reg(unsigned r) const { return reg_[r & 63]; }
    // A host read of RWDATA: the pixel there, then the next one is fetched.
    u32 read_data();

    // What the real board does with registers nobody has described, or in
    // its geometry engines: the pixel format, the depth and stencil tests
    // and the blending of shaded spans.
    void set_format(u32 format) { format_ = format; }
    void set_depth(bool test, u32 func, u32 write_mask) { ztest_ = test, zfunc_ = func & 7, zmask_ = write_mask & 0xFFFFFF; }
    struct Stencil {
        bool on = false;
        u8 func = 0, ref = 0, mask = 0, write_mask = 0;
        u8 fail = 0, zfail = 0, zpass = 0;  // 0 keep, 1 invert, 2 zero, 3 replace, 4 increment, 5 decrement
    };
    void set_stencil(const Stencil& s) { stencil_ = s; }
    // Factors: 0 zero, 1 one, 2 the other side's colour, 3 one minus that,
    // 4 source alpha, 5 one minus that.
    void set_blend(bool on, u32 src, u32 dst) { blend_ = on, blend_src_ = src, blend_dst_ = dst; }
    void set_alpha(u32 start, s32 step) { alpha_ = start, dalpha_ = step; }  // 8.11
    // A shaded span to the right in one go: what writing X, Y, NUMPIX, the
    // colour, its steps and IR does. DX is 1 and DY 0.
    void span(int x, int y, u32 n, const std::array<u32, 3>& start, const std::array<u32, 3>& step);
    // The depth buffer word: depth in bits 23:0, stencil above.
    void fill_depth(int x0, int y0, int x1, int y1, u32 value, u32 mask);  // x1, y1 exclusive
    // Screen to screen, the planes PIXMASK and AUXMASK select.
    void copy(int sx, int sy, int w, int h, int dx, int dy);
    // The same as OpenGL's pixel copy: zoomed, from one buffer of `bits`
    // deep pixels (0: a single buffer), through logic op, scissor and
    // window test.
    void copy_gl(int sx, int sy, int w, int h, int dx, int dy, unsigned zx, unsigned zy, unsigned bits, unsigned bank);

    // A pixel: window ID (31:28), overlay and popup planes (27:24), colour
    // (23:0). Row 0 is the bottom of the screen.
    // Only the rows asked for are sure to be up to date: the host's graphics
    // card may have newer ones.
    const std::vector<u32>& pixels(int y0 = 0, int y1 = kHeight - 1) const { return own(Gr2Gpu::kPixels, y0, y1, false), fb_; }
    const std::vector<u32>& depth(int y0 = 0, int y1 = kHeight - 1) const { return own(Gr2Gpu::kDepth, y0, y1, false), z_; }
    u64 pixels_drawn() const { return drawn_; }
    // Rows written since the display last looked, and whether there are any.
    std::vector<u8>& written_rows() { return row_written_; }
    bool& written() { return written_; }

    // Draw GL's primitives on the host's graphics card from here on (gr2_gpu.h);
    // false, with the reason, if there is none that can.
    bool use_gpu(std::string& error);
    Gr2Gpu* gpu();  // null: there is none, or it has failed
    // An item has been handed to it that may change these rows.
    void card_drew(int y0, int y1, double pixels) {
        std::fill(row_written_.begin() + y0, row_written_.begin() + y1 + 1, u8{1});
        written_ = true, drawn_ += static_cast<u64>(pixels);
    }

    static std::array<u32, 3> rgb332(u32 v);  // to 8 bits a channel
    static std::array<u32, 3> rgb121(u32 v);
    static std::array<u32, 3> rgb444(u32 v) { return {(v >> 4 & 0xF) * 17, (v & 0xF) * 17, (v >> 8 & 0xF) * 17}; }  // green lowest, then red

private:
    // Before the processor touches these rows (what is not on the screen does not count).
    void own(Gr2Gpu::Plane plane, int y0, int y1, bool write) const {
        if (!gpu_) return;
        y0 = std::max(y0, 0), y1 = std::min(y1, kHeight - 1);
        if (y0 <= y1) gpu_->host(plane, y0, y1, write);
    }
    void own_drawn(int y0, int y1) const {  // for drawing with the current tests
        own(Gr2Gpu::kPixels, y0, y1, true);
        if (ztest_ || stencil_.on) own(Gr2Gpu::kDepth, y0, y1, true);
    }
    void execute();
    template <bool kDepthStencil, bool kBlend> void shaded_span();
    template <bool kDepth, bool kDithered> void plain_span();
    void shaded();
    void smooth_line(bool top);
    void flat_span(unsigned step);
    u32 colour(s64 r, s64 g, s64 b, int x, int y) const;
    u32 blended(const std::array<u32, 3>& s, u32 a, u32 at, int x, int y) const;
    std::array<u32, 3> dst_rgb(u32 pixel) const;
    u32 pack(u32 rgb, int x, int y) const;
    u32 aux() const;
    u32 mask() const { return (reg_[kAuxMask] & 0xFF) << 24 | reg_[kPixMask]; }
    bool clip(int x, int y) const {
        return x >= x0_ && x <= x1_ && y >= y0_ && y <= y1_;
    }
    void set_clip();
    bool pattern(int x, u32 n) const;
    bool window_ok(u32 ir, u32 pixel) const;
    void store(std::size_t at, u32 src, u32 mask);
    bool depth_stencil(std::size_t at, s64 z);
    u32 plane_read(std::size_t at) const;
    void plane_write(std::size_t at, u32 data);
    void load_iterators();
    void step_iterators();
    void read_buffer();
    void write_buffer();
    void touch(int y) { row_written_[static_cast<std::size_t>(y)] = 1, written_ = true; }

    std::array<u32, 64> reg_{};
    std::vector<u32> fb_, z_;
    std::vector<u8> row_written_;
    bool written_ = true;
    u64 drawn_ = 0;
    int x0_ = 0, x1_ = 0, y0_ = 0, y1_ = 0;  // XMIN.. YMAX within the screen

    s64 ix_ = 0, iy_ = 0, iz_ = 0;  // 14 bits of fraction
    s64 ir_ = 0, ig_ = 0, ib_ = 0;  // 11 bits
    u32 left_ = 0;
    enum class Stream { None, Read, Write } stream_ = Stream::None;

    u32 format_ = 0;
    bool ztest_ = false;
    u32 zfunc_ = 0, zmask_ = 0;
    Stencil stencil_;
    bool blend_ = false;
    u32 blend_src_ = 0, blend_dst_ = 0;
    s64 alpha_ = 0;
    s32 dalpha_ = 0;

    std::unique_ptr<Gr2Gpu> gpu_;
};

}  // namespace vb::ip22
