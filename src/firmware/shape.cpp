// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/shape.h"

#include <algorithm>
#include <cmath>

#include "firmware/font.h"

namespace sg::firmware {

namespace {

Shape::Point around(float x, float y, float radius, float degrees) {
    const float a = degrees * 3.14159265f / 180;
    return {x + radius * std::sin(a), y - radius * std::cos(a)};
}

const Outline* outline(char c) { return c >= 32 && c < 127 ? &kOutlines[c - 32] : nullptr; }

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

Shape& Shape::text(float x, float y, const std::string& s, float size) {
    const float scale = size / kOutlineUnits;
    for (char c : s) {
        const Outline* const o = outline(c);
        if (!o) continue;
        // Outlines of a count and as many points; between two points beside
        // the curve lies one on it.
        for (const s16* p = kOutlinePoints + o->start; *p; p += 1 + 2 * *p) {
            const int n = *p;
            const auto on = [&](int i) { return (p[1 + 2 * (i % n)] & 1) != 0; };
            const auto at = [&](int i) { return Point{x + static_cast<float>(p[1 + 2 * (i % n)] >> 1) * scale, y - static_cast<float>(p[2 + 2 * (i % n)]) * scale}; };
            const auto middle = [](Point a, Point b) { return Point{(a.x + b.x) / 2, (a.y + b.y) / 2}; };
            std::vector<Point> line;
            for (int i = 0; i < n; ++i) {
                if (on(i)) {
                    line.push_back(at(i));
                    continue;
                }
                const Point from = on(i + n - 1) ? at(i + n - 1) : middle(at(i + n - 1), at(i)), by = at(i), to = on(i + 1) ? at(i + 1) : middle(at(i), at(i + 1));
                constexpr int kSteps = 8;
                for (int k = 0; k <= kSteps; ++k) {
                    const float t = static_cast<float>(k) / kSteps, u = 1 - t;
                    line.push_back({u * u * from.x + 2 * u * t * by.x + t * t * to.x, u * u * from.y + 2 * u * t * by.y + t * t * to.y});
                }
            }
            polygon(std::move(line));
        }
        x += static_cast<float>(o->advance) * scale;
    }
    return *this;
}

float Shape::text_width(const std::string& s, float size) {
    int units = 0;
    for (char c : s)
        if (const Outline* const o = outline(c)) units += o->advance;
    return static_cast<float>(units) * size / kOutlineUnits;
}

// How much of each pixel the area covers: 16 lines through every row, the
// pieces of them inside the area measured exactly.
void Shape::draw(std::vector<u32>& picture, int w, int h, u32 colour) const {
    constexpr int kLines = 16;
    float top = static_cast<float>(h), bottom = 0;
    for (const auto& o : outlines_)
        for (const Point& p : o) top = std::min(top, p.y), bottom = std::max(bottom, p.y);
    std::vector<float> covered(static_cast<std::size_t>(w));
    std::vector<std::pair<float, int>> crossings;
    for (int y = std::max(static_cast<int>(top), 0); y < std::min(static_cast<int>(bottom) + 1, h); ++y) {
        std::fill(covered.begin(), covered.end(), 0.0f);
        for (int l = 0; l < kLines; ++l) {
            const float at = static_cast<float>(y) + (static_cast<float>(l) + 0.5f) / kLines;
            crossings.clear();
            for (const auto& o : outlines_)
                for (std::size_t i = 0; i < o.size(); ++i) {
                    const Point a = o[i], b = o[i + 1 < o.size() ? i + 1 : 0];
                    if ((a.y <= at) != (b.y <= at)) crossings.emplace_back(std::clamp(a.x + (b.x - a.x) * (at - a.y) / (b.y - a.y), 0.0f, static_cast<float>(w)), a.y < b.y ? 1 : -1);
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
            u32 mixed = 0xFF000000u;
            for (int shift = 0; shift < 24; shift += 8) {
                const float below = static_cast<float>(pixel >> shift & 0xFF), above = static_cast<float>(colour >> shift & 0xFF);
                mixed |= static_cast<u32>(below + (above - below) * part + 0.5f) << shift;
            }
            pixel = mixed;
        }
    }
}

}  // namespace sg::firmware
