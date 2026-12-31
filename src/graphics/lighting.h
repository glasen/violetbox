// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL's lights and materials, for any board: what programs set, what the graphics card is told
// of it (gpu/corners.h), and the light on vertices that the card does not get, as in gpu/corners.glsl.
#pragma once

#include <array>

#include "core/types.h"
#include "graphics/gpu/corners.h"
#include "graphics/vectors.h"

namespace vb::gl {

// Plain data, whose layout IMPACT's contexts have in them. Position and direction are in eye space.
struct Light {
    Vec4 ambient{0, 0, 0, 1}, diffuse{0, 0, 0, 1}, specular{0, 0, 0, 1}, position{0, 0, 1, 0};
    Vec3 direction{0, 0, -1};  // of a spot
    float exponent = 0, cutoff = 180;
    Vec3 attenuation{1, 0, 0};
};
struct Material {
    Vec4 ambient{0.2f, 0.2f, 0.2f, 1}, diffuse{0.8f, 0.8f, 0.8f, 1}, specular{0, 0, 0, 1}, emission{0, 0, 0, 1};
    float shininess = 0;
    Vec3 indexes{0, 1, 1};  // for colour indexes: ambient, diffuse, specular
};

// glLight and glMaterial, with GL's names for what is set.
void set_light(Light& l, u32 what, const Vec4& v, const Matrix& modelview);
void set_material(std::array<Material, 2>& sides, u32 face, u32 what, const Vec4& v);

// What glColorMaterial's `mode` sets, as in gpu::Side::from_colour.
u32 colour_material_parts(u32 mode);

// For the card. `from_colour`: these parts are the corner's colour instead.
gpu::Side describe_side(const Material& m, u32 from_colour);
gpu::Lamp describe_lamp(const Light& l);

// The colour of a vertex. The normal is in eye space and points to the side that `m` is of; of `l` counts all but its sides.
Vec4 light(const gpu::Lighting& l, const Material& m, const Vec3& eye, const Vec3& normal);
// For colour indexes: how bright the diffuse and the specular light is.
struct Brightness {
    float diffuse = 0, specular = 0;
};
Brightness brightness(const gpu::Lighting& l, float shininess, const Vec3& eye, const Vec3& normal);

// x to the power y, both positive; quicker than std::pow where the result is 0.
float power(float x, float y);

}  // namespace vb::gl
