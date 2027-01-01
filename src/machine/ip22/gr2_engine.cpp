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
// GR2 command engine: how commands are put together from FIFO words, the
// PROM's text port, X's 2D commands and reading the screen back.
#include "machine/ip22/gr2_engine.h"

#include <algorithm>
#include <cstring>

#include "core/log.h"

namespace vb::ip22 {

namespace {

// Text port commands (FIFO word index).
enum : u32 { kTpInit = 401, kTpColour, kTpFinish, kTpPoint, kTpRect, kTpMove, kTpLine, kTpChar, kTpCopy, kTpPixels = 417, kData = 479 };

// Kernel requests: context switch, save, restore, and two that only finish.
enum : u32 { kPcx0 = 0x1E0, kSave = 0x1E1, kRestore = 0x1E2, kSaveExt = 0x1E3, kRestoreExt = 0x1E4, kPcx6 = 0x1E6, kSwitch = 0x1F0 };
enum : u32 { kGlFlush = 0x006, kGlFinish = 0x0A3, kSync2d = 0x155, kCurveAt = 0x09B };

// X's 2D commands.
enum : u32 {
    k2dBegin = 300, k2dLineSeg = 301, k2dPolyline = 302, k2dPointList = 303, k2dRects = 304, k2dSpans = 305, k2dLineRun = 307, k2dAuxMask = 309,
    k2dColourOff = 311, k2dColourOn = 312, k2dStippleOpaque = 313, k2dTileSetup = 314, k2dTileData = 315,
    k2dTileDataLast = 318, k2dStippleBox = 319, k2dStippleBoxOdd = 320, k2dTileRect = 321, k2dTileRectOdd = 322,
    k2dGlyph8 = 323, k2dGlyph64 = 326, k2dDmaWrite = 327, k2dLineMode = 328, k2dLineClip = 330, k2dMode = 331,
    k2dRop = 332, k2dCid = 336, k2dImageFormat = 337, k2dDmaRead = 338, k2dCopy = 340, k2dImage = 342,
    k2dImageSmall = 343, k2dReadImage = 344, k2dSegments = 345, k2dStippledSpans = 346, k2dStippledSpans32 = 347,
    k2dStippleRect = 348, k2dMono8 = 349, k2dMono64 = 352, k2dPoints = 353, k2dDashes = 354, k2dLineSegAlt = 355, k2dSegmentsAlt = 356, k2dPolylineAlt = 357, k2dEnd = 490,
};
// Pixel rectangles the kernel sends or fetches by DMA for the GL.
enum : u32 { kGlDmaRead = 0x0AC, kGlDmaWrite = 0x0B5, kGlDmaWriteZoom = 0x0B8 };

// X pads lists of points with ones off the screen.
constexpr u32 kPadX = 1280, kPadY = 1024;
constexpr u32 kReadImageAt = 0x6C00;  // where in shared memory X finds the pixels it reads
constexpr int kW = Gr2Raster::kWidth, kH = Gr2Raster::kHeight;

bool pixel_dma(u32 cmd) { return cmd == k2dDmaWrite || cmd == kGlDmaWrite || cmd == kGlDmaWriteZoom; }
bool image(u32 cmd) { return cmd == k2dImage || cmd == k2dImageSmall || pixel_dma(cmd); }
bool tile_data(u32 cmd) { return cmd >= k2dTileData && cmd <= k2dTileDataLast; }

int s(u32 v) { return static_cast<int>(v); }
int mod(int a, int b) { return (a % b + b) % b; }
u32 wide4(u32 n) { return (n & 0xF) * 17; }
// The leftmost n bits.
u32 left_bits(u32 n) { return n >= 32 ? ~0u : n ? ~(~0u >> n) : 0; }

}  // namespace

Gr2Engine::Gr2Engine(Gr2Raster& raster, Gr2Host& host) : re_(raster), host_(host) { reset(); }

void Gr2Engine::reset() {
    unknown_.clear();
    cmd_ = need_ = nargs_ = last_nargs_ = 0;
    args_.fill(0);
    started_ = old_numbers_ = false;
    stream_words_ = stream_items_ = 0;
    cx_ = cy_ = 0;
    pattern_on_ = false;
    s2_ = {};
    tile_w_ = tile_h_ = tile_len_ = tile_format_ = 0;
    tile_.fill(0);
    stipple_opaque_ = false;
    line_clip_ = {0, kW - 1, 0, kH - 1};
    have_prev_ = false;
    image_.fill(0);
    image_rows_ = 0;
    gl_ = GlState{};
    depth_sent_ = blend_sent_ = window_sent_ = false;
    pix_n_ = 0;
    have_context_ = false;
    saved_.clear();
    restoring_.clear();
    restore_left_ = 0;
}

// Words each command takes, its own included.
u32 Gr2Engine::arg_count(u32 cmd) {
    switch (cmd) {
        case kTpInit: case kTpColour: case kTpFinish: return 1;
        case kTpPoint: case kTpMove: return 2;
        case kTpRect: case kTpLine: return 4;
        case kTpChar: return 25;
        case kTpCopy: return 8;
        case kSwitch: return 3;
        case kSave: case kSaveExt: case kPcx0: case kPcx6: return 1;
        case kRestore: case kRestoreExt: case kCurveAt: case kTpPixels: return kStream;
        case kSync2d: case kGlFinish: case kGlFlush: return 1;
        case k2dBegin: case k2dAuxMask: case k2dColourOff: case k2dColourOn: case k2dMode: case k2dCid: case k2dEnd:
        case k2dLineMode: case k2dStippleOpaque: return 1;
        case k2dImageFormat: return 2;
        case k2dReadImage: return 5;
        case k2dDmaRead: case kGlDmaRead: return 7;
        case k2dRop: case k2dLineClip: return 4;
        case k2dTileSetup: return 5;
        case k2dMono8: case k2dMono8 + 1: case k2dMono8 + 2: case k2dMono64: return 4 + (4u << (cmd - k2dMono8));
        case k2dGlyph8: case k2dGlyph8 + 1: case k2dGlyph8 + 2: case k2dGlyph64: return 4 + (8u << (cmd - k2dGlyph8));
        case k2dStippleRect: case k2dStippleBox: case k2dStippleBoxOdd: case k2dTileRect: case k2dTileRectOdd: return 7;
        case k2dCopy: return 8;
        case k2dSpans: case k2dPolyline: case k2dPolylineAlt: case k2dSegments: case k2dSegmentsAlt: case k2dLineSeg: case k2dLineSegAlt:
        case k2dPoints: case k2dPointList: case k2dLineRun: case k2dDashes: case k2dRects:
        case k2dStippledSpans: case k2dStippledSpans32: return kStream;
        default: break;
    }
    if (image(cmd) || tile_data(cmd)) return kStream;
    const u32 n = gl_arg_count(cmd);
    return n ? n : kOpen;
}

void Gr2Engine::push(u32 index, u32 value) {
    // IRIX 4's GL commands from 0xA0 to 0xDC are one higher than later ones.
    if (old_numbers_ && index < 0x8000 && (index & 0x1FF) >= 0xA0 && (index & 0x1FF) <= 0xDC) --index;
    if (index == kUnstall) {
        if (need_ == kOpen) complete();
        need_ = nargs_ = 0;
        started_ = true;
        return;
    }
    if (!need_ && port_words(index)) return gl_port(index, value);  // most words
    const bool repeat = need_ && need_ != kOpen && need_ != kStream && nargs_ < need_;
    const bool data = index == kDmaData || (index < 0x8000 && ((index & 0x1FF) == kData || (index & 0x1FF) == 0));
    if (data) {
        if (!need_) {
            if (started_ && (index == kData || index == 0)) {
                started_ = false;
                old_numbers_ = index == 0;
                init_drawing();
                finish(kFin2);
            } else if (gl_.port_n && gl_.port_n < port_words(gl_.port)) {  // the rest of a lighting parameter, a line's width or dashes
                gl_port(gl_.port, value);
            }
            return;
        }
        if (need_ == kStream) {
            stream_word(value);
            return;
        }
        if (nargs_ < kMaxArgs) args_[nargs_] = value;
        ++nargs_;
    } else if (!repeat && port_words(index)) {
        // Matrices, vertices, colours: every word to the same place.
        if (need_ == kStream) end_stream();
        else if (need_ == kOpen) complete();
        need_ = nargs_ = 0;
        gl_port(index, value);
        return;
    } else if (repeat && index == cmd_) {  // its arguments go to the command's own place
        if (nargs_ < kMaxArgs) args_[nargs_] = value;
        ++nargs_;
    } else {
        if (need_ == kStream) end_stream();
        else if (need_ == kOpen) complete();
        else if (need_) VB_LOG(Debug, "gr2", "command %x dropped after %u of %u words", cmd_, nargs_, need_);
        started_ = false;
        cmd_ = index;
        need_ = arg_count(index);
        args_[0] = value;
        nargs_ = 1;
        if (need_ == kStream) {
            stream_words_ = stream_items_ = 0;
            if (tile_data(index)) tile_word(value);
            if (index == kCurveAt) curve_at(std::bit_cast<float>(value));
            if (index == k2dPolyline || index == k2dPolylineAlt) have_prev_ = false;
            if (image(index)) image_[0] = value, image_rows_ = 0;
            if (index == kRestore) {
                restoring_.clear();
                restore_left_ = value;
                if (!value) {
                    need_ = 0;
                    finish(kFin2);
                }
            }
            if (index == kRestoreExt) restore_counted_ = false;
            return;
        }
    }
    if (need_ != kOpen && nargs_ >= need_) complete();
}

void Gr2Engine::complete() {
    last_nargs_ = std::min(nargs_, kMaxArgs);
    need_ = nargs_ = 0;
    execute(cmd_);
}

void Gr2Engine::tile_word(u32 value) {
    if (tile_len_ < kTileWords) tile_[tile_len_] = value;
    ++tile_len_;
}

void Gr2Engine::stream_word(u32 value) {
    if (cmd_ == kRestore) {
        if (restoring_.size() < kImageWords) restoring_.push_back(value);
        if (--restore_left_) return;
        need_ = 0;
        restore_context();
        finish(kFin2);
        return;
    }
    if (cmd_ == kRestoreExt) {  // nothing was saved there, but take what comes
        if (!restore_counted_) restore_counted_ = true, restore_left_ = value;
        else if (restore_left_) --restore_left_;
        if (!restore_left_) {
            need_ = 0;
            finish(kFin2);
        }
        return;
    }
    if (tile_data(cmd_)) return tile_word(value);
    if (cmd_ == kTpPixels) return port_pixels(value);
    if (cmd_ == kCurveAt) return curve_at(std::bit_cast<float>(value));
    if (image(cmd_)) return image_word(value);

    unsigned group = 4;
    if (cmd_ == k2dSpans) group = 3;
    if (cmd_ == k2dPolyline || cmd_ == k2dPolylineAlt || cmd_ == k2dPoints || cmd_ == k2dPointList) group = 2;
    if (cmd_ == k2dLineRun) group = 6;
    if (cmd_ == k2dDashes) group = 10;
    args_[1 + stream_words_] = value;
    if (++stream_words_ < group) return;
    stream_words_ = 0;
    const u32* a = &args_[1];
    if (cmd_ == k2dRects) return rect2d(s(a[0]), s(a[1]), s(a[2]), s(a[3]));
    const bool stippled = cmd_ == k2dStippledSpans || cmd_ == k2dStippledSpans32;
    if (++stream_items_ == 1) setup2d(stippled ? s2_.on : s2_.fg);
    const bool pad = a[0] == kPadX && a[1] == kPadY;
    switch (cmd_) {
        case k2dSpans:
            if (a[0] < kPadX && a[1] < kPadY) span(s(a[0]), kH - 1 - s(a[1]), std::min(s(a[2]), kW - s(a[0])));
            break;
        case k2dStippledSpans:
        case k2dStippledSpans32: stippled_span(s(a[0]), s(a[1]), s(a[2]), a[3]); break;
        case k2dPoints:
        case k2dPointList:
            if (!pad) line2d(s(a[0]), s(a[1]), s(a[0]), s(a[1]), true);
            break;
        case k2dLineRun:  // a piece of a dashed line: its start, the error there, the line's width and height, the piece's length
            if (!pad) line_run(s(a[0]), s(a[1]), s(a[2]), s(a[3]), s(a[4]), s(a[5]), ~0u);
            break;
        case k2dDashes: {  // a whole one without its last point; the pattern begins with its lowest bit and has 16
            const int dx = s(a[3]) - s(a[1]), dy = s(a[4]) - s(a[2]), length = std::max(std::abs(dx), std::abs(dy));
            if (length < 0x10000) line_run(s(a[1]), s(a[2]), length, dx, dy, length, a[0] << 16 | (a[0] & 0xFFFF));
            break;
        }
        case k2dSegments:  // with the last point
        case k2dSegmentsAlt:
        case k2dLineSeg:   // without
        case k2dLineSegAlt:
            if (!pad && !(a[0] == kPadX && a[2] == kPadX)) line2d(s(a[0]), s(a[1]), s(a[2]), s(a[3]), cmd_ != k2dLineSeg && cmd_ != k2dLineSegAlt);
            break;
        default:  // polylines: joints once, the last point not at all
            if (pad) {
                have_prev_ = false;
                break;
            }
            if (have_prev_) line2d(prev_x_, prev_y_, s(a[0]), s(a[1]), false);
            prev_x_ = s(a[0]), prev_y_ = s(a[1]);
            have_prev_ = true;
            break;
    }
}

void Gr2Engine::end_stream() {
    have_prev_ = false;
    need_ = nargs_ = stream_words_ = 0;
}

void Gr2Engine::execute(u32 cmd) {
    const auto& a = args_;
    switch (cmd) {
        case kTpInit: init_drawing(); return;
        case kTpColour:  // OpenBSD repeats the index in all four bytes
            re_.reg(R::kR, (a[0] & 0xFF) << 11);
            re_.reg(R::kG, 0);
            re_.reg(R::kB, 0);
            return;
        case kTpFinish: case kGlFlush: case k2dEnd: case k2dLineMode: return;
        case kTpPoint: span(s(a[0]), s(a[1]), 1); return;
        case kTpRect: {
            const int x0 = std::min(s(a[0]), s(a[2])), x1 = std::max(s(a[0]), s(a[2]));
            const int y0 = std::max(std::min(s(a[1]), s(a[3])), 0), y1 = std::min(std::max(s(a[1]), s(a[3])), kH - 1);
            for (int y = y0; y <= y1; ++y) span(x0, y, std::min(x1, kW - 1) - x0 + 1);
            return;
        }
        case kTpMove: cx_ = s(a[0]), cy_ = s(a[1]); return;
        case kTpChar: draw_char(); return;
        case kTpCopy: re_.copy(s(a[2]), kH - s(a[3]) - s(a[5]), s(a[4]), s(a[5]), s(a[6]), kH - s(a[7]) - s(a[5])); return;

        case kSwitch: switch_context(a[0], a[1]); finish(kFin2); return;
        case kSave:
            host_.dma_out = saved_, host_.dma_taken = 0;
            finish(kFin2);
            return;
        case kSaveExt:
            host_.dma_out.clear(), host_.dma_taken = 0;
            finish(kFin2);
            return;
        case kPcx0: case kPcx6: finish(kFin2); return;
        case kSync2d: case kGlFinish: finish(kFin3); return;

        case k2dBegin:
            full_screen();
            re_.reg(R::kEnabPat, 0);
            re_.reg(R::kEnabWid, 0);
            re_.reg(R::kRwMode, R::kFb);
            pattern_on_ = false;
            line_clip_ = {0, kW - 1, 0, kH - 1};
            return;
        case k2dMode: s2_.mode = a[0]; return;
        case k2dAuxMask: s2_.aux_mask = a[0]; return;
        case k2dColourOff: s2_.off = a[0]; return;
        case k2dColourOn: s2_.on = a[0]; return;
        case k2dCid: s2_.cid = a[0]; return;
        case k2dImageFormat: s2_.image_format = a[0], s2_.image_skip = a[1]; return;
        case k2dRop: s2_.fg = a[0], s2_.planes = a[1], s2_.op = a[2], s2_.flag = a[3]; return;
        case k2dStippleOpaque: stipple_opaque_ = a[0] & 1; return;
        case k2dLineClip: line_clip_ = {s(a[0]), s(a[1]), s(a[2]), s(a[3])}; return;
        case k2dTileSetup: tile_w_ = a[1], tile_h_ = a[2], tile_format_ = a[3], tile_len_ = 0; return;
        case k2dTileRect: case k2dTileRectOdd:
            if (tile_format_ == 3) stipple_rect(s(a[1]), s(a[3]), s(a[2]), s(a[4]), s(a[5]), s(a[6]));
            else tile_rect(s(a[1]), s(a[3]), s(a[2]), s(a[4]), s(a[5]), s(a[6]));
            return;
        case k2dStippleRect: case k2dStippleBox: case k2dStippleBoxOdd:
            stipple_rect(s(a[1]), s(a[3]), s(a[2]), s(a[4]), s(a[5]), s(a[6]));
            return;
        case k2dCopy:
            setup2d(s2_.fg);
            re_.copy(s(a[2]), kH - s(a[3]) - s(a[5]), s(a[4]), s(a[5]), s(a[6]), kH - s(a[7]) - s(a[5]));
            return;
        case k2dReadImage: case k2dDmaRead: {
            const bool dma = cmd == k2dDmaRead;
            Read r;
            r.x = s(a[dma ? 0 : 1]), r.top = kH - 1 - s(a[dma ? 1 : 2]);
            r.w = a[dma ? 2 : 3], r.rows = a[dma ? 3 : 4], r.words = a[dma ? 4 : 0];
            r.format = s2_.image_format, r.skip = s2_.image_skip >> (2 - std::min(r.format, 2u));
            if (dma) read_to_dma(r);
            else read_to_shared(r, kReadImageAt);
            return;
        }
        case kGlDmaRead: dma_read(); return;
        default: break;
    }
    if (cmd >= k2dMono8 && cmd <= k2dMono64) return mono_image(4u << (cmd - k2dMono8));
    if (cmd >= k2dGlyph8 && cmd <= k2dGlyph64) return mono_image(8u << (cmd - k2dGlyph8));
    if (gl_execute(cmd)) return;
    if (std::find(unknown_.begin(), unknown_.end(), cmd) == unknown_.end() && unknown_.size() < 256) {
        unknown_.push_back(cmd);
        VB_LOG(Info, "gr2", "unknown command %x (%u words, the first %08x)", cmd, last_nargs_, a[0]);
    }
}

// ---- text port ----------------------------------------------------------------

// The Indigo's PROM tests the board with this: 1 to the screen or 0 from it,
// the rectangle's corners, then by DMA a word for every pixel's colour index,
// the bottom row first.
void Gr2Engine::port_pixels(u32 value) {
    const u32 k = stream_words_++;
    if (k < 4) args_[1 + k] = value;
    if (k < 3) return;
    const int x0 = s(args_[1]), y0 = s(args_[2]), x1 = std::min(s(args_[3]), kW - 1), y1 = std::min(s(args_[4]), kH - 1);
    const u32 w = static_cast<u32>(std::max(x1 - x0 + 1, 0)), rows = static_cast<u32>(std::max(y1 - y0 + 1, 0));
    if (k > 3 && k - 4 < w * rows) {
        re_.reg(R::kR, (value & 0xFF) << 11);
        re_.reg(R::kG, 0);
        re_.reg(R::kB, 0);
        span(x0 + s((k - 4) % w), y0 + s((k - 4) / w), 1);
    }
    if (!args_[0]) {
        Read r;
        r.x = x0, r.top = y1, r.w = r.words = w, r.rows = rows;
        r.decode = Decode::Ci8, r.bottom_up = true;
        host_.dma_out = read_pixels(r), host_.dma_taken = 0;
    } else if (k - 3 < w * rows) {
        return;
    }
    need_ = 0;
    finish(kFin1);
}

void Gr2Engine::full_screen() {
    re_.reg(R::kXMin, 0);
    re_.reg(R::kXMax, kW - 1);
    re_.reg(R::kYMin, 0);
    re_.reg(R::kYMax, kH - 1);
}

void Gr2Engine::init_drawing() {
    cx_ = cy_ = 0;
    pattern_on_ = false;
    re_.reg(R::kFunc, R::kCopy);
    re_.reg(R::kPixMask, 0xFFFFFF);
    for (unsigned r : {R::kEnabRgb, R::kNoPup, R::kPupData, R::kAuxMask, R::kWidData, R::kAuxData, R::kRwMode, R::kEnabPat,
                       R::kAlignPat, R::kEnabWid, R::kDx, R::kDy, R::kDr, R::kDg, R::kDb, R::kR, R::kG, R::kB})
        re_.reg(r, 0);
    full_screen();
}

void Gr2Engine::span(int x, int y, int n) {
    if (x < 0) n += x, x = 0;
    if (n <= 0 || y < 0 || y >= kH || x >= kW) return;
    if (pattern_on_) re_.reg(R::kEnabPat, 0), pattern_on_ = false;
    re_.reg(R::kX, static_cast<u32>(x));
    re_.reg(R::kY, static_cast<u32>(y));
    re_.reg(R::kNumPix, static_cast<u32>(std::min(n, kW - x)));
    re_.reg(R::kIr, R::kFlat);
}

void Gr2Engine::span(int x, int y, int n, u32 pattern) {
    if (x < 0) pattern = -x >= 32 ? 0 : pattern << -x, n += x, x = 0;
    if (n <= 0 || y < 0 || y >= kH || x >= kW) return;
    if (!pattern_on_) re_.reg(R::kEnabPat, 1), pattern_on_ = true;
    re_.reg(R::kPatHigh, pattern >> 16);
    re_.reg(R::kPatLow, pattern);
    re_.reg(R::kX, static_cast<u32>(x));
    re_.reg(R::kY, static_cast<u32>(y));
    re_.reg(R::kNumPix, static_cast<u32>(std::min(n, kW - x)));
    re_.reg(R::kIr, R::kFlat);
}

// Width; height, mode, origin, advance, then 18 rows from the bottom up.
void Gr2Engine::draw_char() {
    const auto& a = args_;
    const u32 w = std::min(a[0], 32u), h = std::min(a[1], 18u);
    const int left = cx_ - s(a[3]), bottom = cy_ - s(a[4]);
    for (u32 k = 0; k < h; ++k) {
        // 16-bit rows, but for characters wider than that in mode 2.
        const u32 row = a[7 + k], bits = (a[2] == 2 && w > 16 ? row : row << 16) & left_bits(w);
        if (bits) span(left, bottom + s(k), s(w), bits);
    }
    cx_ += s(a[5]), cy_ += s(a[6]);
}

// ---- 2D -------------------------------------------------------------------------

// Colours and boxes are X's: rows count from the top.

// What the next spans write, in the planes selected: the window IDs' own
// value, the overlay's four planes (mode 8), two of them (mode 0xB), or the
// colour planes.
void Gr2Engine::value2d(u32 v) {
    if (s2_.cid & 0xF000) return;
    switch (s2_.mode & 0xFF) {
        case 8: re_.reg(R::kAuxData, v & 0xF); break;
        case 0xB: re_.reg(R::kAuxData, s2_.aux_mask & 0xC ? (v << 2) & 0xC : v & 3); break;
        default: colour2d(v); break;
    }
}

void Gr2Engine::colour2d(u32 pixel) {
    if ((s2_.mode & 0xFF) == 2) pixel = wide4(pixel) | wide4(pixel >> 4) << 8 | wide4(pixel >> 8) << 16;  // 4-4-4
    rgb2d(pixel);
}

// An image's pixel: X has widened the 12-bit ones itself.
void Gr2Engine::image2d(u32 pixel) {
    if ((s2_.mode & 0xFF) == 2 && !(s2_.cid & 0xF000)) rgb2d(pixel);
    else value2d(pixel);
}

void Gr2Engine::rgb2d(u32 pixel) {
    re_.reg(R::kR, (pixel & 0xFF) << 11);
    re_.reg(R::kG, ((pixel >> 8) & 0xFF) << 11);
    re_.reg(R::kB, ((pixel >> 16) & 0xFF) << 11);
}

void Gr2Engine::setup2d(u32 colour) {
    re_.reg(R::kFunc, s2_.op & 0xF);
    colour2d(colour);
    re_.reg(R::kNoPup, 1);
    if (s2_.cid & 0xF000) {  // the window ID planes alone
        re_.reg(R::kWidData, (s2_.cid >> 8) & 0xF);
        re_.reg(R::kAuxData, 0);
        re_.reg(R::kAuxMask, 0xF0);
        re_.reg(R::kPixMask, 0);
        return;
    }
    const u32 mode = s2_.mode & 0xFF, planes = s2_.planes & 0xFFFFFF;
    if (mode == 8 || mode == 0xB) {
        re_.reg(R::kAuxMask, s2_.aux_mask & 0xF);
        re_.reg(R::kPixMask, 0);
        value2d(colour);
        return;
    }
    re_.reg(R::kAuxData, 0);
    re_.reg(R::kAuxMask, 0);
    if (mode == 2) {  // 12-bit colour: the flag names the buffer, unless the mask already does
        re_.reg(R::kPixMask, !(s2_.flag & 8) ? planes & 0xFFF : planes & 0xFFF000 ? planes : planes << 12);
        re_.set_format(R::kRgb12);
        re_.reg(R::kEnabDith, 0);
    } else {
        re_.reg(R::kPixMask, planes);
        re_.set_format(R::kRgb24);
    }
}

void Gr2Engine::rect2d(int x1, int y1, int x2, int y2) {
    x1 = std::max(x1, 0), y1 = std::max(y1, 0), x2 = std::min(x2, kW), y2 = std::min(y2, kH);
    if (x1 >= x2 || y1 >= y2) return;
    setup2d(s2_.fg);
    for (int y = y1; y < y2; ++y) span(x1, kH - 1 - y, x2 - x1);
}

// Glyphs and bitmaps up to 64 wide: x; y, width, rows, then the rows, two
// to a word up to 16 wide, one up to 32, else two words each.
void Gr2Engine::mono_image(unsigned words) {
    const auto& a = args_;
    const int x = s(a[0]), y = s(a[1]);
    const u32 w = std::min(a[2], 64u);
    const u32 rows = std::min(a[3], w <= 16 ? words * 2 : w <= 32 ? words : words / 2);
    if (stipple_opaque_) {
        setup2d(s2_.off);
        for (u32 r = 0; r < rows; ++r) span(x, kH - 1 - (y + s(r)), s(w));
    }
    setup2d(s2_.on);
    for (u32 r = 0; r < rows; ++r) {
        const int gy = kH - 1 - (y + s(r));
        if (w <= 32) {
            const u32 bits = (w > 16 ? a[4 + r] : r & 1 ? a[4 + r / 2] << 16 : a[4 + r / 2] & 0xFFFF0000u) & left_bits(w);
            if (bits) span(x, gy, s(w), bits);
        } else {
            if (a[4 + 2 * r]) span(x, gy, 32, a[4 + 2 * r]);
            const u32 bits = a[5 + 2 * r] & left_bits(w - 32);
            if (bits) span(x + 32, gy, s(w - 32), bits);
        }
    }
}

// Images: x; y, width, rows, words a row, format, bytes to skip, then the
// rows. The kernel's DMA has 0 in the last two.
void Gr2Engine::image_word(u32 value) {
    const u32 k = stream_words_++;
    if (k < 6) {
        image_[1 + k] = value;
        if (k < 5) return;
        if (pixel_dma(cmd_)) {
            const u32 words = std::max(image_[4], 1u), per = (image_[2] + words - 1) / words;
            image_[5] = per == 4 ? 2 : per == 2 ? 1 : 0;
            image_[6] = 0;
        }
        if (cmd_ == k2dDmaWrite || !pixel_dma(cmd_)) setup2d(s2_.fg);
        return;
    }
    const auto [x, y, w, rows, words0, format, skip] = image_;
    const u32 words = std::max(words0, 1u), i = (k - 6) % words;
    if (image_rows_ >= rows) return;  // padding
    if (i < kRowWords) image_row_[i] = value;
    if (i + 1 < words) return;
    const u32 kept = std::min(words, kRowWords);
    if (cmd_ == kGlDmaWrite || cmd_ == kGlDmaWriteZoom)
        pixel_row(s(x), s(y), image_rows_, w, rows, format, image_row_.data(), kept, cmd_ == kGlDmaWriteZoom ? Zoom::Both : Zoom::None);
    else
        image_row(s(x), s(y + image_rows_), w, format, skip >> (2 - std::min(format, 2u)), kept);
    if (++image_rows_ == rows && pixel_dma(cmd_)) finish(kFin2);
}

void Gr2Engine::image_row(int x, int y, u32 w, u32 format, u32 skip, u32 words) {
    if (y < 0 || y >= kH) return;
    const u32 per = format == 2 ? 4 : format == 1 ? 2 : 1, bits = 32 / per;
    auto pixel = [&](u32 n) -> u32 {
        if (n / per >= words) return 0;
        const u32 v = image_row_[n / per];
        return per == 1 ? v : (v >> (32 - bits * (1 + n % per))) & ((1u << bits) - 1);
    };
    w = std::min(w, 4096u);
    for (u32 n = 0; n < w;) {
        const u32 c = pixel(skip + n);
        u32 e = n + 1;
        while (e < w && pixel(skip + e) == c) ++e;
        const int at = x + s(n);
        if (at < kW && at + s(e - n) > 0) {
            image2d(c);
            span(at, kH - 1 - y, s(e - n));
        }
        n = e;
    }
}

// Bresenham's line, in horizontal runs.
void Gr2Engine::line2d(int x, int y, int x1, int y1, bool last) {
    // Coordinates are 16-bit in X: anything else is not a line.
    if (std::abs(x) > 0x10000 || std::abs(y) > 0x10000 || std::abs(x1) > 0x10000 || std::abs(y1) > 0x10000) return;
    const int cx1 = std::max(line_clip_[0], 0), cx2 = std::min(line_clip_[1], kW - 1);
    const int cy1 = std::max(line_clip_[2], 0), cy2 = std::min(line_clip_[3], kH - 1);
    const int dx = std::abs(x1 - x), dy = -std::abs(y1 - y), sx = x1 >= x ? 1 : -1, sy = y1 >= y ? 1 : -1;
    int err = dx + dy;
    bool any = false;
    int ry = 0, a = 0, b = 0;
    auto flush = [&] {
        if (any) span(a, kH - 1 - ry, b - a + 1);
        any = false;
    };
    for (;;) {
        const bool end = x == x1 && y == y1;
        if (end && !last) break;
        if (x >= cx1 && x <= cx2 && y >= cy1 && y <= cy2) {
            if (any && ry == y && (x == b + 1 || x == a - 1)) {
                a = std::min(a, x), b = std::max(b, x);
            } else {
                flush();
                any = true, ry = y, a = b = x;
            }
        }
        if (end) break;
        const int e2 = 2 * err;
        if (e2 >= dy) err += dy, x += sx;
        if (e2 <= dx) err += dx, y += sy;
    }
    flush();
}

// Part of a line, where the pattern (lowest bit first) has bits: each step along the longer side takes twice the
// shorter one off the error, and with nothing left the line steps aside, as line2d()'s do.
void Gr2Engine::line_run(int x, int y, int error, int dx, int dy, int length, u32 pattern) {
    const bool flat = std::abs(dx) > std::abs(dy);
    const int major = std::max(std::abs(dx), std::abs(dy)), minor = std::min(std::abs(dx), std::abs(dy)), sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    for (int i = 0; i < std::min(length, 0x10000); ++i) {
        if (pattern >> (i & 31) & 1) line2d(x, y, x, y, true);
        error -= 2 * minor;
        const bool aside = error <= 0;
        if (aside) error += 2 * major;
        if (flat || aside) x += sx;
        if (!flat || aside) y += sy;
    }
}

// The pattern's top bit is the span's first pixel; it repeats every 32.
void Gr2Engine::stippled_span(int x, int y, int w, u32 pattern) {
    if (y < 0 || y >= kH || w <= 0 || x >= kW) return;
    w = std::min(w, kW - x);
    const int gy = kH - 1 - y;
    if (stipple_opaque_) {
        value2d(s2_.off);
        span(x, gy, w);
        value2d(s2_.on);
    }
    for (int i = 0; i < w; i += 32) {
        const int n = std::min(w - i, 32);
        const u32 bits = pattern & left_bits(static_cast<u32>(n));
        if (bits) span(x + i, gy, n, bits);
    }
}

void Gr2Engine::stipple_rect(int ox, int oy, int x1, int y1, int x2, int y2) {
    x1 = std::max(x1, 0), y1 = std::max(y1, 0), x2 = std::min(x2, kW), y2 = std::min(y2, kH);
    const int tw = std::clamp(s(tile_w_), 1, 0x10000), th = std::clamp(s(tile_h_), 1, 0x10000), stride = (tw + 31) / 32;
    if (x1 >= x2 || y1 >= y2) return;
    setup2d(s2_.on);
    u32 current = s2_.on;
    for (int y = y1; y < y2; ++y) {
        const int row = mod(y - oy, th) * stride;
        auto bit = [&](int x) {
            const int tx = mod(x - ox, tw);
            const unsigned at = static_cast<unsigned>(row + tx / 32);
            return at < kTileWords && ((tile_[at] >> (31 - tx % 32)) & 1);
        };
        for (int x = x1; x < x2;) {
            const bool on = bit(x);
            int e = x + 1;
            while (e < x2 && bit(e) == on) ++e;
            if (on || stipple_opaque_) {
                const u32 c = on ? s2_.on : s2_.off;
                if (c != current) value2d(current = c);
                span(x, kH - 1 - y, e - x);
            }
            x = e;
        }
    }
}

void Gr2Engine::tile_rect(int ox, int oy, int x1, int y1, int x2, int y2) {
    x1 = std::max(x1, 0), y1 = std::max(y1, 0), x2 = std::min(x2, kW), y2 = std::min(y2, kH);
    if (x1 >= x2 || y1 >= y2) return;
    const int tw = std::clamp(s(tile_w_), 1, 0x10000), th = std::clamp(s(tile_h_), 1, 0x10000);
    const int per = tile_format_ == 2 ? 4 : tile_format_ == 1 ? 2 : 1, bits = 32 / per, stride = (tw + per - 1) / per;
    setup2d(s2_.fg);
    for (int y = y1; y < y2; ++y) {
        const int row = mod(y - oy, th) * stride;
        auto pixel = [&](int x) -> u32 {
            const int tx = mod(x - ox, tw);
            const unsigned at = static_cast<unsigned>(row + tx / per);
            const u32 v = at < kTileWords ? tile_[at] : 0;
            return per == 1 ? v : (v >> (32 - bits * (1 + tx % per))) & ((1u << bits) - 1);
        };
        for (int x = x1; x < x2;) {
            const u32 c = pixel(x);
            int e = x + 1;
            while (e < x2 && pixel(e) == c) ++e;
            image2d(c);
            span(x, kH - 1 - y, e - x);
            x = e;
        }
    }
}

// ---- screen to host ---------------------------------------------------------------

// The pixel value in the planes X has selected: the reverse of value2d().
u32 Gr2Engine::read_value2d(u32 p) const {
    const u32 aux = (p >> 24) & 0xF;
    switch (s2_.mode & 0xFF) {
        case 8: return aux;
        case 0xB: return s2_.aux_mask & 0xC ? aux >> 2 : aux & 3;
        case 2: {
            const auto c = R::rgb444(p >> (s2_.flag & 8 ? 12 : 0));
            return c[0] | c[1] << 8 | c[2] << 16;
        }
        default: return p & 0xFFFFFF;
    }
}

u32 Gr2Engine::decode(const Read& r, u32 p) const {
    auto rgb = [](const std::array<u32, 3>& c) { return 0xFF000000u | c[0] | c[1] << 8 | c[2] << 16; };
    switch (r.decode) {
        case Decode::Planes2d: return read_value2d(p);
        case Decode::Overlay: return p >> 26 & 3;
        case Decode::Popup: return p >> 24 & 3;
        case Decode::Rgb24: return 0xFF000000u | (p & 0xFFFFFF);
        case Decode::Rgb12: return rgb(R::rgb444(p >> (12 * r.bank)));
        case Decode::Ci12: return (p >> (12 * r.bank)) & 0xFFF;
        case Decode::Ci8: return (p >> (8 * r.bank)) & 0xFF;
        case Decode::Rgb8: return rgb(R::rgb332((p >> (8 * r.bank)) & 0xFF));
        case Decode::Rgb4: return rgb(R::rgb121((p >> (4 * r.bank)) & 0xF));
        default: {  // depth, with the visual's stencil bits right above it
            const u32 stencil = std::min(gl_.stencil_bits, 8u), depth = 24 - stencil;
            return (p & ((1u << depth) - 1)) | ((p >> 24) & ((1u << stencil) - 1)) << depth;
        }
    }
}

std::vector<u32> Gr2Engine::read_pixels(const Read& r) const {
    const u32 per = r.format == 2 ? 4 : r.format == 1 ? 2 : 1, bits = 32 / per;
    const int skip = s(std::min(r.skip, per - 1));
    if (u64{r.rows} * r.words > 0x400000) return {};
    const int low = r.top - s(r.rows) + 1;
    const std::vector<u32>& planes = r.decode == Decode::Depth ? re_.depth(low, r.top) : re_.pixels(low, r.top);
    std::vector<u32> out(static_cast<std::size_t>(r.rows) * r.words);
    for (u32 row = 0; row < r.rows; ++row) {
        const int y = r.bottom_up ? r.top - s(r.rows) + 1 + s(row) : r.top - s(row);
        if (y < 0 || y >= kH) continue;
        for (u32 n = 0; n < r.words * per; ++n) {
            const int i = s(n) - skip;
            if (i < 0 || static_cast<u32>(i) >= r.w) continue;
            const int x = r.x + i;
            const u32 p = x >= 0 && x < kW ? planes[static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x)] : 0;
            const u32 v = decode(r, p) & (per == 1 ? ~0u : (1u << bits) - 1);
            out[static_cast<std::size_t>(row) * r.words + n / per] |= v << (32 - bits * (n % per + 1));
        }
    }
    return out;
}

void Gr2Engine::read_to_shared(const Read& r, u32 word) {
    for (u32 v : read_pixels(r)) host_.put(word++, v);
    finish(kFin3);
}

void Gr2Engine::read_to_dma(const Read& r) {
    host_.dma_out = read_pixels(r), host_.dma_taken = 0;
    finish(kFin2);
}

}  // namespace vb::ip22
