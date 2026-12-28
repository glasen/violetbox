// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice_gl.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace sg::ip19 {

namespace {

constexpr VeniceGl::Matrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

float f(u32 v) { return std::bit_cast<float>(v); }
u32 bits(float v) { return std::bit_cast<u32>(v); }
float integer(u32 v) { return static_cast<float>(static_cast<s32>(v)); }
float byte(u32 v) { return static_cast<float>(v & 0xFF) / 255.0f; }
float signed_byte(u32 v) { return (2.0f * static_cast<float>(static_cast<s8>(v)) + 1.0f) / 255.0f; }
float word16(u32 v) { return static_cast<float>(v & 0xFFFF) / 65535.0f; }
float signed_word16(u32 v) { return (2.0f * static_cast<float>(static_cast<s16>(v)) + 1.0f) / 65535.0f; }
float word32(u32 v) { return static_cast<float>(static_cast<double>(v) / 4294967295.0); }
float signed_word32(u32 v) { return static_cast<float>((2.0 * static_cast<s32>(v) + 1.0) / 4294967295.0); }

template <typename T>
bool compare(u32 func, T a, T b) {
    switch (func & 7) {
        case 0: return false;
        case 1: return a < b;
        case 2: return a == b;
        case 3: return a <= b;
        case 4: return a > b;
        case 5: return a != b;
        case 6: return a >= b;
        default: return true;
    }
}

std::array<float, 3> unit(std::array<float, 3> v) {
    const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (n > 0) for (float& x : v) x /= n;
    return v;
}

u32 pack(const float* c) {
    u32 v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= static_cast<u32>(std::clamp(c[i], 0.0f, 1.0f) * 255.0f + 0.5f) << 8 * i;
    return v;
}

VeniceGl::Vec unpack(u32 v) { return {byte(v), byte(v >> 8), byte(v >> 16), byte(v >> 24)}; }

u32 logic(u32 op, u32 s, u32 d) {
    switch (op & 15) {
        case 0: return 0;
        case 1: return s & d;
        case 2: return s & ~d;
        case 3: return s;
        case 4: return ~s & d;
        case 5: return d;
        case 6: return s ^ d;
        case 7: return s | d;
        case 8: return ~(s | d);
        case 9: return ~(s ^ d);
        case 10: return ~d;
        case 11: return s | ~d;
        case 12: return ~s;
        case 13: return ~s | d;
        case 14: return ~(s & d);
        default: return ~0u;
    }
}

VeniceGl::Vec factor(u32 which, const VeniceGl::Vec& s, const VeniceGl::Vec& d, const VeniceGl::Vec& constant) {
    const auto minus = [](const VeniceGl::Vec& v) { return VeniceGl::Vec{1 - v[0], 1 - v[1], 1 - v[2], 1 - v[3]}; };
    const auto all = [](float v) { return VeniceGl::Vec{v, v, v, v}; };
    switch (which) {
        case 0: return all(0);
        case 0x300: return s;
        case 0x301: return minus(s);
        case 0x302: return all(s[3]);
        case 0x303: return all(1 - s[3]);
        case 0x304: return all(d[3]);
        case 0x305: return all(1 - d[3]);
        case 0x306: return d;
        case 0x307: return minus(d);
        case 0x308: { const float m = std::min(s[3], 1 - d[3]); return {m, m, m, 1}; }
        case 0x8001: return constant;
        case 0x8002: return minus(constant);
        case 0x8003: return all(constant[3]);
        case 0x8004: return all(1 - constant[3]);
        default: return all(1);
    }
}

}  // namespace

VenicePlanes::VenicePlanes()
    : color{std::vector<u32>(kWidth * kHeight), std::vector<u32>(kWidth * kHeight)},
      depth(kWidth * kHeight, 1.0f), stencil(kWidth * kHeight), window(kWidth * kHeight) {}

VeniceGl::VeniceGl(VenicePlanes& planes, std::function<void(std::span<const u32>)> answer) : planes_(planes), answer_(std::move(answer)) {
    for (auto& stack : matrices_) stack.push_back(kIdentity);
    s_.lights[0].diffuse = s_.lights[0].specular = {1, 1, 1, 1};
    s_.polygon_pattern.fill(~0u);
}

void VeniceGl::set_window(int x, int y, int w, int h, u32 id) {
    window_x_ = x, window_y_ = y, window_w_ = w, window_h_ = h, window_id_ = id;
    limits_changed();
}

void VeniceGl::limits_changed() {
    x1_ = std::max(0, -window_x_);
    y1_ = std::max(0, -window_y_);
    x2_ = std::min(window_w_, VenicePlanes::kWidth - window_x_);
    y2_ = std::min(window_h_, VenicePlanes::kHeight - window_y_);
    if (s_.scissor_on) {
        x1_ = std::max(x1_, s_.scissor[0]);
        y1_ = std::max(y1_, s_.scissor[1]);
        x2_ = std::min(x2_, s_.scissor[0] + s_.scissor[2]);
        y2_ = std::min(y2_, s_.scissor[1] + s_.scissor[3]);
    }
}

void VeniceGl::target_changed() {
    const unsigned front = planes_.shown[window_id_ & 0xFF] & 1;
    target_count_ = 0;
    switch (s_.draw_buffer) {
        case 0: break;
        case 0x400: case 0x402: case 0x404: case 0x406: targets_[target_count_++] = &planes_.color[front]; break;
        case 0x408: case 0x407:
            targets_[0] = &planes_.color[0];
            targets_[1] = &planes_.color[1];
            target_count_ = 2;
            break;
        default: targets_[target_count_++] = &planes_.color[front ^ 1]; break;
    }
}

VeniceGl::Matrix& VeniceGl::matrix() { return matrices_[std::clamp(s_.matrix_mode, 1u, 3u) - 1].back(); }

void VeniceGl::multiply(const Matrix& m) {
    Matrix& a = matrix();
    Matrix r;
    for (unsigned c = 0; c < 4; ++c)
        for (unsigned i = 0; i < 4; ++i) r[c * 4 + i] = a[i] * m[c * 4] + a[4 + i] * m[c * 4 + 1] + a[8 + i] * m[c * 4 + 2] + a[12 + i] * m[c * 4 + 3];
    a = r;
    normal_stale_ = true;
}

void VeniceGl::enable(u32 what, bool on) {
    switch (what) {
        case 0x0B20: break;  // line smoothing
        case 0x0B24: s_.stipple_lines = on; break;
        case 0x0B42: s_.stipple_polygons = on; break;
        case 0x0B44: s_.cull = on; break;
        case 0x0B50: s_.lighting = on; break;
        case 0x0B57:
            s_.color_material = on;
            if (on) set_color(s_.color);
            break;
        case 0x0B60: s_.fog = on; break;
        case 0x0B71: s_.depth_test = on; break;
        case 0x0B90: s_.stencil_test = on; break;
        case 0x0BA1: s_.normalize = on; break;
        case 0x0BC0: s_.alpha_test = on; break;
        case 0x0BD0: s_.dither = on; break;
        case 0x0BE2: s_.blend = on; break;
        case 0x0BF1: s_.logic = on; break;
        case 0x0C11:
            s_.scissor_on = on;
            limits_changed();
            break;
        case 0x8037: s_.offset_on = on; break;
        default:
            if (what >= 0x3000 && what < 0x3006) s_.clip_enabled = on ? s_.clip_enabled | 1u << (what & 7) : s_.clip_enabled & ~(1u << (what & 7));
            if (what >= 0x4000 && what < 0x4008) s_.lights[what & 7].on = on;
            break;
    }
}

bool VeniceGl::enabled(u32 what) const {
    switch (what) {
        case 0x0B24: return s_.stipple_lines;
        case 0x0B42: return s_.stipple_polygons;
        case 0x0B44: return s_.cull;
        case 0x0B50: return s_.lighting;
        case 0x0B57: return s_.color_material;
        case 0x0B60: return s_.fog;
        case 0x0B71: return s_.depth_test;
        case 0x0B90: return s_.stencil_test;
        case 0x0BA1: return s_.normalize;
        case 0x0BC0: return s_.alpha_test;
        case 0x0BD0: return s_.dither;
        case 0x0BE2: return s_.blend;
        case 0x0BF1: return s_.logic;
        case 0x0C11: return s_.scissor_on;
        case 0x8037: return s_.offset_on;
        default:
            if (what >= 0x3000 && what < 0x3006) return s_.clip_enabled >> (what & 7) & 1;
            if (what >= 0x4000 && what < 0x4008) return s_.lights[what & 7].on;
            return false;
    }
}

void VeniceGl::get(u32 what) {
    std::array<u32, 18> out{};  // the values start at the second word
    const auto ints = [&](std::initializer_list<u32> v) { std::copy(v.begin(), v.end(), out.begin() + 1); };
    const auto floats = [&](std::span<const float> v) { for (std::size_t i = 0; i < v.size() && i < 16; ++i) out[1 + i] = bits(v[i]); };
    const auto doubles = [&](std::initializer_list<double> v) {  // low half first
        unsigned i = 1;
        for (const double d : v) {
            const u64 b = std::bit_cast<u64>(d);
            out[i++] = static_cast<u32>(b);
            out[i++] = static_cast<u32>(b >> 32);
        }
    };
    const auto one = [&](float v) { out[1] = bits(v); };
    switch (what) {
        case 0x0B11: one(s_.point_size); break;
        case 0x0B21: one(s_.line_width); break;
        case 0x0C20: one(s_.clear_index); break;
        case 0x0C21: ints({s_.index_mask}); break;
        case 0x0B25: ints({s_.line_pattern}); break;
        case 0x0B26: ints({s_.line_factor}); break;
        case 0x0B40: ints({s_.polygon_mode[0], s_.polygon_mode[1]}); break;
        case 0x0B45: ints({s_.cull_face}); break;
        case 0x0B46: ints({s_.front_face}); break;
        case 0x0B51: ints({s_.local_viewer}); break;
        case 0x0B52: ints({s_.two_sided}); break;
        case 0x0B53: floats(s_.scene_ambient); break;
        case 0x0B54: ints({s_.smooth ? 0x1D01u : 0x1D00u}); break;
        case 0x0B55: ints({s_.color_material_face}); break;
        case 0x0B56: ints({s_.color_material_mode}); break;
        case 0x0B62: one(s_.fog_density); break;
        case 0x0B63: one(s_.fog_start); break;
        case 0x0B64: one(s_.fog_end); break;
        case 0x0B65: ints({s_.fog_mode}); break;
        case 0x0B66: floats(s_.fog_color); break;
        case 0x0B70: doubles({s_.near, s_.far}); break;
        case 0x0B72: ints({s_.depth_write}); break;
        case 0x0B73: doubles({s_.clear_depth}); break;
        case 0x0B74: ints({0x200 + s_.depth_func}); break;
        case 0x0B91: ints({s_.clear_stencil}); break;
        case 0x0B92: ints({0x200 + s_.stencil_func}); break;
        case 0x0B93: ints({s_.stencil_mask}); break;
        case 0x0B94: ints({s_.stencil_ops[0]}); break;
        case 0x0B95: ints({s_.stencil_ops[1]}); break;
        case 0x0B96: ints({s_.stencil_ops[2]}); break;
        case 0x0B97: ints({s_.stencil_ref}); break;
        case 0x0B98: ints({s_.stencil_write}); break;
        case 0x0BA0: ints({s_.matrix_mode == 1 ? 0x1701u : s_.matrix_mode == 3 ? 0x1702u : 0x1700u}); break;
        case 0x0BA2: floats(s_.viewport); break;
        case 0x0BA3: ints({static_cast<u32>(matrices_[1].size())}); break;
        case 0x0BA4: ints({static_cast<u32>(matrices_[0].size())}); break;
        case 0x0BA5: ints({static_cast<u32>(matrices_[2].size())}); break;
        case 0x0BA6: floats(matrices_[1].back()); break;
        case 0x0BA7: floats(matrices_[0].back()); break;
        case 0x0BA8: floats(matrices_[2].back()); break;
        case 0x0BB0: ints({static_cast<u32>(saved_.size())}); break;
        case 0x0BC1: ints({0x200 + s_.alpha_func}); break;
        case 0x0BC2: one(s_.alpha_ref); break;
        case 0x0BE0: ints({s_.blend_dest}); break;
        case 0x0BE1: ints({s_.blend_source}); break;
        case 0x0BF0: ints({s_.logic_op}); break;
        case 0x0C01: ints({s_.draw_buffer}); break;
        case 0x0C10:
            for (unsigned i = 0; i < 4; ++i) out[1 + i] = static_cast<u32>(s_.scissor[i]);
            break;
        case 0x0C22: floats(s_.clear_color); break;
        case 0x0C23:
            for (unsigned i = 0; i < 4; ++i) out[1 + i] = s_.color_mask >> 8 * i & 1;
            break;
        case 0x8005: floats(s_.blend_color); break;
        case 0x8009: ints({s_.blend_equation}); break;
        case 0x8038: one(s_.offset_factor); break;
        case 0x8039: one(s_.offset_bias); break;
        default: ints({enabled(what)}); break;
    }
    answer_(out);
}

void VeniceGl::restore(u32 groups, const State& old) {
    const auto copy = [&](auto... member) { ((s_.*member = old.*member), ...); };
    using S = State;
    if (groups & 0x1) copy(&S::index, &S::raster_index, &S::color, &S::normal, &S::tex, &S::raster, &S::raster_color, &S::raster_valid);
    if (groups & 0x2) copy(&S::point_size);
    if (groups & 0x4) copy(&S::line_width, &S::stipple_lines, &S::line_factor, &S::line_pattern);
    if (groups & 0x8) copy(&S::cull, &S::cull_face, &S::front_face, &S::polygon_mode, &S::stipple_polygons, &S::offset_on, &S::offset_factor, &S::offset_bias);
    if (groups & 0x10) copy(&S::polygon_pattern);
    if (groups & 0x40)
        copy(&S::lights, &S::materials, &S::scene_ambient, &S::local_viewer, &S::two_sided, &S::lighting, &S::color_material,
             &S::color_material_face, &S::color_material_mode, &S::smooth);
    if (groups & 0x80) copy(&S::fog, &S::fog_mode, &S::fog_density, &S::fog_start, &S::fog_end, &S::fog_color);
    if (groups & 0x100) copy(&S::depth_test, &S::depth_func, &S::depth_write, &S::clear_depth);
    if (groups & 0x400)
        copy(&S::stencil_test, &S::stencil_func, &S::stencil_ref, &S::stencil_mask, &S::stencil_write, &S::stencil_ops, &S::clear_stencil);
    if (groups & 0x800) copy(&S::viewport, &S::near, &S::far);
    if (groups & 0x1000) copy(&S::matrix_mode, &S::normalize, &S::clip_enabled, &S::clip_planes);
    if (groups & 0x4000)
        copy(&S::alpha_test, &S::alpha_func, &S::alpha_ref, &S::blend, &S::blend_source, &S::blend_dest, &S::blend_equation, &S::blend_color,
             &S::logic, &S::logic_op, &S::dither, &S::color_mask, &S::draw_buffer, &S::clear_color,
             &S::clear_index, &S::index_mask);
    if (groups & 0x80000) copy(&S::scissor, &S::scissor_on);
    if (groups & 0x2000) {
        std::array<bool, 8> lit;
        for (unsigned i = 0; i < 8; ++i) lit[i] = old.lights[i].on;
        copy(&S::alpha_test, &S::blend, &S::clip_enabled, &S::color_material, &S::cull, &S::depth_test, &S::dither, &S::fog, &S::lighting,
             &S::stipple_lines, &S::logic, &S::normalize, &S::stipple_polygons, &S::scissor_on, &S::stencil_test, &S::offset_on);
        for (unsigned i = 0; i < 8; ++i) s_.lights[i].on = lit[i];
    }
    limits_changed();
}

void VeniceGl::light_parameter(std::span<const u32> w, bool integers) {
    if (w.size() < 3) return;
    Light& l = s_.lights[w[0] & 7];
    Vec v{};
    const bool color = w[1] < 0x1203;
    for (std::size_t i = 0; i < 4 && i + 2 < w.size(); ++i) v[i] = !integers ? f(w[2 + i]) : color ? signed_word32(w[2 + i]) : integer(w[2 + i]);
    switch (w[1]) {
        case 0x1200: l.ambient = v; break;
        case 0x1201: l.diffuse = v; break;
        case 0x1202: l.specular = v; break;
        case 0x1203: l.position = times(matrices_[1].back(), v); break;
        case 0x1204: {
            v[3] = 0;
            l.direction = times(matrices_[1].back(), v);
            break;
        }
        case 0x1205: l.exponent = v[0]; break;
        case 0x1206: l.cutoff = v[0]; break;
        case 0x1207: case 0x1208: case 0x1209: l.attenuation[w[1] - 0x1207] = v[0]; break;
        default: break;
    }
}

void VeniceGl::material_parameter(std::span<const u32> w, bool integers) {
    if (w.size() < 3) return;
    Vec v{};
    for (std::size_t i = 0; i < 4 && i + 2 < w.size(); ++i) v[i] = !integers ? f(w[2 + i]) : w[1] == 0x1601 ? integer(w[2 + i]) : signed_word32(w[2 + i]);
    for (unsigned side = 0; side < 2; ++side) {
        if (w[0] != 0x408 && w[0] != 0x404 + side) continue;
        Material& m = s_.materials[side];
        switch (w[1]) {
            case 0x1200: m.ambient = v; break;
            case 0x1201: m.diffuse = v; break;
            case 0x1202: m.specular = v; break;
            case 0x1600: m.emission = v; break;
            case 0x1601: m.shininess = v[0]; break;
            case 0x1602: m.ambient = m.diffuse = v; break;
            default: break;
        }
    }
}

void VeniceGl::set_color(const Vec& c) {
    s_.color = c;
    if (!s_.color_material) return;
    const std::array<u32, 6> w{s_.color_material_face, s_.color_material_mode, bits(c[0]), bits(c[1]), bits(c[2]), bits(c[3])};
    material_parameter(w, false);
}

VeniceGl::Vec VeniceGl::light(const Vec& eye, const std::array<float, 3>& n, const Material& m) const {
    Vec c;
    for (unsigned i = 0; i < 3; ++i) c[i] = m.emission[i] + m.ambient[i] * s_.scene_ambient[i];
    c[3] = m.diffuse[3];
    for (const Light& l : s_.lights) {
        if (!l.on) continue;
        std::array<float, 3> to{l.position[0], l.position[1], l.position[2]};
        float strength = 1;
        if (l.position[3] != 0) {
            for (unsigned i = 0; i < 3; ++i) to[i] = to[i] / l.position[3] - eye[i];
            const float d2 = to[0] * to[0] + to[1] * to[1] + to[2] * to[2];
            strength = 1 / (l.attenuation[0] + l.attenuation[1] * std::sqrt(d2) + l.attenuation[2] * d2);
        }
        to = unit(to);
        if (l.cutoff != 180) {
            const auto axis = unit({l.direction[0], l.direction[1], l.direction[2]});
            const float along = -(to[0] * axis[0] + to[1] * axis[1] + to[2] * axis[2]);
            if (along < std::cos(l.cutoff * 3.14159265f / 180)) strength = 0;
            else if (l.exponent != 0) strength *= std::pow(along, l.exponent);
        }
        if (strength == 0) continue;
        const float facing = n[0] * to[0] + n[1] * to[1] + n[2] * to[2];
        float shine = 0;
        if (facing > 0) {
            std::array<float, 3> half = to;
            if (s_.local_viewer) {
                const auto viewer = unit({-eye[0], -eye[1], -eye[2]});
                for (unsigned i = 0; i < 3; ++i) half[i] += viewer[i];
            } else {
                half[2] += 1;
            }
            half = unit(half);
            const float at = std::max(0.0f, n[0] * half[0] + n[1] * half[1] + n[2] * half[2]);
            shine = m.shininess == 0 ? 1.0f : at > 0 ? std::pow(at, m.shininess) : 0.0f;
        }
        for (unsigned i = 0; i < 3; ++i)
            c[i] += strength * (m.ambient[i] * l.ambient[i] + std::max(0.0f, facing) * m.diffuse[i] * l.diffuse[i] + shine * m.specular[i] * l.specular[i]);
    }
    for (float& x : c) x = std::clamp(x, 0.0f, 1.0f);
    return c;
}

VeniceGl::Vertex VeniceGl::transform(const Vec& object) {
    Vertex v;
    const Matrix& m = matrices_[1].back();
    v.eye = times(m, object);
    v.clip = times(matrices_[0].back(), v.eye);
    v.tex = times(matrices_[2].back(), s_.tex);
    if (!s_.lighting || indexed()) {
        v.color = v.back = indexed() ? Vec{s_.index, 0, 0, 1} : s_.color;
        return v;
    }
    if (normal_stale_) {  // the inverse transpose of the upper left part
        const auto minor = [&](unsigned a, unsigned b, unsigned c, unsigned d) { return m[a] * m[d] - m[b] * m[c]; };
        normal_matrix_ = {minor(5, 6, 9, 10), minor(8, 10, 4, 6), minor(4, 5, 8, 9), minor(2, 1, 10, 9), minor(0, 2, 8, 10),
                          minor(1, 0, 9, 8), minor(1, 2, 5, 6), minor(2, 0, 6, 4), minor(0, 1, 4, 5)};
        const float det = m[0] * normal_matrix_[0] + m[1] * normal_matrix_[1] + m[2] * normal_matrix_[2];
        if (det != 0) for (float& x : normal_matrix_) x /= det;
        normal_stale_ = false;
    }
    const auto& k = normal_matrix_;
    const Vec& o = s_.normal;
    std::array<float, 3> n{k[0] * o[0] + k[3] * o[1] + k[6] * o[2], k[1] * o[0] + k[4] * o[1] + k[7] * o[2], k[2] * o[0] + k[5] * o[1] + k[8] * o[2]};
    if (s_.normalize) n = unit(n);
    v.color = light(v.eye, n, s_.materials[0]);
    if (s_.two_sided) v.back = light(v.eye, {-n[0], -n[1], -n[2]}, s_.materials[1]);
    else v.back = v.color;
    return v;
}

void VeniceGl::to_window(Vertex& v) const {
    v.q = v.clip[3] != 0 ? 1 / v.clip[3] : 1;
    v.x = s_.viewport[0] + (v.clip[0] * v.q + 1) * s_.viewport[2] * 0.5f;
    v.y = s_.viewport[1] + (v.clip[1] * v.q + 1) * s_.viewport[3] * 0.5f;
    v.z = s_.near + (v.clip[2] * v.q + 1) * (s_.far - s_.near) * 0.5f;
}

void VeniceGl::vertex(float x, float y, float z, float w) {
    if (primitive_ < 0) return;
    const Vertex v = transform({x, y, z, w});
    const unsigned n = count_++;
    switch (primitive_) {
        case 0: point(v); return;
        case 1:
            if (n & 1) stipple_at_ = 0, line(kept_[0], v), kept_.clear();
            else kept_.assign(1, v);
            return;
        case 2: case 3:
            if (n == 0) first_ = v, stipple_at_ = 0;
            else line(kept_[0], v);
            kept_.assign(1, v);
            return;
        case 4:
            kept_.push_back(v);
            if (kept_.size() == 3) polygon(kept_.data(), 3, 7, v), kept_.clear();
            return;
        case 5:
            kept_.push_back(v);
            if (kept_.size() == 3) {
                if (n & 1) std::swap(kept_[0], kept_[1]);
                polygon(kept_.data(), 3, 7, v);
                if (n & 1) std::swap(kept_[0], kept_[1]);
                kept_.erase(kept_.begin());
            }
            return;
        case 6:
            kept_.push_back(v);
            if (kept_.size() == 3) polygon(kept_.data(), 3, 7, v), kept_.erase(kept_.begin() + 1);
            return;
        case 7:
            kept_.push_back(v);
            if (kept_.size() == 4) polygon(kept_.data(), 4, 15, v), kept_.clear();
            return;
        case 8:
            kept_.push_back(v);
            if (kept_.size() == 4) {
                const std::array<Vertex, 4> quad{kept_[0], kept_[1], kept_[3], kept_[2]};
                polygon(quad.data(), 4, 15, v);
                kept_.erase(kept_.begin(), kept_.begin() + 2);
            }
            return;
        default: kept_.push_back(v); return;
    }
}

void VeniceGl::end() {
    if (primitive_ == 2 && count_ > 1) line(kept_[0], first_);
    if (primitive_ == 9 && kept_.size() > 2) polygon(kept_.data(), static_cast<unsigned>(kept_.size()), ~0u, kept_[0]);
    kept_.clear();
    primitive_ = -1;
    ++planes_.changes;
}

namespace {

// How far inside a clipping plane a point is: six of the view volume, then the program's own.
float inside(unsigned plane, const VeniceGl::Vec& c, const VeniceGl::Vec& eye, const std::array<VeniceGl::Vec, 6>& own) {
    if (plane < 6) return plane & 1 ? c[3] - c[plane >> 1] : c[3] + c[plane >> 1];
    const VeniceGl::Vec& p = own[plane - 6];
    return p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2] + p[3] * eye[3];
}

template <typename V>
V between(const V& a, const V& b, float t) {
    V r = a;
    for (unsigned i = 0; i < 4; ++i) {
        r.clip[i] += (b.clip[i] - a.clip[i]) * t;
        r.eye[i] += (b.eye[i] - a.eye[i]) * t;
        r.color[i] += (b.color[i] - a.color[i]) * t;
        r.back[i] += (b.back[i] - a.back[i]) * t;
        r.tex[i] += (b.tex[i] - a.tex[i]) * t;
    }
    return r;
}

}  // namespace

void VeniceGl::polygon(const Vertex* v, unsigned n, u32 edges, const Vertex& flat) {
    std::vector<Vertex> in(v, v + n), out;
    if (!s_.smooth) for (Vertex& x : in) x.color = flat.color, x.back = flat.back;
    std::vector<bool> edge(n), edge_out;
    for (unsigned i = 0; i < n; ++i) edge[i] = i > 31 || (edges >> i & 1);  // from this vertex to the next
    const u32 planes = 0x3F | s_.clip_enabled << 6;
    for (unsigned p = 0; p < 12; ++p) {
        if (!(planes >> p & 1)) continue;
        bool cut = false;
        for (const Vertex& x : in) cut |= inside(p, x.clip, x.eye, s_.clip_planes) < 0;
        if (!cut) continue;
        out.clear();
        edge_out.clear();
        for (std::size_t i = 0; i < in.size(); ++i) {
            const std::size_t j = i + 1 == in.size() ? 0 : i + 1;
            const float a = inside(p, in[i].clip, in[i].eye, s_.clip_planes), b = inside(p, in[j].clip, in[j].eye, s_.clip_planes);
            if (a >= 0) out.push_back(in[i]), edge_out.push_back(edge[i]);
            if ((a >= 0) != (b >= 0)) out.push_back(between(in[i], in[j], a / (a - b))), edge_out.push_back(a < 0 && edge[i]);
        }
        in.swap(out);
        edge.swap(edge_out);
        if (in.size() < 3) return;
    }
    for (Vertex& x : in) to_window(x);
    float area = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        const Vertex &a = in[i], &b = in[i + 1 == in.size() ? 0 : i + 1];
        area += a.x * b.y - b.x * a.y;
    }
    if (area == 0) return;
    const bool back = (area > 0) == (s_.front_face == 0x900);
    if (s_.cull && (s_.cull_face == 0x408 || (s_.cull_face == 0x405) == back)) return;
    if (back && s_.two_sided) for (Vertex& x : in) x.color = x.back;
    const u32 mode = s_.polygon_mode[back];
    if (mode == 0x1B00) {
        for (std::size_t i = 0; i < in.size(); ++i) if (edge[i]) point(in[i]);
        return;
    }
    if (mode == 0x1B01) {
        stipple_at_ = 0;
        for (std::size_t i = 0; i < in.size(); ++i) if (edge[i]) segment(in[i], in[i + 1 == in.size() ? 0 : i + 1]);
        return;
    }
    float offset = 0;
    if (s_.offset_on) {
        const Vertex &a = in[0], &b = in[1], &c = in[2];
        const float d = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
        if (d != 0) {
            const float zx = ((b.z - a.z) * (c.y - a.y) - (c.z - a.z) * (b.y - a.y)) / d, zy = ((c.z - a.z) * (b.x - a.x) - (b.z - a.z) * (c.x - a.x)) / d;
            offset = s_.offset_factor * std::max(std::abs(zx), std::abs(zy));
        }
        offset += s_.offset_bias;
    }
    for (std::size_t i = 2; i < in.size(); ++i) triangle(in[0], in[i - 1], in[i], offset);
}

void VeniceGl::line(Vertex a, Vertex b) {
    if (!s_.smooth) a.color = b.color;
    const u32 planes = 0x3F | s_.clip_enabled << 6;
    for (unsigned p = 0; p < 12; ++p) {
        if (!(planes >> p & 1)) continue;
        const float x = inside(p, a.clip, a.eye, s_.clip_planes), y = inside(p, b.clip, b.eye, s_.clip_planes);
        if (x < 0 && y < 0) return;
        if (x < 0) a = between(a, b, x / (x - y));
        else if (y < 0) b = between(b, a, y / (y - x));
    }
    to_window(a);
    to_window(b);
    segment(a, b);
}

void VeniceGl::point(Vertex v) {
    const u32 planes = 0x3F | s_.clip_enabled << 6;
    for (unsigned p = 0; p < 12; ++p) if ((planes >> p & 1) && inside(p, v.clip, v.eye, s_.clip_planes) < 0) return;
    to_window(v);
    target_changed();
    const int size = std::max(1, static_cast<int>(s_.point_size + 0.5f));
    const int x = static_cast<int>(std::floor(v.x - (size - 1) * 0.5f)), y = static_cast<int>(std::floor(v.y - (size - 1) * 0.5f));
    for (int j = 0; j < size; ++j) for (int i = 0; i < size; ++i) fragment(x + i, y + j, v.z, v.color.data(), std::abs(v.eye[2]));
}

void VeniceGl::segment(const Vertex& a, const Vertex& b) {
    target_changed();
    const float dx = b.x - a.x, dy = b.y - a.y;
    const bool steep = std::abs(dy) > std::abs(dx);
    const float length = steep ? std::abs(dy) : std::abs(dx);
    const int width = std::max(1, static_cast<int>(s_.line_width + 0.5f));
    // Pixel centres along the major axis from the first end up to, not with, the last
    const float from = steep ? a.y : a.x, to = steep ? b.y : b.x;
    const int step = to >= from ? 1 : -1;
    const int first = static_cast<int>(step > 0 ? std::ceil(from - 0.5f) : std::floor(from - 0.5f));
    const int last = static_cast<int>(step > 0 ? std::ceil(to - 0.5f) : std::floor(to - 0.5f));
    for (int at = first; at != last; at += step, ++stipple_at_) {
        if (s_.stipple_lines && !(s_.line_pattern >> (stipple_at_ / std::max(1u, s_.line_factor) & 15) & 1)) continue;
        const float t = length > 0 ? std::clamp(std::abs(static_cast<float>(at) + 0.5f - from) / length, 0.0f, 1.0f) : 0;
        const float across = steep ? a.x + dx * t : a.y + dy * t;
        const int other = static_cast<int>(std::floor(across - (width - 1) * 0.5f));
        const float z = a.z + (b.z - a.z) * t, eye = std::abs(a.eye[2] + (b.eye[2] - a.eye[2]) * t);
        float c[4];
        for (unsigned i = 0; i < 4; ++i) c[i] = a.color[i] + (b.color[i] - a.color[i]) * t;
        for (int i = 0; i < width; ++i) steep ? fragment(other + i, at, z, c, eye) : fragment(at, other + i, z, c, eye);
    }
}

void VeniceGl::triangle(const Vertex& a, const Vertex& b0, const Vertex& c0, float offset) {
    target_changed();
    // Work with corners on a grid of 1/16 pixel, so that neighbours share edges exactly.
    const auto grid = [](float v) { return static_cast<s64>(std::lround(std::clamp(v, -32768.0f, 32767.0f) * 16)); };
    const Vertex *b = &b0, *c = &c0;
    s64 ax = grid(a.x), ay = grid(a.y), bx = grid(b->x), by = grid(b->y), cx = grid(c->x), cy = grid(c->y);
    s64 area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
    if (area == 0) return;
    if (area < 0) {
        std::swap(b, c);
        std::swap(bx, cx);
        std::swap(by, cy);
        area = -area;
    }
    const int x1 = std::max(x1_, static_cast<int>(std::min({ax, bx, cx}) >> 4)), x2 = std::min(x2_, static_cast<int>(std::max({ax, bx, cx}) >> 4) + 1);
    const int y1 = std::max(y1_, static_cast<int>(std::min({ay, by, cy}) >> 4)), y2 = std::min(y2_, static_cast<int>(std::max({ay, by, cy}) >> 4) + 1);
    if (x1 >= x2 || y1 >= y2) return;
    struct Edge { s64 dx, dy, at; };
    const s64 px = x1 * 16 + 8, py = y1 * 16 + 8;
    const auto edge = [&](s64 x, s64 y, s64 u, s64 v) {  // positive on the left of (x, y) to (u, v)
        Edge e{-(v - y) * 16, (u - x) * 16, (u - x) * (py - y) - (v - y) * (px - x)};
        if (!(v < y || (v == y && u < x))) --e.at;  // pixels exactly on it belong to one side
        return e;
    };
    Edge ea = edge(bx, by, cx, cy), eb = edge(cx, cy, ax, ay), ec = edge(ax, ay, bx, by);
    const float scale = 1 / static_cast<float>(area);
    const bool plain = a.color == b->color && a.color == c->color;
    for (int y = y1; y < y2; ++y) {
        s64 wa = ea.at, wb = eb.at, wc = ec.at;
        const u32 pattern = s_.stipple_polygons ? s_.polygon_pattern[y & 31] : ~0u;
        for (int x = x1; x < x2; ++x, wa += ea.dx, wb += eb.dx, wc += ec.dx) {
            if ((wa | wb | wc) < 0) continue;
            if (!(pattern >> (31 - (x & 31)) & 1)) continue;
            const float u = static_cast<float>(wb) * scale, v = static_cast<float>(wc) * scale;
            const float z = a.z + (b->z - a.z) * u + (c->z - a.z) * v + offset;
            float color[4] = {a.color[0], a.color[1], a.color[2], a.color[3]};
            if (!plain) for (unsigned i = 0; i < 4; ++i) color[i] += (b->color[i] - a.color[i]) * u + (c->color[i] - a.color[i]) * v;
            const float eye = s_.fog ? std::abs(a.eye[2] + (b->eye[2] - a.eye[2]) * u + (c->eye[2] - a.eye[2]) * v) : 0;
            fragment(x, y, z, color, eye);
        }
        ea.at += ea.dy, eb.at += eb.dy, ec.at += ec.dy;
    }
}

void VeniceGl::fragment(int x, int y, float z, const float* given, float distance) {
    if (x < x1_ || x >= x2_ || y < y1_ || y >= y2_) return;
    const std::size_t at = static_cast<std::size_t>(VenicePlanes::kHeight - 1 - (window_y_ + y)) * VenicePlanes::kWidth + static_cast<std::size_t>(window_x_ + x);
    if (planes_.window[at] != (window_id_ & 0xFF)) return;
    Vec c{given[0], given[1], given[2], given[3]};
    if (s_.fog) {
        float k = 1;
        if (s_.fog_mode == 0x2601) k = s_.fog_end != s_.fog_start ? (s_.fog_end - distance) / (s_.fog_end - s_.fog_start) : 1;
        else if (s_.fog_mode == 0x801) k = std::exp(-s_.fog_density * s_.fog_density * distance * distance);
        else k = std::exp(-s_.fog_density * distance);
        k = std::clamp(k, 0.0f, 1.0f);
        for (unsigned i = 0; i < 3; ++i) c[i] = c[i] * k + s_.fog_color[i] * (1 - k);
    }
    if (s_.alpha_test && !compare(s_.alpha_func, c[3], s_.alpha_ref)) return;
    z = std::clamp(z, 0.0f, 1.0f);
    const bool nearer = !s_.depth_test || compare(s_.depth_func, z, planes_.depth[at]);
    if (s_.stencil_test) {
        u8& value = planes_.stencil[at];
        const bool pass = compare(s_.stencil_func, s_.stencil_ref & s_.stencil_mask & 0xFF, value & s_.stencil_mask & 0xFF);
        u8 next = value;
        switch (s_.stencil_ops[!pass ? 0 : !nearer ? 1 : 2]) {
            case 0: next = 0; break;
            case 0x1E01: next = static_cast<u8>(s_.stencil_ref); break;
            case 0x1E02: next = value == 0xFF ? value : static_cast<u8>(value + 1); break;
            case 0x1E03: next = value == 0 ? value : static_cast<u8>(value - 1); break;
            case 0x150A: next = static_cast<u8>(~value); break;
            default: break;
        }
        value = static_cast<u8>((value & ~s_.stencil_write) | (next & s_.stencil_write));
        if (!pass) return;
    }
    if (!nearer) return;
    if (s_.depth_test && s_.depth_write) planes_.depth[at] = z;
    for (unsigned t = 0; t < target_count_; ++t) {
        u32& pixel = (*targets_[t])[at];
        u32 out;
        if (indexed()) {
            out = static_cast<u32>(static_cast<s32>(c[0])) & 0xFFF;
            if (s_.logic) out = logic(s_.logic_op, out, pixel) & 0xFFF;
            pixel = (pixel & ~s_.index_mask) | (out & s_.index_mask);
            continue;
        }
        if (s_.blend) {
            for (float& v : c) v = std::clamp(v, 0.0f, 1.0f);
            const Vec d = unpack(pixel);
            Vec r{};
            if (s_.blend_equation == 0x8007) {
                for (unsigned i = 0; i < 4; ++i) r[i] = std::min(c[i], d[i]);
            } else if (s_.blend_equation == 0x8008) {
                for (unsigned i = 0; i < 4; ++i) r[i] = std::max(c[i], d[i]);
            } else {
                const Vec fs = factor(s_.blend_source, c, d, s_.blend_color), fd = factor(s_.blend_dest, c, d, s_.blend_color);
                const float cs = s_.blend_equation == 0x800B ? -1.0f : 1.0f, cd = s_.blend_equation == 0x800A ? -1.0f : 1.0f;
                for (unsigned i = 0; i < 4; ++i) r[i] = cs * c[i] * fs[i] + cd * d[i] * fd[i];
            }
            out = pack(r.data());
        } else {
            out = pack(c.data());
            if (s_.logic) out = logic(s_.logic_op, out, pixel);
        }
        pixel = (pixel & ~s_.color_mask) | (out & s_.color_mask);
    }
}

void VeniceGl::clear(u32 mask) {
    target_changed();
    const u32 color = indexed() ? static_cast<u32>(static_cast<s32>(s_.clear_index)) & 0xFFF : pack(s_.clear_color.data());
    const u32 writable = indexed() ? s_.index_mask : s_.color_mask;
    for (int y = y1_; y < y2_; ++y) {
        const std::size_t row = static_cast<std::size_t>(VenicePlanes::kHeight - 1 - (window_y_ + y)) * VenicePlanes::kWidth + static_cast<std::size_t>(window_x_);
        for (int x = x1_; x < x2_; ++x) {
            const std::size_t at = row + static_cast<std::size_t>(x);
            if (planes_.window[at] != (window_id_ & 0xFF)) continue;
            if (mask & 0x4000) for (unsigned t = 0; t < target_count_; ++t) {
                u32& p = (*targets_[t])[at];
                p = (p & ~writable) | (color & writable);
            }
            if ((mask & 0x100) && s_.depth_write) planes_.depth[at] = s_.clear_depth;
            if (mask & 0x400) planes_.stencil[at] = static_cast<u8>((planes_.stencil[at] & ~s_.stencil_write) | (s_.clear_stencil & s_.stencil_write));
        }
    }
    ++planes_.changes;
}

void VeniceGl::raster_position(const Vec& object) {
    Vertex v = transform(object);
    s_.raster_valid = true;
    for (unsigned p = 0; p < 12; ++p) if (((0x3F | s_.clip_enabled << 6) >> p & 1) && inside(p, v.clip, v.eye, s_.clip_planes) < 0) s_.raster_valid = false;
    to_window(v);
    s_.raster = {v.x, v.y, v.z, v.clip[3]};
    s_.raster_color = s_.color;
    s_.raster_index = s_.index;
    if (!indexed()) s_.raster_color = v.color;
}

void VeniceGl::bitmap(std::span<const u32> rows) {
    if (!s_.raster_valid) return;
    target_changed();
    const Vec color = indexed() ? Vec{s_.raster_index, 0, 0, 1} : s_.raster_color;
    const int x = static_cast<int>(std::floor(s_.raster[0] + tile_[2])), y = static_cast<int>(std::floor(s_.raster[1] + tile_[3]));
    for (int j = 0; j < static_cast<int>(tile_[1]) && (j + 1) * row_words_ <= static_cast<int>(rows.size()); ++j) {
        const std::size_t r = static_cast<std::size_t>(j * row_words_);
        const u64 row = (static_cast<u64>(rows[r]) << 32 | (row_words_ == 2 ? rows[r + 1] : 0)) << row_skip_;
        for (int i = 0; i < static_cast<int>(tile_[0]) && i < 32; ++i)
            if (row << i >> 63) fragment(x + i, y + j, s_.raster[2], color.data(), 0);
    }
    ++planes_.changes;
}

bool VeniceGl::data(std::span<const u32> words) {
    switch (wants_) {
        case Wants::Bitmap: bitmap(words); return true;
        case Wants::Stipple:
            for (std::size_t i = 0; i < words.size() && i < 32; ++i) s_.polygon_pattern[i] = words[i];
            return true;
        default: return false;
    }
}

bool VeniceGl::command(u32 cmd, std::span<const u32> w) {
    const auto at = [&](std::size_t i) { return i < w.size() ? w[i] : 0; };
    const auto real = [&](std::size_t i) { return i < w.size() ? f(w[i]) : 0.0f; };
    wants_ = Wants::Nothing;
    if (cmd >= 0x00A && cmd <= 0x013) {
        primitive_ = static_cast<int>(cmd - 0x00A);
        count_ = 0;
        kept_.clear();
        return true;
    }
    switch (cmd) {
        case 0x007: end(); break;
        case 0x001: vertex(real(0), real(1), 0, 1); break;
        case 0x002: vertex(real(0), real(1), real(2), 1); break;
        case 0x048: vertex(real(0), real(1), real(2), real(3)); break;
        case 0x041: vertex(integer(at(0)), integer(at(1)), 0, 1); break;
        case 0x042: vertex(integer(at(0)), integer(at(1)), integer(at(2)), 1); break;
        case 0x088: vertex(integer(at(0)), integer(at(1)), integer(at(2)), integer(at(3))); break;

        case 0x07E: set_color({real(0), real(1), real(2), 1}); break;
        case 0x0BD: set_color({real(0), real(1), real(2), real(3)}); break;
        case 0x0FE: set_color({byte(at(0)), byte(at(1)), byte(at(2)), 1}); break;
        case 0x075: set_color({byte(at(0)), byte(at(1)), byte(at(2)), byte(at(3))}); break;
        case 0x0BE: set_color({signed_byte(at(0)), signed_byte(at(1)), signed_byte(at(2)), 1}); break;
        case 0x0FD: set_color({signed_byte(at(0)), signed_byte(at(1)), signed_byte(at(2)), signed_byte(at(3))}); break;
        case 0x0BC: set_color({word16(at(0)), word16(at(1)), word16(at(2)), 1}); break;
        case 0x07D: set_color({word16(at(0)), word16(at(1)), word16(at(2)), word16(at(3))}); break;
        case 0x07C: set_color({signed_word16(at(0)), signed_word16(at(1)), signed_word16(at(2)), 1}); break;
        case 0x03D: set_color({signed_word16(at(0)), signed_word16(at(1)), signed_word16(at(2)), signed_word16(at(3))}); break;
        case 0x03C: set_color({word32(at(0)), word32(at(1)), word32(at(2)), 1}); break;
        case 0x0F5: set_color({word32(at(0)), word32(at(1)), word32(at(2)), word32(at(3))}); break;
        case 0x0F4: set_color({signed_word32(at(0)), signed_word32(at(1)), signed_word32(at(2)), 1}); break;
        case 0x0B5: set_color({signed_word32(at(0)), signed_word32(at(1)), signed_word32(at(2)), signed_word32(at(3))}); break;

        case 0x003: s_.index = integer(at(0)); break;
        case 0x043: s_.index = real(0); break;

        case 0x0FC: s_.normal = {real(0), real(1), real(2), 0}; break;
        case 0x034: s_.normal = {signed_byte(at(0)), signed_byte(at(1)), signed_byte(at(2)), 0}; break;
        case 0x0DB: s_.normal = {signed_word16(at(0)), signed_word16(at(1)), signed_word16(at(2)), 0}; break;
        case 0x03E: s_.normal = {signed_word32(at(0)), signed_word32(at(1)), signed_word32(at(2)), 0}; break;

        case 0x0F3: s_.tex = {real(0), 0, 0, 1}; break;
        case 0x005: s_.tex = {real(0), real(1), 0, 1}; break;
        case 0x019: s_.tex = {real(0), real(1), real(2), 1}; break;
        case 0x05C: s_.tex = {real(0), real(1), real(2), real(3)}; break;
        case 0x04A: s_.tex = {integer(at(0)), 0, 0, 1}; break;
        case 0x045: s_.tex = {integer(at(0)), integer(at(1)), 0, 1}; break;
        case 0x09C: s_.tex = {integer(at(0)), integer(at(1)), integer(at(2)), integer(at(3))}; break;

        case 0x1B2: raster_position({real(0), real(1), 0, 1}); break;
        case 0x074: raster_position({real(0), real(1), real(2), 1}); break;
        case 0x1DC: raster_position({real(0), real(1), real(2), real(3)}); break;
        case 0x1F2: raster_position({integer(at(0)), integer(at(1)), 0, 1}); break;
        case 0x0B4: raster_position({integer(at(0)), integer(at(1)), integer(at(2)), 1}); break;
        case 0x0DD: raster_position({integer(at(0)), integer(at(1)), integer(at(2)), integer(at(3))}); break;

        case 0x135: case 0x13D: {
            const auto v = [&](std::size_t i) { return cmd == 0x135 ? real(i) : integer(at(i)); };
            command(0x013, std::array<u32, 1>{0});
            vertex(v(0), v(1), 0, 1);
            vertex(v(2), v(1), 0, 1);
            vertex(v(2), v(3), 0, 1);
            vertex(v(0), v(3), 0, 1);
            end();
            break;
        }

        case 0x092: s_.matrix_mode = at(0); break;
        case 0x168: case 0x1A8: {
            Matrix m;
            for (unsigned i = 0; i < 16; ++i) m[i] = real(i);
            if (cmd == 0x168) matrix() = m, normal_stale_ = true;
            else multiply(m);
            break;
        }
        case 0x1D3: {
            auto& stack = matrices_[std::clamp(s_.matrix_mode, 1u, 3u) - 1];
            if (stack.size() < 64) stack.push_back(stack.back());
            break;
        }
        case 0x10D: {
            auto& stack = matrices_[std::clamp(s_.matrix_mode, 1u, 3u) - 1];
            if (stack.size() > 1) stack.pop_back();
            normal_stale_ = true;
            break;
        }
        case 0x0DA: multiply({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, real(0), real(1), real(2), 1}); break;
        case 0x11B: multiply({real(0), 0, 0, 0, 0, real(1), 0, 0, 0, 0, real(2), 0, 0, 0, 0, 1}); break;
        case 0x1F5: {
            const auto [x, y, z] = unit({real(1), real(2), real(3)});
            const float angle = real(0) * 3.14159265358979f / 180, c = std::cos(angle), s = std::sin(angle), k = 1 - c;
            multiply({x * x * k + c, y * x * k + z * s, x * z * k - y * s, 0, x * y * k - z * s, y * y * k + c, y * z * k + x * s, 0,
                      x * z * k + y * s, y * z * k - x * s, z * z * k + c, 0, 0, 0, 0, 1});
            break;
        }

        case 0x071: enable(at(0), true); break;
        case 0x0B1: enable(at(0), false); break;
        case 0x035: for (unsigned i = 0; i < 4; ++i) s_.viewport[i] = integer(at(i)); break;
        case 0x0B2: s_.near = std::clamp(real(0), 0.0f, 1.0f), s_.far = std::clamp(real(1), 0.0f, 1.0f); break;
        case 0x09D:
            for (unsigned i = 0; i < 4; ++i) s_.scissor[i] = static_cast<s32>(at(i));
            limits_changed();
            break;
        case 0x109: s_.smooth = at(0) != 0; break;
        case 0x1F0: s_.cull_face = at(0); break;
        case 0x070: s_.front_face = at(0); break;
        case 0x072:
            if (at(0) != 0x405) s_.polygon_mode[0] = at(1);
            if (at(0) != 0x404) s_.polygon_mode[1] = at(1);
            break;
        case 0x0D7: s_.line_factor = std::clamp(at(0), 1u, 256u), s_.line_pattern = at(1); break;
        case 0x14C: s_.line_width = real(0); break;
        case 0x18C: s_.point_size = real(0); break;
        case 0x039: wants_ = Wants::Stipple; break;
        case 0x0F1: if (saved_.size() < 16) saved_.emplace_back(at(0), s_); break;
        case 0x031:
            if (saved_.empty()) break;
            restore(saved_.back().first, saved_.back().second);
            saved_.pop_back();
            break;

        case 0x009: s_.depth_func = at(0); break;
        case 0x1D2: s_.depth_write = at(0) != 0; break;
        case 0x1B1: s_.clear_depth = std::clamp(real(0), 0.0f, 1.0f); break;
        case 0x171: s_.clear_stencil = at(0); break;
        case 0x1C9: s_.stencil_write = at(0); break;
        case 0x13C: s_.stencil_func = at(0), s_.stencil_ref = at(1), s_.stencil_mask = at(2); break;
        case 0x134: s_.stencil_ops = {at(0), at(1), at(2)}; break;
        case 0x156: s_.alpha_func = at(0), s_.alpha_ref = std::clamp(real(1), 0.0f, 1.0f); break;
        case 0x172: s_.blend_source = at(0), s_.blend_dest = at(1); break;
        case 0x133: s_.blend_equation = at(0); break;
        case 0x15C: s_.blend_color = {real(0), real(1), real(2), real(3)}; break;
        case 0x1F6: s_.logic_op = at(0); break;
        case 0x17D:
            s_.color_mask = 0;
            for (unsigned i = 0; i < 4; ++i) if (at(i)) s_.color_mask |= 0xFFu << 8 * i;
            break;
        case 0x0F0: s_.draw_buffer = at(0); break;
        case 0x01E: if (at(0) == 0x4000) s_.clear_color = {real(1), real(2), real(3), real(4)};
            if (at(0) == 0x10000000) s_.clear_index = real(1);
            break;
        case 0x192: s_.index_mask = at(0); break;
        case 0x131: clear(at(0)); break;

        case 0x19F: light_parameter(w, false); break;
        case 0x1DF: light_parameter(w, true); break;
        case 0x01F: material_parameter(w, false); break;
        case 0x05F: material_parameter(w, true); break;
        case 0x05E: case 0x09E: {
            const auto v = [&](std::size_t i) { return cmd == 0x05E ? real(i) : at(0) == 0xB53 ? signed_word32(at(i)) : integer(at(i)); };
            if (at(0) == 0xB51) s_.local_viewer = v(1) != 0;
            if (at(0) == 0xB52) s_.two_sided = v(1) != 0;
            if (at(0) == 0xB53) s_.scene_ambient = {v(1), v(2), v(3), v(4)};
            break;
        }
        case 0x057:
            s_.color_material_face = at(0), s_.color_material_mode = at(1);
            set_color(s_.color);
            break;
        case 0x0DE: case 0x137: {
            const auto v = [&](std::size_t i) { return cmd == 0x0DE ? real(i) : at(0) == 0xB66 ? signed_word32(at(i)) : integer(at(i)); };
            switch (at(0)) {
                case 0xB62: s_.fog_density = v(1); break;
                case 0xB63: s_.fog_start = v(1); break;
                case 0xB64: s_.fog_end = v(1); break;
                case 0xB65: s_.fog_mode = static_cast<u32>(v(1)); break;
                case 0xB66: s_.fog_color = {v(1), v(2), v(3), v(4)}; break;
                default: break;
            }
            break;
        }
        case 0x19E: {  // the plane goes to eye coordinates with the inverse of the modelview matrix
            Matrix m = matrices_[1].back(), inverse = kIdentity;
            for (unsigned c = 0; c < 4; ++c) {
                unsigned best = c;
                for (unsigned r = c; r < 4; ++r) if (std::abs(m[c * 4 + r]) > std::abs(m[c * 4 + best])) best = r;
                if (m[c * 4 + best] == 0) break;
                for (unsigned k = 0; k < 4; ++k) std::swap(m[k * 4 + c], m[k * 4 + best]), std::swap(inverse[k * 4 + c], inverse[k * 4 + best]);
                const float d = m[c * 4 + c];
                for (unsigned k = 0; k < 4; ++k) m[k * 4 + c] /= d, inverse[k * 4 + c] /= d;
                for (unsigned r = 0; r < 4; ++r) {
                    const float t = m[c * 4 + r];
                    if (r != c) for (unsigned k = 0; k < 4; ++k) m[k * 4 + r] -= t * m[k * 4 + c], inverse[k * 4 + r] -= t * inverse[k * 4 + c];
                }
            }
            Vec p;
            for (unsigned c = 0; c < 4; ++c) p[c] = real(1) * inverse[c * 4] + real(2) * inverse[c * 4 + 1] + real(3) * inverse[c * 4 + 2] + real(4) * inverse[c * 4 + 3];
            if (at(0) - 0x3000 < 6) s_.clip_planes[at(0) - 0x3000] = p;
            break;
        }

        case 0x1F9: break;  // a bitmap begins; its pieces follow
        case 0x1BD: case 0x1A5:
            tile_ = {integer(at(0)), integer(at(1)), real(2), real(3)};
            row_words_ = at(6) == 0x38 ? 2 : 1;  // two when the first pixel is not at a byte's start
            row_skip_ = at(4) >> 16 & 31;
            wants_ = Wants::Bitmap;
            break;
        case 0x097: s_.raster[0] += real(0), s_.raster[1] += real(1); break;

        case 0x03A: get(at(0)); break;
        case 0x07A: answer_(std::array<u32, 2>{0, std::exchange(error_, 0)}); break;
        case 0x1F3: {
            std::array<u32, 29> out{};
            const auto put = [&](unsigned i, const Vec& v, unsigned n) { for (unsigned k = 0; k < n; ++k) out[1 + i + k] = bits(v[k]); };
            put(0, s_.color, 4);
            out[1 + 4] = bits(s_.index);
            out[1 + 16] = bits(s_.raster_index);
            put(5, s_.normal, 3);
            put(8, s_.tex, 4);
            put(12, s_.raster_color, 4);
            put(17, s_.tex, 4);
            put(21, s_.raster, 4);
            out[1 + 25] = bits(s_.raster_valid ? 1.0f : 0.0f);
            out[1 + 27] = bits(1.0f);
            answer_(out);
            break;
        }
        case 0x12B:  // the start of a program: about its visual
            s_.draw_buffer = at(3) ? 0x405 : 0x404;  // double buffered?
            break;
        case 0x0B3: if (error_ == 0) error_ = at(0); break;  // an error that the library found
        case 0x0B6: if (at(0)) answer_({}); break;  // wait until all is drawn
        case 0x053: case 0x04B: case 0x1FE: case 0x132: break;  // settings that change nothing here
        default: return false;
    }
    return true;
}

}  // namespace sg::ip19
