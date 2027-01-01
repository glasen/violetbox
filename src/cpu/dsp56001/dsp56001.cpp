// SPDX-License-Identifier: GPL-2.0-or-later
// Reference: Motorola DSP56000/DSP56001 Digital Signal Processor User's Manual.
#include "cpu/dsp56001/dsp56001.h"

#include <bit>
#include <cmath>
#include <numbers>

#include "core/log.h"

namespace vb {

namespace {
constexpr u64 kAccMask = (u64{1} << 56) - 1;
constexpr u32 kWord = 0xFFFFFF;
// Operating mode register
constexpr u32 kDataRoms = 4;
// SSI status
constexpr u32 kTransmitUnderrun = 1u << 4, kReceiveOverrun = 1u << 5, kTransmitEmpty = 1u << 6, kReceiveFull = 1u << 7;
constexpr u32 kTimerIrq = 1u << 13;  // SCR
// Internal peripherals, in X
enum Peripheral : u16 {
    kPbc = 0xFFE0, kPcc, kPbddr, kPcddr, kPbd, kPcd,
    kCra = 0xFFEC, kCrb, kSsiStatus, kSsiData, kScr, kSciStatus, kSccr,
    kBcr = 0xFFFE, kIpr,
};
enum Mode : unsigned { kMinusN, kPlusN, kMinus1, kPlus1, kPlain, kOffsetN, kExtension, kPreMinus1 };
constexpr unsigned kAbsolute = kExtension << 3, kImmediate = kExtension << 3 | 4;
// Pseudo registers of long moves
constexpr unsigned kLong = 64;
enum Long : unsigned { kA10, kB10, kLongX, kLongY, kLongA, kLongB, kAB, kBA };

u64 acc_of_word(u32 w) { return (sext8(w >> 16) << 40 | u64{w} << 24) & kAccMask; }
u64 acc_of_long(u64 v) { return ((v & u64{1} << 47 ? u64{0xFF} << 48 : 0) | v) & kAccMask; }
s64 signed_acc(u64 v) { return static_cast<s64>(v << 8) >> 8; }
s32 signed_word(u32 w) { return static_cast<s32>(w << 8) >> 8; }

// The tables in X and Y: expanding 8-bit telephone samples (mu-law, then
// A-law), and one period of a sine.
struct Tables {
    std::array<u32, 256> x{}, y{};
    Tables() {
        for (u32 i = 0; i < 128; ++i) {
            const u32 exponent = 7 - (i >> 4), step = 15 - (i & 15);
            x[i] = ((((2 * step + 33) << exponent) - 33) << 10) & kWord;
            const u32 a = i ^ 0x55, e = a >> 4 & 7, m = a & 15;
            x[128 + i] = ((e ? (2 * m + 33) << (e - 1) : 2 * m + 1) << 11) & kWord;
        }
        for (u32 i = 0; i < 256; ++i) {
            const double s = std::sin(2 * std::numbers::pi * i / 256) * 0x800000;
            y[i] = static_cast<u32>(std::min(static_cast<s32>(std::lround(s)), 0x7FFFFF)) & kWord;
        }
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}
}  // namespace

Dsp56001::Dsp56001(Board& board) : board_(board) { reset(0xE000); }

void Dsp56001::reset(u16 start) {
    m_.fill(0xFFFF);
    sr_ = 3u << kMaskShift;
    omr_ = 2;
    sp_ = 0;
    pc_ = start;
    waiting_ = in_vector_ = jumped_ = false;
    ipr_ = cra_ = crb_ = scr_ = sccr_ = 0;
    bcr_ = 0xFFFF;
    pbd_ = pbddr_ = pbc_ = pcc_ = pcddr_ = pcd_ = 0;
    ssi_status_ = kTransmitEmpty;
    timer_next_ = ~u64{0};
    timer_due_ = false;
    irq_edge_ = {};
    update_sources();
}

// --- Memory ---

u32 Dsp56001::read(Space space, u16 a) {
    if (space == kP) return a < p_.size() ? p_[a] : board_.read(space, a) & kWord;
    if (a < 0x100) return (space == kX ? x_ : y_)[a];
    if (a < 0x200 && (omr_ & kDataRoms)) return (space == kX ? tables().x : tables().y)[a & 0xFF];
    if (space == kX && a >= 0xFFC0) return read_peripheral(a);
    return board_.read(space, a) & kWord;
}

void Dsp56001::write(Space space, u16 a, u32 value) {
    value &= kWord;
    if (space == kP && a < p_.size()) p_[a] = value;
    else if (space != kP && a < 0x100) (space == kX ? x_ : y_)[a] = value;
    else if (space == kX && a >= 0xFFC0) write_peripheral(a, value);
    else if (space == kP || a >= 0x200 || !(omr_ & kDataRoms)) board_.write(space, a, value);
}

u32 Dsp56001::read_peripheral(u16 a) {
    switch (a) {
        case kPbc: return pbc_;
        case kPcc: return pcc_;
        case kPbddr: return pbddr_;
        case kPcddr: return pcddr_;
        case kPbd: return (pbd_ & pbddr_) | (board_.port_b_input() & ~pbddr_ & 0x7FFF);
        case kPcd: return pcd_ & pcddr_;
        case kCra: return cra_;
        case kCrb: return crb_;
        case kSsiStatus: return ssi_status_;
        case kSsiData:
            ssi_status_ &= ~(kReceiveFull | kReceiveOverrun);
            update_sources();
            return rx_;
        case kScr: return scr_;
        case kSciStatus: return 3;  // nothing left to send
        case kSccr: return sccr_;
        case kBcr: return bcr_;
        case kIpr: return ipr_;
        default: return 0;
    }
}

void Dsp56001::write_peripheral(u16 a, u32 value) {
    const u16 v = static_cast<u16>(value);
    switch (a) {
        case kPbc: pbc_ = v & 1; break;
        case kPcc: pcc_ = v & 0x1FF; break;
        case kPbddr: pbddr_ = v & 0x7FFF, drive_port_b(); break;
        case kPcddr: pcddr_ = v & 0x1FF; break;
        case kPbd: pbd_ = v & 0x7FFF, drive_port_b(); break;
        case kPcd: pcd_ = v & 0x1FF; break;
        case kCra: cra_ = v; break;
        case kCrb: crb_ = v; break;
        case kSsiData:
            tx_ = value;
            ssi_status_ &= ~(kTransmitEmpty | kTransmitUnderrun);
            break;
        case kScr:
        case kSccr: {
            (a == kScr ? scr_ : sccr_) = v;
            const u64 period = u64{64} * ((sccr_ & 0xFFF) + 1) * (sccr_ & 1u << 13 ? 8 : 1);
            timer_next_ = scr_ & kTimerIrq ? clock_ + period : ~u64{0};
            timer_due_ = false;
            break;
        }
        case kBcr: bcr_ = v; break;
        case kIpr: ipr_ = v; break;
        default: return;
    }
    update_sources();
}

void Dsp56001::drive_port_b() { board_.port_b_changed(static_cast<u16>((pbd_ & pbddr_) | (~pbddr_ & 0x7FFF))); }

u32 Dsp56001::transmit_frame() {
    if (ssi_status_ & kTransmitEmpty) ssi_status_ |= kTransmitUnderrun;
    ssi_status_ |= kTransmitEmpty;
    update_sources();
    return tx_;
}

void Dsp56001::receive_frame(u32 word) {
    if (ssi_status_ & kReceiveFull) {
        ssi_status_ |= kReceiveOverrun;
    } else {
        rx_ = word & kWord;
        ssi_status_ |= kReceiveFull;
    }
    update_sources();
}

// --- Interrupts ---

void Dsp56001::set_irq(Irq line, bool level) {
    if (level && !irq_level_[line]) irq_edge_[line] = true;
    irq_level_[line] = level;
    update_sources();
}

void Dsp56001::update_sources() {
    u32 s = 0;
    const auto set = [&s](Source source, bool on) { s |= u32{on} << source; };
    set(kSrcIrqA, ipr_ & 1u << 2 ? irq_edge_[kIrqA] : irq_level_[kIrqA]);
    set(kSrcIrqB, ipr_ & 1u << 5 ? irq_edge_[kIrqB] : irq_level_[kIrqB]);
    if ((crb_ & kReceiveIrq) && (ssi_status_ & kReceiveFull)) set(ssi_status_ & kReceiveOverrun ? kSrcReceiveError : kSrcReceive, true);
    if ((crb_ & kTransmitIrq) && (ssi_status_ & kTransmitEmpty)) set(ssi_status_ & kTransmitUnderrun ? kSrcTransmitError : kSrcTransmit, true);
    set(kSrcTimer, timer_due_);
    sources_ = s;
}

// Runs the two instruction words at the vector in between. Where they call a
// subroutine, that becomes a handler of the usual kind (jump_to_subroutine).
bool Dsp56001::take_interrupt() {
    static constexpr struct {
        u8 vector, level_shift;
    } kTable[kSources] = {{0x08, 0}, {0x0A, 3}, {0x0E, 12}, {0x0C, 12}, {0x12, 12}, {0x10, 12}, {0x1C, 14}};
    unsigned best = kSources, level = 0;  // (levels from 1; 0 is off)
    for (unsigned s = 0; s < kSources; ++s) {
        const unsigned l = sources_ & 1u << s ? ipr_ >> kTable[s].level_shift & 3 : 0;
        if (l > level) best = s, level = l;
    }
    if (level <= (sr_ >> kMaskShift & 3)) return false;
    if (best <= kSrcIrqB) irq_edge_[best] = false;
    if (best == kSrcTimer) timer_due_ = false;
    update_sources();

    waiting_ = false;
    vector_return_ = pc_;
    vector_level_ = level;
    in_vector_ = true;
    pc_ = kTable[best].vector;
    const u16 end = pc_ + 2;
    jumped_ = false;
    while (!jumped_ && pc_ < end) execute(fetch());
    if (!jumped_) pc_ = vector_return_;
    in_vector_ = false;
    return true;
}

// --- The program ---

void Dsp56001::run_until(u64 clock) {
    limit_ = clock;
    while (clock_ < limit_) {
        if (clock_ >= timer_next_) {
            timer_next_ += u64{64} * ((sccr_ & 0xFFF) + 1) * (sccr_ & 1u << 13 ? 8 : 1);
            timer_due_ = true;
            update_sources();
        }
        if (sources_ && take_interrupt()) continue;
        if (waiting_) {
            clock_ = std::min(limit_, std::max(clock_ + 1, timer_next_));
            continue;
        }
        step();
    }
}

void Dsp56001::step() {
    jumped_ = false;
    execute(fetch());
    if ((sr_ & kLoop) && !jumped_ && pc_ == static_cast<u16>(la_ + 1)) {
        if (--lc_) pc_ = stack_[sp_ & 15][0];
        else end_loop();
    }
}

void Dsp56001::execute(u32 op) {
    ++instructions_;
    clock_ += 2;
    if (op >> 20 || (op >> 17 == 4 && !(op & 1u << 14))) parallel(op);
    else single(op);
}

void Dsp56001::undefined(u32 op) {
    if (!warned_) VB_LOG(Warn, "dsp", "undefined instruction %06x before %04x", op, pc_);
    warned_ = true;
}

void Dsp56001::push(u32 high, u32 low) {
    sp_ = (sp_ + 1) & 63;
    if ((sp_ & 15) == 0 && !warned_) {
        VB_LOG(Warn, "dsp", "stack overflow at %04x", pc_);
        warned_ = true;
    }
    stack_[sp_ & 15] = {static_cast<u16>(high), static_cast<u16>(low)};
}

// (With a count of 0: 65536 times.)
void Dsp56001::begin_loop(u32 count) {
    const u16 last = static_cast<u16>(fetch());
    push(la_, lc_);
    push(pc_, sr_);
    la_ = last;
    lc_ = static_cast<u16>(count);
    sr_ |= kLoop;
    clock_ += 4;
}

void Dsp56001::end_loop() {
    sr_ = (sr_ & ~kLoop) | (stack_[sp_ & 15][1] & kLoop);
    sp_ = (sp_ - 1) & 63;
    la_ = stack_[sp_ & 15][0], lc_ = stack_[sp_ & 15][1];
    sp_ = (sp_ - 1) & 63;
}

void Dsp56001::jump_to_subroutine(u16 to) {
    push(in_vector_ ? vector_return_ : pc_, sr_);
    if (in_vector_) sr_ = (sr_ & 0xFF) | vector_level_ << kMaskShift;
    pc_ = to;
    jumped_ = true;
}

bool Dsp56001::condition(unsigned cc) const {
    const bool c = sr_ & kC, v = sr_ & kV, z = sr_ & kZ, n = sr_ & kN, u = sr_ & kU, e = sr_ & kE, l = sr_ & kL;
    bool met = false;
    switch (cc & 7) {
        case 0: met = c; break;
        case 1: met = n != v; break;
        case 2: met = z; break;
        case 3: met = n; break;
        case 4: met = z || (!u && !e); break;
        case 5: met = e; break;
        case 6: met = l; break;
        case 7: met = z || n != v; break;
    }
    return met == (cc >= 8);  // the first eight are the opposites
}

// --- Registers and addresses ---

// A or B as 24 bits (or 48): scaled, and the nearest there is if it does not fit.
u64 Dsp56001::limited(unsigned b, bool two_words) {
    s64 v = signed_acc(acc_[b]);
    if (sr_ & kScaleDown) v >>= 1;
    if (sr_ & kScaleUp) v = signed_acc(static_cast<u64>(v) << 1); 
    const s64 before = signed_acc(acc_[b]), largest = (s64{1} << 47) - 1;
    const bool too_big = sr_ & kScaleUp ? before > largest >> 1 || before < -(largest >> 1) - 1 : v > largest || v < -largest - 1;
    u64 r = static_cast<u64>(v);
    if (too_big) {
        sr_ |= kL;
        r = before < 0 ? u64{1} << 47 : static_cast<u64>(largest);
    }
    return two_words ? r & 0xFFFFFFFFFFFF : r >> 24 & kWord;
}

u32 Dsp56001::reg(unsigned number) {
    switch (number) {
        case kX0: case kX1: case kY0: case kY1: return in_[number - kX0];
        case kA0: case kB0: return acc_[number & 1] & kWord;
        case kA1: case kB1: return acc_[number & 1] >> 24 & kWord;
        case kA2: case kB2: return static_cast<u32>(sext8(acc_[number & 1] >> 48)) & kWord;
        case kA: case kB: return static_cast<u32>(limited(number & 1, false));
        case kSr: return sr_;
        case kOmr: return omr_;
        case kSp: return sp_;
        case kSsh: {
            const u32 v = stack_[sp_ & 15][0];
            sp_ = (sp_ - 1) & 63;
            return v;
        }
        case kSsl: return stack_[sp_ & 15][1];
        case kLa: return la_;
        case kLc: return lc_;
        default: break;
    }
    if (number >= kR0 && number < kN0) return r_[number & 7];
    if (number >= kN0 && number < kM0) return n_[number & 7];
    if (number >= kM0 && number < kM0 + 8) return m_[number & 7];
    return 0;
}

void Dsp56001::set_reg(unsigned number, u32 value) {
    value &= kWord;
    const u16 half = static_cast<u16>(value);
    u64& a = acc_[number & 1];
    switch (number) {
        case kX0: case kX1: case kY0: case kY1: in_[number - kX0] = value; return;
        case kA0: case kB0: a = (a & ~u64{kWord}) | value; return;
        case kA1: case kB1: a = (a & ~(u64{kWord} << 24)) | u64{value} << 24; return;
        case kA2: case kB2: a = (a & 0xFFFFFFFFFFFF) | u64{value & 0xFF} << 48; return;
        case kA: case kB: a = acc_of_word(value); return;
        case kSr: sr_ = half; return;
        case kOmr: omr_ = value & 0xFF; return;
        case kSp: sp_ = value & 63; return;
        case kSsh:
            sp_ = (sp_ + 1) & 63;
            stack_[sp_ & 15][0] = half;
            return;
        case kSsl: stack_[sp_ & 15][1] = half; return;
        case kLa: la_ = half; return;
        case kLc: lc_ = half; return;
        default: break;
    }
    if (number >= kR0 && number < kN0) r_[number & 7] = half;
    else if (number >= kN0 && number < kM0) n_[number & 7] = half;
    else if (number >= kM0 && number < kM0 + 8) m_[number & 7] = half;
}

// By the modifier: straight on, in a ring of M + 1 words that begins at a
// multiple of a power of two, or (M = 0) with the carry running to the right.
u16 Dsp56001::indexed(unsigned n, int by) const {
    const u16 r = r_[n], m = m_[n];
    if (m == 0xFFFF) return static_cast<u16>(r + by);
    if (m == 0) {
        const auto reversed = [](u32 v) {
            u32 o = 0;
            for (int i = 0; i < 16; ++i) o |= (v >> i & 1) << (15 - i);
            return o;
        };
        return static_cast<u16>(reversed(reversed(r) + reversed(static_cast<u16>(by))));
    }
    const int size = m + 1, block = static_cast<int>(std::bit_ceil(static_cast<u32>(size)));
    const int low = r & ~(block - 1), high = low + size - 1;
    // A step of whole blocks goes to the same place in another ring.
    if (by % block == 0) return static_cast<u16>(r + by);
    int at = r + by;
    if (at > high) at -= size;
    else if (at < low) at += size;
    return static_cast<u16>(at);
}

void Dsp56001::update(unsigned mode, unsigned n) {
    const int offset = static_cast<s16>(n_[n]);
    switch (mode) {
        case kMinusN: r_[n] = indexed(n, -offset); break;
        case kPlusN: r_[n] = indexed(n, offset); break;
        case kMinus1: r_[n] = indexed(n, -1); break;
        case kPlus1: r_[n] = indexed(n, 1); break;
        default: break;
    }
}

u16 Dsp56001::address(unsigned mode, unsigned n) {
    switch (mode) {
        case kOffsetN: clock_ += 2; return indexed(n, static_cast<s16>(n_[n]));
        case kExtension: clock_ += 2; return static_cast<u16>(fetch());
        case kPreMinus1: clock_ += 2; return r_[n] = indexed(n, -1);
        default: break;
    }
    const u16 at = r_[n];
    update(mode, n);
    return at;
}

u32 Dsp56001::operand(Space space, unsigned ea) {
    if (ea == kImmediate) {
        clock_ += 2;
        return fetch();
    }
    return read(space, address(ea >> 3, ea & 7));
}

// --- Arithmetic ---

void Dsp56001::result_flags(u64 v) {
    v &= kAccMask;
    const unsigned top = sr_ & kScaleDown ? 48 : sr_ & kScaleUp ? 46 : 47;
    const u64 extension = v >> top, all = (u64{1} << (56 - top)) - 1;
    u32 f = 0;
    if (extension != 0 && extension != all) f |= kE;
    if (!((v >> top ^ v >> (top - 1)) & 1)) f |= kU;
    if (v >> 55) f |= kN;
    if (!v) f |= kZ;
    set_flags(kE | kU | kN | kZ, f);
}

u64 Dsp56001::add(u64 a, u64 b, u32 carry, u32& flags) const {
    const u64 r = a + b + carry;
    flags = (r >> 56 & 1 ? kC : 0) | ((a ^ r) & (b ^ r) & u64{1} << 55 ? kV : 0);
    return r & kAccMask;
}

u64 Dsp56001::subtract(u64 a, u64 b, u32 borrow, u32& flags) const {
    const u64 r = a - b - borrow;
    flags = (r >> 56 & 1 ? kC : 0) | ((a ^ b) & (a ^ r) & u64{1} << 55 ? kV : 0);
    return r & kAccMask;
}

u64 Dsp56001::shift_left(u64 a, u32& flags) const {
    flags = (a >> 55 ? kC : 0) | ((a ^ a << 1) & u64{1} << 55 ? kV : 0);
    return a << 1 & kAccMask;
}

// To the nearest, and between two to the even one
u64 Dsp56001::rounded(u64 v) const {
    const unsigned at = sr_ & kScaleDown ? 24 : sr_ & kScaleUp ? 22 : 23;
    v += u64{1} << at;
    const u64 below = (u64{2} << at) - 1;
    if (!(v & below)) v &= ~(u64{2} << at);
    return v & ~below & kAccMask;
}

// The lower eight bits of an instruction with a parallel move
void Dsp56001::arithmetic(unsigned op) {
    if (!op) return;
    const unsigned d = op >> 3 & 1, kind = op & 7;
    u64& a = acc_[d];
    u32 f = 0;
    if (op & 0x80) {  // multiply, and add to the accumulator or not, and round or not
        static constexpr u8 kPairs[8][2] = {{0, 0}, {2, 2}, {1, 0}, {3, 2}, {0, 3}, {2, 0}, {1, 2}, {3, 1}};
        const auto& p = kPairs[op >> 4 & 7];
        u64 product = static_cast<u64>(s64{signed_word(in_[p[0]])} * signed_word(in_[p[1]]) * 2);
        if (op & 4) product = 0 - product;
        product &= kAccMask;
        a = op & 2 ? add(a, product, 0, f) : product;
        if (op & 1) a = rounded(a);
        result_flags(a);
        set_flags(kV, f & kV);
        if (f & kV) sr_ |= kL;
        return;
    }
    const unsigned s = op >> 4;  // the other operand
    const auto logic = [&](u32 v, u32 carry_mask, u32 carry) {  // on the middle word alone
        a = (a & ~(u64{kWord} << 24)) | u64{v & kWord} << 24;
        set_flags(kN | kZ | kV | carry_mask, (v & 0x800000 ? kN : 0) | (v & kWord ? 0 : kZ) | (carry ? kC : 0));
    };
    const auto done = [&](u32 mask) {  // those of C and V that the operation sets
        result_flags(a);
        set_flags(mask, f & mask);
        if (f & mask & kV) sr_ |= kL;
    };
    const auto compare = [&](u64 x, u64 y) {
        const u64 r = subtract(x, y, 0, f);
        result_flags(r);
        set_flags(kC | kV, f);
        if (f & kV) sr_ |= kL;
    };
    const auto magnitude = [](u64 v) { return v >> 55 ? (0 - v) & kAccMask : v; };
    const u32 middle = a >> 24 & kWord;

    if (s >= 4) {
        static constexpr u8 kInput[4] = {0, 2, 1, 3};  // x0, y0, x1, y1
        const u32 w = in_[kInput[s - 4]];
        const u64 v = acc_of_word(w);
        switch (kind) {
            case 0: a = add(a, v, 0, f), done(kC | kV); break;
            case 1: a = v; break;  // TFR sets nothing
            case 2: logic(middle | w, 0, 0); break;
            case 3: logic(middle ^ w, 0, 0); break;
            case 4: a = subtract(a, v, 0, f), done(kC | kV); break;
            case 5: compare(a, v); break;
            case 6: logic(middle & w, 0, 0); break;
            case 7: compare(magnitude(a), magnitude(v)); break;
        }
        return;
    }
    if (s >= 2 && (kind & 3) < 2) {  // ADD, ADC, SUB, SBC with x or y as 48 bits
        const u64 v = acc_of_long(u64{in_[s == 2 ? 1 : 3]} << 24 | in_[s == 2 ? 0 : 2]);
        const u32 carry = kind & 1 ? sr_ & kC : 0;
        a = kind & 4 ? subtract(a, v, carry, f) : add(a, v, carry, f);
        done(kC | kV);
        return;
    }
    const u64 other = acc_[d ^ 1];
    u32 f2 = 0;
    switch (s << 4 | kind) {
        case 0x01: a = other; break;
        case 0x02: a = add(static_cast<u64>(signed_acc(a) >> 1) & kAccMask, other, 0, f), done(kC | kV); break;
        case 0x03: done(kV); break;
        case 0x05: compare(a, other); break;
        case 0x06: a = subtract(static_cast<u64>(signed_acc(a) >> 1) & kAccMask, other, 0, f), done(kC | kV); break;
        case 0x07: compare(magnitude(a), magnitude(other)); break;
        case 0x10: a = add(a, other, 0, f), done(kC | kV); break;
        case 0x11: {
            const u64 before = a;
            a = rounded(a);
            f = ~before & a & u64{1} << 55 && !(before >> 55) ? kV : 0;
            done(kV);
            break;
        }
        case 0x12:
            a = add(shift_left(a, f2), other, 0, f);
            f = ((f ^ f2) & kC) | ((f | f2) & kV);
            done(kC | kV);
            break;
        case 0x13: a = 0, done(kV); break;
        case 0x14: a = subtract(a, other, 0, f), done(kC | kV); break;
        case 0x16:
            a = subtract(shift_left(a, f2), other, 0, f);
            f = ((f ^ f2) & kC) | ((f | f2) & kV);
            done(kC | kV);
            break;
        case 0x17: logic(~middle, 0, 0); break;
        case 0x22: f = a & 1 ? kC : 0, a = static_cast<u64>(signed_acc(a) >> 1) & kAccMask, done(kC | kV); break;
        case 0x23: logic(middle >> 1, kC, middle & 1); break;
        case 0x26: f = a == u64{1} << 55 ? kV : 0, a = magnitude(a), done(kV); break;
        case 0x27: logic(middle >> 1 | (sr_ & kC) << 23, kC, middle & 1); break;
        case 0x32: a = shift_left(a, f), done(kC | kV); break;
        case 0x33: logic(middle << 1, kC, middle >> 23); break;
        case 0x36: f = a == u64{1} << 55 ? kV : 0, a = (0 - a) & kAccMask, done(kV); break;
        case 0x37: logic(middle << 1 | (sr_ & kC), kC, middle >> 23); break;
        default: undefined(op); break;
    }
}

// --- Parallel moves ---

u64 Dsp56001::long_read(unsigned l) {
    switch (l) {
        case kA10: case kB10: return acc_[l] & 0xFFFFFFFFFFFF;
        case kLongX: return u64{in_[1]} << 24 | in_[0];
        case kLongY: return u64{in_[3]} << 24 | in_[2];
        case kLongA: case kLongB: return limited(l & 1, true);
        default: {
            const u64 first = limited(l & 1, false);
            return first << 24 | limited(~l & 1, false);
        }
    }
}

void Dsp56001::finish_move(const Move& m) {
    if (!m.reg) return;
    if (m.reg < kLong) return set_reg(m.reg, static_cast<u32>(m.value));
    const u32 high = m.value >> 24 & kWord, low = m.value & kWord;
    switch (const unsigned l = m.reg - kLong) {
        case kA10: case kB10: acc_[l] = (acc_[l] & u64{0xFF} << 48) | m.value; break;
        case kLongX: in_[1] = high, in_[0] = low; break;
        case kLongY: in_[3] = high, in_[2] = low; break;
        case kLongA: case kLongB: acc_[l & 1] = acc_of_long(m.value); break;
        default: acc_[l & 1] = acc_of_word(high), acc_[~l & 1] = acc_of_word(low); break;
    }
}

// Everything is read before the arithmetic and registers are written after it.
void Dsp56001::parallel(u32 op) {
    static constexpr u8 kXSide[4] = {kX0, kX1, kA, kB}, kYSide[4] = {kY0, kY1, kA, kB};
    Move first, second;
    const unsigned ea = op >> 8 & 0x3F;
    const bool load = op & 1u << 15, full = op & 1u << 14;
    const unsigned group = op >> 20;
    // Memory to register or back, with a full address
    const auto memory = [&](Space space, unsigned reg_number, Move& m) {
        if (load) m = {reg_number, operand(space, ea)};
        else {
            const u32 value = reg(reg_number);
            write(space, address(ea >> 3, ea & 7), value);
        }
    };

    if (group >= 8) {  // X and Y at once, by two address registers of different halves
        const unsigned rx = op >> 8 & 7, ry = (op >> 13 & 3) | (~rx & 4);
        const unsigned mode_x = op >> 11 & 3, mode_y = op >> 20 & 3;
        const unsigned x = kXSide[op >> 18 & 3], y = kYSide[op >> 16 & 3];
        const bool load_y = op & 1u << 22;
        const u32 out_x = load ? 0 : reg(x), out_y = load_y ? 0 : reg(y);
        const u16 at_x = r_[rx], at_y = r_[ry];
        const auto move_on = [this](unsigned mode, unsigned n) {  // (Rn), +Nn, -1, +1
            if (mode) update(mode, n);
        };
        move_on(mode_x, rx);
        move_on(mode_y, ry);
        if (load) first = {x, read(kX, at_x)};
        else write(kX, at_x, out_x);
        if (load_y) second = {y, read(kY, at_y)};
        else write(kY, at_y, out_y);
    } else if (group >= 4) {
        const Space space = op & 1u << 19 ? kY : kX;
        const unsigned number = (op >> 17 & 0x18) | (op >> 16 & 7);
        if (number >= 4) {
            if (full) memory(space, number, first);
            else if (load) first = {number, read(space, static_cast<u16>(ea))};
            else write(space, static_cast<u16>(ea), reg(number));
        } else {  // both halves of a long word, the upper in X
            const unsigned l = (op >> 17 & 4) | (op >> 16 & 3);
            const u64 value = load ? 0 : long_read(l);
            const u16 at = full ? address(ea >> 3, ea & 7) : static_cast<u16>(ea);
            if (load) {
                const u32 high = read(kX, at);
                first = {kLong + l, u64{high} << 24 | read(kY, at)};
            } else {
                write(kX, at, static_cast<u32>(value >> 24));
                write(kY, at, static_cast<u32>(value));
            }
        }
    } else if (group >= 2) {
        if ((op & 0xFFE000) == 0x204000) {
            update(op >> 11 & 3, op >> 8 & 7);
        } else if ((op & 0xFC0000) == 0x200000) {
            if (const unsigned from = op >> 13 & 31) first = {op >> 8 & 31u, reg(from)};
        } else {
            const unsigned number = op >> 16 & 31;
            const bool fraction = number < kA0 || number == kA || number == kB;
            first = {number, (op >> 8 & 0xFFu) << (fraction ? 16 : 0)};
        }
    } else if (group == 1) {  // one side with memory, the other from A or B (or to it)
        if (!full) {
            second = {op & 1u << 16 ? kY1 : kY0, reg(op & 1u << 17 ? kB : kA)};
            memory(kX, kXSide[op >> 18 & 3], first);
        } else {
            second = {op & 1u << 18 ? kX1 : kX0, reg(op & 1u << 19 ? kB : kA)};
            memory(kY, kYSide[op >> 16 & 3], first);
        }
    } else {  // A or B to memory while it takes x0 or y0
        const unsigned d = op >> 16 & 1;
        second = {kA + d, load ? in_[2] : in_[0]};
        const u32 value = reg(kA + d);
        write(load ? kY : kX, address(ea >> 3, ea & 7), value);
    }
    arithmetic(op & 0xFF);
    finish_move(first);
    finish_move(second);
}

// --- All others ---

void Dsp56001::single(u32 op) {
    const unsigned ea = op >> 8 & 0x3F;
    const bool load = op & 1u << 15, full = op & 1u << 14;
    switch (op >> 16) {
        case 0x00:
            if ((op & 0xFC) == 0xB8 || (op & 0xFC) == 0xF8) {  // ANDI, ORI to half of the status, or the mode
                const u32 i = op >> 8 & 0xFF, which = op & 3;
                const bool set = op & 0x40;
                if (which == 2) omr_ = set ? omr_ | i : omr_ & i;
                else {
                    const unsigned shift = which ? 0 : 8;
                    sr_ = set ? sr_ | i << shift : sr_ & (i << shift | 0xFF00u >> shift);
                }
                return;
            }
            switch (op) {
                case 0x00: return;
                case 0x04:  // RTI
                case 0x0C:  // RTS
                    clock_ += 2;
                    pc_ = stack_[sp_ & 15][0];
                    if (op == 0x04) sr_ = stack_[sp_ & 15][1];
                    sp_ = (sp_ - 1) & 63;
                    jumped_ = true;
                    return;
                case 0x84: return;  // RESET, of peripherals: none has more than the program sets
                case 0x86:          // WAIT
                case 0x87: waiting_ = true; return;
                case 0x8C: end_loop(); return;
                default: return undefined(op);
            }
        case 0x01: {
            u64& a = acc_[op >> 3 & 1];
            u32 f = 0;
            if ((op & 0xFFC7) == 0x8040) {  // DIV: one bit of a quotient
                static constexpr u8 kInput[4] = {0, 2, 1, 3};
                const u64 divisor = acc_of_word(in_[kInput[op >> 4 & 3]]);
                const bool differ = (a ^ divisor) >> 55 & 1;
                u32 ignored = 0;
                a = shift_left(a, f) | (sr_ & kC);
                a = differ ? add(a, divisor, 0, ignored) : subtract(a, divisor, 0, ignored);
                set_flags(kC | kV, (a >> 55 ? 0 : kC) | (f & kV));
                if (f & kV) sr_ |= kL;
            } else if ((op & 0xF8F7) == 0xD815) {  // NORM: one step
                u16& r = r_[op >> 8 & 7];
                if (sr_ & kE) a = static_cast<u64>(signed_acc(a) >> 1) & kAccMask, r = indexed(op >> 8 & 7, 1);
                else if ((sr_ & (kU | kZ)) == kU) a = shift_left(a, f), r = indexed(op >> 8 & 7, -1);
                result_flags(a);
                set_flags(kV, f & kV);
                if (f & kV) sr_ |= kL;
            } else {
                undefined(op);
            }
            return;
        }
        case 0x02:
        case 0x03: {  // Tcc
            if (!condition(op >> 12 & 15)) return;
            static constexpr u8 kInput[4] = {0, 2, 1, 3};
            const unsigned s = op >> 4 & 7, d = op >> 3 & 1;
            if (s >= 4) acc_[d] = acc_of_word(in_[kInput[s - 4]]);
            else if (!s) acc_[d] = acc_[d ^ 1];
            if (op >> 16 == 3) r_[op & 7] = r_[op >> 8 & 7];
            return;
        }
        case 0x04:
            if ((op & 0xE0F0) == 0x4010) {  // LUA
                const unsigned n = op >> 8 & 7;
                const u16 before = r_[n];
                clock_ += 2;
                update(op >> 11 & 3, n);
                const u16 value = r_[n];
                r_[n] = before;
                set_reg(kR0 + (op & 15), value);
                return;
            }
            return move_control(op);
        case 0x05: return move_control(op);
        case 0x06: {  // DO and REP
            u32 count = 0;
            if (op & 0x80) count = (op & 15) << 8 | (op >> 8 & 0xFF);
            else if (load && full) count = reg(ea);
            else count = read(op & 0x40 ? kY : kX, full ? address(ea >> 3, ea & 7) : static_cast<u16>(ea));
            if (!(op & 0x20)) return begin_loop(count);
            clock_ += 2;
            const u16 at = pc_;
            count &= 0xFFFF;
            for (u32 n = count ? count : 0x10000; n; --n) {
                pc_ = at;
                execute(fetch());
            }
            return;
        }
        case 0x07:  // program memory
            clock_ += 4;
            if (full) {
                const unsigned number = op & 0x3F;
                if (load) set_reg(number, read(kP, address(ea >> 3, ea & 7)));
                else {
                    const u32 value = reg(number);
                    write(kP, address(ea >> 3, ea & 7), value);
                }
            } else if (load) {
                set_reg(op & 0x3F, read(kP, static_cast<u16>(ea)));
            } else {
                write(kP, static_cast<u16>(ea), reg(op & 0x3F));
            }
            return;
        case 0x08:
        case 0x09: return move_peripheral(op);
        case 0x0A:
        case 0x0B: return bit_or_jump(op);
        case 0x0C:
            clock_ += 2;
            pc_ = op & 0xFFF, jumped_ = true;
            return;
        case 0x0D: clock_ += 2; return jump_to_subroutine(op & 0xFFF);
        case 0x0E:
        case 0x0F:
            clock_ += 2;
            if (!condition(op >> 12 & 15)) return;
            if (op >> 16 == 0x0F) return jump_to_subroutine(op & 0xFFF);
            pc_ = op & 0xFFF, jumped_ = true;
            return;
        default: return undefined(op);
    }
}

// Between a control register and memory, another register or a constant
void Dsp56001::move_control(u32 op) {
    const unsigned control = op & 0x3F, ea = op >> 8 & 0x3F;
    const bool load = op & 1u << 15, full = op & 1u << 14;
    if (!(op & 0x20)) return undefined(op);
    if (op >> 16 == 4) {
        if (load) set_reg(control, reg(ea));
        else set_reg(ea, reg(control));
    } else if (op & 0x80) {
        set_reg(control, op >> 8 & 0xFF);
    } else {
        const Space space = op & 0x40 ? kY : kX;
        if (load) set_reg(control, full ? operand(space, ea) : read(space, static_cast<u16>(ea)));
        else {
            const u32 value = reg(control);
            write(space, full ? address(ea >> 3, ea & 7) : static_cast<u16>(ea), value);
        }
    }
    update_sources();
}

// Between one of the last 64 words of X or Y and memory or a register
void Dsp56001::move_peripheral(u32 op) {
    const Space side = op & 1u << 16 ? kY : kX;
    const u16 at = static_cast<u16>(0xFFC0 | (op & 0x3F));
    const unsigned ea = op >> 8 & 0x3F;
    const bool store = op & 1u << 15;  // to the peripheral
    clock_ += 2;
    if (!(op & 0xC0)) {
        if (store) write(side, at, reg(ea));
        else set_reg(ea, read(side, at));
        return;
    }
    const Space space = !(op & 0x80) ? kP : op & 0x40 ? kY : kX;
    if (store) {
        write(side, at, operand(space, ea));
    } else {
        const u32 value = read(side, at);
        write(space, address(ea >> 3, ea & 7), value);
    }
}

// BCLR, BSET, BCHG, BTST; the jumps on a bit; and jumps to a full address
void Dsp56001::bit_or_jump(u32 op) {
    const unsigned ea = op >> 8 & 0x3F, form = op >> 14 & 3, bit = op & 31;
    const bool second = op & 1u << 16;
    clock_ += 2;
    if (form == 3 && (op & 0x80)) {  // JMP, JSR and on a condition
        const u16 to = address(ea >> 3, ea & 7);
        if ((op & 0x20) && !condition(op & 15)) return;
        if (second) return jump_to_subroutine(to);
        pc_ = to, jumped_ = true;
        return;
    }
    const bool jump = form == 3 ? !(op & 0x40) : op & 0x80;
    const Space space = op & 0x40 ? kY : kX;
    const u16 at = form == 0 ? static_cast<u16>(ea) : form == 1 ? address(ea >> 3, ea & 7) : static_cast<u16>(0xFFC0 | ea);
    const u32 value = form == 3 ? reg(ea) : read(space, at), mask = 1u << bit;
    const bool was = value & mask, one = op & 0x20;
    if (jump) {
        const u16 to = static_cast<u16>(fetch());
        clock_ += 2;
        if (was != one) return;
        if (second) return jump_to_subroutine(to);
        pc_ = to, jumped_ = true;
        return;
    }
    set_flags(kC, was ? kC : 0);
    if (second && one) return;  // BTST
    const u32 changed = second ? value ^ mask : one ? value | mask : value & ~mask;
    if (form == 3) set_reg(ea, changed);
    else write(space, at, changed);
}

}  // namespace vb
