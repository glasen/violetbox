// SPDX-License-Identifier: GPL-2.0-or-later
// Areas with smooth edges: the letters and icons of the built-in PROM.
#pragma once

#include <string>
#include <vector>

#include "core/types.h"

namespace sg::firmware {

class Shape {
public:
    struct Point {
        float x, y;
    };

    // Outlines. One that runs against the one around it cuts a hole.
    Shape& polygon(std::vector<Point> corners);
    Shape& box(float x, float y, float w, float h) { return polygon({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}); }
    Shape& disc(float x, float y, float radius, bool hole = false);
    Shape& ring(float x, float y, float radius, float width) { return disc(x, y, radius).disc(x, y, radius - width, true); }
    // A piece of a ring; degrees clockwise from the top.
    Shape& arc(float x, float y, float radius, float width, float from, float to);
    // A line of text in letters of `size` pixels, y at their feet.
    Shape& text(float x, float y, const std::string& s, float size);
    static float text_width(const std::string& s, float size);

    // Fills the area in a picture of w * h pixels.
    void draw(std::vector<u32>& picture, int w, int h, u32 colour) const;

private:
    std::vector<std::vector<Point>> outlines_;
};

}  // namespace sg::firmware
