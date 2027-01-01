// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// The guest's floating-point arithmetic on the host's: number classes, one
// operation under the guest's rounding mode with the exceptions it raised, and
// the FCR31 bits for them. Shared by the processors' FPUs.
//
// Only for files compiled with strict floating-point semantics
// (-frounding-math / /fp:strict); see CMakeLists.txt.
#pragma once

#include <cfenv>
#include <cmath>
#include <cstring>

#include "core/types.h"

#if defined(_MSC_VER) && !defined(__clang__)
#pragma fenv_access(on)
#elif defined(__clang__)
#pragma STDC FENV_ACCESS ON
#endif

namespace vb::mips::fp {

// FCR31
constexpr u32 kFcrRoundMask = 0x3u;
constexpr u32 kFcrCond = 1u << 23;
constexpr u32 kFcrFS = 1u << 24;
constexpr u32 kCauseMask = 0x0003F000u;
constexpr u32 kCauseE = 1u << 17;
constexpr u32 kCauseV = 1u << 16;
constexpr u32 kCauseZ = 1u << 15;
constexpr u32 kCauseO = 1u << 14;
constexpr u32 kCauseU = 1u << 13;
constexpr u32 kCauseI = 1u << 12;
constexpr u32 kEnableU = 1u << 8;
constexpr u32 kEnableI = 1u << 7;

enum Fmt : unsigned { kFmtS = 16, kFmtD = 17, kFmtW = 20, kFmtL = 21 };

template <typename F>
struct Traits;

template <>
struct Traits<float> {
    using Bits = u32;
    static constexpr Bits kExp = 0x7F800000u;
    static constexpr Bits kFrac = 0x007FFFFFu;
    static constexpr Bits kSignalBit = 0x00400000u;  // set = signaling (legacy MIPS)
    static constexpr Bits kSign = 0x80000000u;
    static constexpr Bits kDefaultNaN = 0x7FBFFFFFu;
    static constexpr Bits kMinNormal = 0x00800000u;
};

template <>
struct Traits<double> {
    using Bits = u64;
    static constexpr Bits kExp = 0x7FF0000000000000ull;
    static constexpr Bits kFrac = 0x000FFFFFFFFFFFFFull;
    static constexpr Bits kSignalBit = 0x0008000000000000ull;
    static constexpr Bits kSign = 0x8000000000000000ull;
    static constexpr Bits kDefaultNaN = 0x7FF7FFFFFFFFFFFFull;
    static constexpr Bits kMinNormal = 0x0010000000000000ull;
};

enum class Class { Zero, Normal, Denormal, Infinity, QuietNaN, SignalingNaN };

template <typename F>
Class classify(typename Traits<F>::Bits b) {
    using T = Traits<F>;
    const auto exp = b & T::kExp, frac = b & T::kFrac;
    if (exp == 0) return frac ? Class::Denormal : Class::Zero;
    if (exp != T::kExp) return Class::Normal;
    if (!frac) return Class::Infinity;
    return (frac & T::kSignalBit) ? Class::SignalingNaN : Class::QuietNaN;
}

template <typename F>
F from_bits(typename Traits<F>::Bits b) {
    F f;
    std::memcpy(&f, &b, sizeof f);
    return f;
}

template <typename F>
typename Traits<F>::Bits to_bits(F f) {
    typename Traits<F>::Bits b;
    std::memcpy(&b, &f, sizeof b);
    return b;
}

[[maybe_unused]] inline int host_rounding(u32 rm) {
    switch (rm & 3) {
        case 0: return FE_TONEAREST;
        case 1: return FE_TOWARDZERO;
        case 2: return FE_UPWARD;
        default: return FE_DOWNWARD;
    }
}

// Forces a value through memory so the compiler cannot move the arithmetic
// that produces or consumes it across the fenv calls. (MSVC honours fenv
// ordering under /fp:strict.)
template <typename T>
VB_FORCEINLINE void fp_barrier(T& v) {
#if defined(__GNUC__) || defined(__clang__)
    asm volatile("" : "+m"(v));
#else
    (void)v;
#endif
}

// Runs `op(args...)` under the given rounding mode and returns the host
// exception flags it raised (as FE_* bits). On x86-64 and AArch64 with GCC
// or Clang this goes straight to the SSE / FP control and status registers
// that the arithmetic uses: the <cfenv> calls also manage the x87 unit and
// cost several times the operation itself.
#if (defined(__x86_64__) || defined(__aarch64__)) && (defined(__GNUC__) || defined(__clang__))
#define VB_DIRECT_FENV 1
#endif

#if defined(VB_DIRECT_FENV) && defined(__x86_64__)
VB_FORCEINLINE u32 get_fp_control() {
    u32 v;
    asm volatile("stmxcsr %0" : "=m"(v));
    return v;
}
VB_FORCEINLINE void set_fp_control(u32 v) { asm volatile("ldmxcsr %0" : : "m"(v)); }

// The host's MXCSR with no exception flags and rounding to nearest, as the
// emulator itself runs. Each guest operation starts from it with its own
// rounding mode, so flags left over from host code never leak in; the host's
// leftover flags are not restored (nothing on the host reads them).
inline const u32 kHostFpBase = get_fp_control() & ~0x603Fu;

template <typename R, typename Op, typename... Args>
R host_eval(u32 rm, int& flags, Op op, Args... args) {
    // MXCSR: exception flags in bits 5:0, rounding control in bits 14:13
    // (nearest, down, up, toward zero).
    static constexpr u32 kRound[4] = {0u << 13, 3u << 13, 2u << 13, 1u << 13};  // guest RN, RZ, RP, RM
    const u32 round = kRound[rm & 3];
    set_fp_control(kHostFpBase | round);
    (fp_barrier(args), ...);
    R r = op(args...);
    fp_barrier(r);
    const u32 status = get_fp_control();
    if (round) set_fp_control(kHostFpBase);  // back to nearest for the host
    flags = ((status & 0x01) ? FE_INVALID : 0) | ((status & 0x04) ? FE_DIVBYZERO : 0) |
            ((status & 0x08) ? FE_OVERFLOW : 0) | ((status & 0x10) ? FE_UNDERFLOW : 0) |
            ((status & 0x20) ? FE_INEXACT : 0);
    return r;
}
#elif defined(VB_DIRECT_FENV) && defined(__aarch64__)
// The host's FPCR with rounding to nearest, as the emulator itself runs; see
// the x86-64 version. FPSR's cumulative flags are cleared before each
// operation and not restored.
inline u64 read_fpcr() {
    u64 v;
    asm volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
inline const u64 kHostFpcr = read_fpcr() & ~(3ull << 22);

template <typename R, typename Op, typename... Args>
R host_eval(u32 rm, int& flags, Op op, Args... args) {
    // FPCR rounding mode in bits 23:22 (nearest, +inf, -inf, toward zero);
    // FPSR cumulative flags IOC, DZC, OFC, UFC, IXC in bits 4:0.
    static constexpr u64 kRound[4] = {0ull << 22, 3ull << 22, 1ull << 22, 2ull << 22};  // guest RN, RZ, RP, RM
    const u64 round = kRound[rm & 3];
    if (round) asm volatile("msr fpcr, %0" : : "r"(kHostFpcr | round));
    asm volatile("msr fpsr, xzr");
    (fp_barrier(args), ...);
    R r = op(args...);
    fp_barrier(r);
    u64 status;
    asm volatile("mrs %0, fpsr" : "=r"(status));
    if (round) asm volatile("msr fpcr, %0" : : "r"(kHostFpcr));
    flags = ((status & 0x01) ? FE_INVALID : 0) | ((status & 0x02) ? FE_DIVBYZERO : 0) |
            ((status & 0x04) ? FE_OVERFLOW : 0) | ((status & 0x08) ? FE_UNDERFLOW : 0) |
            ((status & 0x10) ? FE_INEXACT : 0);
    return r;
}
#else
template <typename R, typename Op, typename... Args>
R host_eval(u32 rm, int& flags, Op op, Args... args) {
    const int saved = std::fegetround();
    std::fesetround(host_rounding(rm));
    std::feclearexcept(FE_ALL_EXCEPT);
    (fp_barrier(args), ...);
    R r = op(args...);
    fp_barrier(r);
    flags = std::fetestexcept(FE_ALL_EXCEPT);
    std::fesetround(saved);
    return r;
}
#endif

// The integral value of `v` in rounding mode `mode` (FCR31.RM order:
// nearest-even, toward zero, up, down). Computed exactly without the host's
// rounding mode, since some C libraries round to integers with the x87
// unit's setting rather than the one the arithmetic uses.
inline double round_integral(double v, u32 mode) {
    switch (mode & 3) {
        case 1: return std::trunc(v);
        case 2: return std::ceil(v);
        case 3: return std::floor(v);
        default: {
            // From trunc() alone: v - trunc(v) is exact, so the comparison
            // with one half is too (some round() implementations add 0.5
            // first and round 0.49999999999999994 up).
            const double t = std::trunc(v);
            const double frac = std::fabs(v - t);
            const double away = t + (v < 0 ? -1.0 : 1.0);
            if (frac < 0.5) return t;
            if (frac > 0.5) return away;
            return std::fmod(t, 2.0) == 0 ? t : away;  // a tie: to the even neighbour
        }
    }
}

// Cause bits for host flags other than underflow, which is handled separately.
inline u32 cause_from_host(int flags) {
    u32 c = 0;
    if (flags & FE_INVALID) c |= kCauseV;
    if (flags & FE_DIVBYZERO) c |= kCauseZ;
    if (flags & FE_OVERFLOW) c |= kCauseO | kCauseI;
    if (flags & FE_INEXACT) c |= kCauseI;
    return c;
}

// Result delivered for an untrapped underflow with FS=1: zero or the smallest
// normal number of the right sign, depending on the rounding direction.
template <typename F>
typename Traits<F>::Bits flushed(bool negative, u32 rm) {
    using T = Traits<F>;
    switch (rm & 3) {
        case 2: return negative ? T::kSign : T::kMinNormal;              // toward +inf
        case 3: return negative ? (T::kSign | T::kMinNormal) : 0;        // toward -inf
        default: return negative ? T::kSign : 0;                         // nearest, toward zero
    }
}

}  // namespace vb::mips::fp
