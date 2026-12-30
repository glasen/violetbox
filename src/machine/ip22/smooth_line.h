// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Which pixels an antialiased line covers, and how much of each.
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace vb::ip22 {

// The rectangle `width` wide (at least 1, not rounded) along the segment
// from (ax, ay) to (bx, by).
class SmoothLine {
public:
    SmoothLine(float ax, float ay, float bx, float by, float width)
        : ax_(ax), ay_(ay), hw_(std::max(width, 1.0f) / 2) {
        const float dx = bx - ax, dy = by - ay;
        len_ = std::sqrt(dx * dx + dy * dy);
        ux_ = dx / len_, uy_ = dy / len_;
        // Samples lie within 0.375 of a pixel's centre in x and in y; the
        // rest is for rounding.
        reach_ = 0.375f * (std::abs(ux_) + std::abs(uy_)) + 0.05f;
        per_ux_ = std::abs(ux_) < 1e-3f ? 0 : 1 / ux_, per_uy_ = std::abs(uy_) < 1e-3f ? 0 : 1 / uy_;
        x0_ = static_cast<int>(std::floor(std::min(ax, bx) - hw_)), x1_ = static_cast<int>(std::ceil(std::max(ax, bx) + hw_));
        y0_ = static_cast<int>(std::floor(std::min(ay, by) - hw_)), y1_ = static_cast<int>(std::ceil(std::max(ay, by) + hw_));
    }
    float ux() const { return ux_; }
    float uy() const { return uy_; }
    float length() const { return len_; }
    int first_row() const { return y0_; }
    int end_row() const { return y1_; }

    // The pixels of row `y` the line may touch: [first, end). (All of the
    // rectangle around a long diagonal line would be many times as many.)
    void row(int y, int& first, int& end) const {
        first = x0_, end = x1_;
        const float ry = static_cast<float>(y) + 0.5f - ay_;
        clip(per_uy_, -ry * ux_, -hw_ - reach_, hw_ + reach_, first, end);
        clip(per_ux_, ry * uy_, -reach_, len_ + reach_, first, end);
        if (end < first) end = first;
    }

    // Coverage of pixel (px, py), from 4 x 4 samples: 0..16.
    unsigned coverage(int px, int py) const {
        unsigned in = 0;  // a bit for each sample inside
#if defined(__SSE2__) || defined(_M_X64)
        // A row of samples at a time, with the same sums as below.
        const __m128 at = _mm_setr_ps(0.125f, 0.375f, 0.625f, 0.875f);
        const __m128 rx = _mm_sub_ps(_mm_add_ps(_mm_set1_ps(static_cast<float>(px)), at), _mm_set1_ps(ax_));
        const __m128 ry = _mm_sub_ps(_mm_add_ps(_mm_set1_ps(static_cast<float>(py)), at), _mm_set1_ps(ay_));
        const __m128 along_x = _mm_mul_ps(rx, _mm_set1_ps(ux_)), along_y = _mm_mul_ps(ry, _mm_set1_ps(uy_));
        const __m128 across_x = _mm_mul_ps(rx, _mm_set1_ps(uy_)), across_y = _mm_mul_ps(ry, _mm_set1_ps(ux_));
        const __m128 zero = _mm_setzero_ps(), len = _mm_set1_ps(len_), hw = _mm_set1_ps(hw_), sign = _mm_set1_ps(-0.0f);
        const auto row = [&](__m128 ay, __m128 cy) {
            const __m128 along = _mm_add_ps(along_x, ay), across = _mm_andnot_ps(sign, _mm_sub_ps(across_x, cy));
            const __m128 ok = _mm_and_ps(_mm_and_ps(_mm_cmpge_ps(along, zero), _mm_cmplt_ps(along, len)), _mm_cmple_ps(across, hw));
            in = in << 4 | static_cast<unsigned>(_mm_movemask_ps(ok));
        };
        row(_mm_shuffle_ps(along_y, along_y, 0x00), _mm_shuffle_ps(across_y, across_y, 0x00));
        row(_mm_shuffle_ps(along_y, along_y, 0x55), _mm_shuffle_ps(across_y, across_y, 0x55));
        row(_mm_shuffle_ps(along_y, along_y, 0xAA), _mm_shuffle_ps(across_y, across_y, 0xAA));
        row(_mm_shuffle_ps(along_y, along_y, 0xFF), _mm_shuffle_ps(across_y, across_y, 0xFF));
#else
        for (unsigned k = 0; k < 16; ++k) {
            const float rx = static_cast<float>(px) + (static_cast<float>(k % 4) + 0.5f) / 4 - ax_;
            const float ry = static_cast<float>(py) + (static_cast<float>(k / 4) + 0.5f) / 4 - ay_;
            const float along = rx * ux_ + ry * uy_, across = rx * uy_ - ry * ux_;
            in = in << 1 | static_cast<unsigned>(along >= 0 && along < len_ && std::abs(across) <= hw_);
        }
#endif
        return static_cast<unsigned>(std::popcount(in));
    }

private:
    // Narrows [first, end) to the pixels x for which (x + 0.5 - ax) / per
    // + rest is within [lo, hi]; `per` 0: (nearly) the same all along the row.
    void clip(float per, float rest, float lo, float hi, int& first, int& end) const {
        if (per == 0) return;
        const float p = (lo - rest) * per, q = (hi - rest) * per, base = ax_ - 0.5f;
        const float from = base + std::min(p, q), to = base + std::max(p, q);
        // (Rounded by conversion, which rounds towards zero: std::floor and
        // std::ceil are calls on a plain x86-64. Compared first: out of the
        // range of an int there is nothing to convert.)
        if (from > static_cast<float>(first)) {
            if (from >= static_cast<float>(end)) first = end;
            else first = static_cast<int>(from), first += static_cast<float>(first) < from;
        }
        if (to < static_cast<float>(end)) {
            if (to < static_cast<float>(first)) end = first;
            else end = static_cast<int>(to), end += static_cast<float>(end) <= to;
        }
    }

    float ax_, ay_, hw_, len_, ux_, uy_;
    float reach_, per_ux_, per_uy_;
    int x0_, x1_, y0_, y1_;
};

}  // namespace vb::ip22
