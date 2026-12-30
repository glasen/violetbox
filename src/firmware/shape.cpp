// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/shape.h"

#include <algorithm>
#include <cmath>

namespace sg::firmware {

namespace {

Shape::Point around(float x, float y, float radius, float degrees) {
    const float a = degrees * 3.14159265f / 180;
    return {x + radius * std::sin(a), y - radius * std::cos(a)};
}

}  // namespace

Shape& Shape::polygon(std::vector<Point> corners) {
    outlines_.push_back(std::move(corners));
    return *this;
}

Shape& Shape::disc(float x, float y, float radius, bool hole) {
    std::vector<Point> p;
    for (int i = 0; i < 72; ++i) p.push_back(around(x, y, radius, static_cast<float>(hole ? -5 * i : 5 * i)));
    return polygon(std::move(p));
}

Shape& Shape::arc(float x, float y, float radius, float width, float from, float to) {
    constexpr int kSteps = 48;
    std::vector<Point> p;
    for (int i = 0; i <= kSteps; ++i) p.push_back(around(x, y, radius, from + (to - from) * static_cast<float>(i) / kSteps));
    for (int i = kSteps; i >= 0; --i) p.push_back(around(x, y, radius - width, from + (to - from) * static_cast<float>(i) / kSteps));
    return polygon(std::move(p));
}

Shape& Shape::oval(float x, float y, float across, float down, bool hole) {
    std::vector<Point> p;
    for (int i = 0; i < 72; ++i) {
        const Point on = around(0, 0, 1, static_cast<float>(hole ? -5 * i : 5 * i));
        p.push_back({x + on.x * across, y + on.y * down});
    }
    return polygon(std::move(p));
}

Shape& Shape::stroke(const std::vector<Point>& points, float width, bool closed) {
    const float half = width / 2;
    for (std::size_t i = 0; i < points.size(); ++i) {
        disc(points[i].x, points[i].y, half);
        if (i + 1 == points.size() && !closed) break;
        const Point a = points[i], b = points[(i + 1) % points.size()];
        const float length = std::hypot(b.x - a.x, b.y - a.y);
        if (length == 0) continue;
        const float x = (b.y - a.y) / length * half, y = (a.x - b.x) / length * half;
        polygon({{a.x + x, a.y + y}, {b.x + x, b.y + y}, {b.x - x, b.y - y}, {a.x - x, a.y - y}});
    }
    return *this;
}

// How much of each pixel the area covers: 16 lines through every row, the
// pieces of them inside the area measured exactly.
void Shape::draw(std::vector<u32>& picture, int w, int h, const Paint& paint, Point by) const {
    constexpr int kLines = 16;
    const float across = paint.b.x - paint.a.x, down = paint.b.y - paint.a.y, square = across * across + down * down;
    float top = static_cast<float>(h), bottom = 0;
    for (const auto& o : outlines_)
        for (const Point& p : o) top = std::min(top, p.y + by.y), bottom = std::max(bottom, p.y + by.y);
    std::vector<float> covered(static_cast<std::size_t>(w));
    std::vector<std::pair<float, int>> crossings;
    for (int y = std::max(static_cast<int>(top), 0); y < std::min(static_cast<int>(bottom) + 1, h); ++y) {
        std::fill(covered.begin(), covered.end(), 0.0f);
        for (int l = 0; l < kLines; ++l) {
            const float at = static_cast<float>(y) + (static_cast<float>(l) + 0.5f) / kLines - by.y;
            crossings.clear();
            for (const auto& o : outlines_)
                for (std::size_t i = 0; i < o.size(); ++i) {
                    const Point a = o[i], b = o[i + 1 < o.size() ? i + 1 : 0];
                    if ((a.y <= at) != (b.y <= at)) {
                        const float x = by.x + a.x + (b.x - a.x) * (at - a.y) / (b.y - a.y);
                        crossings.emplace_back(std::clamp(x, 0.0f, static_cast<float>(w)), a.y < b.y ? 1 : -1);
                    }
                }
            std::sort(crossings.begin(), crossings.end());
            int winding = 0;
            for (std::size_t i = 0; i + 1 < crossings.size(); ++i) {
                winding += crossings[i].second;
                if (winding == 0) continue;
                const float from = crossings[i].first, to = crossings[i + 1].first;
                for (int x = static_cast<int>(from); x < w && static_cast<float>(x) < to; ++x)
                    covered[static_cast<std::size_t>(x)] += std::min(to, static_cast<float>(x + 1)) - std::max(from, static_cast<float>(x));
            }
        }
        for (int x = 0; x < w; ++x) {
            const float part = std::min(covered[static_cast<std::size_t>(x)] / kLines, 1.0f);
            if (part <= 0) continue;
            u32& pixel = picture[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            const float right = static_cast<float>(x) + 0.5f - by.x - paint.a.x, below_a = static_cast<float>(y) + 0.5f - by.y - paint.a.y;
            const float along = square == 0 ? 0 : std::clamp((right * across + below_a * down) / square, 0.0f, 1.0f);
            u32 mixed = 0xFF000000u;
            for (int shift = 0; shift < 24; shift += 8) {
                const float below = static_cast<float>(pixel >> shift & 0xFF), first = static_cast<float>(paint.from >> shift & 0xFF);
                const float above = first + (static_cast<float>(paint.to >> shift & 0xFF) - first) * along;
                mixed |= static_cast<u32>(below + (above - below) * part + 0.5f) << shift;
            }
            pixel = mixed;
        }
    }
}

}  // namespace sg::firmware
