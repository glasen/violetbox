// SPDX-License-Identifier: GPL-2.0-or-later
// Triangles that the graphics card still has to light and set up, for any
// board, in the layout that both the C++ side and the shaders use. The board's
// geometry.comp makes its items of them.
#ifndef VB_GRAPHICS_CORNERS_H
#define VB_GRAPHICS_CORNERS_H
#include "tiles.h"
#ifdef __cplusplus
namespace vb::gpu {
#endif

// A triangle. Its corners go counter-clockwise, and it is not empty.
struct Raw {
    uint item, state;    // which
    int xa, xb, ya, yb;  // its box
    uint corner[3], flat_corner;  // of the last the triangle has its colour as a whole, if there is one (kNone)
    uint back;           // whether that is what is seen
    float offset;        // of the depth
};

// A corner of raw triangles. It is on the screen, but not lit yet.
const uint kCorners = 3u * kItems + 1u, kLightings = 256u;  // to a batch, at most (the first half of a flat quadrangle has a fourth corner)
const uint kUnlit = ~0u, kNone = ~0u;
struct Corner {
    float x, y, z, q;  // in the window; 1 / w
    float eye[3];
    uint lighting;     // which one, or kUnlit: it keeps its colour
    float colour[4], tex[4], normal[3];
    float fog;         // how much of the colour the fog leaves, where that is known already
};

const uint kNormalize = 1u, kTwoSided = 2u, kLocalViewer = 4u, kFogged = 8u;  // flags of a Lighting (kFogged: the lit colour goes through the fog)
const uint kNear = 1u, kSpot = 2u;                                            // kinds of a Lamp
struct Side {
    float ambient[3], diffuse[4], specular[3], emission[3], shininess;
    uint from_colour;  // what the corner's colour is instead: 1 ambient, 2 diffuse, 4 specular, 8 emission
};
struct Lamp {
    uint kind;
    float ambient[3], diffuse[3], specular[3];
    float to[3], middle[3], axis[3];  // the direction to it, or where it is if that is near; half way to the viewer; of the spot
    float edge, exponent, attenuation[3];  // the cosine of the spot's cutoff
};
struct Lighting {
    float normal[9];  // the matrix for normals, by columns
    uint flags, lamps;
    float scene[3], fog[3];
    Side side[2];
    Lamp lamp[8];
};

#ifdef __cplusplus
}  // namespace vb::gpu
#endif
#endif
