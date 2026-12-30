// SPDX-License-Identifier: GPL-2.0-or-later
// Areas with smooth edges: the name and icons of the built-in PROM.
#pragma once

#include <vector>

#include "core/types.h"

namespace sg::firmware {

class Shape {
public:
    struct Point {
        float x, y;
    };

    // A colour, or two that blend into each other from one point to another.
    struct Paint {
        u32 from, to;
        Point a{0, 0}, b{0, 0};
        Paint(u32 colour) : from(colour), to(colour) {}
        Paint(u32 first, Point at, u32 second, Point until) : from(first), to(second), a(at), b(until) {}
    };

    // Outlines. One that runs against the one around it cuts a hole.
    Shape& polygon(std::vector<Point> corners);
    Shape& box(float x, float y, float w, float h) { return polygon({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}); }
    Shape& disc(float x, float y, float radius, bool hole = false);
    Shape& ring(float x, float y, float radius, float width) { return disc(x, y, radius).disc(x, y, radius - width, true); }
    // A piece of a ring; degrees clockwise from the top.
    Shape& arc(float x, float y, float radius, float width, float from, float to);
    // An ellipse.
    Shape& oval(float x, float y, float across, float down, bool hole = false);
    // A line through points, with round ends and corners.
    Shape& stroke(const std::vector<Point>& points, float width, bool closed = false);

    // Fills the area in a picture of w * h pixels, moved by `by`.
    void draw(std::vector<u32>& picture, int w, int h, const Paint& paint, Point by = {0, 0}) const;

private:
    std::vector<std::vector<Point>> outlines_;
};

}  // namespace sg::firmware
