// SPDX-License-Identifier: GPL-2.0-or-later
#include "layout.h"
#include "tiles.glsl"

ivec4 box(uint i) { return ivec4(item[i].xa, item[i].ya, item[i].xb, item[i].yb); }

// How far inside an edge of a triangle the centre of a pixel is.
int edge_at(uint i, int e, int x, int y) {
    return item[i].ex[e] * (y * 16 + 8 - item[i].y[e]) - item[i].ey[e] * (x * 16 + 8 - item[i].x[e]);
}
// Where a line is across its longer axis, in 1/16384.
int across(uint i, int n) { return item[i].y[0] * 1024 + n * item[i].ey[0]; }

// Whether item i may touch the tile whose first pixel is (x, y).
bool touches(uint i, int x, int y) {
    if (x > item[i].xb || x + 7 < item[i].xa || y > item[i].yb || y + 7 < item[i].ya) return false;
    if (item[i].kind == kTriangle) {
        for (int e = 0; e < 3; ++e)  // the tile's innermost centre
            if (edge_at(i, e, item[i].ey[e] > 0 ? x : x + 7, item[i].ex[e] > 0 ? y + 7 : y) < 0) return false;
    } else if (item[i].kind == kLine) {
        bool wide = item[i].u[0] != 0;
        int a = wide ? x : y, b = wide ? y : x, n0 = (a - item[i].x[0]) * item[i].ex[0], n1 = (a + 7 - item[i].x[0]) * item[i].ex[0];
        n0 = clamp(n0, 0, item[i].ex[1] - 1), n1 = clamp(n1, 0, item[i].ex[1] - 1);
        int at0 = across(i, n0) >> 14, at1 = across(i, n1) >> 14;
        return max(at0, at1) >= b && min(at0, at1) <= b + 7;
    }
    return true;
}
