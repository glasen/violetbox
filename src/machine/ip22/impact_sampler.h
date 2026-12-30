// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// A texture made ready for a primitive's many fragments: what
// ImpactTram::sample() and environment() work out from the registers for
// each fragment, worked out once. The results are the same, bit for bit.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define SG_IMPACT_SSE2 1
#endif

#include "machine/ip22/impact_te.h"

namespace sg::ip22 {

class ImpactSampler {
public:
    ImpactSampler(const ImpactTram& tram, const GeTexture& t);

    // Whether the level of detail matters at all, and whether only its sign
    // does (magnified or not); lambda is then the footprint's log2.
    bool needs_footprint() const { return needs_footprint_; }

    // The fragment colour `c` through the texel at (s, t), the environment
    // and fog; `rho` is the footprint in level-0 texels (0: not known), `r`
    // the third coordinate, of a volume.
    void shade(float* c, float s, float t, float rho, float fog, float r = 0) const {
        float x[4];
        if (t_.plain()) {
            sample(x, s, t, rho);
            if (t_.detail()) from_.add_detail(t_, x, s, t, rho);
            environment(c, x);
        } else {
            const auto y = ImpactTram::environment(t_, {c[0], c[1], c[2], c[3]}, from_.sample(t_, s, t, rho > 1 || (rho > 0 && t_.detail()) ? std::log2(rho) : 0, r));
            std::copy(y.begin(), y.end(), c);
        }
        if (t_.fog) {
            fog = std::clamp(fog, 0.0f, 1.0f);
            for (unsigned k = 0; k < 3; ++k) c[k] = fog * c[k] + (1 - fog) * t_.fog_colour[k];
        }
    }

    // The footprint's log2 is the level of detail: positive above 1.
    void sample(float* c, float s, float t, float rho) const {
        if (!std::isfinite(s) || !std::isfinite(t)) s = t = 0;
        if (!(rho > 1)) return level(c, 0, s, t, mag_linear_);
        if (!top_) return level(c, 0, s, t, min_linear_);
        const float lambda = std::min(std::log2(rho), 32.0f);
        if (!mip_linear_) {
            const int l = std::clamp(static_cast<int>(std::ceil(lambda + 0.5f)) - 1, 0, top_);
            return level(c, static_cast<unsigned>(l), s, t, min_linear_);
        }
        const int l0 = std::clamp(static_cast<int>(lambda), 0, top_), l1 = std::min(l0 + 1, top_);
        const float f = std::clamp(lambda - static_cast<float>(l0), 0.0f, 1.0f);
        float a[4], b[4];
        level(a, static_cast<unsigned>(l0), s, t, min_linear_), level(b, static_cast<unsigned>(l1), s, t, min_linear_);
        for (unsigned k = 0; k < 4; ++k) c[k] = a[k] + (b[k] - a[k]) * f;
    }

    void environment(float* f, const float* tex) const {
        float ct[3], at = 1;
        if (tex_rgb_) ct[0] = tex[0], ct[1] = tex[1], ct[2] = tex[2];
        else ct[0] = ct[1] = ct[2] = tex[0];
        if (alpha_from_ < 4) at = tex[alpha_from_];
        switch (env_mode_) {
            case 1:
                if (has_c_) {
                    const float a = has_a_ ? at : 1;
                    for (unsigned k = 0; k < 3; ++k) f[k] = f[k] * (1 - a) + ct[k] * a;
                }
                break;
            case 2:
                if (has_c_)
                    for (unsigned k = 0; k < 3; ++k) f[k] = f[k] * (1 - ct[k]) + env_c_[k] * ct[k];
                if (has_a_) f[3] = intensity_ ? f[3] * (1 - at) + env_a_ * at : f[3] * at;
                break;
            case 3:
                if (has_a_) f[3] = f[3] * at;
                break;
            default:
                if (has_c_)
                    for (unsigned k = 0; k < 3; ++k) f[k] = f[k] * ct[k];
                if (has_a_) f[3] = f[3] * at;
                break;
        }
    }

private:
    struct Level {
        long s_mask = 0, t_mask = 0;  // width and height less one
        unsigned s_shift = 0;         // log2 of the width
        float w = 1, h = 1;
        std::size_t base = 0;         // nibble address of texel (0, 0)
    };

    static long floor_int(float v) {
        const long i = static_cast<long>(v);
        return i - (static_cast<float>(i) > v);
    }

    std::size_t address(const Level& l, std::size_t s, std::size_t t) const {
        return (l.base + ((t << l.s_shift) + s) * cell_) & (ImpactTram::kNibbles - 1);
    }

#if defined(SG_IMPACT_SSE2)
    // A texel of 8-bit components, all four at once.
    __m128 fetch_bytes(const Level& l, long s, long t) const {
        s32 v;
        std::memcpy(&v, tram_ + std::min(address(l, static_cast<std::size_t>(s), static_cast<std::size_t>(t)) / 2, ImpactTram::kBytes - 4), 4);
        const __m128i zero = _mm_setzero_si128(), b = _mm_cvtsi32_si128(v & byte_mask_);
        return _mm_div_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(b, zero), zero)), _mm_set1_ps(255.0f));
    }
#endif

    void fetch(float* c, const Level& l, std::size_t s, std::size_t t) const {
        const std::size_t a = address(l, s, t);
        const u8* p = tram_ + a / 2;
        u64 v = 0;
        for (unsigned k = 0; k < (cell_ + 1) / 2; ++k) v |= u64{p[k]} << (8 * k);
        v >>= 4 * (a & 1);  // (a cell of one nibble)
        for (unsigned k = 0; k < 4; ++k) c[k] = value_[(v >> shift_[k]) & value_mask_[k]];
    }

    // One axis's texel index, wrapped or clamped; false: outside, on the border.
    static bool axis(long& v, long mask, bool clamp) {
        if (!clamp) {
            v &= mask;
            return true;
        }
        return v >= 0 && v <= mask;
    }

    void texel(float* c, unsigned lv, long i, long j) const {
        const Level& l = levels_[lv];
        long s = i, t = j;
        if (axis(s, l.s_mask, clamp_s_) && axis(t, l.t_mask, clamp_t_)) return fetch(c, l, static_cast<std::size_t>(s), static_cast<std::size_t>(t));
        const auto b = from_.texel(t_, lv, i, j);
        for (unsigned k = 0; k < 4; ++k) c[k] = b[k];
    }

    void level(float* c, unsigned lv, float s, float t, bool linear) const {
        const Level& l = levels_[lv];
        if (gl_clamp_s_) s = std::clamp(s, 0.0f, 1.0f);
        if (gl_clamp_t_) t = std::clamp(t, 0.0f, 1.0f);
        const float u = std::clamp(s * l.w, -1.0e6f, 1.0e6f), v = std::clamp(t * l.h, -1.0e6f, 1.0e6f);
        if (!linear) {
            long i = floor_int(u), j = floor_int(v);
            if (gl_clamp_s_) i = std::min(i, l.s_mask);
            if (gl_clamp_t_) j = std::min(j, l.t_mask);
            return texel(c, lv, i, j);
        }
        const float uu = u - 0.5f, vv = v - 0.5f;
        const long i = floor_int(uu), j = floor_int(vv);
        const float a = uu - static_cast<float>(i), b = vv - static_cast<float>(j);
        float t00[4], t10[4], t01[4], t11[4];
        long s0 = i, s1 = i + 1, r0 = j, r1 = j + 1;
        const bool inside = axis(s0, l.s_mask, clamp_s_) & axis(s1, l.s_mask, clamp_s_) & axis(r0, l.t_mask, clamp_t_) & axis(r1, l.t_mask, clamp_t_);
#if defined(SG_IMPACT_SSE2)
        if (inside && bytes_) {
            const __m128 a1 = _mm_set1_ps(1 - a), a0 = _mm_set1_ps(a), b1 = _mm_set1_ps(1 - b), b0 = _mm_set1_ps(b);
            const __m128 p = _mm_mul_ps(_mm_mul_ps(fetch_bytes(l, s0, r0), a1), b1), q = _mm_mul_ps(_mm_mul_ps(fetch_bytes(l, s1, r0), a0), b1);
            const __m128 r = _mm_mul_ps(_mm_mul_ps(fetch_bytes(l, s0, r1), a1), b0), u1 = _mm_mul_ps(_mm_mul_ps(fetch_bytes(l, s1, r1), a0), b0);
            _mm_storeu_ps(c, _mm_add_ps(_mm_add_ps(_mm_add_ps(p, q), r), u1));
            return;
        }
#endif
        if (inside) {
            fetch(t00, l, static_cast<std::size_t>(s0), static_cast<std::size_t>(r0)), fetch(t10, l, static_cast<std::size_t>(s1), static_cast<std::size_t>(r0));
            fetch(t01, l, static_cast<std::size_t>(s0), static_cast<std::size_t>(r1)), fetch(t11, l, static_cast<std::size_t>(s1), static_cast<std::size_t>(r1));
        } else {
            texel(t00, lv, i, j), texel(t10, lv, i + 1, j), texel(t01, lv, i, j + 1), texel(t11, lv, i + 1, j + 1);
        }
        for (unsigned k = 0; k < 4; ++k)
            c[k] = t00[k] * (1 - a) * (1 - b) + t10[k] * a * (1 - b) + t01[k] * (1 - a) * b + t11[k] * a * b;
    }

    const ImpactTram& from_;
    const GeTexture& t_;
    const u8* tram_;
    const float* value_;                    // a component's value as a float, 0..1
    unsigned cell_ = 4;                     // nibbles a texel takes
    std::array<unsigned, 4> shift_{};       // each component's place in its cell
    std::array<unsigned, 4> value_mask_{};  // 0: a component the texture has not
    bool bytes_ = false;  // components of 8 bits, one after the other from the cell's first byte
    s32 byte_mask_ = 0;  // the bytes the texture has
    bool clamp_s_, clamp_t_, gl_clamp_s_, gl_clamp_t_;
    bool mag_linear_, min_linear_, mip_linear_, needs_footprint_;
    int top_ = 0;
    std::array<Level, 16> levels_;
    // The environment.
    unsigned env_mode_ = 0, alpha_from_ = 4;
    bool has_c_ = true, has_a_ = false, tex_rgb_ = false, intensity_ = false;
    std::array<float, 3> env_c_{};
    float env_a_ = 0;
};

}  // namespace sg::ip22
