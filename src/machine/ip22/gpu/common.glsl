// SPDX-License-Identifier: GPL-2.0-or-later
#include "layout.h"

layout(push_constant) uniform Push { Batch batch; };
layout(std430, binding = 0) readonly buffer Items { Item item[]; };
layout(std430, binding = 1) readonly buffer States { State st[]; };
layout(std430, binding = 2) buffer Bins { uint bins[]; };
// Words of items with large ones among them, then a bit for each large item.
layout(std430, binding = 7) readonly buffer Large { uint large_word[kItemWords]; uint large[kItemWords]; };

// Whether item i may touch the tile whose first framebuffer pixel is (fx, fy).
bool touches(uint i, int fx, int fy) {
    int x = fx - item[i].ox, y = fy - item[i].oy;
    if (x > item[i].xb || x + 7 < item[i].xa || y > item[i].yb || y + 7 < item[i].ya) return false;
    if (item[i].kind == kTriangle) {
        // Outside when the tile's innermost pixel centre is outside an edge,
        // by more than the rounding of the exact test that follows.
        for (int e = 0; e < 3; ++e) {
            float ex = item[i].ex[e], ey = item[i].ey[e];
            float dy = float(y) + (ex > 0 ? 7.5 : 0.5) - item[i].y[e], dx = float(x) + (ey > 0 ? 0.5 : 7.5) - item[i].x[e];
            float a = ex * dy, b = ey * dx;
            if (a - b < -1e-5 * (abs(a) + abs(b)) - 1e-6) return false;
        }
    } else if (item[i].kind == kLine || item[i].kind == kSmoothLine) {
        vec2 a = vec2(item[i].x[0], item[i].y[0]), d = vec2(item[i].x[1], item[i].y[1]) - a, r = vec2(x + 4, y + 4) - a;
        float reach = item[i].kind == kLine ? float(item[i].u[2]) : item[i].area;
        return abs(d.x * r.y - d.y * r.x) <= length(d) * (reach + 8);
    }
    return true;
}

void put_in_bin(uint tile, uint word, uint bits) {
    atomicOr(bins[tile * kBinWords], 1u << word);
    atomicOr(bins[tile * kBinWords + 1 + word], bits);
}
