// SPDX-License-Identifier: GPL-2.0-or-later
// For the boards' geometry.comp: OpenGL's light for the corners of raw triangles.
layout(std430, binding = 4) readonly buffer Corners { Corner corner[]; };
layout(std430, binding = 5) readonly buffer Lightings { Lighting lighting[]; };
layout(std430, binding = 6) readonly buffer Raws { Raw raw[]; };

vec3 unit(vec3 v) {
    float n = length(v);
    return n > 0 ? v / n : v;
}

vec4 lit(uint i, bool back) {
    vec4 given = vec4(corner[i].colour[0], corner[i].colour[1], corner[i].colour[2], corner[i].colour[3]);
    uint l = corner[i].lighting, flags = lighting[l].flags, side = back && (flags & kTwoSided) != 0 ? 1 : 0;
    vec3 o = vec3(corner[i].normal[0], corner[i].normal[1], corner[i].normal[2]), eye = vec3(corner[i].eye[0], corner[i].eye[1], corner[i].eye[2]);
#define ROW(k) dot(vec3(lighting[l].normal[k], lighting[l].normal[k + 3], lighting[l].normal[k + 6]), o)
    vec3 n = vec3(ROW(0), ROW(1), ROW(2));
    if ((flags & kNormalize) != 0) n = unit(n);
    if (side == 1) n = -n;
#define PART(name) vec3(lighting[l].side[side].name[0], lighting[l].side[side].name[1], lighting[l].side[side].name[2])
    uint from = lighting[l].side[side].from_colour;
    vec3 ambient = (from & 1) != 0 ? given.rgb : PART(ambient), diffuse = (from & 2) != 0 ? given.rgb : PART(diffuse);
    vec3 specular = (from & 4) != 0 ? given.rgb : PART(specular), emission = (from & 8) != 0 ? given.rgb : PART(emission);
    float shininess = lighting[l].side[side].shininess;
    vec3 c = emission + ambient * vec3(lighting[l].scene[0], lighting[l].scene[1], lighting[l].scene[2]);
    for (uint k = 0; k < lighting[l].lamps; ++k) {
#define LAMP(name) vec3(lighting[l].lamp[k].name[0], lighting[l].lamp[k].name[1], lighting[l].lamp[k].name[2])
        uint kind = lighting[l].lamp[k].kind;
        vec3 to = LAMP(to);
        float strength = 1;
        if ((kind & kNear) != 0) {
            to -= eye;
            float d2 = dot(to, to);
            float less = dot(LAMP(attenuation), vec3(1, sqrt(d2), d2));
            strength = less > 0 ? 1 / less : 1;
            to = unit(to);
        }
        if ((kind & kSpot) != 0) {
            float along = -dot(to, LAMP(axis)), exponent = lighting[l].lamp[k].exponent;
            if (along < lighting[l].lamp[k].edge) continue;
            if (exponent != 0) strength *= along > 0 ? pow(along, exponent) : 0;
        }
        float facing = dot(n, to), shine = 0;
        vec3 gloss = specular * LAMP(specular);
        if (facing > 0 && gloss != vec3(0)) {
            vec3 middle = LAMP(middle);
            if ((flags & kLocalViewer) != 0) middle = unit(to + unit(-eye));
            else if ((kind & kNear) != 0) middle = unit(to + vec3(0, 0, 1));
            float at = max(0, dot(n, middle));
            shine = shininess == 0 ? 1 : at > 0 ? pow(at, shininess) : 0;
        }
        c += strength * (ambient * LAMP(ambient) + max(0, facing) * diffuse * LAMP(diffuse) + shine * gloss);
    }
    vec4 all = clamp(vec4(c, (from & 2) != 0 ? given.a : lighting[l].side[side].diffuse[3]), 0, 1);
    if ((flags & kFogged) != 0) all.rgb = mix(vec3(lighting[l].fog[0], lighting[l].fog[1], lighting[l].fog[2]), all.rgb, corner[i].fog);
    return all;
}

vec4 colour_of(uint i, bool back) {
    if (corner[i].lighting != kUnlit) return lit(i, back);
    return vec4(corner[i].colour[0], corner[i].colour[1], corner[i].colour[2], corner[i].colour[3]);
}
