// SPDX-License-Identifier: GPL-2.0-or-later
// What the drawing on the host's graphics card is told, in the layout that
// both the C++ side and the shaders use: members of four bytes only. Pixels
// count from the screen's upper left.
#ifndef SG_VENICE_GPU_LAYOUT_H
#define SG_VENICE_GPU_LAYOUT_H
#ifdef __cplusplus
#include "core/types.h"
namespace sg::ip19::gpu {
using uint = u32;
#endif

const uint kItems = 1024u, kStates = 128u;  // to a batch, at most
const uint kItemWords = kItems / 32u;
const uint kBinWords = kItemWords + 1u;    // a tile's items: which words are not 0, then a bit an item
const uint kWidth = 1280u, kHeight = 1024u;
const uint kLevels = 14u;
const uint kImages = kLevels + 2u;         // a texture's levels, then its detail image and its colour table
const uint kCurve = 33u;                   // of a detail or sharpen texture
const uint kSpanWords = 6u;                // a pixel of a span: colour, depth, distance

struct Batch {
    int tx0, ty0, ntx, nty;  // its tiles of 8 x 8 pixels
    uint items, big_words;   // items, and words of them with large ones
};

// Flags of a State
const uint kFog = 1u << 0, kAlphaTest = 1u << 1, kDepthTest = 1u << 2, kDepthWrite = 1u << 3, kStencil = 1u << 4;
const uint kBlend = 1u << 5, kLogic = 1u << 6, kIndex = 1u << 7, kStipple = 1u << 8, kTex = 1u << 9;
const uint kClampS = 1u << 10, kClampT = 1u << 11, kClampR = 1u << 12;
const uint kMagLinear = 1u << 13, kMipmaps = 1u << 14, kAlphaKept = 1u << 15;
const uint kSharpen = 1u << 16, kDetail = 1u << 17, kDetailAdds = 1u << 18, kMoreColour = 1u << 19, kMoreAlpha = 1u << 20, kTable = 1u << 21;

struct State {
    uint flags;
    uint window, targets;  // the window's ID; a bit for each colour buffer
    int ox, oy;            // the pixel in the window is x - ox, oy - y
    uint mask;             // of colour or index
    uint alpha_func, depth_func;
    float alpha_ref;
    uint st_func, st_ref, st_mask, st_write, st_ops[3];
    uint blend_src, blend_dst, blend_eq, logic_op;
    float blend_colour[4];
    uint fog_mode;
    float fog_density, fog_start, fog_end, fog_colour[3];
    uint min_filter, environment, levels;
    float env_colour[3];
    uint tw[kImages], th[kImages], td[kImages], tat[kImages];  // an image's size, and its first texel
    float curve[kCurve], detail_repeats[2];
    uint stipple[32];
};

// The kinds of Item, and what each keeps where. Colours, depths and distances
// are values at a start, and how they change along two weights (triangles) or
// one (lines).
const uint kTriangle = 0u;  // at, dx, dy: the edges at the box's upper left pixel and their steps; scale: 1 / twice the area
                            // ref: the first corner in 1/16 pixels of the window; tex: s/w, t/w, r/w, 1/w there, their steps along x and y
const uint kLine = 1u;      // at[0]: first step, at[1]: last; dx[0]: step, dx[1]: width, dx[2]: steep; scale: length;
                            // ref: stipple position, pattern | factor << 16; f: start, across there, its change; offset: its slope; tex: at the start, change
const uint kBox = 2u;       // one colour, already textured
const uint kSpan = 3u;      // one row; ref[0]: its pixels' first word
const uint kClear = 4u;     // at[0]: colour, at[1]: which: colour 1, depth 2, stencil 4, at[2]: the stencil value; z[0]

struct Item {
    uint kind, state;
    int xa, xb, ya, yb;  // its box, with its last pixels
    int at[3], dx[3], dy[3], ref[2];
    float scale, offset;
    float c[12], z[3], eye[3], tex[12], f[3];
};

#ifdef __cplusplus
}  // namespace sg::ip19::gpu
#endif
#endif
