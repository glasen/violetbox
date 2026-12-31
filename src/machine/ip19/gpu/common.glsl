// SPDX-License-Identifier: GPL-2.0-or-later
#include "layout.h"

layout(push_constant) uniform Push { Batch batch; };
#ifdef VB_ITEMS_CHANGE
layout(std430, binding = 0) buffer Items { Item item[]; };
#else
layout(std430, binding = 0) readonly buffer Items { Item item[]; };
#endif
layout(std430, binding = 1) readonly buffer States { State st[]; };
layout(std430, binding = 2) buffer Bins { uint bins[]; };
// Words of items with large ones among them, then a bit for each large item.
layout(std430, binding = 3) readonly buffer Large { uint large_word[kItemWords]; uint large[kItemWords]; };

// Whether item i may touch the tile whose first pixel is (x, y).
bool touches(uint i, int x, int y) {
    if (x > item[i].xb || x + 7 < item[i].xa || y > item[i].yb || y + 7 < item[i].ya) return false;
    if (item[i].kind == kTriangle) {
        bool beside = (st[item[i].state].flags & kMultisample) != 0;  // samples are up to half a pixel from the centre
        for (int e = 0; e < 3; ++e) {
            int dx = item[i].dx[e], dy = item[i].dy[e];
            int most = item[i].at[e] + dx * (x - item[i].xa) + dy * (y - item[i].ya) + 7 * (max(dx, 0) + max(dy, 0));
            if (beside) most += (abs(dx) + abs(dy)) / 2;
            if (most < 0) return false;
        }
    } else if (item[i].kind == kLine) {
        // The line's middle where the tile begins and ends, along the line
        bool steep = item[i].dx[2] != 0;
        uint s = item[i].state;
        vec2 at = steep ? vec2(st[s].oy - y - 7, x - st[s].ox) : vec2(x - st[s].ox, st[s].oy - y - 7);
        float a = item[i].f[1] + (at.x - item[i].f[0]) * item[i].offset, b = a + 8 * item[i].offset, reach = float(item[i].dx[1]) + 2 + abs(item[i].offset);
        return max(a, b) + reach >= at.y && min(a, b) - reach <= at.y + 8;
    }
    return true;
}

void put_in_bin(uint tile, uint word, uint bits) {
    atomicOr(bins[tile * kBinWords], 1u << word);
    atomicOr(bins[tile * kBinWords + 1 + word], bits);
}
