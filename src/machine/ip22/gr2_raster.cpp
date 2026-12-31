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
// GR2 raster engine (see gr2_raster.h). Register layout and meaning follow
// MAME's model of the RE2, its predecessor.
#include "machine/ip22/gr2_raster.h"

#include <algorithm>

#include "core/log.h"

namespace vb::ip22 {

namespace {

constexpr u32 kRegMask[64] = {
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x0000000f, 0x00000003,
    0x00000001, 0x0000000f, 0x07ffffff, 0x003fffff, 0x00000003, 0x0000ffff, 0x0000ffff, 0x00ffffff,
    0x00003fff, 0x00ffffff, 0x000fffff, 0x000fffff, 0x00ffffff, 0x007fffff, 0x0007ffff, 0x0007ffff,
    0x0000ffff, 0x000000ff, 0x0000ffff, 0x0000ffff, 0x000007ff, 0x0000ffff, 0x000007ff, 0x00000007,
    0xffffffff, 0x00ffffff, 0x000001ff, 0x0000000f, 0x0000000f, 0x00000007, 0x00000001, 0x00000003,
    0x0000003f, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x00000001, 0x0000000f, 0x0000000f,
    0x000000ff, 0x00000001, 0x00000003, 0x0003ffff, 0x00000001, 0x00003fff, 0x00000001, 0x000000ff,
    0x00000003, 0x000007ff, 0x000007ff, 0x00000fff, 0x00000fff, 0x00000001, 0x00000001, 0x00000000,
};

constexpr u32 kBayer[4][4] = {{0, 12, 3, 15}, {8, 4, 11, 7}, {2, 14, 1, 13}, {10, 6, 9, 5}};

// A channel's 8 bits dithered to 4: by threshold, then value.
constexpr auto kDithered = [] {
    std::array<std::array<u8, 256>, 16> table{};
    for (u32 t = 0; t < 16; ++t)
        for (u32 p = 0; p < 256; ++p) {
            const u32 s = p - (p >> 4);
            table[t][p] = static_cast<u8>((s >> 4) + ((s & 15) > t ? 1 : 0));
        }
    return table;
}();

s64 sext(u32 v, unsigned bits) { return static_cast<s64>(static_cast<s32>(v << (32 - bits)) >> (32 - bits)); }

u32 channel(s64 v) { return static_cast<u32>(std::clamp<s64>(v >> 11, 0, 255)); }

u32 logic_op(u32 func, u32 s, u32 d) {
    switch (func & 0xF) {
        case 0: return 0;
        case 1: return s & d;
        case 2: return s & ~d;
        case 3: return s;
        case 4: return ~s & d;
        case 5: return d;
        case 6: return s ^ d;
        case 7: return s | d;
        case 8: return ~(s | d);
        case 9: return ~(s ^ d);
        case 10: return ~d;
        case 11: return s | ~d;
        case 12: return ~s;
        case 13: return ~s | d;
        case 14: return ~(s & d);
        default: return ~0u;
    }
}

bool compare(u32 func, u32 a, u32 b) {  // GL's order: never, less, ... always
    switch (func & 7) {
        case 0: return false;
        case 1: return a < b;
        case 2: return a == b;
        case 3: return a <= b;
        case 4: return a > b;
        case 5: return a != b;
        case 6: return a >= b;
        default: return true;
    }
}

constexpr std::size_t offset(int x, int y) {
    return static_cast<std::size_t>(y) * Gr2Raster::kWidth + static_cast<std::size_t>(x);
}

}  // namespace

Gr2Raster::Gr2Raster() { reset(); }

void Gr2Raster::reset() {
    constexpr std::size_t n = static_cast<std::size_t>(kWidth) * kHeight;
    reg_.fill(0);
    fb_.assign(n, 0);
    z_.assign(n, 0);
    row_written_.assign(kHeight, 1);
    written_ = true;
    ix_ = iy_ = iz_ = ir_ = ig_ = ib_ = alpha_ = 0;
    dalpha_ = 0;
    left_ = 0;
    stream_ = Stream::None;
    format_ = 0;
    ztest_ = blend_ = false;
    zfunc_ = zmask_ = blend_src_ = blend_dst_ = 0;
    stencil_ = {};
    set_clip();
    if (gpu_) gpu_->all_new();
}

bool Gr2Raster::use_gpu(std::string& error) {
    gpu_ = Gr2Gpu::create({fb_.data(), z_.data()}, error);
    return gpu_ != nullptr;
}

Gr2Gpu* Gr2Raster::gpu() {
    if (gpu_ && gpu_->failed()) {
        VB_LOG(Error, "gr2", "the graphics card (%s) stopped answering: drawing on the processor from here on", gpu_->device().c_str());
        gpu_.reset();
    }
    return gpu_.get();
}

void Gr2Raster::set_clip() {
    x0_ = static_cast<int>(reg_[kXMin]), x1_ = std::min(static_cast<int>(reg_[kXMax]), kWidth - 1);
    y0_ = static_cast<int>(reg_[kYMin]), y1_ = std::min(static_cast<int>(reg_[kYMax]), kHeight - 1);
}

void Gr2Raster::reg(unsigned r, u32 value) {
    r &= 63;
    const u32 v = value & kRegMask[r];
    reg_[r] = v;
    switch (r) {
        case kRgb:  // 9-9-9, into the iterators' integer parts
            reg_[kR] = ((v >> 18) & 0x1FF) << 11;
            reg_[kG] = (((v >> 9) & 0x1FF) << 11) & kRegMask[kG];
            reg_[kB] = ((v & 0x1FF) << 11) & kRegMask[kB];
            break;
        case kYx:
            reg_[kX] = v & 0xFFF;
            reg_[kY] = (v >> 12) & 0x7FF;
            break;
        case kXMin: case kXMax: case kYMin: case kYMax: set_clip(); break;
        case kIr: execute(); break;
        case kRwData:
            if (stream_ == Stream::Write) write_buffer();
            break;
        default: break;
    }
}

u32 Gr2Raster::read_data() {
    const u32 v = reg_[kRwData];
    if (stream_ == Stream::Read) read_buffer();
    return v;
}

void Gr2Raster::load_iterators() {
    ix_ = static_cast<s64>(reg_[kX]) << 14;
    iy_ = static_cast<s64>(reg_[kY]) << 14;
    // The start's fraction, in 1/16 pixel, belongs to the minor axis: the
    // other one steps by whole pixels from a whole one.
    const s64 frac = static_cast<s64>(reg_[kXyFrac] & 0xF) << 10;
    const s64 dx = sext(reg_[kDx], 16);
    if (dx == 0x4000 || dx == -0x4000) iy_ |= frac;
    else ix_ |= frac;
    iz_ = sext(reg_[kZ], 24) * (1 << 14);
    ir_ = reg_[kR], ig_ = reg_[kG], ib_ = reg_[kB];
    left_ = reg_[kNumPix];
}

void Gr2Raster::step_iterators() {
    ix_ += sext(reg_[kDx], 16);
    iy_ += sext(reg_[kDy], 16);
    iz_ += sext(reg_[kDzi], 24) * (1 << 14) + static_cast<s64>(reg_[kDzf]);
    ir_ += sext(reg_[kDr], 24);
    ig_ += sext(reg_[kDg], 20);
    ib_ += sext(reg_[kDb], 20);
    alpha_ += dalpha_;
}

void Gr2Raster::execute() {
    load_iterators();
    if (gpu_ && left_ && reg_[kIr] != kReadBuf && reg_[kIr] != kWriteBuf) {
        const int from = static_cast<int>(iy_ >> 14), to = static_cast<int>((iy_ + sext(reg_[kDy], 16) * (left_ - 1)) >> 14);
        own_drawn(std::min(from, to), std::max(from, to));
    }
    switch (reg_[kIr]) {
        case kShaded: shaded(); break;
        case kFlat: flat_span(5); break;
        case kFlat4: flat_span(20); break;
        case kReadBuf:
            stream_ = Stream::Read;
            read_buffer();
            break;
        case kWriteBuf: stream_ = left_ ? Stream::Write : Stream::None; break;
        case kTopLine: smooth_line(true); break;
        case kBotLine: smooth_line(false); break;
        default: break;
    }
}

// One half of a smooth line: the pixels it lies on or the ones above, as opaque as it covers them.
void Gr2Raster::smooth_line(bool top) {
    const s64 dx = sext(reg_[kDx], 16);
    const bool along_x = dx == 0x4000 || dx == -0x4000;
    for (u32 n = left_; n; --n) {
        const s64 part = (along_x ? iy_ : ix_) & 0x3FFF, alpha = alpha_;
        alpha_ = alpha * (top ? part : 0x4000 - part) >> 14;
        left_ = 1;
        shaded();
        alpha_ = alpha;
        step_iterators();
    }
}

void Gr2Raster::shaded() {
    const bool zs = ztest_ || stencil_.on, mix = blend_ && format_ != kCi12 && format_ != kCi8;
    // Most spans: to the right, in true colour, every pixel copied.
    const bool dithered = format_ == kRgb12 && reg_[kEnabDith];
    if (!mix && !stencil_.on && !reg_[kEnabPat] && !reg_[kEnabWid] && reg_[kFunc] == kCopy && (format_ == kRgb24 || dithered) &&
        reg_[kDx] == 0x4000 && !reg_[kDy]) {
        if (zs) dithered ? plain_span<true, true>() : plain_span<true, false>();
        else dithered ? plain_span<false, true>() : plain_span<false, false>();
        return;
    }
    if (zs) mix ? shaded_span<true, true>() : shaded_span<true, false>();
    else mix ? shaded_span<false, true>() : shaded_span<false, false>();
}

void Gr2Raster::span(int x, int y, u32 n, const std::array<u32, 3>& start, const std::array<u32, 3>& step) {
    reg_[kX] = static_cast<u32>(x) & kRegMask[kX], reg_[kY] = static_cast<u32>(y) & kRegMask[kY];
    reg_[kNumPix] = n & kRegMask[kNumPix];
    reg_[kR] = start[0] & kRegMask[kR], reg_[kG] = start[1] & kRegMask[kG], reg_[kB] = start[2] & kRegMask[kB];
    reg_[kDr] = step[0] & kRegMask[kDr], reg_[kDg] = step[1] & kRegMask[kDg], reg_[kDb] = step[2] & kRegMask[kDb];
    reg_[kIr] = kShaded;
    own_drawn(y, y);
    load_iterators();
    shaded();
}

u32 Gr2Raster::colour(s64 r, s64 g, s64 b, int x, int y) const {
    if (format_ == kCi12) {
        const u32 i = static_cast<u32>(std::clamp<s64>(r >> 11, 0, 0xFFF));
        return i | i << 12;
    }
    if (format_ == kCi8) {
        const u32 i = channel(r);
        return i | i << 8;
    }
    return pack(channel(r) | channel(g) << 8 | channel(b) << 16, x, y);
}

u32 Gr2Raster::pack(u32 rgb, int x, int y) const {
    switch (format_) {
        case kRgb12: {
            u32 v = 0;
            if (reg_[kEnabDith]) {
                const auto& d = kDithered[kBayer[x & 3][y & 3]];
                v = u32{d[rgb & 0xFF]} << 4 | u32{d[(rgb >> 8) & 0xFF]} | u32{d[(rgb >> 16) & 0xFF]} << 8;
            } else {
                v = (rgb & 0xF0) | ((rgb >> 12) & 0xF) | ((rgb >> 12) & 0xF00);
            }
            return v | v << 12;
        }
        case kRgb8: {  // 3-3-2: red 7:5, blue 4:3, green 2:0
            const u32 v = (rgb & 0xE0) | ((rgb >> 19) & 0x18) | ((rgb >> 13) & 7);
            return v | v << 8;
        }
        case kRgb4: {  // 1-2-1: red 3, green 2:1, blue 0
            const u32 v = ((rgb >> 4) & 8) | ((rgb >> 13) & 6) | ((rgb >> 23) & 1);
            return v | v << 4;
        }
        default: return rgb & 0xFFFFFF;
    }
}

std::array<u32, 3> Gr2Raster::rgb121(u32 v) { return {((v >> 3) & 1) * 255, ((v >> 1) & 3) * 85, (v & 1) * 255}; }

std::array<u32, 3> Gr2Raster::rgb332(u32 v) {
    auto c3 = [](u32 c) { return c << 5 | c << 2 | c >> 1; };
    return {c3((v >> 5) & 7), c3(v & 7), ((v >> 3) & 3) * 0x55};
}

// The colour under a blended pixel, from the buffer being drawn.
std::array<u32, 3> Gr2Raster::dst_rgb(u32 p) const {
    const u32 planes = reg_[kPixMask];
    switch (format_) {
        case kRgb12: return rgb444(planes & 0xFFF ? p : p >> 12);
        case kRgb8: return rgb332(planes & 0xFF ? p & 0xFF : (p >> 8) & 0xFF);
        case kRgb4: return rgb121(planes & 0xF ? p & 0xF : (p >> 4) & 0xF);
        default: return {p & 0xFF, (p >> 8) & 0xFF, (p >> 16) & 0xFF};
    }
}

u32 Gr2Raster::blended(const std::array<u32, 3>& s, u32 a, u32 pixel, int x, int y) const {
    const std::array<u32, 3> d = dst_rgb(pixel);
    auto factor = [a](u32 code, u32 other) -> u32 {
        switch (code) {
            case 0: return 0;
            case 2: return other;
            case 3: return 255 - other;
            case 4: return a;
            case 5: return 255 - a;
            default: return 255;
        }
    };
    u32 out = 0;
    for (unsigned k = 0; k < 3; ++k) {
        const u32 v = (s[k] * factor(blend_src_, d[k]) + d[k] * factor(blend_dst_, s[k]) + 127) / 255;
        out |= std::min(v, 255u) << (8 * k);
    }
    return pack(out, x, y);
}

u32 Gr2Raster::aux() const {
    if (reg_[kNoPup]) return reg_[kWidData] << 28 | reg_[kAuxData] << 24;
    return reg_[kWidData] << 28 | (reg_[kAuxData] & 3) << 26 | reg_[kPupData] << 24;
}

bool Gr2Raster::pattern(int x, u32 n) const {
    if (!reg_[kEnabPat]) return true;
    const u32 i = (reg_[kAlignPat] ? static_cast<u32>(x) : n) & 31;
    return ((reg_[kPatHigh] << 16 | reg_[kPatLow]) >> (31 - i)) & 1;
}

bool Gr2Raster::window_ok(u32 ir, u32 pixel) const {
    if (!reg_[kEnabWid]) return true;
    if ((ir == kTopLine || ir == kBotLine) && !reg_[kEnabLwid]) return true;
    const u32 differ = (pixel >> 28) ^ reg_[kCurWid];
    if (reg_[kFbOption] & 1) return !(differ & (reg_[kDepthFn] & 8 ? 0xE : 0xF));
    return !(differ & 3);
}

inline void Gr2Raster::store(std::size_t at, u32 src, u32 mask) {
    const u32 d = fb_[at];
    const u32 v = reg_[kFunc] == kCopy ? src : logic_op(reg_[kFunc], src, d);
    fb_[at] = (d & ~mask) | (v & mask);
    ++drawn_;
}

// The stencil and depth tests of one pixel, with what they write.
bool Gr2Raster::depth_stencil(std::size_t at, s64 iz) {
    const u32 word = z_[at];
    u32 updated = word;
    bool pass = true;
    unsigned op = 0;
    const Stencil& s = stencil_;
    if (s.on && !compare(s.func, s.ref & s.mask, (word >> 24) & s.mask)) pass = false, op = s.fail;
    if (pass && ztest_) {
        // Depth is signed: IRIS GL uses all 24 bits, OpenGL the positive half.
        const u32 z = static_cast<u32>(std::clamp<s64>(iz >> 14, -0x800000, 0x7FFFFF)) & 0xFFFFFF;
        if (compare(zfunc_, z ^ 0x800000, (word & 0xFFFFFF) ^ 0x800000)) updated = (updated & ~zmask_) | (z & zmask_);
        else pass = false, op = s.zfail;
    }
    if (pass) op = s.zpass;
    if (s.on) {
        const u32 old = updated >> 24;
        u32 v = old;
        switch (op) {
            case 1: v = ~old & 0xFF; break;
            case 2: v = 0; break;
            case 3: v = s.ref; break;
            case 4: v = std::min(old + 1, 0xFFu); break;
            case 5: v = old ? old - 1 : 0; break;
            default: break;
        }
        v = (old & ~u32{s.write_mask}) | (v & s.write_mask);
        updated = (updated & 0xFFFFFF) | (v & 0xFF) << 24;
    }
    z_[at] = updated;
    return pass;
}

template <bool kDepthStencil, bool kBlend>
void Gr2Raster::shaded_span() {
    const u32 planes = aux(), m = mask(), n = left_;
    const s64 dx = sext(reg_[kDx], 16), dy = sext(reg_[kDy], 16);
    const s64 dz = sext(reg_[kDzi], 24) * (1 << 14) + static_cast<s64>(reg_[kDzf]);
    const s64 dr = sext(reg_[kDr], 24), dg = sext(reg_[kDg], 20), db = sext(reg_[kDb], 20), da = dalpha_;
    s64 x = ix_, y = iy_, z = iz_, r = ir_, g = ig_, b = ib_, a = alpha_;
    const bool plain = !reg_[kEnabPat], any_window = !reg_[kEnabWid];
    int row = -1;
    for (u32 i = 0; i < n; ++i) {
        const int px = static_cast<int>(x >> 14), py = static_cast<int>(y >> 14);
        if (clip(px, py) && (plain || pattern(px, i))) {
            const std::size_t at = offset(px, py);
            if ((any_window || window_ok(kShaded, fb_[at])) && (!kDepthStencil || depth_stencil(at, z))) {
                const u32 c = kBlend ? blended({channel(r), channel(g), channel(b)}, channel(a), fb_[at], px, py)
                                     : colour(r, g, b, px, py);
                store(at, planes | c, m);
                if (py != row) touch(row = py);
            }
        }
        x += dx, y += dy, z += dz, r += dr, g += dg, b += db, a += da;
    }
    alpha_ = a;
    left_ = 0;
}

// The same for the usual span, with everything that cannot change on the way
// looked up once.
template <bool kDepth, bool kDithered>
void Gr2Raster::plain_span() {
    const int x0 = static_cast<int>(ix_ >> 14), y = static_cast<int>(iy_ >> 14);
    const int first = std::max(x0, x0_), last = std::min(x0 + static_cast<int>(left_) - 1, x1_);
    left_ = 0;
    if (first > last || y < y0_ || y > y1_) return;
    const s64 dz = sext(reg_[kDzi], 24) * (1 << 14) + static_cast<s64>(reg_[kDzf]);
    const s64 dr = sext(reg_[kDr], 24), dg = sext(reg_[kDg], 20), db = sext(reg_[kDb], 20);
    const s64 skip = first - x0;
    s64 z = iz_ + dz * skip, r = ir_ + dr * skip, g = ig_ + dg * skip, b = ib_ + db * skip;
    const u32 planes = aux(), m = mask(), zfunc = zfunc_, zmask = zmask_;
    u32* const row = fb_.data() + offset(0, y);
    u32* const depths = z_.data() + offset(0, y);
    const u8* dither[4] = {};
    if (kDithered)
        for (int k = 0; k < 4; ++k) dither[k] = vb::ip22::kDithered[kBayer[k][y & 3]].data();
    u64 drawn = 0;
    for (int x = first; x <= last; ++x, z += dz, r += dr, g += dg, b += db) {
        if (kDepth) {
            const u32 d = depths[x], old = (d & 0xFFFFFF) ^ 0x800000;
            const u32 at = static_cast<u32>(std::clamp<s64>(z >> 14, -0x800000, 0x7FFFFF)) & 0xFFFFFF, now = at ^ 0x800000;
            // GL's comparisons are three bits: less, equal, greater.
            if (!(zfunc & (now < old ? 1 : now == old ? 2 : 4))) continue;
            depths[x] = (d & ~zmask) | (at & zmask);
        }
        u32 c;
        if (kDithered) {
            const u8* const t = dither[x & 3];
            c = u32{t[channel(r)]} << 4 | u32{t[channel(g)]} | u32{t[channel(b)]} << 8;
            c |= c << 12;
        } else {
            c = channel(r) | channel(g) << 8 | channel(b) << 16;
        }
        row[x] = (row[x] & ~m) | ((planes | c) & m);
        ++drawn;
    }
    drawn_ += drawn;
    if (drawn) touch(y);
}

// NUMPIX pixels to the right, the colour stepping once every `step`.
void Gr2Raster::flat_span(unsigned step) {
    const int x0 = static_cast<int>(ix_ >> 14), y = static_cast<int>(iy_ >> 14);
    const u32 planes = aux(), m = mask(), n = left_;
    left_ = 0;
    if (!n || y < y0_ || y > y1_) return;
    const bool dither = format_ == kRgb12 && reg_[kEnabDith];
    if (!reg_[kDr] && !reg_[kDg] && !reg_[kDb]) {  // one colour, or four with dithering
        std::array<u32, 4> c;
        for (int k = 0; k < 4; ++k) c[static_cast<unsigned>(k)] = planes | colour(ir_, ig_, ib_, dither ? k : x0, y);
        const int first = std::max(x0, x0_), last = std::min(x0 + static_cast<int>(n) - 1, x1_);
        if (first > last) return;
        touch(y);
        if (!reg_[kEnabPat] && !reg_[kEnabWid] && reg_[kFunc] == kCopy) {
            u32* const row = fb_.data() + offset(0, y);
            if (!dither) {
                const u32 v = c[0] & m;
                for (int x = first; x <= last; ++x) row[x] = (row[x] & ~m) | v;
            } else {
                for (int x = first; x <= last; ++x) row[x] = (row[x] & ~m) | (c[static_cast<unsigned>(x & 3)] & m);
            }
            drawn_ += static_cast<u64>(last - first + 1);
            return;
        }
        for (int x = first; x <= last; ++x) {
            const std::size_t at = offset(x, y);
            if (pattern(x, static_cast<u32>(x - x0)) && window_ok(kFlat, fb_[at])) store(at, c[static_cast<unsigned>(x & 3)], m);
        }
        return;
    }
    touch(y);
    for (u32 i = 0; i < n; ++i) {
        const int x = x0 + static_cast<int>(i);
        if (clip(x, y) && pattern(x, i)) {
            const std::size_t at = offset(x, y);
            if (window_ok(kFlat, fb_[at])) store(at, planes | colour(ir_, ig_, ib_, x, y), m);
        }
        if ((i + 1) % step == 0) step_iterators();
    }
}

u32 Gr2Raster::plane_read(std::size_t at) const {
    const u32 p = fb_[at];
    switch (reg_[kRwMode]) {
        case kPup: return (p >> 24) & 3;
        case kUaux: return (p >> 24) & 0xF;
        case kWid: return p >> 28;
        case kZb: case kZbPacked: return z_[at];
        case kFbPacked: return p;
        default: return p & 0xFFFFFF;
    }
}

void Gr2Raster::plane_write(std::size_t at, u32 data) {
    const u32 aux_mask = reg_[kAuxMask];
    switch (reg_[kRwMode]) {
        case kPup: store(at, (data & 3) << 24, (aux_mask & 3) << 24); break;
        case kUaux: store(at, (data & 0xF) << 24, (aux_mask & (reg_[kNoPup] ? 0xF : 0xC)) << 24); break;
        case kWid: store(at, (data & 0xF) << 28, ((aux_mask >> 4) & 0xF) << 28); break;
        case kZb: case kZbPacked: z_[at] = data & 0xFFFFFF; break;
        case kFbPacked: fb_[at] = data; break;
        default: store(at, data & 0xFFFFFF, reg_[kPixMask]); break;
    }
}

void Gr2Raster::read_buffer() {
    if (!left_) {
        stream_ = Stream::None;
        return;
    }
    const int x = static_cast<int>(ix_ >> 14), y = static_cast<int>(iy_ >> 14);
    own(reg_[kRwMode] == kZb || reg_[kRwMode] == kZbPacked ? Gr2Gpu::kDepth : Gr2Gpu::kPixels, y, y, false);
    reg_[kRwData] = x >= 0 && y >= 0 && x < kWidth && y < kHeight ? plane_read(offset(x, y)) : 0;
    step_iterators();
    --left_;
}

void Gr2Raster::write_buffer() {
    const u32 mode = reg_[kUpacMode], data = reg_[kRwData];  // 0: a 32-bit pixel, 1: two of 16, 3: four of 8
    for (u32 i = 0; i <= mode && left_; ++i) {
        const int x = static_cast<int>(ix_ >> 14), y = static_cast<int>(iy_ >> 14);
        if (clip(x, y)) {
            const std::size_t at = offset(x, y);
            own(Gr2Gpu::kPixels, y, y, true);
            if (reg_[kRwMode] == kZb || reg_[kRwMode] == kZbPacked) own(Gr2Gpu::kDepth, y, y, true);
            if (window_ok(kWriteBuf, fb_[at])) {
                plane_write(at, mode == 1 ? (data >> (16 * (1 - i))) & 0xFFFF : mode == 3 ? (data >> (8 * (3 - i))) & 0xFF : data);
                touch(y);
            }
        }
        step_iterators();
        --left_;
    }
    if (!left_) stream_ = Stream::None;
}

void Gr2Raster::fill_depth(int x0, int y0, int x1, int y1, u32 value, u32 m) {
    x0 = std::max(x0, 0), y0 = std::max(y0, 0), x1 = std::min(x1, kWidth), y1 = std::min(y1, kHeight);
    own(Gr2Gpu::kDepth, y0, y1 - 1, true);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            u32& z = z_[offset(x, y)];
            z = (z & ~m) | (value & m);
        }
}

void Gr2Raster::copy(int sx, int sy, int w, int h, int dx, int dy) {
    const u32 m = mask();
    own(Gr2Gpu::kPixels, sy, sy + h - 1, false);
    own(Gr2Gpu::kPixels, dy, dy + h - 1, true);
    // Away from the overlap.
    for (int jj = 0; jj < h; ++jj) {
        const int j = dy > sy ? h - 1 - jj : jj, ys = sy + j, yd = dy + j;
        if (ys < 0 || ys >= kHeight || yd < y0_ || yd > y1_) continue;
        for (int ii = 0; ii < w; ++ii) {
            const int i = dx > sx ? w - 1 - ii : ii, xs = sx + i, xd = dx + i;
            if (xs < 0 || xs >= kWidth || !clip(xd, yd)) continue;
            store(offset(xd, yd), fb_[offset(xs, ys)], m);
            ++drawn_;
        }
        touch(yd);
    }
}

void Gr2Raster::copy_gl(int sx, int sy, int w, int h, int dx, int dy, unsigned zx, unsigned zy, unsigned bits, unsigned bank) {
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return;
    const int mx = static_cast<int>(std::max(zx, 1u)), my = static_cast<int>(std::max(zy, 1u));
    own(Gr2Gpu::kPixels, sy, sy + h - 1, false);
    own(Gr2Gpu::kPixels, dy, dy + h * my - 1, true);
    std::vector<u32> src(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            const int x = sx + i, y = sy + j;
            if (x < 0 || y < 0 || x >= kWidth || y >= kHeight) continue;
            u32 v = fb_[offset(x, y)];
            if (bits) {  // the buffer read, in both
                const u32 c = (v >> (bits * bank)) & ((1u << bits) - 1);
                v = (v & 0xFF000000u) | c | c << bits;
            }
            src[static_cast<std::size_t>(j * w + i)] = v;
        }
    const u32 m = mask();
    for (int j = 0; j < h * my; ++j) {
        const int y = dy + j;
        if (y < y0_ || y > y1_) continue;
        touch(y);
        for (int i = 0; i < w * mx; ++i) {
            const int x = dx + i;
            if (!clip(x, y)) continue;
            const std::size_t at = offset(x, y);
            if (window_ok(kWriteBuf, fb_[at])) store(at, src[static_cast<std::size_t>(j / my * w + i / mx)], m);
        }
    }
}

}  // namespace vb::ip22
