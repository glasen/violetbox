// SPDX-License-Identifier: GPL-2.0-or-later
#include "graphics/lighting.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace vb::gl {

void set_light(Light& l, u32 what, const Vec4& v, const Matrix& modelview) {
    switch (what) {
        case 0x1200: l.ambient = v; break;
        case 0x1201: l.diffuse = v; break;
        case 0x1202: l.specular = v; break;
        case 0x1203: l.position = times(modelview, v); break;
        case 0x1204: {
            const Vec4 to = times(modelview, {v[0], v[1], v[2], 0});
            l.direction = {to[0], to[1], to[2]};
            break;
        }
        case 0x1205: l.exponent = v[0]; break;
        case 0x1206: l.cutoff = v[0]; break;
        case 0x1207: case 0x1208: case 0x1209: l.attenuation[what - 0x1207] = v[0]; break;
        default: break;
    }
}

void set_material(std::array<Material, 2>& sides, u32 face, u32 what, const Vec4& v) {
    for (u32 i = 0; i < 2; ++i) {
        if (face != 0x408 && face != 0x404 + i) continue;
        Material& m = sides[i];
        switch (what) {
            case 0x1200: m.ambient = v; break;
            case 0x1201: m.diffuse = v; break;
            case 0x1202: m.specular = v; break;
            case 0x1600: m.emission = v; break;
            case 0x1601: m.shininess = v[0]; break;
            case 0x1602: m.ambient = m.diffuse = v; break;
            case 0x1603: m.indexes = {v[0], v[1], v[2]}; break;
            default: break;
        }
    }
}

u32 colour_material_parts(u32 mode) {
    switch (mode) {
        case 0x1200: return 1;  // GL_AMBIENT
        case 0x1201: return 2;  // GL_DIFFUSE
        case 0x1202: return 4;  // GL_SPECULAR
        case 0x1600: return 8;  // GL_EMISSION
        case 0x1602: return 3;  // GL_AMBIENT_AND_DIFFUSE
        default: return 0;
    }
}

gpu::Side describe_side(const Material& m, u32 from_colour) {
    gpu::Side to{};
    // (What the colour replaces stays 0: it would only make two descriptions differ.)
    if (!(from_colour & 1)) std::copy_n(m.ambient.begin(), 3, to.ambient);
    if (!(from_colour & 2)) std::copy_n(m.diffuse.begin(), 4, to.diffuse);
    if (!(from_colour & 4)) std::copy_n(m.specular.begin(), 3, to.specular);
    if (!(from_colour & 8)) std::copy_n(m.emission.begin(), 3, to.emission);
    to.shininess = m.shininess, to.from_colour = from_colour;
    return to;
}

gpu::Lamp describe_lamp(const Light& l) {
    gpu::Lamp to{};
    const auto put = [](const auto& from, float* at) { std::copy_n(from.begin(), 3, at); };
    const auto& p = l.position;
    const bool near = p[3] != 0;
    to.kind = (near ? gpu::kNear : 0) | (l.cutoff != 180 ? gpu::kSpot : 0);
    put(l.ambient, to.ambient), put(l.diffuse, to.diffuse), put(l.specular, to.specular), put(l.attenuation, to.attenuation);
    const Vec3 at = near ? Vec3{p[0] / p[3], p[1] / p[3], p[2] / p[3]} : unit({p[0], p[1], p[2]});
    put(at, to.to), put(unit({at[0], at[1], at[2] + 1}), to.middle);  // (the middle is used only for a light and a viewer far away)
    put(unit(l.direction), to.axis);
    to.edge = std::cos(l.cutoff * 3.14159265f / 180), to.exponent = l.exponent;
    return to;
}

// A highlight's edge is full of powers too small for a float, which std::pow
// is slow to find out: it raises the underflow exception. Here a bound shows
// them to be 0: a float's bits grow by 2^23 for every power of two, and
// between two of them log2 is at most 0.0861 above a straight line.
float power(float x, float y) {
    const float log2_at_most = static_cast<float>(std::bit_cast<u32>(x)) / 8388608.0f - 127 + 0.0862f;
    if (y * log2_at_most < -151.0f) return 0;
    return std::pow(x, y);
}

namespace {

// Calls add(lamp, strength, facing, shine) for every light that reaches a vertex; `shines(lamp)`: whether that has a highlight.
template <typename Shines, typename Add>
void each_lamp(const gpu::Lighting& l, float shininess, const Vec3& eye, const Vec3& n, Shines&& shines, Add&& add) {
    for (u32 i = 0; i < l.lamps; ++i) {
        const gpu::Lamp& lamp = l.lamp[i];
        Vec3 to{lamp.to[0], lamp.to[1], lamp.to[2]};
        float strength = 1;
        const bool near = (lamp.kind & gpu::kNear) != 0;
        if (near) {
            for (unsigned k = 0; k < 3; ++k) to[k] -= eye[k];
            const float far = std::sqrt(dot(to, to)), less = lamp.attenuation[0] + lamp.attenuation[1] * far + lamp.attenuation[2] * far * far;
            strength = less > 0 ? 1 / less : 1;
            to = unit(to);
        }
        if (lamp.kind & gpu::kSpot) {
            const float along = -(to[0] * lamp.axis[0] + to[1] * lamp.axis[1] + to[2] * lamp.axis[2]);
            if (along < lamp.edge) continue;
            if (lamp.exponent != 0) strength *= along > 0 ? power(along, lamp.exponent) : 0;
        }
        const float facing = dot(n, to);
        float shine = 0;
        if (facing > 0 && shines(lamp)) {
            Vec3 middle{lamp.middle[0], lamp.middle[1], lamp.middle[2]};
            if (l.flags & gpu::kLocalViewer) {
                const Vec3 viewer = unit({-eye[0], -eye[1], -eye[2]});
                middle = unit({to[0] + viewer[0], to[1] + viewer[1], to[2] + viewer[2]});
            } else if (near) {
                middle = unit({to[0], to[1], to[2] + 1});
            }
            const float at = dot(n, middle);
            shine = shininess == 0 ? 1 : at > 0 ? power(at, shininess) : 0;
        }
        add(lamp, strength, std::max(0.0f, facing), shine);
    }
}

}  // namespace

Vec4 light(const gpu::Lighting& l, const Material& m, const Vec3& eye, const Vec3& normal) {
    Vec4 c;
    for (unsigned k = 0; k < 3; ++k) c[k] = m.emission[k] + m.ambient[k] * l.scene[k];
    c[3] = m.diffuse[3];
    const auto shines = [&](const gpu::Lamp& lamp) {
        return m.specular[0] * lamp.specular[0] != 0 || m.specular[1] * lamp.specular[1] != 0 || m.specular[2] * lamp.specular[2] != 0;
    };
    each_lamp(l, m.shininess, eye, normal, shines, [&](const gpu::Lamp& lamp, float strength, float facing, float shine) {
        for (unsigned k = 0; k < 3; ++k)
            c[k] += strength * (m.ambient[k] * lamp.ambient[k] + facing * m.diffuse[k] * lamp.diffuse[k] + shine * m.specular[k] * lamp.specular[k]);
    });
    for (float& x : c) x = std::clamp(x, 0.0f, 1.0f);
    return c;
}

Brightness brightness(const gpu::Lighting& l, float shininess, const Vec3& eye, const Vec3& normal) {
    Brightness sum;
    const auto of = [](const float* c) { return 0.30f * c[0] + 0.59f * c[1] + 0.11f * c[2]; };
    each_lamp(l, shininess, eye, normal, [](const gpu::Lamp&) { return true; }, [&](const gpu::Lamp& lamp, float strength, float facing, float shine) {
        sum.diffuse += strength * facing * of(lamp.diffuse), sum.specular += strength * shine * of(lamp.specular);
    });
    return sum;
}

}  // namespace vb::gl
