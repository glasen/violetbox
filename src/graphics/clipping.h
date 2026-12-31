// SPDX-License-Identifier: GPL-2.0-or-later
// Clipping, and what else depends only on where a polygon's corners are, for any board.
// A vertex has `clip` and `eye`, its places in clip and eye space, `edge`, whether the edge from
// it to the next is one of the program's, and between(other, t), the vertex on the way to another.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <vector>

#include "core/types.h"
#include "graphics/vectors.h"

namespace vb::gl {

using Planes = std::array<Vec4, 6>;  // the program's own, in eye space

// How far inside a clipping plane a point is: six of the view volume, then the program's own.
template <typename V>
float inside(unsigned plane, const V& v, const Planes& own) {
    if (plane < 6) return plane & 1 ? v.clip[3] - v.clip[plane >> 1] : v.clip[3] + v.clip[plane >> 1];
    return dot(own[plane - 6], v.eye);
}

// The planes that a point is outside of, a bit each. `enabled`: which of the program's own count.
template <typename V>
u32 outside(const V& v, const Planes& own, u32 enabled) {
    u32 set = 0;
    for (unsigned i = 0; i < 3; ++i) set |= (v.clip[3] + v.clip[i] < 0 ? 1u : 0) << 2 * i | (v.clip[3] - v.clip[i] < 0 ? 2u : 0) << 2 * i;
    for (u32 planes = (enabled & 0x3F) << 6; planes; planes &= planes - 1) {
        const unsigned p = static_cast<unsigned>(std::countr_zero(planes));
        if (inside(p, v, own) < 0) set |= 1u << p;
    }
    return set;
}

// A convex polygon against the `planes` that some corner is outside of; what is left is empty or has at least three.
// `cut_edge`: whether the edges along the planes count as the program's.
template <typename V>
void clip_polygon(std::vector<V>& v, std::vector<V>& room, u32 planes, const Planes& own, bool cut_edge) {
    for (; planes; planes &= planes - 1) {
        const unsigned p = static_cast<unsigned>(std::countr_zero(planes));
        room.clear();
        for (std::size_t i = 0; i < v.size(); ++i) {
            const V &a = v[i], &b = v[i + 1 == v.size() ? 0 : i + 1];
            const float at_a = inside(p, a, own), at_b = inside(p, b, own);
            if (at_a >= 0) room.push_back(a);
            if ((at_a >= 0) == (at_b >= 0)) continue;
            room.push_back(a.between(b, at_a / (at_a - at_b)));
            room.back().edge = at_a >= 0 ? cut_edge : a.edge;
        }
        v.swap(room);
        if (v.size() < 3) return v.clear();
    }
}

// False if nothing is left of the line.
template <typename V>
bool clip_line(V& a, V& b, const Planes& own, u32 enabled) {
    const u32 of_a = outside(a, own, enabled), of_b = outside(b, own, enabled);
    if (of_a & of_b) return false;
    float from = 0, to = 1;
    for (u32 planes = of_a | of_b; planes; planes &= planes - 1) {
        const unsigned p = static_cast<unsigned>(std::countr_zero(planes));
        const float at_a = inside(p, a, own), at_b = inside(p, b, own), t = at_a / (at_a - at_b);
        if (at_a < 0) from = std::max(from, t);
        else to = std::min(to, t);
    }
    if (from > to) return false;
    const V first = a, last = b;
    if (from > 0) a = first.between(last, from);
    if (to < 1) b = first.between(last, to);
    return true;
}

// Twice the area of a polygon in the window, positive if it goes counter-clockwise. `at(i)` gives a corner with x and y.
template <typename At>
float area(std::size_t n, At&& at) {
    float sum = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const auto &a = at(i), &b = at(i + 1 == n ? 0 : i + 1);
        sum += a.x * b.y - b.x * a.y;
    }
    return sum;
}

// How much a triangle's depth changes from pixel to pixel, for glPolygonOffset; 0 if it is empty.
template <typename V>
float steepness(const V& a, const V& b, const V& c) {
    const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
    const float d = ux * vy - uy * vx;
    return d == 0 ? 0 : std::max(std::abs((uz * vy - uy * vz) / d), std::abs((ux * vz - uz * vx) / d));
}

}  // namespace vb::gl
