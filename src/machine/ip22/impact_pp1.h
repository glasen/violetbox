// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// IMPACT's pixel processors (PP1): dither, logic op and pixel formats, shared
// by the raster engine's single pixels and the GL side's rows of them.
#pragma once

#include <algorithm>

#include "core/types.h"

namespace vb::ip22::pp1 {

constexpr u64 kWord36 = (u64{1} << 36) - 1;

// 4x4 ordered dither thresholds (0-15).
constexpr u8 kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

inline u64 logic_op(unsigned op, u64 src, u64 dst) {
    switch (op & 15) {
        case 0x0: return 0;
        case 0x1: return src & dst;
        case 0x2: return src & ~dst;
        case 0x3: return src;
        case 0x4: return ~src & dst;
        case 0x5: return dst;
        case 0x6: return src ^ dst;
        case 0x7: return src | dst;
        case 0x8: return ~(src | dst);
        case 0x9: return ~(src ^ dst);
        case 0xA: return ~dst;
        case 0xB: return src | ~dst;
        case 0xC: return ~src;
        case 0xD: return ~src | dst;
        case 0xE: return ~(src & dst);
        default: return ~u64{0};
    }
}

// A colour (8-8-8-8 red lowest, or an index) as pixel type `type` keeps it,
// at framebuffer (fx, fy).
inline u64 format(unsigned type, bool dither, bool size36, int fx, int fy, u32 colour) {
    const u32 r = colour & 0xFF, g = (colour >> 8) & 0xFF, b = (colour >> 16) & 0xFF, a = colour >> 24;
    switch (type) {
        case 0:
        case 1: {  // pixel pairs (4:4:4 or 5:5:5): the colour in both halves
            const unsigned bits = type == 0 ? 4 : 5;
            auto q = [&](u32 c) {
                if (!dither) return c >> (8 - bits);
                const u32 th = kBayer[fy & 3][fx & 3];
                const u32 v = (c * ((1u << bits) - 1) * 16 + th * 255) / (255 * 16);
                return std::min(v, (1u << bits) - 1);
            };
            const u64 v = q(r) | (q(g) << bits) | (q(b) << (2 * bits));
            if (type == 0) return v | (v << 12) | (u64{a >> 4} << 24) | (u64{a >> 4} << 28);
            return v | (v << 15) | (u64{a >> 7} << 30) | (u64{a >> 7} << 31);
        }
        case 2: return colour;  // RGBA 8888
        case 3: {
            u64 w = colour & 0xFFFFFF;
            if (size36) w |= u64{(r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8)} << 24;  // 12:12:12 low nibbles
            return w;
        }
        default: return (colour & 0xFFF) | (u64{colour & 0xFFF} << 12);  // colour index, both buffers
    }
}

}  // namespace vb::ip22::pp1
