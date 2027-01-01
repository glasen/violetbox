// SPDX-License-Identifier: GPL-2.0-or-later
// References: the register names in IRIX's sys/lg1hw.h, and what IRIX's
// drivers and hardware tests expect of the board; NetBSD
// sys/arch/sgimips/gio/light.c; MAME sgi/light.cpp, vc1.cpp; esp32sgi lg1.c.
#include "machine/ip12/lg1.h"

#include <algorithm>
#include <cstring>

#include "core/log.h"

namespace vb::ip12 {

namespace {
constexpr u32 kGo = 0x800;  // an access here also starts the command
constexpr u32 kConfigRegs = 0x4790;

enum Rex : unsigned {
    kCommand, kAux1, kXState, kXStartI, kXStartF, kXStart, kXEndF, kYStartI, kYStartF, kYStart, kYEndF, kXSave,
    kMinorSlope, kXyMove, kColorRedI, kColorRedF, kColorGreenI, kColorGreenF, kColorBlueI, kColorBlueF,
    kSlopeRed, kSlopeGreen, kSlopeBlue, kColorBack, kZPattern, kLsPattern, kLsMode, kAWeight, kRwAux1, kRwAux2,
    kRwMask, kSmask1X, kSmask1Y, kXEndI, kYEndI, kRexRegisters,
};
// Register numbers from kConfigRegs on
enum Config : unsigned {
    kSmask2X = 0, kAux2 = 6, kClock = 21, kDac = 22, kConfigSelect = 23, kVc1 = 24, kToggleContext = 25, kConfigMode = 26,
    kXyWin = 27, kConfigRegisters = 28,
};

enum Opcode : unsigned { kNop = 0, kDraw = 1, kSaveStipple = 2, kLoadPixels = 3, kSmoothTop = 4, kSmoothBottom = 5, kSmoothAux = 6 };
enum CommandBit : u32 {
    kBlock = 1u << 3, kLength32 = 1u << 4, kQuad = 1u << 5, kXMajor = 1u << 6, kXyContinue = 1u << 7, kStopOnX = 1u << 8,
    kStopOnY = 1u << 9, kUseZPattern = 1u << 10, kUseStipple = 1u << 11, kAdvanceLast = 1u << 12, kStippleContinue = 1u << 13,
    kRgb = 1u << 14, kDither = 1u << 15, kCompare = 1u << 16, kShade = 1u << 17, kInitFraction = 1u << 18, kCopy = 1u << 19,
    kShadeContinue = 1u << 20, kHostColor = 1u << 21, kStippleOpaque = 1u << 22, kZOpaque = 1u << 23, kZContinue = 1u << 24,
    kLeftToRight = 1u << 25,
};
enum Aux1Bit : u32 {
    kToBuffer0 = 1u << 2, kToBuffer1 = 1u << 3, kFromBuffer1 = 1u << 4, kDoubleBuffer = 1u << 5,
    kLess = 1u << 6, kEqual = 1u << 7, kGreater = 1u << 8, kDitherRange = 1u << 9,
};
enum Planes : unsigned { kPixelPlanes = 1, kOverlayPlanes = 2, kCidPlanes = 3 };
constexpr unsigned kLogicCopy = 3;
constexpr u32 kColorMask = 0xFFFFF, kFraction = 0x7FFF;
constexpr unsigned kSegments = 4;

// What the configuration registers' devices are, by kConfigSelect
enum Vc1Select : unsigned { kVc1Regs, kVc1Modes, kVc1Sram, kVc1Test, kVc1AddressLow, kVc1AddressHigh, kVc1Control };
enum DacSelect : unsigned { kDacWriteAddress, kDacPalette, kDacMask, kDacReadAddress, kDacRegs = 6 };
constexpr unsigned kClockRevision = 4;
constexpr unsigned kDacCommand0 = 0x82, kDacCommand1 = 0x83;  // registers of the Bt479
constexpr u8 kDac8Bits = 2;
constexpr unsigned kVc1ChipRevision = 5, kVc1FirstByte = 0x80;
constexpr u8 kBoardRevision = 1, kNoVideoOption = 0x40, kVc1Revision = 2;
constexpr u32 kRexRevision = 1;

enum Vc1Reg : unsigned { kCursorTable = 0x20, kCursorX = 0x22, kCursorY = 0x24, kCursorMode = 0x26, kCursorXTable = 0x28, kDidTable = 0x40, kDidTableEnd = 0x42,
    kDidModulus = 0x45 };
enum Vc1ControlBit : u8 { kNoInterrupt = 1, kVc1On = 4, kPicture = 8, kCursor = 0x10, kCursorOn = 0x20 };  // (kPicture: the display IDs)
constexpr int kCursorXOffset = 140, kCursorYOffset = 39, kCursorSize = 32;
constexpr unsigned kCursorBytes = 256;
constexpr unsigned kOverlayColors = 0x310, kCursorColors = 0x320;  // in the palettes

constexpr u8 kDitherMatrix[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

// How RWAUX2 shows RWAUX1: the two middle bytes swapped.
constexpr u32 swizzled(u32 v) { return (v & 0xFF0000FF) | (v >> 8 & 0xFF00) | (v & 0xFF00) << 8; }

constexpr int signed11(u32 v) { return static_cast<int>(v << 21) >> 21; }

// The whole pixels of a position, 0 to 4095 (negative ones are none), and of an end.
constexpr int whole(u32 at) { return static_cast<int>(at >> 15 & 0xFFF); }
constexpr int whole_end(u32 at) { return static_cast<int>(at >> 11 & 0xFFF); }

// A slope comes with its sign apart (the top of a float with a large constant
// added) and is kept as a number of `bits` bits.
constexpr u32 slope(u32 v, unsigned bits) {
    const u32 mask = (1u << bits) - 1;
    return v >> 31 ? (0 - (v & mask >> 1)) & mask : v & mask;
}

constexpr u8 logic(unsigned op, u8 s, u8 d) {
    const unsigned r = (op & 1 ? s & d : 0u) | (op & 2 ? s & ~d : 0u) | (op & 4 ? ~s & d : 0u) | (op & 8 ? ~s & ~d : 0u);
    return static_cast<u8>(r);
}
}  // namespace

struct Lg1::Draw {
    unsigned op, planes, logic_op;
    bool two_buffers;
    u8 write_mask;
    bool solid;       // one colour, no conditions but the rectangle
    u8 solid_color;
    int dx, dy;       // where copied pixels come from
    // The screen masks: the first one's rectangle (or all), then those of
    // which one has to let the pixel through.
    int left = 0, right = kWidth - 1, top = 0, bottom = kLines - 1;
    bool any_of = false;
    std::array<u8, 4096> copied;  // the run's source, read before anything is written
};

Lg1::Lg1(Scheduler& scheduler, double cpu_hz)
    : scheduler_(scheduler), retrace_timer_(scheduler, [this] { retrace(); }), frame_cycles_(static_cast<u64>(cpu_hz / 60.0)),
      pixels_(kWidth * kLines), aux_(kWidth * kLines), line_changed_(kLines) {
    reset();
}

void Lg1::reset() {
    std::fill(pixels_.begin(), pixels_.end(), u8{0});
    std::fill(aux_.begin(), aux_.end(), u8{0});
    next_ = current_ = {};
    command_ = aux1_ = xend_ = yend_ = minor_slope_ = xymove_ = colorback_ = aweight_ = 0;
    aux2_ = kPixelPlanes << 29;
    rwmask_ = 0xFF;
    slope_ = {};
    smask_ = {};
    x_step_ = y_step_ = 1;
    config_mode_ = 0;
    xywin_ = 0x08000800;
    config_select_ = clock_latch_ = dac_latch_ = vc1_latch_ = 0;
    sram_ = {};
    vc1_regs_ = modes_ = {};
    vc1_address_ = 0;
    vc1_control_ = kNoInterrupt;
    vc1_first_byte_ = 0;
    palette_.fill(0xFF000000);
    dac_regs_ = {};
    dac_address_ = 0, dac_mask_ = 0xFF, dac_part_ = 0;
    changed_all();
    retrace_timer_.schedule_in(frame_cycles_);
}

void Lg1::start_picture() {
    constexpr unsigned kTable = 0x4000, kLine = 0x4800, kGlyph = 0x3000;
    const auto put16 = [](u8* at, unsigned v) { at[0] = static_cast<u8>(v >> 8), at[1] = static_cast<u8>(v); };
    for (unsigned y = 0; y < kHeight; ++y) put16(&sram_[kTable + 2 * y], kLine);
    put16(&sram_[kLine], 1);  // one run of pixels with display ID 0, from the left edge on
    put16(&sram_[kLine + 2], 0);
    put16(&vc1_regs_[kDidTable], kTable);
    put16(&vc1_regs_[kDidTableEnd], kTable + 2 * kHeight);
    put16(&vc1_regs_[kCursorTable], kGlyph);
    dac_regs_[kDacCommand1] = kDac8Bits;
    vc1_control_ = kNoInterrupt | kVc1On | kPicture | kCursor;
    changed_all();
}

void Lg1::retrace() {
    ++frames_;
    retrace_timer_.schedule_in(frame_cycles_);
    if (!(vc1_control_ & kNoInterrupt)) set_irq(kRetrace, true);
}

// ------------------------------------------------------------- bus access ---

bool Lg1::read(u32 offset, unsigned size, u64& value) {
    if (offset - kBoard >= kBoardSize) return value = 0, true;
    if (size == 8) {
        u64 high = 0, low = 0;
        read(offset, 4, high);
        read(offset + 4, 4, low);
        value = high << 32 | low;
        return true;
    }
    const u32 at = (offset - kBoard) & ~(kGo | 3);
    const bool starts = offset & kGo;
    u32 word = 0;
    if (at < 4 * kRexRegisters) {
        word = read_rex(at / 4);
        if (starts) go();
    } else if (at >= kConfigRegs && at < kConfigRegs + 4 * kConfigRegisters) {
        word = read_config((at - kConfigRegs) / 4);
        if (starts) transfer_config((at - kConfigRegs) / 4, false);
    }
    value = (u64{word} >> ((4 - size - (offset & 3)) * 8)) & ((u64{1} << (size * 8)) - 1);
    return true;
}

bool Lg1::write(u32 offset, unsigned size, u64 value) {
    if (offset - kBoard >= kBoardSize) return true;
    if (size == 8) {
        write(offset, 4, value >> 32);
        return write(offset + 4, 4, value & 0xFFFFFFFF);
    }
    if (size != 4) VB_LOG(Debug, "lg1", "write of %u bytes to %04x = %llx", size, offset, static_cast<unsigned long long>(value));
    const u32 at = (offset - kBoard) & ~(kGo | 3);
    const bool starts = offset & kGo;
    const u32 word = static_cast<u32>(value);
    if (at < 4 * kRexRegisters) {
        write_rex(at / 4, word);
        if (starts) go();
    } else if (at >= kConfigRegs && at < kConfigRegs + 4 * kConfigRegisters) {
        write_config((at - kConfigRegs) / 4, word);
        if (starts) transfer_config((at - kConfigRegs) / 4, true);
    }
    return true;
}

// ------------------------------------------------------ the REX's registers ---

u32 Lg1::read_rex(unsigned reg) const {
    const Working& w = current_;
    switch (reg) {
        case kCommand: return command_;
        case kAux1: return aux1_;
        // (Fields of other registers, together for the X server.)
        case kXState:
            return (w.color[0] >> 11 & 0xFF) | colorback_ << 8 | (rwmask_ & 0xFF) << 16 | (command_ >> 28) << 24 |
                   (command_ & kHostColor ? 1u << 28 : 0) | (command_ & kCopy ? 1u << 29 : 0) |
                   (command_ & kStippleOpaque ? 1u << 30 : 0) | (command_ & kZOpaque ? 1u << 31 : 0);
        case kXStartI: return w.x >> 15;
        case kXStartF: return w.x >> 4;
        case kXStart: return w.x;
        case kXEndF: return xend_;
        case kXEndI: return xend_ >> 11;
        case kYStartI: return w.y >> 15;
        case kYStartF: return w.y >> 4;
        case kYStart: return w.y;
        case kYEndF: return yend_;
        case kYEndI: return yend_ >> 11;
        case kXSave: return w.xsave;
        case kMinorSlope: return minor_slope_;
        case kXyMove: return xymove_;
        case kColorRedI: case kColorGreenI: case kColorBlueI: return w.color[(reg - kColorRedI) / 2] >> 11 & 0xFF;
        case kColorRedF: case kColorGreenF: case kColorBlueF: return w.color[(reg - kColorRedF) / 2];
        case kSlopeRed: case kSlopeGreen: case kSlopeBlue: return slope_[reg - kSlopeRed];
        case kColorBack: return colorback_;
        case kZPattern: return w.zpattern;
        case kLsPattern: return w.lspattern;
        case kLsMode: return w.lsmode;
        case kAWeight: return aweight_;
        case kRwAux1: return w.rwaux1;
        case kRwAux2: return swizzled(w.rwaux1);
        case kRwMask: return rwmask_;
        case kSmask1X: case kSmask1Y: return smask_[reg - kSmask1X];
        default: return 0;
    }
}

void Lg1::write_rex(unsigned reg, u32 v) {
    Working& w = next_;
    const auto start_x = [&w](u32 x) { w.x = x, w.xsave = x >> 15; };
    switch (reg) {
        case kCommand: command_ = v; break;
        case kAux1: aux1_ = v & 0x3FF; break;
        case kXState:
            w.color[0] = (v & 0xFF) << 11;
            colorback_ = v >> 8 & 0xFF;
            rwmask_ = (rwmask_ & 0xFF00) | (v >> 16 & 0xFF);
            command_ &= ~(0xF0000000 | kHostColor | kCopy | kStippleOpaque | kZOpaque);
            command_ |= (v >> 24 & 0xF) << 28;
            if (v & 1u << 28) command_ |= kHostColor;
            if (v & 1u << 29) command_ |= kCopy;
            if (v & 1u << 30) command_ |= kStippleOpaque;
            if (v & 1u << 31) command_ |= kZOpaque;
            break;
        case kXStartI: start_x((v & 0xFFF) << 15); break;
        case kXStartF: start_x((v & 0x7FFFFF) << 4); break;
        case kXStart: start_x(v & 0x7FFFFFF); break;
        case kXEndF: xend_ = v & 0x7FF800; break;
        case kXEndI: xend_ = (v & 0xFFF) << 11; break;
        case kYStartI: w.y = (v & 0xFFF) << 15; break;
        case kYStartF: w.y = (v & 0x7FFFFF) << 4; break;
        case kYStart: w.y = v & 0x7FFFFFF; break;
        case kYEndF: yend_ = v & 0x7FF800; break;
        case kYEndI: yend_ = (v & 0xFFF) << 11; break;
        case kXSave: w.xsave = v & 0xFFF; break;
        case kMinorSlope: minor_slope_ = slope(v, 17); break;
        case kXyMove: xymove_ = v & 0x07FF07FF; break;
        case kColorRedI: case kColorGreenI: case kColorBlueI: w.color[(reg - kColorRedI) / 2] = (v & 0xFF) << 11; break;
        case kColorRedF: case kColorGreenF: case kColorBlueF: w.color[(reg - kColorRedF) / 2] = v & kColorMask; break;
        case kSlopeRed: case kSlopeGreen: case kSlopeBlue: {
            const u32 s = slope(v, 21);
            slope_[reg - kSlopeRed] = s | (s & 0x80000) << 1;
            break;
        }
        case kColorBack: colorback_ = v & 0xFF; break;
        case kZPattern: w.zpattern = v; break;
        case kLsPattern: w.lspattern = v; break;
        case kLsMode: w.lsmode = v & 0xFFFFF; break;
        case kAWeight: aweight_ = v; break;
        case kRwAux1: w.rwaux1 = v; break;
        case kRwAux2: w.rwaux1 = swizzled(v); break;
        case kRwMask: rwmask_ = v & 0xFFFF; break;
        case kSmask1X: case kSmask1Y: smask_[reg - kSmask1X] = v & 0x03FF03FF; break;
        default: break;
    }
}

// ------------------------------------------------------------------ drawing ---

void Lg1::take_over() {
    const Working& n = next_;
    Working& w = current_;
    if (!(command_ & kXyContinue)) {
        w.x = n.x, w.y = n.y, w.xsave = n.xsave;
        x_step_ = whole_end(xend_) < whole(w.x) ? -1 : 1;
        y_step_ = whole_end(yend_) < whole(w.y) ? -1 : 1;
        if (command_ & kInitFraction) {
            u32& minor = command_ & kXMajor ? w.y : w.x;
            minor = (minor & ~kFraction) | (aux1_ & 3) << 13;
        }
    }
    if (!(command_ & kShadeContinue)) w.color = n.color;
    if (!(command_ & kStippleContinue)) w.lspattern = n.lspattern, w.lsmode = n.lsmode;
    if (!(command_ & kZContinue)) w.zpattern = n.zpattern;
    w.rwaux1 = n.rwaux1;
}

void Lg1::go() {
    take_over();
    const unsigned op = command_ & 7;
    if (op == kSaveStipple) {
        next_.lspattern = current_.lspattern, next_.lsmode = current_.lsmode;
        return;
    }
    if (op == kNop || op == 7) return;
    Draw d = prepare();
    if (op == kLoadPixels) return load_pixels(d);
    // A line runs along x or y only, without being a block or horizontal
    // groups of four.
    if (!(command_ & (kBlock | kQuad)) && command_ & (kXMajor | kStopOnY)) draw_line(d);
    else draw_run(d);
}

Lg1::Draw Lg1::prepare() const {
    Draw d;
    d.op = command_ & 7;
    d.planes = aux2_ >> 29 & 3;
    d.logic_op = command_ >> 28;
    d.two_buffers = aux1_ & kDoubleBuffer && d.planes == kPixelPlanes;
    d.write_mask = static_cast<u8>(rwmask_);
    if (d.two_buffers) {
        d.write_mask = static_cast<u8>((rwmask_ & 0xF) * 0x11);
        if (!(aux1_ & kToBuffer0)) d.write_mask &= 0xF0;
        if (!(aux1_ & kToBuffer1)) d.write_mask &= 0x0F;
    } else if (d.planes == kOverlayPlanes) {
        d.write_mask &= 3;
    } else if (d.planes == kCidPlanes) {
        d.write_mask = static_cast<u8>((d.write_mask & 3) << 2);
    } else if (d.planes == 0) {
        d.write_mask = 0;
    }
    d.dx = signed11(xymove_ >> 16), d.dy = signed11(xymove_);
    if (aux2_ & 1) {
        d.left = static_cast<int>(smask_[0] & 0x3FF), d.right = static_cast<int>(smask_[0] >> 16);
        d.top = static_cast<int>(smask_[1] & 0x3FF), d.bottom = static_cast<int>(smask_[1] >> 16);
    }
    // (Clip ID 0 to 3 each has its bit; all bits let every pixel through.)
    d.any_of = aux2_ & 0xE || (aux2_ & 1 && ((aux2_ >> 8 & 0xF) != 0xF || !(aux2_ & 0x10)));
    d.solid = d.op == kDraw && !(command_ & (kUseZPattern | kUseStipple | kCompare | kShade | kCopy | kHostColor)) &&
              !(command_ & kDither) && !d.any_of;
    if (d.solid) d.solid_color = color(d, 0, 0, 0);
    return d;
}

bool Lg1::passes(const Draw& d, int sx, int sy) const {
    if (!d.any_of) return sx >= d.left && sx <= d.right && sy >= d.top && sy <= d.bottom;
    const unsigned cid = aux_[static_cast<unsigned>(sy) * kWidth + static_cast<unsigned>(sx)] >> 2 & 3;
    const auto lets = [&](unsigned n) {
        const u32 h = smask_[2 * n], v = smask_[2 * n + 1];
        const bool inside = sx >= static_cast<int>(h & 0x3FF) && sx <= static_cast<int>(h >> 16) && sy >= static_cast<int>(v & 0x3FF) &&
                            sy <= static_cast<int>(v >> 16);
        return inside == ((aux2_ >> (4 + n) & 1) != 0) && (aux2_ >> (8 + 4 * n + cid) & 1);
    };
    if (aux2_ & 1 && !lets(0)) return false;
    if (!(aux2_ & 0xE)) return true;
    for (unsigned n = 1; n < 4; ++n)
        if (aux2_ >> n & 1 && lets(n)) return true;
    return false;
}

// What the patterns say about the next pixel: to draw it, and in which colour.
bool Lg1::stipple(bool& background) const {
    background = false;
    if (command_ & kUseZPattern && !(current_.zpattern >> 31)) {
        if (!(command_ & kZOpaque)) return false;
        background = true;
    }
    if (command_ & kUseStipple && !(current_.lspattern >> 31)) {
        if (!(command_ & kStippleOpaque)) return false;
        background = true;
    }
    return true;
}

// On to the next pixel's pattern bits and colour.
void Lg1::advance(bool line_pattern) {
    Working& w = current_;
    if (command_ & kUseZPattern) w.zpattern = w.zpattern << 1 | w.zpattern >> 31;
    if (command_ & kUseStipple && line_pattern) {
        // Each bit counts for some pixels (0 is 1). The pattern may be shorter than 32.
        u32 count = std::max(w.lsmode >> 8 & 0xFF, 1u) - 1;
        if (!count) {
            const unsigned length = (w.lsmode >> 16 & 0xF) + 17;
            w.lspattern = w.lspattern << 1 | (w.lspattern >> 31) << (32 - length);
            count = w.lsmode & 0xFF;
        }
        w.lsmode = (w.lsmode & 0xF00FF) | count << 8;
    }
    if (command_ & kShade)
        for (unsigned c = 0; c < 3; ++c) w.color[c] = (w.color[c] + slope_[c]) & kColorMask;
}

// The drawing colour as the planes hold it.
u8 Lg1::color(const Draw& d, int sx, int sy, unsigned number) const {
    const u32 host = current_.rwaux1;
    const bool from_host = command_ & kHostColor;
    unsigned v;
    unsigned weight = 15;
    if (d.op >= kSmoothTop && d.op <= kSmoothAux) {
        // How much of the pixel the line covers, in fifteenths.
        const u32 minor = command_ & kXMajor ? current_.y : current_.x;
        const unsigned part = minor >> 12 & 7;
        weight = d.op == kSmoothAux ? current_.rwaux1 & 0xF : aweight_ >> (4 * (d.op == kSmoothTop ? part : 7 - part)) & 0xF;
    }
    const unsigned dither = command_ & kDither ? kDitherMatrix[sy & 3][sx & 3] : 0;
    if (command_ & kRgb) {
        std::array<unsigned, 3> c;
        for (unsigned k = 0; k < 3; ++k) {
            const u32 i = from_host ? host >> (8 * k) & 0xFF : current_.color[k] >> 11;
            c[k] = (i < 0x100 ? i : i < 0x180 ? 0xFFu : 0u) * weight / 15;
        }
        // (The range bit spreads the levels, so that dithering keeps the brightness.
        // OpenGL does it itself for 3 bits, and only for these.)
        const auto level = [&](unsigned i, unsigned bits) {
            if (command_ & kDither && aux1_ & kDitherRange && bits < 3) i -= i >> bits;
            return std::min((i + (dither << (8 - bits) >> 4)) >> (8 - bits), (1u << bits) - 1);
        };
        v = d.two_buffers ? level(c[0], 1) << 3 | level(c[1], 2) << 1 | level(c[2], 1)
                          : level(c[0], 3) << 5 | level(c[2], 2) << 3 | level(c[1], 3);
    } else {
        // (Pixels from and to the host fill the word from the top, be it one or
        // four. A block that one command fills has one colour.)
        const bool four = command_ & kQuad && !(command_ & kBlock && command_ & kStopOnX);
        v = from_host ? host >> (four ? 24 - 8 * (number & 3) : 24) & 0xFF : (current_.color[0] + (dither << 7)) >> 11 & 0xFF;
        if (d.op != kDraw) v = (v & 0xF0) | weight;
    }
    return d.two_buffers ? static_cast<u8>((v & 0xF) * 0x11) : static_cast<u8>(v);
}

// A pixel of the chosen planes, and of the buffer that is read from.
u8 Lg1::stored(const Draw& d, std::size_t at) const {
    if (d.planes == kOverlayPlanes) return aux_[at] & 3;
    if (d.planes == kCidPlanes) return aux_[at] >> 2 & 3;
    const u8 v = pixels_[at];
    return d.two_buffers ? static_cast<u8>((aux1_ & kFromBuffer1 ? v >> 4 : v & 0xF) * 0x11) : v;
}

u8 Lg1::source(const Draw& d, int sx, int sy) const {
    const bool there = sx >= 0 && sx < static_cast<int>(kWidth) && sy >= 0 && sy < static_cast<int>(kLines);
    return there ? stored(d, static_cast<unsigned>(sy) * kWidth + static_cast<unsigned>(sx)) : u8{0};
}

void Lg1::draw_pixel(Draw& d, int sx, int sy, unsigned number) {
    bool background;
    if (!stipple(background)) return;
    if (sx < 0 || sx >= static_cast<int>(kWidth) || sy < 0 || sy >= static_cast<int>(kLines) || !passes(d, sx, sy)) return;
    const std::size_t at = static_cast<unsigned>(sy) * kWidth + static_cast<unsigned>(sx);
    u8 s = background ? static_cast<u8>(d.two_buffers ? (colorback_ & 0xF) * 0x11 : colorback_)
           : command_ & kCopy ? d.copied[number % d.copied.size()] : color(d, sx, sy, number);
    if (command_ & kCompare) {
        const u8 old = stored(d, at);
        if (!(aux1_ & (s < old ? kLess : s == old ? kEqual : kGreater))) return;
    }
    u8& to = d.planes == kPixelPlanes ? pixels_[at] : aux_[at];
    if (d.planes == kCidPlanes) s = static_cast<u8>(s << 2);
    to = static_cast<u8>((to & ~d.write_mask) | (logic(d.logic_op, s, to) & d.write_mask));
    ++pixels_drawn_;
}

// A run of one colour, or a copy that changes nothing on the way.
bool Lg1::draw_plain_run(const Draw& d, int sx, int sy, int step, unsigned count) {
    if (!d.solid || d.planes != kPixelPlanes) return false;
    if (sy < d.top || sy > d.bottom || sy < 0 || sy >= static_cast<int>(kLines)) return true;
    const int first = std::max({step > 0 ? sx : sx - static_cast<int>(count) + 1, d.left, 0});
    const int last = std::min({step > 0 ? sx + static_cast<int>(count) - 1 : sx, d.right, static_cast<int>(kWidth) - 1});
    if (first > last) return true;
    u8* const to = &pixels_[static_cast<unsigned>(sy) * kWidth];
    const u8 mask = d.write_mask;
    if (d.logic_op == kLogicCopy && mask == 0xFF) {
        std::memset(to + first, d.solid_color, static_cast<std::size_t>(last - first + 1));
    } else {
        for (int x = first; x <= last; ++x) to[x] = static_cast<u8>((to[x] & ~mask) | (logic(d.logic_op, d.solid_color, to[x]) & mask));
    }
    pixels_drawn_ += static_cast<u64>(last - first + 1);
    return true;
}

namespace {
// Coordinates count from the window's corner; the screen's is at 2048.
int to_screen(u32 at, u32 offset) { return static_cast<int>(((at >> 15) + offset) & 0xFFF) - 2048; }
u32 moved(u32 at, int pixels) { return (at + (static_cast<u32>(pixels) << 15)) & 0x7FFFFFF; }
}  // namespace

// Pixels from left to right or right to left: a run per command, or all lines
// of a block. Without an end in x, a command draws only the pixels that one
// pattern or word from the host is for; up to an end, these repeat.
void Lg1::draw_run(Draw& d) {
    Working& w = current_;
    const bool block = command_ & kBlock, stop = command_ & (kStopOnX | kBlock);
    const unsigned limit = command_ & kLength32 ? 32 : command_ & kStopOnX ? ~0u : command_ & kQuad ? 4 : 1;
    const int step = stop ? x_step_ : 1;
    if (step < 0 && command_ & kLeftToRight) return;  // an empty row, whose end lies before its start
    for (unsigned lines = 0; lines < 4096; ++lines) {
        const int left = (whole_end(xend_) - whole(w.x)) * step + 1;
        const unsigned count = std::min(limit, stop ? static_cast<unsigned>(std::max(left, 0)) : limit);
        const int sx = to_screen(w.x, xywin_ >> 16), sy = to_screen(w.y, xywin_);
        if (command_ & kCopy)
            for (unsigned k = 0; k < count; ++k) d.copied[k % d.copied.size()] = source(d, sx + static_cast<int>(k) * step + d.dx, sy + d.dy);
        if (!draw_plain_run(d, sx, sy, step, count)) {
            for (unsigned k = 0; k < count; ++k) {
                draw_pixel(d, sx + static_cast<int>(k) * step, sy, k);
                advance(true);
            }
        }
        if (count && sy >= 0 && sy < static_cast<int>(kLines)) changed_line(sy);
        w.x = moved(w.x, static_cast<int>(count) * step);
        if (!block || static_cast<int>(count) < left) return;
        const bool last = whole(w.y) == whole_end(yend_);
        w.x = (w.x & kFraction) | w.xsave << 15;
        w.y = moved(w.y, y_step_);
        if (last || limit != ~0u || !(command_ & kStopOnY)) return;
    }
}

void Lg1::draw_line(Draw& d) {
    Working& w = current_;
    const bool along_x = command_ & kXMajor;
    u32& major = along_x ? w.x : w.y;
    u32& minor = along_x ? w.y : w.x;
    const int step = along_x ? x_step_ : y_step_;
    const bool stop = command_ & (along_x ? kStopOnX : kStopOnY);
    const int left = (whole_end(along_x ? xend_ : yend_) - whole(major)) * step + 1;
    unsigned count = command_ & kLength32 ? 32 : stop ? ~0u : 1;
    if (stop) count = std::min(count, static_cast<unsigned>(std::max(left, 0)));
    const u32 slope = static_cast<u32>(static_cast<int>(minor_slope_ << 15) >> 15);
    for (unsigned k = 0; k < count; ++k) {
        const int sx = to_screen(w.x, xywin_ >> 16), sy = to_screen(w.y, xywin_);
        if (command_ & kCopy) d.copied[k % d.copied.size()] = source(d, sx + d.dx, sy + d.dy);
        draw_pixel(d, sx, sy, k);
        if (sy >= 0 && sy < static_cast<int>(kLines)) changed_line(sy);
        // (The next line of a row begins with the pixel this one ends with.)
        advance(command_ & kAdvanceLast || static_cast<int>(k) + 1 < left || !stop);
        major = moved(major, step);
        minor = (minor + slope) & 0x7FFFFFF;
    }
}

// Pixels for the host, the first one in the top byte.
void Lg1::load_pixels(const Draw& d) {
    Working& w = current_;
    const bool stop = command_ & (kStopOnX | kBlock);
    const int step = stop ? x_step_ : 1;
    const int left = (whole_end(xend_) - whole(w.x)) * step + 1;
    const unsigned wanted = command_ & kQuad ? 4 : 1;
    const unsigned count = stop ? std::min(wanted, static_cast<unsigned>(std::max(left, 0))) : wanted;
    const int sx = to_screen(w.x, xywin_ >> 16), sy = to_screen(w.y, xywin_);
    const u8 mask = d.planes == kPixelPlanes ? (d.two_buffers ? 0x0F : 0xFF) : 3;
    u32 v = 0;
    for (unsigned k = 0; k < count; ++k) v |= static_cast<u32>(source(d, sx + static_cast<int>(k) * step, sy) & mask) << (24 - 8 * k);
    w.rwaux1 = v;
    w.x = moved(w.x, static_cast<int>(count) * step);
    if (command_ & kBlock && static_cast<int>(count) >= left) {
        w.x = (w.x & kFraction) | w.xsave << 15;
        w.y = moved(w.y, y_step_);
    }
}

// ------------------------------------- configuration registers, VC1, colours ---

u32 Lg1::read_config(unsigned reg) const {
    switch (reg) {
        case kAux2: return aux2_;
        case kClock: return clock_latch_;
        case kDac: return dac_latch_;
        case kConfigSelect: return config_select_;
        case kVc1: return vc1_latch_;
        case kConfigMode: return (config_mode_ & ~0x1F001FFFu) | kRexRevision << 4;  // never busy, nothing waits
        case kXyWin: return xywin_;
        default: return reg < kAux2 ? smask_[2 + reg] : 0;
    }
}

void Lg1::write_config(unsigned reg, u32 v) {
    switch (reg) {
        case kAux2: aux2_ = v & 0x7FFFFFFF; break;
        case kClock: clock_latch_ = static_cast<u8>(v); break;
        case kDac: dac_latch_ = static_cast<u8>(v); break;
        case kConfigSelect: config_select_ = v & 7; break;
        case kVc1: vc1_latch_ = static_cast<u8>(v); break;
        case kToggleContext:
            std::swap(next_, current_);
            break;
        case kConfigMode: config_mode_ = v; break;
        case kXyWin: xywin_ = v & 0x0FFF0FFF; break;
        default:
            if (reg < kAux2) smask_[2 + reg] = v & 0x03FF03FF;
            break;
    }
}

// An access with "go" passes the latched byte on to the other chips, or
// fetches the next one.
void Lg1::transfer_config(unsigned reg, bool write) {
    if (reg == kClock && !write) clock_latch_ = config_select_ == kClockRevision ? kBoardRevision | kNoVideoOption : 0;
    if (reg == kDac) {
        if (write) dac_write(dac_latch_);
        else dac_latch_ = dac_read();
    }
    if (reg == kVc1) {
        if (write) vc1_write(vc1_latch_);
        else vc1_latch_ = vc1_read();
    }
}

u8 Lg1::vc1_read() {
    switch (config_select_) {
        case kVc1Regs: {
            const u16 at = vc1_address_++;
            return at == kVc1FirstByte ? vc1_first_byte_ : vc1_regs_[at & 0x7F];
        }
        case kVc1Modes: return modes_[vc1_address_++ & 0x7F];
        case kVc1Sram: return sram_[vc1_address_++ & 0x7FFF];
        case kVc1Test: return vc1_address_++ == kVc1ChipRevision ? kVc1Revision : 0;
        case kVc1AddressLow: return static_cast<u8>(vc1_address_);
        case kVc1AddressHigh: return static_cast<u8>(vc1_address_ >> 8);
        case kVc1Control: return vc1_control_;
        default: return 0;
    }
}

void Lg1::vc1_write(u8 v) {
    // The memories take two bytes at a time.
    const auto pair = [&](u8* memory, unsigned size) {
        const unsigned at = vc1_address_++ & (size - 1);
        if (!(at & 1)) {
            vc1_first_byte_ = v;
            return;
        }
        if (memory[at - 1] == vc1_first_byte_ && memory[at] == v) return;
        memory[at - 1] = vc1_first_byte_, memory[at] = v;
        changed_all();
    };
    switch (config_select_) {
        case kVc1Regs: {
            const unsigned at = vc1_address_++ & 0x7F;
            u8& reg = vc1_regs_[at];
            v &= at == kCursorX || at == kCursorXTable ? 0x07 : at == kCursorY ? 0x0F : at == kDidModulus ? 0x07 : 0xFF;
            if (reg != v) changed_all();
            reg = v;
            break;
        }
        case kVc1Modes: pair(modes_.data(), static_cast<unsigned>(modes_.size())); break;
        case kVc1Sram: pair(sram_.data(), static_cast<unsigned>(sram_.size())); break;
        case kVc1AddressLow: vc1_address_ = static_cast<u16>((vc1_address_ & 0xFF00) | v); break;
        case kVc1AddressHigh: vc1_address_ = static_cast<u16>((vc1_address_ & 0xFF) | v << 8); break;
        case kVc1Control:
            if (vc1_control_ != v) changed_all();
            vc1_control_ = v;
            break;
        default: break;
    }
}

u8 Lg1::dac_read() {
    switch (config_select_) {
        case kDacWriteAddress: case kDacReadAddress: return dac_address_;
        case kDacPalette: {
            const unsigned bank = (dac_regs_[kDacCommand0] >> 4 & 3) * 256;
            const u8 v = static_cast<u8>(palette_[bank | dac_address_] >> (16 - 8 * dac_part_));
            if (++dac_part_ == 3) dac_part_ = 0, ++dac_address_;
            return dac_regs_[kDacCommand1] & kDac8Bits ? v : v >> 2;
        }
        case kDacMask: return dac_mask_;
        case kDacRegs: return dac_regs_[dac_address_++];
        default: return 0;
    }
}

void Lg1::dac_write(u8 v) {
    switch (config_select_) {
        case kDacWriteAddress: case kDacReadAddress: dac_address_ = v, dac_part_ = 0; break;
        case kDacPalette: {
            dac_color_[dac_part_] = dac_regs_[kDacCommand1] & kDac8Bits ? v : static_cast<u8>(v << 2);
            if (++dac_part_ < 3) break;
            dac_part_ = 0;
            u32& entry = palette_[(dac_regs_[kDacCommand0] >> 4 & 3) * 256u | dac_address_++];
            const u32 rgb = 0xFF000000 | u32{dac_color_[0]} << 16 | u32{dac_color_[1]} << 8 | dac_color_[2];
            if (entry != rgb) changed_all();
            entry = rgb;
            break;
        }
        case kDacMask: dac_mask_ = v; changed_all(); break;
        case kDacRegs: dac_regs_[dac_address_++] = v; break;
        default: break;
    }
}

// ------------------------------------------------------------------ picture ---

// Where each line's list of display IDs is: a line's entry in the table says
// so, or that the last one counts for some more lines.
std::vector<u16> Lg1::line_tables() const {
    std::vector<u16> tables(kHeight);
    const unsigned table = vc1_reg16(kDidTable);
    unsigned repeat = 0;
    u16 last = 0;
    for (unsigned y = 0; y < kHeight; ++y) {
        if (repeat) {
            --repeat;
        } else if (const unsigned entry = sram16(table + 2 * y); entry & 0x8000) {
            repeat = (entry & 0x7FFF) - 1;
        } else {
            last = static_cast<u16>(entry);
        }
        tables[y] = last;
    }
    return tables;
}

void Lg1::render_line(unsigned y, unsigned table, u32* out) const {
    if (!(vc1_control_ & kPicture)) {
        std::fill_n(out, kWidth, 0xFF000000u);
        return;
    }
    const u8* const pixels = &pixels_[y * kWidth];
    const u8* const aux = &aux_[y * kWidth];
    const unsigned runs = sram16(table);
    const auto run = [&](unsigned from, unsigned to, unsigned did) {
        const unsigned mode = modes_[2 * did + 1];
        const unsigned bank = (mode >> 2 & 3) << 8;
        for (unsigned x = from; x < to; ++x) {
            unsigned v = pixels[x];
            if (mode & 1) v = (mode & 0xF0) | (mode & 2 ? v >> 4 : v & 0xF);
            out[x] = palette_[aux[x] & 3 ? kOverlayColors | (aux[x] & 3u) : bank | (v & dac_mask_)];
        }
    };
    unsigned from = 0, did = runs ? sram16(table + 2) & 31 : 0;
    for (unsigned k = 2; k <= runs && k <= kWidth; ++k) {
        // (Each waits for its pixel, so one that is not further right never comes.)
        const unsigned entry = sram16(table + 2 * k), x = std::min(entry >> 5, kWidth);
        if (x <= from) break;
        run(from, x, did);
        from = x, did = entry & 31;
    }
    run(from, kWidth, did);

    int cx, cy;
    if (!cursor_position(cx, cy)) return;
    const int row = static_cast<int>(y) - cy;
    const unsigned kind = vc1_regs_[kCursorMode] & 3;  // (IRIX 4 sets higher bits, too)
    if (kind == 0 && row >= 0 && row < kCursorSize) {
        const unsigned glyph = vc1_reg16(kCursorTable) + 4 * static_cast<unsigned>(row);
        for (int k = 0; k < kCursorSize; ++k) {
            const unsigned byte = glyph + static_cast<unsigned>(k) / 8, bit = 7 - static_cast<unsigned>(k) % 8;
            const unsigned c = (sram_[byte & 0x7FFF] >> bit & 1u) | (sram_[(byte + 128) & 0x7FFF] >> bit & 1u) << 1;
            if (c && cx + k >= 0 && cx + k < static_cast<int>(kWidth)) out[cx + k] = palette_[kCursorColors | c];
        }
    }
}

bool Lg1::cursor_position(int& x, int& y) const {
    if (!(vc1_control_ & kCursorOn) || !(vc1_control_ & kPicture)) return false;
    x = static_cast<int>(vc1_reg16(kCursorX)) - kCursorXOffset;
    y = static_cast<int>(vc1_reg16(kCursorY)) - kCursorYOffset;
    return true;
}

u32 Lg1::cursor_shape() const {
    u32 hash = 2166136261u;
    for (unsigned k = 0; k < kCursorBytes; ++k) hash = (hash ^ sram_[(vc1_reg16(kCursorTable) + k) & 0x7FFF]) * 16777619u;
    return hash ? hash : 1;
}

bool Lg1::render(std::vector<u32>& argb, unsigned& width, unsigned& height) {
    constexpr std::size_t size = std::size_t{kWidth} * kHeight;
    const bool all = all_changed_ || argb.size() != size;
    argb.resize(size);
    width = kWidth, height = kHeight;
    const auto tables = line_tables();
    for (unsigned y = 0; y < kHeight; ++y)
        if (all || line_changed_[y]) render_line(y, tables[y], argb.data() + std::size_t{y} * kWidth);
    std::fill(line_changed_.begin(), line_changed_.end(), u8{0});
    all_changed_ = false;
    return true;
}

bool Lg1::render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const {
    argb.resize(std::size_t{kWidth} * kHeight);
    width = kWidth, height = kHeight;
    const auto tables = line_tables();
    for (unsigned y = 0; y < kHeight; ++y) render_line(y, tables[y], argb.data() + std::size_t{y} * kWidth);
    return true;
}

}  // namespace vb::ip12
