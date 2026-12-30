// SPDX-License-Identifier: GPL-2.0-or-later
// The rarer parts of OpenGL on RealityEngine2: selection and feedback,
// evaluators, the accumulation buffer, and smooth edges.
#include <algorithm>
#include <bit>
#include <cmath>

#include "machine/ip19/venice_color.h"
#include "machine/ip19/venice_gl.h"

namespace vb::ip19 {

namespace {

constexpr u32 kFeedback = 0x1C01, kSelect = 0x1C02;

float real(u32 v) { return std::bit_cast<float>(v); }
u32 bits(float v) { return std::bit_cast<u32>(v); }

struct Curve { VeniceGl::Vec value, slope; };

// The point of a Bezier curve at t, and its slope there
Curve bezier(std::vector<VeniceGl::Vec> p, float t) {
    const float order = static_cast<float>(p.size() - 1);
    VeniceGl::Vec slope{};
    for (std::size_t n = p.size() - 1; n > 0; --n) {
        if (n == 1) for (unsigned c = 0; c < 4; ++c) slope[c] = (p[1][c] - p[0][c]) * order;
        for (std::size_t i = 0; i < n; ++i) for (unsigned c = 0; c < 4; ++c) p[i][c] += (p[i + 1][c] - p[i][c]) * t;
    }
    return {p[0], slope};
}

}  // namespace

// ---- Selection and feedback: what would be drawn goes to the program instead ----

void VeniceGl::send_hit() {
    if (!hit_) return;
    hit_ = false;
    const auto depth = [](float z) { return static_cast<u32>(std::clamp(static_cast<double>(z), 0.0, 1.0) * 4294967295.0); };
    std::vector<u32> record{++hits_, static_cast<u32>(names_.size()), depth(hit_low_), depth(hit_high_)};
    record.insert(record.end(), names_.begin(), names_.end());
    if (iris_.on) {  // short numbers: how many names, one that differs from hit to hit, the names; whole words
        record.assign(1, static_cast<u32>(names_.size()) << 16 | (hits_ & 0xFFFF));
        for (std::size_t i = 0; i < names_.size(); i += 2) record.push_back(names_[i] << 16 | (i + 1 < names_.size() ? names_[i + 1] & 0xFFFF : 0));
    }
    if (to_program) to_program(record);
}

void VeniceGl::report(u32 token, std::span<const Vertex> vertices) {
    if (mode_ == kSelect) {
        for (const Vertex& v : vertices) {
            hit_low_ = hit_ ? std::min(hit_low_, v.z) : v.z;
            hit_high_ = hit_ ? std::max(hit_high_, v.z) : v.z;
            hit_ = true;
        }
        return;
    }
    if (iris_.on) return iris_report(token, vertices);
    std::vector<u32> out{bits(static_cast<float>(token))};
    if (token == 0x703) out.push_back(bits(static_cast<float>(vertices.size())));
    const u32 type = feedback_ & 7;  // 2D, 3D, 3D and colour, 3D, colour and texture, 4D, colour and texture
    for (const Vertex& v : vertices) {
        out.push_back(bits(v.x));
        out.push_back(bits(v.y));
        if (type > 0) out.push_back(bits(v.z));
        if (type > 3) out.push_back(bits(v.clip[3]));
        if (type > 1) for (unsigned i = 0; i < (indexed() ? 1u : 4u); ++i) out.push_back(bits(v.color[i]));
        if (type > 2) for (unsigned i = 0; i < 4; ++i) out.push_back(bits(v.tex[i]));
    }
    if (to_program) to_program(out);
}

// IRIS GL's (Graphics Library Programming Guide, 17.3): a number for what it is (<gl/feed.h>), how many values follow, and
// for each corner x, y, z, red, green, blue, alpha (or the index in red's place) and four of the texture. Polygons come as
// triangles.
void VeniceGl::iris_report(u32 token, std::span<const Vertex> vertices) {
    constexpr float kPoint = 95, kPolygon = 72, kPosition = 163, kLine = 113;
    if (token == 0x703 && vertices.size() > 3) {
        for (std::size_t i = 2; i < vertices.size(); ++i) iris_report(token, std::array{vertices[0], vertices[i - 1], vertices[i]});
        return;
    }
    std::vector<u32> out;
    const auto put = [&](float v) { out.push_back(bits(v)); };
    put(token == 0 ? kPosition : token == 0x701 ? kPoint : token == 0x703 ? kPolygon : kLine);
    put(static_cast<float>(vertices.size() * (token == 0 ? 3 : 11)));
    for (const Vertex& v : vertices) {
        for (const float at : {v.x, v.y, v.z}) put(at);
        if (token == 0) continue;
        for (unsigned i = 0; i < 4; ++i) put(!indexed() ? v.color[i] * 255 : i == 0 ? v.color[0] : 0);
        for (const float t : v.tex) put(t);
    }
    if (to_program) to_program(out);
}

// Bitmaps and images are reported with the raster position.
void VeniceGl::report_raster(u32 token) {
    if (mode_ != kFeedback || !s_.raster_valid) return;
    Vertex v;
    v.x = s_.raster[0], v.y = s_.raster[1], v.z = s_.raster[2], v.clip[3] = s_.raster[3];
    v.color = indexed() ? Vec{s_.raster_index, 0, 0, 1} : s_.raster_color;
    v.tex = s_.tex;
    report(token, {&v, 1});
}

// ---- Evaluators ----

VeniceGl::Vec VeniceGl::Map::at(float u, float v, Vec* along_u, Vec* along_v) const {
    const auto part = [](float x, float from, float to) { return to != from ? (x - from) / (to - from) : 0; };
    u = part(u, range[0], range[1]), v = part(v, range[2], range[3]);
    std::vector<Vec> curve, slopes;
    for (u32 i = 0; i < orders[0]; ++i) {
        const auto row = points.begin() + static_cast<std::ptrdiff_t>(i * orders[1]);
        const Curve c = bezier({row, row + static_cast<std::ptrdiff_t>(orders[1])}, v);
        curve.push_back(c.value);
        slopes.push_back(c.slope);
    }
    const Curve c = bezier(curve, u);
    if (along_u) *along_u = c.slope;
    if (along_v) *along_v = bezier(slopes, u).value;
    return c.value;
}

void VeniceGl::evaluate(unsigned dimensions, float u, float v) {
    const auto& maps = dimensions == 1 ? curves_ : surfaces_;
    const auto ready = [](const Map& m) { return m.on && !m.points.empty() && m.filled == m.points.size(); };
    const Vec color = s_.color, normal = s_.normal, tex = s_.tex;
    const float index = s_.index;
    if (ready(maps[2])) {
        const Vec c = maps[2].at(u, v);
        if (indexed()) s_.index = c[0];
        else set_color(c);
    }
    if (ready(maps[1])) s_.tex = maps[1].at(u, v);
    if (ready(maps[3])) s_.normal = maps[3].at(u, v);
    if (ready(maps[0])) {
        Vec along_u, along_v;
        const Vec p = maps[0].at(u, v, &along_u, &along_v);
        if (dimensions == 2 && s_.auto_normal) {
            const Vec &a = along_u, &b = along_v;
            std::array<float, 3> n{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length > 0) s_.normal = {n[0] / length, n[1] / length, n[2] / length, 0};
        }
        vertex(p[0], p[1], p[2], p[3]);
    }
    if (ready(maps[2]) && !indexed()) set_color(color);
    s_.normal = normal, s_.tex = tex, s_.index = index;
}

// ---- The accumulation buffer ----

void VeniceGl::accumulate(u32 what, float value) {
    if (mode_ != 0x1C00) return;
    auto& sums = planes_->accumulation;
    if (sums.empty()) sums.resize(planes_->window.size());
    target_changed();
    if (planes_->gpu) {
        const int bottom = VenicePlanes::kHeight - window_y_;
        if (what == 0x100 || what == 0x101) planes_->host(number_of(read_plane()), bottom - y2_, bottom - y1_, false);
        if (what == 0x102) to_host(y1_, y2_);
    }
    const auto& source = read_plane();
    for (int y = y1_; y < y2_; ++y)
        for (int x = x1_; x < x2_; ++x) {
            const auto at = place_of(x, y);
            if (!at || !owns(*at)) continue;
            auto& sum = sums[*at];
            switch (what) {
                case 0x100: case 0x101: {
                    const Vec c = unpack_color(source[*at]);
                    for (unsigned i = 0; i < 4; ++i) sum[i] = (what == 0x100 ? sum[i] : 0) + c[i] * value;
                    break;
                }
                case 0x102: {
                    Vec c;
                    for (unsigned i = 0; i < 4; ++i) c[i] = sum[i] * value;
                    for (unsigned t = 0; t < target_count_; ++t) {
                        u32& pixel = (*targets_[t])[*at];
                        pixel = (pixel & ~s_.color_mask) | (pack_color(c.data()) & s_.color_mask);
                    }
                    break;
                }
                case 0x103: for (float& v : sum) v *= value; break;
                case 0x104: for (float& v : sum) v += value; break;
                case 0: sum = s_.clear_accumulation; break;
                default: break;
            }
            if (what != 0x102) for (float& v : sum) v = std::clamp(v, -1.0f, 1.0f);
        }
    ++planes_->changes;
}

// ---- Smooth edges: how much of a pixel is covered goes into alpha ----

void VeniceGl::smooth_point(const Vertex& v, const Vec& color) {
    const float radius = std::max(s_.point_size, 1.0f) / 2;
    if (!spans_begin()) to_host(static_cast<int>(std::floor(v.y - radius - 1)), static_cast<int>(v.y + radius + 1) + 1);
    for (int y = static_cast<int>(std::floor(v.y - radius - 1)); y <= static_cast<int>(v.y + radius + 1); ++y)
        for (int x = static_cast<int>(std::floor(v.x - radius - 1)); x <= static_cast<int>(v.x + radius + 1); ++x) {
            const float covered = std::min(radius + 0.5f - std::hypot(static_cast<float>(x) + 0.5f - v.x, static_cast<float>(y) + 0.5f - v.y), 1.0f);
            if (covered <= 0) continue;
            Vec c = color;
            c[3] *= covered;
            fragment(x, y, v.z, c.data(), std::abs(v.eye[2]));
        }
    spans_end();
}

// The color at every pixel comes from shade(t, color), with t from 0 at a to 1 at b.
void VeniceGl::smooth_segment(const Vertex& a, const Vertex& b, const std::function<void(float, float*)>& shade) {
    const float dx = b.x - a.x, dy = b.y - a.y, length = std::hypot(dx, dy);
    if (length <= 0) return;
    const float ux = dx / length, uy = dy / length, half = std::max(s_.line_width, 1.0f) / 2;
    const bool steep = std::abs(dy) > std::abs(dx);
    const float reach = (half + 1) / std::max(std::abs(steep ? uy : ux), 0.5f);
    const float from = steep ? a.y : a.x, to = steep ? b.y : b.x;
    if (!spans_begin()) to_host(static_cast<int>(std::floor(std::min(a.y, b.y) - reach)) - 2, static_cast<int>(std::max(a.y, b.y) + reach) + 3);
    const int step = to >= from ? 1 : -1;
    const int first = static_cast<int>(std::floor(from)) - step, last = static_cast<int>(std::floor(to)) + 2 * step;
    for (int at = first; at != last; at += step) {
        const float along = std::abs(static_cast<float>(at) + 0.5f - from), t = std::clamp(along / std::abs(to - from), 0.0f, 1.0f);
        const unsigned dash = stipple_at_ + static_cast<unsigned>(along);
        if (s_.stipple_lines && !(s_.line_pattern >> (dash / std::max(1u, s_.line_factor) & 15) & 1)) continue;
        const float middle = steep ? a.x + dx * t : a.y + dy * t;
        for (int other = static_cast<int>(std::floor(middle - reach)); other <= static_cast<int>(middle + reach); ++other) {
            const int x = steep ? other : at, y = steep ? at : other;
            const float px = static_cast<float>(x) + 0.5f - a.x, py = static_cast<float>(y) + 0.5f - a.y;
            const float forward = px * ux + py * uy, sideways = std::abs(px * uy - py * ux);
            const float covered = std::clamp(half + 0.5f - sideways, 0.0f, 1.0f) * std::clamp(std::min(forward, length - forward) + 0.5f, 0.0f, 1.0f);
            if (covered <= 0) continue;
            float c[4];
            const float exact = std::clamp(forward / length, 0.0f, 1.0f);
            shade(exact, c);
            c[3] *= covered;
            fragment(x, y, a.z + (b.z - a.z) * exact, c, std::abs(a.eye[2] + (b.eye[2] - a.eye[2]) * exact));
        }
    }
    spans_end();
    stipple_at_ += static_cast<unsigned>(std::abs(to - from));
}

// A convex polygon in window coordinates, whole, so that no inner edges show.
void VeniceGl::smooth_polygon(std::span<const Vertex> v, float offset) {
    target_changed();
    const std::size_t n = v.size();
    float left = v[0].x, right = left, low = v[0].y, high = low;
    for (const Vertex& p : v) left = std::min(left, p.x), right = std::max(right, p.x), low = std::min(low, p.y), high = std::max(high, p.y);
    float area = 0;
    for (std::size_t i = 0; i < n; ++i) area += v[i].x * v[(i + 1) % n].y - v[(i + 1) % n].x * v[i].y;
    const float side = area > 0 ? 1.0f : -1.0f;
    const auto cross = [](const Vertex& a, const Vertex& b, float x, float y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
    const auto cell = [](float at) { return static_cast<int>(std::floor(std::clamp(at, -8192.0f, 8192.0f))); };
    // The corner weights at a point, from the triangle of the fan that holds it, or is next to it
    struct Weights { std::size_t corner = 1; float a = 1, b = 0, c = 0; };
    const auto weigh = [&](float x, float y) {
        Weights best;
        float least = -INFINITY;
        for (std::size_t i = 1; i + 1 < n; ++i) {
            const float whole = cross(v[0], v[i], v[i + 1].x, v[i + 1].y);
            if (whole == 0) continue;
            const float b = cross(v[i + 1], v[0], x, y) / whole, c = cross(v[0], v[i], x, y) / whole, a = 1 - b - c;
            if (const float inside = std::min({a, b, c}); inside > least) least = inside, best = {i, a, b, c};
        }
        return best;
    };
    const bool with_texture = textured();
    const auto coordinates = [&](float x, float y) {
        const Weights w = weigh(x, y);
        std::array<float, 4> t;
        for (unsigned i = 0; i < 4; ++i) t[i] = v[0].tex[i] * v[0].q * w.a + v[w.corner].tex[i] * v[w.corner].q * w.b + v[w.corner + 1].tex[i] * v[w.corner + 1].q * w.c;
        return std::array<float, 3>{t[0] / t[3], t[1] / t[3], t[2] / t[3]};
    };
    if (!spans_begin()) to_host(cell(low), cell(high) + 1);
    for (int y = std::max(y1_, cell(low)); y < std::min(y2_, cell(high) + 1); ++y)
        for (int x = std::max(x1_, cell(left)); x < std::min(x2_, cell(right) + 1); ++x) {
            if (s_.stipple_polygons && !(s_.polygon_pattern[static_cast<std::size_t>(y & 31)] >> (31 - (x & 31)) & 1)) continue;
            int covered = 0;  // of 4 by 4 places
            for (int k = 0; k < 16; ++k) {
                const float sx = static_cast<float>(x) + (static_cast<float>(k & 3) + 0.5f) / 4, sy = static_cast<float>(y) + (static_cast<float>(k >> 2) + 0.5f) / 4;
                bool in = true;
                for (std::size_t i = 0; i < n && in; ++i) in = cross(v[i], v[(i + 1) % n], sx, sy) * side >= 0;
                covered += in;
            }
            if (covered == 0) continue;
            const float cx = static_cast<float>(x) + 0.5f, cy = static_cast<float>(y) + 0.5f;
            const Weights w = weigh(cx, cy);
            const Vertex &a = v[0], &b = v[w.corner], &c = v[w.corner + 1];
            float color[4];
            for (unsigned i = 0; i < 4; ++i) color[i] = std::clamp(a.color[i] * w.a + b.color[i] * w.b + c.color[i] * w.c, 0.0f, indexed() ? 4095.0f : 1.0f);
            if (with_texture) {
                const auto here = coordinates(cx, cy), next = coordinates(cx + 1, cy), above = coordinates(cx, cy + 1);
                const float wide = static_cast<float>(texture_.images[0]->width), tall = static_cast<float>(texture_.images[0]->height);
                texture(here, std::max(std::hypot((next[0] - here[0]) * wide, (next[1] - here[1]) * tall), std::hypot((above[0] - here[0]) * wide, (above[1] - here[1]) * tall)), color);
            }
            color[3] *= static_cast<float>(covered) / 16;
            fragment(x, y, a.z * w.a + b.z * w.b + c.z * w.c + offset, color, std::abs(a.eye[2] * w.a + b.eye[2] * w.b + c.eye[2] * w.c));
        }
    spans_end();
}

// ---- Commands ----

bool VeniceGl::mode_command(u32 cmd, std::span<const u32> w) {
    if (w.empty()) return false;
    const auto n = w.size();
    const auto fail = [&](u32 error) { if (error_ == 0) error_ = error; };
    const auto points = [&](u32 count) {  // the next point of a map
        if (filling_ && filling_->filled < filling_->points.size() && n >= count) {
            Vec& p = filling_->points[filling_->filled++];
            p = {0, 0, 0, 1};
            for (u32 i = 0; i < count; ++i) p[i] = real(w[i]);
        }
        return true;
    };
    switch (cmd) {
        case 0x0B0:  // draw, select or feed back
            if (mode_ == kSelect) send_hit();
            mode_ = w[0];
            hits_ = 0;
            hit_ = false;
            return true;
        case 0x1B9: feedback_ = w[0]; return true;
        case 0x179:
            if (mode_ == kFeedback && to_program) to_program(std::array<u32, 2>{bits(1792.0f), w[0]});
            return true;
        case 0x1CF: case 0x04F: case 0x0F6: case 0x08F:  // the names: none, push, replace, pop
            if (mode_ != kSelect) return true;
            send_hit();
            if (cmd == 0x1CF) names_.clear();
            else if (cmd == 0x04F) names_.size() < 64 ? names_.push_back(w[0]) : fail(0x503);
            else if (names_.empty() && iris_.on && cmd == 0x0F6) names_.push_back(w[0]);  // (OpenGL wants a name to be there)
            else if (names_.empty()) fail(cmd == 0x0F6 ? 0x502 : 0x504);
            else if (cmd == 0x0F6) names_.back() = w[0];
            else names_.pop_back();
            return true;

        // A map: what it gives (vertex, texture coordinates, colour, normal), components, orders and ranges; its points follow
        case 0x1F7: case 0x1A1: {
            const bool surface = cmd == 0x1A1;
            if (n < (surface ? 8u : 5u) || w[0] > 3) return true;
            Map& m = (surface ? surfaces_ : curves_)[w[0]];
            const u32 across = w[2], along = surface ? w[3] : 1;
            if (across - 1 >= 64 || along - 1 >= 64) return true;
            const std::size_t at = surface ? 4 : 3;
            m.on = true;
            m.orders = {across, along};
            m.range = {real(w[at]), real(w[at + 1]), surface ? real(w[at + 2]) : 0, surface ? real(w[at + 3]) : 1};
            m.points.assign(std::size_t{across} * along, Vec{0, 0, 0, 1});
            m.filled = 0;
            filling_ = &m;
            return true;
        }
        case 0x183: return points(1);
        case 0x1BB: return points(2);
        case 0x1DA: return points(3);
        case 0x1C8: return points(4);
        case 0x0FB:
            if (n >= 2 && w[1] < 4) (w[0] == 1 ? curves_ : surfaces_)[w[1]].on = false;
            return true;
        case 0x083: evaluate(1, real(w[0]), 0); return true;
        case 0x014:
            if (n >= 2) evaluate(2, real(w[0]), real(w[1]));
            return true;

        case 0x1FB:
            if (n >= 2) accumulate(w[0], real(w[1]));
            return true;
        default: return false;
    }
}

}  // namespace vb::ip19
