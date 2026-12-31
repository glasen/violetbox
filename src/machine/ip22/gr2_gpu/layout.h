// SPDX-License-Identifier: GPL-2.0-or-later
// What GR2's drawing on the host's graphics card is told, in the layout that
// both the C++ side and the shaders use: members of four bytes only.
#ifndef VB_GR2_GPU_LAYOUT_H
#define VB_GR2_GPU_LAYOUT_H
#ifdef __cplusplus
#include "graphics/gpu/corners.h"
namespace vb::ip22::gr2gpu {
using namespace vb::gpu;
#else
#include "corners.h"
#endif

const uint kStates = 64u;  // to a batch, at most
const int kWidth = 1280, kHeight = 1024;

struct Batch {
    Tiles at;
};

// Flags of a State.
const uint kSmooth = 1u, kIndex = 2u, kBlend = 4u, kDepthTest = 8u, kStencil = 16u, kStipple = 32u, kDither = 64u;
const uint kWindow = 128u, kParts = 256u;  // the window ID counts; only the parts of the window with an odd number of `part` show

struct State {
    uint flags, format, mask, op;  // Gr2Raster::Format, planes, logic op
    uint depth_func, depth_mask;
    uint st_func, st_ref, st_cmask, st_wmask, st_ops[3];
    uint blend_src, blend_dst;
    uint window, parts;
    int part[16];  // each x0, y0, x1, y1, the last two exclusive
    int ox, oy;    // the window on the screen
    uint stipple[32];
};

// The kinds of Item, and what each keeps where. Colours are 0..255 a channel, or an index in red.
const uint kTriangle = 0u;  // corners counter-clockwise, in sixteenths of a pixel; edges, twice the area; u[0]: edges whose centres count
const uint kLine = 1u;      // x[0], y[0]: the first step along the longer axis, and the place across there; ex[0]: 1 or -1; ey[0]: across to
                            // a step, 1/16384; ex[1]: steps; u[0]: x is the longer axis; u[1]: 1 or 2: the upper or lower half of a smooth
                            // line; colour in c[0..3], depth in z[0], and by a step in c[4..7] and z[1]
const uint kFlat = 2u;      // colour c[0..3], depth z[0]; u[0]: 32 pixels from x[0] on, bit 31 first; u[1]: with depth, stencil and blending
const uint kClearDepth = 3u;  // u[0], u[1]: value and mask

struct Item {
    uint kind, state;
    int xa, xb, ya, yb;  // its box on the screen
    int x[3], y[3], ex[3], ey[3];
    float area, z[3], c[12];
    uint u[2];
};

#ifdef __cplusplus
}  // namespace vb::ip22::gr2gpu
#endif
#endif
