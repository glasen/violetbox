// SPDX-License-Identifier: GPL-2.0-or-later
// The R3010A floating-point unit (coprocessor 1 of the R3000A), with the
// arithmetic of the host (see cpu/host_fp.h).
//
// Denormal numbers, quiet NaNs, tiny results and integers out of range raise
// Unimplemented Operation, as on the R4000: the system's software finishes
// them. Unlike there, an exception reaches the processor as an interrupt. If
// that is enabled it is taken at the instruction that caused it, which then
// has written no result; IRIX's handler goes on after EPC.
#include "cpu/host_fp.h"
#include "cpu/r3000/r3000.h"

namespace vb::mips {

using namespace fp;

namespace {
constexpr u32 kFcrWritable = 0x0083FFFFu;  // no FS bit: results are never flushed to zero
}

// The interrupt line follows FCR31: a cause whose trap is enabled, or Unimplemented Operation.
bool R3000::fp_update_line() {
    const bool trap = (fcr31 & kCauseE) || ((fcr31 >> 12) & (fcr31 >> 7) & 0x1F);
    set_int_line(kFpuLine, trap);
    return trap;
}

// Ends an operation; true if its result is to be written.
bool R3000::fp_commit(u32 cause) {
    fcr31 = (fcr31 & ~kCauseMask) | cause;
    if (fp_update_line()) {
        if (interrupt_pending()) raise(Exc::Int);
        return false;
    }
    fcr31 |= (cause >> 12 & 0x1F) << 2;  // sticky flags
    return true;
}

void R3000::fp_unimplemented() { fp_commit(kCauseE); }

template <typename F>
void R3000::fp_compute(unsigned func, unsigned ft, unsigned fs, unsigned fd) {
    using T = Traits<F>;
    using Bits = typename T::Bits;
    const auto read = [this](unsigned n) -> Bits {
        if constexpr (sizeof(F) == 4) return fpr[n];
        else return fpr_read64(n);
    };
    const auto write = [this](unsigned n, auto bits) {
        if constexpr (sizeof(bits) == 4) fpr[n] = bits;
        else fpr_write64(n, bits);
    };

    const u32 rm = fcr31 & kFcrRoundMask;
    const Bits a = read(fs), b = read(ft);
    if (func == 0x06) return write(fd, a);  // MOV: a plain copy
    const Class ca = classify<F>(a), cb = classify<F>(b);
    const F fa = from_bits<F>(a), fb = from_bits<F>(b);

    if (func >= 0x30) {  // C.cond: takes quiet NaNs, but (unlike the R4000's) no denormals
        if (ca == Class::Denormal || cb == Class::Denormal) return fp_unimplemented();
        const bool signaling = ca == Class::SignalingNaN || cb == Class::SignalingNaN;
        const bool unordered = signaling || ca == Class::QuietNaN || cb == Class::QuietNaN;
        const bool less = !unordered && fa < fb, equal = !unordered && fa == fb;
        const bool condition = ((func & 4) && less) || ((func & 2) && equal) || ((func & 1) && unordered);
        if (fp_commit(signaling || (unordered && (func & 8)) ? kCauseV : 0))
            fcr31 = condition ? (fcr31 | kFcrCond) : (fcr31 & ~kFcrCond);
        return;
    }

    const bool binary = func <= 0x03;
    const bool to_single = func == 0x20, to_double = func == 0x21, to_word = func == 0x24;
    if (!(binary || func == 0x05 || func == 0x07 || to_word || (to_single && sizeof(F) == 8) || (to_double && sizeof(F) == 4)))
        return fp_unimplemented();
    const auto software = [](Class c) { return c == Class::Denormal || c == Class::QuietNaN; };
    if (software(ca) || (binary && software(cb))) return fp_unimplemented();
    if (ca == Class::SignalingNaN || (binary && cb == Class::SignalingNaN)) {
        if (!fp_commit(kCauseV)) return;
        if (to_word) write(fd, u32{0x7FFFFFFF});
        else if (to_single) write(fd, Traits<float>::kDefaultNaN);
        else if (to_double) write(fd, Traits<double>::kDefaultNaN);
        else write(fd, T::kDefaultNaN);
        return;
    }

    // Ends an operation that the host did with these flags.
    const auto finish = [&]<typename R>(R r, int flags) {
        const auto bits = to_bits(r);
        if ((flags & FE_UNDERFLOW) || classify<R>(bits) == Class::Denormal) return fp_unimplemented();
        if (fp_commit(cause_from_host(flags))) write(fd, std::isnan(r) ? Traits<R>::kDefaultNaN : bits);
    };
    int flags = 0;
    switch (func) {
        case 0x00: { const F r = host_eval<F>(rm, flags, [](F x, F y) { return x + y; }, fa, fb); return finish(r, flags); }
        case 0x01: { const F r = host_eval<F>(rm, flags, [](F x, F y) { return x - y; }, fa, fb); return finish(r, flags); }
        case 0x02: { const F r = host_eval<F>(rm, flags, [](F x, F y) { return x * y; }, fa, fb); return finish(r, flags); }
        case 0x03: { const F r = host_eval<F>(rm, flags, [](F x, F y) { return x / y; }, fa, fb); return finish(r, flags); }
        case 0x05: if (fp_commit(0)) write(fd, static_cast<Bits>(a & ~T::kSign)); return;  // ABS
        case 0x07: if (fp_commit(0)) write(fd, static_cast<Bits>(a ^ T::kSign)); return;   // NEG
        case 0x20: { const float r = host_eval<float>(rm, flags, [](F x) { return static_cast<float>(x); }, fa); return finish(r, flags); }
        case 0x21: if (fp_commit(0)) write(fd, to_bits(static_cast<double>(fa))); return;
        default: {  // CVT.W
            const double v = static_cast<double>(fa);
            const double r = round_integral(v, rm);
            if (ca == Class::Infinity || !(r >= -2147483648.0 && r <= 2147483647.0))
                return void(fp_commit(fcr31 & kCauseV >> 5 ? kCauseV : kCauseE));  // software finishes it unless the trap is enabled
            if (fp_commit(r != v ? kCauseI : 0)) write(fd, static_cast<u32>(static_cast<s32>(r)));
            return;
        }
    }
}

void R3000::fp_convert_from_int(unsigned func, unsigned fs, unsigned fd) {
    const s32 v = static_cast<s32>(fpr[fs]);
    if (func == 0x20) {
        int flags = 0;
        const float r = host_eval<float>(fcr31 & kFcrRoundMask, flags, [](s32 x) { return static_cast<float>(x); }, v);
        if (fp_commit(cause_from_host(flags))) fpr[fd] = to_bits(r);
    } else if (func == 0x21) {
        if (fp_commit(0)) fpr_write64(fd, to_bits(static_cast<double>(v)));
    } else {
        fp_unimplemented();
    }
}

void R3000::execute_cop1(u32 inst) {
    if (!coprocessor_usable(1)) return;
    const unsigned fmt = (inst >> 21) & 31, ft = (inst >> 16) & 31, fs = (inst >> 11) & 31;
    const unsigned fd = (inst >> 6) & 31, func = inst & 63;
    switch (fmt) {
        case 0x00: gpr[ft] = fpr[fs]; return;                                                // MFC1
        case 0x02: gpr[ft] = fs == 31 ? fcr31 : fs == 0 ? opts_.fpu_revision : 0; return;    // CFC1
        case 0x04: fpr[fs] = gpr[ft]; return;                                                // MTC1
        case 0x06:                                                                           // CTC1
            if (fs != 31) return;
            fcr31 = gpr[ft] & kFcrWritable;
            if (fp_update_line() && interrupt_pending()) raise(Exc::Int);
            return;
        case 0x08:  // BC1F, BC1T
            if (ft > 1) return raise(Exc::RI);
            return branch(((fcr31 & kFcrCond) != 0) == (ft == 1), inst);
        case kFmtS: return fp_compute<float>(func, ft, fs, fd);
        case kFmtD: return fp_compute<double>(func, ft, fs, fd);
        case kFmtW: return fp_convert_from_int(func, fs, fd);
        default: return fp_unimplemented();
    }
}

}  // namespace vb::mips
