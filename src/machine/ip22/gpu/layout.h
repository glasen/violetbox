// SPDX-License-Identifier: GPL-2.0-or-later
// What the drawing on the host's graphics card is told, in the layout that
// both the C++ side and the shaders use: members of four bytes only.
#ifndef VB_IMPACT_GPU_LAYOUT_H
#define VB_IMPACT_GPU_LAYOUT_H
#ifdef __cplusplus
#include "core/types.h"
namespace vb::ip22::gpu {
using uint = u32;
#endif

const uint kItems = 1024u, kStates = 64u;  // to a batch, at most
const uint kItemWords = kItems / 32u;
const uint kBinWords = kItemWords + 1u;    // a tile's items: which words are not 0, then a bit an item

// What a batch draws into.
struct Batch {
    int tx0, ty0, ntx, nty;  // its tiles of 8 x 8 framebuffer pixels
    uint items, big_words;   // items, and words of them with large ones
    uint page, tiles, two;   // the buffer's first page, its pages to a row, two raster engines
};

// Flags of a State.
const uint kTex = 1u << 0, kFog = 1u << 1, kAlphaTest = 1u << 2, kDepthTest = 1u << 3, kDepthWrite = 1u << 4;
const uint kBlend = 1u << 5, kIndex = 1u << 6, kStencil = 1u << 7, kStipple = 1u << 8, kDither = 1u << 9;
const uint kSize36 = 1u << 10, kLogic = 1u << 11, kPairB = 1u << 12;
// ... and of its texture: clamped (GL_CLAMP: to 0..1 first), filters, no
// border texels, footprint wanted; what the environment has of the texel.
const uint kClampS = 1u << 13, kClampT = 1u << 14, kGlClampS = 1u << 15, kGlClampT = 1u << 16;
const uint kMagLinear = 1u << 17, kMinLinear = 1u << 18, kMipLinear = 1u << 19, kNoBorder = 1u << 20, kFootprint = 1u << 21;
const uint kHasColour = 1u << 22, kHasAlpha = 1u << 23, kTexRgb = 1u << 24, kIntensity = 1u << 25;
const uint kDetail = 1u << 26;

struct State {
    uint flags;
    uint type, op, mask_lo, mask_hi;  // pixel type, logic op, plane mask
    uint alpha_func;
    float alpha_ref;
    uint depth_func;
    uint blend_src, blend_dst, blend_eq;
    float blend_colour[4];
    uint st_func, st_ref, st_cmask, st_wmask, st_ops[3];
    uint cid_match;
    uint outs;        // screen masks that keep their outside,
    int outside[16];  // each x0, x1, y0, y1
    uint stipple[32];
    // the texture
    uint env_mode, alpha_from;
    float env_c[3], env_a, fog_colour[3];
    int top;                    // the last mipmap level (0: none)
    uint log_w, log_h;
    uint base[16], border[16];  // a level's nibble address, its border's
    uint cell, depth, comps, shift[4];  // nibbles a cell and a component take; each component's first
    float border_colour[4];
    uint detail_base, log_detail;  // the detail texture's first nibble, its texels to one of the texture's
    float detail_weight[32];
};

// The kinds of Item, and what each keeps where.
const uint kTriangle = 0u;     // vertices counter-clockwise; edges, twice the area; u[0]: edges whose centres count
const uint kQuad = 1u;         // its whole box in colour c[0..3], already textured, at depth z[0]
const uint kLine = 2u;         // ends 0 and 1; ex: first and last step, slope; ey: length, start (major, minor)
const uint kSmoothLine = 3u;   // ends 0 and 1; ex: direction, length; area: half the width
const uint kSmoothPoint = 4u;  // centre in x[0], y[0]; area: radius; colour and depth as kQuad
const uint kClearColour = 5u;  // u[0]: the colour
const uint kClearZst = 6u;     // u[0], u[1]: value and mask
// Lines: u[0] stipple position, u[1] pattern | repeat << 16, u[2] width, u[3] x is the major axis

struct Item {
    uint kind, state;
    int xa, xb, ya, yb;  // its box, window coordinates
    int ox, oy;          // the window
    float x[3], y[3], z[3], fog[3];
    float c[12], tq[9];  // colour, and s/w, t/w, q/w, a vertex
    float ex[3], ey[3], area;
    uint u[4];
};

#ifdef __cplusplus
}  // namespace vb::ip22::gpu
#endif
#endif
