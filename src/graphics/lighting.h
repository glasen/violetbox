// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL's lights and materials as the graphics card is told about them (gpu/corners.h), for any board.
#pragma once

#include <algorithm>
#include <cmath>
#include <span>

#include "graphics/gpu/corners.h"

namespace vb {

// What glColorMaterial's `mode` sets, as in gpu::Side::from_colour.
inline u32 colour_material_parts(u32 mode) {
    switch (mode) {
        case 0x1200: return 1;  // GL_AMBIENT
        case 0x1201: return 2;  // GL_DIFFUSE
        case 0x1202: return 4;  // GL_SPECULAR
        case 0x1600: return 8;  // GL_EMISSION
        case 0x1602: return 3;  // GL_AMBIENT_AND_DIFFUSE
        default: return 0;
    }
}

// A light: colours, position and spot direction are in eye space; a cutoff of 180 degrees is no spot.
struct LampSource {
    std::span<const float> ambient, diffuse, specular, position, direction, attenuation;
    float cutoff, exponent;
};

inline gpu::Lamp describe_lamp(const LampSource& l) {
    gpu::Lamp to{};
    const auto put = [](std::span<const float> from, float* at) { std::copy_n(from.begin(), 3, at); };
    const auto unit = [](float* v) {
        const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (n > 0) for (unsigned k = 0; k < 3; ++k) v[k] /= n;
    };
    const bool near = l.position[3] != 0;
    to.kind = (near ? gpu::kNear : 0) | (l.cutoff != 180 ? gpu::kSpot : 0);
    put(l.ambient, to.ambient), put(l.diffuse, to.diffuse), put(l.specular, to.specular);
    put(l.position, to.to), put(l.direction, to.axis), put(l.attenuation, to.attenuation);
    if (near) for (float& v : to.to) v /= l.position[3];
    else unit(to.to);
    to.middle[0] = to.to[0], to.middle[1] = to.to[1], to.middle[2] = to.to[2] + 1;  // (used only for a light and a viewer far away)
    unit(to.middle), unit(to.axis);
    to.edge = std::cos(l.cutoff * 3.14159265f / 180), to.exponent = l.exponent;
    return to;
}

}  // namespace vb
