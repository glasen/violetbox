// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// R4000/R4400, R4600 and R5000 floating-point units (COP1), with the R5000's
// MIPS IV additions (eight condition codes, conditional moves, reciprocals,
// indexed loads and stores, multiply-add).
//
// Arithmetic runs on the host FPU with the guest rounding mode installed and
// host exception flags collected per instruction. Operands and results the
// R4000 hardware does not handle (denormals, quiet NaNs, tiny results,
// out-of-range integer conversions) raise the Unimplemented Operation
// exception exactly where the real FPU does, because the operating system
// completes those operations in software.
//
// This file must be compiled with strict floating-point semantics
// (-frounding-math / /fp:strict); see CMakeLists.txt.
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstring>

#include "core/log.h"
#include "cpu/host_fp.h"
#include "cpu/r4000/r4000.h"

namespace vb::mips {

using namespace fp;

// ---------------------------------------------------------------------------

namespace {

// Whether f() rounds, on the host (rounding to nearest, as the operation
// was translated for).
template <typename F, typename Op>
bool host_inexact(Op op) {
    std::feclearexcept(FE_INEXACT);
    volatile F r = op();
    (void)r;
    return std::fetestexcept(FE_INEXACT) != 0;
}

template <typename F>
F lazy_operand(u64 v) {
    if constexpr (sizeof(F) == 8) return std::bit_cast<double>(v);
    else return std::bit_cast<float>(static_cast<u32>(v));
}

// The operation translated code deferred: ADD, SUB, MUL, DIV, SQRT, RECIP
// (a = 1) or a MIPS IV multiply-add (product rounded, then the sum).
template <typename F>
bool lazy_inexact(u32 w, u64 a_bits, u64 b_bits, u64 c_bits) {
    volatile F a = lazy_operand<F>(a_bits), b = lazy_operand<F>(b_bits), c = lazy_operand<F>(c_bits);
    if ((w >> 26) == 0x13) {
        bool inexact = false;
        volatile F p = 0;
        inexact |= host_inexact<F>([&] {
            p = a * b;
            return F(p);
        });
        if (w & 0x08) inexact |= host_inexact<F>([&] { return F(p - c); });
        else inexact |= host_inexact<F>([&] { return F(p + c); });
        return inexact;
    }
    switch (w & 63) {
        case 0x00: return host_inexact<F>([&] { return F(a + b); });
        case 0x01: return host_inexact<F>([&] { return F(a - b); });
        case 0x02: return host_inexact<F>([&] { return F(a * b); });
        case 0x04: return host_inexact<F>([&] { return F(std::sqrt(a)); });
        default: return host_inexact<F>([&] { return F(a / b); });  // DIV, RECIP
    }
}

}  // namespace

void R4000::resolve_fp_lazy() {
    if (!(fcr31 & kFcrLazyI)) return;
    fcr31 &= ~kFcrLazyI;
    const u32 w = fp_lazy_w_;
    const bool dbl = (w >> 26) == 0x13 ? (w & 1) != 0 : ((w >> 21) & 31) == 0x11;
    std::fenv_t saved;
    std::feholdexcept(&saved);
    std::fesetround(FE_TONEAREST);
    const bool inexact = dbl ? lazy_inexact<double>(w, fp_lazy_a_, fp_lazy_b_, fp_lazy_c_)
                             : lazy_inexact<float>(w, fp_lazy_a_, fp_lazy_b_, fp_lazy_c_);
    std::fesetenv(&saved);
    if (inexact) fcr31 |= kCauseI;
}

bool R4000::fp_commit(u32 cause) {
    fcr31 = (fcr31 & ~(kCauseMask | kFcrLazyI)) | cause;
    const u32 ieee = (cause >> 12) & 0x1F;
    const u32 enables = (fcr31 >> 7) & 0x1F;
    if ((cause & kCauseE) || (ieee & enables)) {
        raise(Exc::FPE);
        return false;
    }
    fcr31 |= ieee << 2;  // sticky flags
    return true;
}

void R4000::fp_unimplemented() {
    fcr31 = (fcr31 & ~(kCauseMask | kFcrLazyI)) | kCauseE;
    raise(Exc::FPE);
}

void R4000::fp_check_ctc1_trap() {
    const u32 cause = (fcr31 >> 12) & 0x3F;
    const u32 enables = ((fcr31 >> 7) & 0x1F) | 0x20;  // E cannot be masked
    if (cause & enables) raise(Exc::FPE);
}

template <typename F>
void R4000::fp_compute(unsigned func, unsigned ft, unsigned fs, unsigned fd) {
    using T = Traits<F>;
    using Bits = typename T::Bits;
    constexpr bool kSingle = sizeof(F) == 4;

    const u32 rm = fcr31 & kFcrRoundMask;
    auto read = [this](unsigned n) -> Bits {
        if constexpr (kSingle) return fpr_read32(n);
        else return fpr_read64(n);
    };
    auto write = [this](unsigned n, Bits v) {
        if constexpr (kSingle) fpr_write32(n, v);
        else fpr_write64(n, v);
    };

    if (func == 0x06) {  // MOV.fmt: a plain copy, no exceptions, Cause untouched
        write(fd, read(fs));
        return;
    }
    if (func >= 0x11 && func <= 0x13 && mips4_enabled()) {  // MOVF/MOVT, MOVZ, MOVN.fmt: copies too
        bool move;
        if (func == 0x11) move = ((fcr31 & fcc_bit(ft >> 2)) != 0) == ((ft & 1) != 0);
        else move = (gpr[ft] == 0) == (func == 0x12);
        if (move) write(fd, read(fs));
        else if (kSingle && r10k_) write(fd, read(fd));  // the R10000 clears the upper half regardless
        return;
    }

    const Bits a = read(fs), b = read(ft);
    const Class ca = classify<F>(a), cb = classify<F>(b);

    // C.cond.fmt: denormals and quiet NaNs are handled in hardware.
    if (func >= 0x30) {
        const unsigned cond = func & 15;
        u32 cause = 0;
        const bool unordered = ca == Class::QuietNaN || ca == Class::SignalingNaN || cb == Class::QuietNaN ||
                               cb == Class::SignalingNaN;
        if (ca == Class::SignalingNaN || cb == Class::SignalingNaN || (unordered && (cond & 8))) cause |= kCauseV;
        const F fa = from_bits<F>(a), fb = from_bits<F>(b);
        const bool less = !unordered && fa < fb;
        const bool equal = !unordered && fa == fb;
        const bool c = ((cond & 4) && less) || ((cond & 2) && equal) || ((cond & 1) && unordered);
        const u32 bit = mips4_enabled() ? fcc_bit(fd >> 2) : kFcrCond;
        if (fp_commit(cause)) fcr31 = c ? (fcr31 | bit) : (fcr31 & ~bit);
        return;
    }

    const bool recip = (func == 0x15 || func == 0x16) && mips4_enabled();  // RECIP, RSQRT
    if ((func == 0x15 || func == 0x16) && !recip) return fp_unimplemented();
    const bool unary = func >= 0x04;  // everything except ADD/SUB/MUL/DIV
    auto operand_check = [&](Class c, u32& cause) -> bool {
        if (c == Class::Denormal || c == Class::QuietNaN) return false;
        if (c == Class::SignalingNaN) cause |= kCauseV;
        return true;
    };
    u32 cause = 0;
    if (!operand_check(ca, cause) || (!unary && !operand_check(cb, cause))) {
        fp_unimplemented();
        return;
    }

    // Finishes an arithmetic result: NaN replacement, tininess and the commit.
    int flags = 0;  // host flags of the operation whose result is passed to finish()
    auto finish = [&](F r, unsigned dest) {
        cause |= cause_from_host(flags);
        Bits rb = to_bits(r);
        if (std::isnan(r)) rb = T::kDefaultNaN;
        const bool tiny = (flags & FE_UNDERFLOW) || classify<F>(rb) == Class::Denormal;
        if (tiny) {
            if (!(fcr31 & kFcrFS) || (fcr31 & (kEnableU | kEnableI))) {
                fp_unimplemented();
                return;
            }
            cause |= kCauseU | kCauseI;
            rb = flushed<F>((rb & T::kSign) != 0, rm);
        }
        if (fp_commit(cause)) write(dest, rb);
    };

    if (cause & kCauseV) {  // signaling NaN operand: invalid, default result
        if (!fp_commit(cause)) return;
        if ((func >= 0x08 && func <= 0x0F) || func == 0x24 || func == 0x25) {
            if (func == 0x25 || func < 0x0C) fpr_write64(fd, 0x7FFFFFFFFFFFFFFFull);
            else fpr_write32(fd, 0x7FFFFFFFu);
        } else if (func == 0x20) {
            fpr_write32(fd, Traits<float>::kDefaultNaN);
        } else if (func == 0x21) {
            fpr_write64(fd, Traits<double>::kDefaultNaN);
        } else {
            write(fd, T::kDefaultNaN);
        }
        return;
    }

    const F fa = from_bits<F>(a), fb = from_bits<F>(b);
    switch (func) {
        case 0x00: return finish(host_eval<F>(rm, flags, [](F x, F y) { return x + y; }, fa, fb), fd);
        case 0x01: return finish(host_eval<F>(rm, flags, [](F x, F y) { return x - y; }, fa, fb), fd);
        case 0x02: return finish(host_eval<F>(rm, flags, [](F x, F y) { return x * y; }, fa, fb), fd);
        case 0x03: return finish(host_eval<F>(rm, flags, [](F x, F y) { return x / y; }, fa, fb), fd);
        case 0x04: return finish(host_eval<F>(rm, flags, [](F x) { return std::sqrt(x); }, fa), fd);
        case 0x15: return finish(host_eval<F>(rm, flags, [](F x) { return F(1) / x; }, fa), fd);  // RECIP
        case 0x16: {  // RSQRT: the square root rounded, then its reciprocal
            int f1 = 0;
            const F root = host_eval<F>(rm, f1, [](F x) { return std::sqrt(x); }, fa);
            if (f1 & FE_INVALID) {  // a negative operand
                flags = f1;
                return finish(root, fd);
            }
            const F r = host_eval<F>(rm, flags, [](F x) { return F(1) / x; }, root);
            flags |= f1;
            return finish(r, fd);
        }
        case 0x05:  // ABS
            if (fp_commit(0)) write(fd, a & ~T::kSign);
            return;
        case 0x07:  // NEG
            if (fp_commit(0)) write(fd, a ^ T::kSign);
            return;

        case 0x08: case 0x09: case 0x0A: case 0x0B:  // ROUND/TRUNC/CEIL/FLOOR.L
        case 0x0C: case 0x0D: case 0x0E: case 0x0F:  // ROUND/TRUNC/CEIL/FLOOR.W
        case 0x24:                                   // CVT.W
        case 0x25: {                                 // CVT.L
            const bool to_long = func == 0x25 || func < 0x0C;
            if (to_long && !ops64_enabled()) {
                fp_unimplemented();
                return;
            }
            // ROUND/TRUNC/CEIL/FLOOR encode their direction in the low two
            // function bits, in the same order as FCR31.RM; CVT uses FCR31.RM.
            const u32 mode = func >= 0x24 ? rm : (func & 3);
            if (ca == Class::Infinity) {  // out of range for any integer format
                fp_unimplemented();
                return;
            }
            const double v = static_cast<double>(fa);
            const double r = round_integral(v, mode);
            const bool inexact = r != v;
            if (to_long) {
                // The R10000 converts results of up to 51 bits; beyond that
                // the operation is left to software.
                const double limit = r10k_ ? 2251799813685248.0 : 9223372036854775808.0;
                if (!(r >= -limit && r < limit)) {
                    fp_unimplemented();
                    return;
                }
                if (fp_commit(inexact ? kCauseI : 0)) fpr_write64(fd, static_cast<u64>(static_cast<s64>(r)));
            } else {
                if (!(r >= -2147483648.0 && r <= 2147483647.0)) {
                    fp_unimplemented();
                    return;
                }
                if (fp_commit(inexact ? kCauseI : 0)) fpr_write32(fd, static_cast<u32>(static_cast<s32>(r)));
            }
            return;
        }

        case 0x20:  // CVT.S.fmt (from D)
            if constexpr (kSingle) {
                fp_unimplemented();  // CVT.S.S is illegal
            } else {
                const float r = host_eval<float>(rm, flags, [](F x) { return static_cast<float>(x); }, fa);
                cause |= cause_from_host(flags);
                u32 rb = to_bits(r);
                const bool tiny = (flags & FE_UNDERFLOW) || classify<float>(rb) == Class::Denormal;
                if (tiny) {
                    if (!(fcr31 & kFcrFS) || (fcr31 & (kEnableU | kEnableI))) {
                        fp_unimplemented();
                        return;
                    }
                    cause |= kCauseU | kCauseI;
                    rb = flushed<float>((rb & Traits<float>::kSign) != 0, rm);
                }
                if (fp_commit(cause)) fpr_write32(fd, rb);
            }
            return;
        case 0x21:  // CVT.D.fmt (from S): exact
            if constexpr (kSingle) {
                if (fp_commit(0)) fpr_write64(fd, to_bits(static_cast<double>(fa)));
            } else {
                fp_unimplemented();  // CVT.D.D is illegal
            }
            return;

        default: fp_unimplemented(); return;
    }
}

void R4000::fp_convert_from_int(unsigned fmt, unsigned func, unsigned fs, unsigned fd) {
    if (func != 0x20 && func != 0x21) {
        fp_unimplemented();
        return;
    }
    if (fmt == kFmtL && !ops64_enabled()) {
        fp_unimplemented();
        return;
    }
    const s64 v = fmt == kFmtW ? static_cast<s64>(static_cast<s32>(fpr_read32(fs))) : static_cast<s64>(fpr_read64(fs));
    const u32 rm = fcr31 & kFcrRoundMask;
    int flags = 0;
    if (func == 0x20) {
        const float r = host_eval<float>(rm, flags, [](s64 x) { return static_cast<float>(x); }, v);
        if (fp_commit(cause_from_host(flags))) fpr_write32(fd, to_bits(r));
    } else {
        const double r = host_eval<double>(rm, flags, [](s64 x) { return static_cast<double>(x); }, v);
        if (fp_commit(cause_from_host(flags))) fpr_write64(fd, to_bits(r));
    }
}

void R4000::execute_cop1(u32 inst) {
    touch();  // FPU state is not part of the idle-loop comparison
    if (!(status_ & sr::CU1)) {
        raise(Exc::CpU, false, false, 1);
        return;
    }
    const unsigned fmt = (inst >> 21) & 31, ft = (inst >> 16) & 31, fs = (inst >> 11) & 31;
    const unsigned fd = (inst >> 6) & 31, func = inst & 63;
    switch (fmt) {
        case 0x00: gpr[ft] = sext32(fpr_read32(fs)); return;  // MFC1
        case 0x01:                                            // DMFC1
            if (!ops64_enabled()) return r10k_ ? raise(Exc::RI) : fp_unimplemented();
            gpr[ft] = fpr_read64(fs);
            return;
        case 0x02:  // CFC1
            if (fs == 31) resolve_fp_lazy();
            gpr[ft] = sext32(fs == 0 ? fir_ : fs == 31 ? fcr31 : 0);
            return;
        case 0x04: fpr_write32(fs, static_cast<u32>(gpr[ft])); return;  // MTC1
        case 0x05:                                                     // DMTC1
            if (!ops64_enabled()) return r10k_ ? raise(Exc::RI) : fp_unimplemented();
            fpr_write64(fs, gpr[ft]);
            return;
        case 0x06:  // CTC1
            if (fs == 31) {
                fcr31 = static_cast<u32>(gpr[ft]) & (mips4_ ? kFcrWriteMask | kFcrCondMips4 : kFcrWriteMask);
                fp_check_ctc1_trap();
            }
            return;
        case 0x08: {  // BC1F / BC1T / BC1FL / BC1TL
            const bool cond = (fcr31 & (mips4_enabled() ? fcc_bit(ft >> 2) : kFcrCond)) != 0;
            const bool want = (ft & 1) != 0;
            const u64 target = cur_pc_ + 4 + (sext16(inst & 0xFFFF) << 2);
            if (ft & 2) branch_likely(cond == want, target);
            else branch(cond == want, target);
            return;
        }
        case kFmtS: fp_compute<float>(func, ft, fs, fd); return;
        case kFmtD: fp_compute<double>(func, ft, fs, fd); return;
        case kFmtW:
        case kFmtL: fp_convert_from_int(fmt, func, fs, fd); return;
        case 18:
        case 19:
        case 22:
        case 23: fp_unimplemented(); return;
        default:
            // Undefined encodings: the R4000 leaves them all to software
            // (Unimplemented Operation); the R10000 too for undefined formats
            // (bits 25:24 = 2 or 3), but undefined opcodes are reserved
            // instructions there.
            if (opts_.core == Core::R4000 || (r10k_ && fmt >= 0x10)) fp_unimplemented();
            else raise(Exc::RI);
            return;
    }
}

// MADD, MSUB, NMADD, NMSUB (.S, .D): fd = +-(fs * ft +- fr). The R5000
// rounds the product before the sum, as two separate operations would.
template <typename F>
void R4000::fp_multiply_add(unsigned func, unsigned fr, unsigned ft, unsigned fs, unsigned fd) {
    using T = Traits<F>;
    using Bits = typename T::Bits;
    constexpr bool kSingle = sizeof(F) == 4;
    auto read = [this](unsigned n) -> Bits {
        if constexpr (kSingle) return fpr_read32(n);
        else return fpr_read64(n);
    };
    auto write = [this](unsigned n, Bits v) {
        if constexpr (kSingle) fpr_write32(n, v);
        else fpr_write64(n, v);
    };
    const u32 rm = fcr31 & kFcrRoundMask;
    const Bits a = read(fs), b = read(ft), c = read(fr);
    u32 cause = 0;
    for (Bits v : {a, b, c}) {
        const Class k = classify<F>(v);
        if (k == Class::Denormal || k == Class::QuietNaN) return fp_unimplemented();
        if (k == Class::SignalingNaN) cause |= kCauseV;
    }
    if (cause & kCauseV) {  // signaling NaN operand: invalid, default result
        if (fp_commit(cause)) write(fd, T::kDefaultNaN);
        return;
    }
    // A tiny intermediate or final result is left to software, as for the
    // separate operations.
    auto tiny = [&](F r, int fl) { return (fl & FE_UNDERFLOW) || classify<F>(to_bits(r)) == Class::Denormal; };
    auto must_trap = [&] { return !(fcr31 & kFcrFS) || (fcr31 & (kEnableU | kEnableI)); };
    int flags = 0;
    F p = host_eval<F>(rm, flags, [](F x, F y) { return x * y; }, from_bits<F>(a), from_bits<F>(b));
    cause |= cause_from_host(flags);
    if (tiny(p, flags)) {
        if (must_trap()) return fp_unimplemented();
        cause |= kCauseU | kCauseI;
        p = from_bits<F>(flushed<F>((to_bits(p) & T::kSign) != 0, rm));
    }
    const bool subtract = (func & 0x08) != 0, negate = (func & 0x10) != 0;
    F r = host_eval<F>(rm, flags, [subtract](F x, F y) { return subtract ? x - y : x + y; }, p, from_bits<F>(c));
    cause |= cause_from_host(flags);
    Bits rb = to_bits(r);
    if (std::isnan(r)) {
        rb = T::kDefaultNaN;
    } else {
        if (tiny(r, flags)) {
            if (must_trap()) return fp_unimplemented();
            cause |= kCauseU | kCauseI;
            rb = flushed<F>((rb & T::kSign) != 0, rm);
        }
        if (negate) rb ^= T::kSign;
    }
    if (fp_commit(cause)) write(fd, rb);
}

u32 R4000::host_fp_control() {
#if defined(VB_DIRECT_FENV) && defined(__x86_64__)
    return kHostFpBase;
#else
    return 0x1F80;  // MXCSR at reset
#endif
}

// Used by the pre-decoded COP1 handlers (r4000.cpp).
template void R4000::fp_compute<float>(unsigned, unsigned, unsigned, unsigned);
template void R4000::fp_compute<double>(unsigned, unsigned, unsigned, unsigned);
template void R4000::fp_multiply_add<float>(unsigned, unsigned, unsigned, unsigned, unsigned);
template void R4000::fp_multiply_add<double>(unsigned, unsigned, unsigned, unsigned, unsigned);

}  // namespace vb::mips
