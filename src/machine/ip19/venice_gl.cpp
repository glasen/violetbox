// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice_gl.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "machine/ip19/venice_color.h"

namespace vb::ip19 {

namespace {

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

constexpr auto pack = pack_color;
constexpr auto unpack = unpack_color;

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
    : depth(kWidth * kHeight, 1.0f), stencil(kWidth * kHeight), owned_(kWidth * kHeight) {
    for (auto& c : color) c.resize(kWidth * kHeight);
    window = owned_;
}

VenicePlanes::VenicePlanes(VenicePlanes& windows)
    : depth(kWidth * kHeight, 1.0f), stencil(kWidth * kHeight), window(windows.window) {
    for (auto& c : color) c.resize(kWidth * kHeight);
    indexed.fill(true);
}

VeniceGl::VeniceGl(VenicePlanes& planes, std::function<void(std::span<const u32>)> answer) : planes_(&planes), window_planes_(&planes), answer_(std::move(answer)) {
    for (auto& stack : matrices_) stack.push_back(kIdentity);
    s_.lights[0].diffuse = s_.lights[0].specular = {1, 1, 1, 1};
    s_.polygon_pattern.fill(~0u);
}

void VeniceGl::set_window(VenicePlanes& planes, int x, int y, int w, int h, u32 id) {
    window_planes_ = &planes;
    choose_planes();
    window_x_ = x, window_y_ = y, window_w_ = w, window_h_ = h, window_id_ = id;
    limits_changed();
    card_stale_ = lights_stale_ = true;
}

// IRIS GL's draw modes: the window's own planes, or the popup or underlay planes in the same place. Only the first have samples.
void VeniceGl::choose_planes() {
    VenicePlanes* const other = !iris_.on ? nullptr : iris_.draw_mode == 0x20 ? window_planes_->popup : iris_.draw_mode == 0x80 ? window_planes_->underlay : nullptr;
    planes_ = other ? other : window_planes_;
    samples_ = other ? 0 : window_samples_;
    card_stale_ = true;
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

void VeniceGl::target_changed() {  // (often called, seldom with something new)
    // The constants from 0x400: front left, front right, back left, back right, front, back, left, right, all. Without stereo there are only left ones.
    static constexpr std::array<u8, 9> kWhich{1, 4, 2, 8, 5, 10, 3, 12, 15};  // a bit each for front left, back left, front right, back right
    u32 set = 0;
    if (iris_.on) set = iris_draws() ? iris_.buffers : 0;
    else if (s_.draw_buffer - 0x400 < kWhich.size()) {
        set = kWhich[s_.draw_buffer - 0x400] & (stereo_ ? 15u : 3u);
        if (planes_->shown[window_id_ & 0xFF] & 1) set = (set & 5) << 1 | (set >> 1 & 5);  // what is shown is the front
    }
    if (set == target_set_ && planes_ == target_planes_) return;
    target_set_ = set, target_planes_ = planes_;
    target_count_ = 0;
    for (unsigned i = 0; i < targets_.size(); ++i) if (set >> i & 1) targets_[target_count_++] = &planes_->color[i];
}

VeniceGl::Matrix& VeniceGl::matrix() { return matrices_[std::clamp(s_.matrix_mode, 1u, 4u) - 1].back(); }

VeniceGl::Matrix VeniceGl::product(const Matrix& a, const Matrix& m) {
    Matrix r;
    for (unsigned c = 0; c < 4; ++c)
        for (unsigned i = 0; i < 4; ++i) r[c * 4 + i] = a[i] * m[c * 4] + a[4 + i] * m[c * 4 + 1] + a[8 + i] * m[c * 4 + 2] + a[12 + i] * m[c * 4 + 3];
    return r;
}

void VeniceGl::multiply(const Matrix& m) {
    matrix() = product(matrix(), m);
    normal_stale_ = true;
}

void VeniceGl::enable(u32 what, bool on) {
    switch (what) {
        case 0x0B10: s_.smooth_points = on; break;
        case 0x0B20: s_.smooth_lines = on; break;
        case 0x0B41: s_.smooth_polygons = on; break;
        case 0x0D80: s_.auto_normal = on; break;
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
        case 0x8011: s_.filter = on; break;
        case 0x8012: s_.filter_parted = on; break;
        case 0x8024: s_.histogram = on; break;
        case 0x802E: s_.extremes = on; break;
        case 0x809D: s_.multisample = on; break;
        case 0x809E: s_.alpha_to_mask = on; break;
        case 0x809F: s_.alpha_to_one = on; break;
        case 0x80A0: s_.sample_mask = on; break;
        default:
            if (what >= 0x3000 && what < 0x3006) s_.clip_enabled = on ? s_.clip_enabled | 1u << (what & 7) : s_.clip_enabled & ~(1u << (what & 7));
            if (what >= 0x0C60 && what < 0x0C64) s_.generators[what & 3].on = on;
            if (what >= 0x4000 && what < 0x4008) s_.lights[what & 7].on = on;
            break;
    }
}

bool VeniceGl::enabled(u32 what) const {
    switch (what) {
        case 0x0B10: return s_.smooth_points;
        case 0x0B20: return s_.smooth_lines;
        case 0x0B41: return s_.smooth_polygons;
        case 0x0D80: return s_.auto_normal;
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
        case 0x8011: return s_.filter;
        case 0x8012: return s_.filter_parted;
        case 0x8024: return s_.histogram;
        case 0x802E: return s_.extremes;
        case 0x809D: return s_.multisample;
        case 0x809E: return s_.alpha_to_mask;
        case 0x809F: return s_.alpha_to_one;
        case 0x80A0: return s_.sample_mask;
        default:
            if (what >= 0x3000 && what < 0x3006) return s_.clip_enabled >> (what & 7) & 1;
            if (what >= 0x0C60 && what < 0x0C64) return s_.generators[what & 3].on;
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
        case 0x0BA0: ints({s_.matrix_mode == 1 ? 0x1701u : s_.matrix_mode == 3 ? 0x1702u : s_.matrix_mode == 4 ? 0x1800u : 0x1700u}); break;
        case 0x0BA2: floats(s_.viewport); break;
        case 0x0BA3: ints({static_cast<u32>(matrices_[1].size())}); break;
        case 0x0BA4: ints({static_cast<u32>(matrices_[0].size())}); break;
        case 0x0BA5: ints({static_cast<u32>(matrices_[2].size())}); break;
        case 0x0BA6: floats(matrices_[1].back()); break;
        case 0x0BA7: floats(matrices_[0].back()); break;
        case 0x0BA8: floats(matrices_[2].back()); break;
        case 0x0BB0: ints({static_cast<u32>(saved_.size())}); break;
        case 0x80B1: floats(matrices_[3].back()); break;
        case 0x80B2: ints({static_cast<u32>(matrices_[3].size())}); break;
        case 0x0BC1: ints({0x200 + s_.alpha_func}); break;
        case 0x0BC2: one(s_.alpha_ref); break;
        case 0x0BE0: ints({s_.blend_dest}); break;
        case 0x0BE1: ints({s_.blend_source}); break;
        case 0x0BF0: ints({s_.logic_op}); break;
        case 0x0C01: ints({s_.draw_buffer}); break;
        case 0x0C02: ints({read_buffer_}); break;
        case 0x0C10:
            for (unsigned i = 0; i < 4; ++i) out[1 + i] = static_cast<u32>(s_.scissor[i]);
            break;
        case 0x0C22: floats(s_.clear_color); break;
        case 0x0B80: floats(s_.clear_accumulation); break;
        case 0x0C40: ints({mode_}); break;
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
    if (groups & 0x2) copy(&S::point_size, &S::smooth_points);
    if (groups & 0x4) copy(&S::line_width, &S::smooth_lines, &S::stipple_lines, &S::line_factor, &S::line_pattern);
    if (groups & 0x8) copy(&S::smooth_polygons, &S::cull, &S::cull_face, &S::front_face, &S::polygon_mode, &S::stipple_polygons, &S::offset_on, &S::offset_factor, &S::offset_bias);
    if (groups & 0x10) copy(&S::polygon_pattern);
    if (groups & 0x2020) copy(&S::filter, &S::filter_parted, &S::histogram, &S::extremes);
    if (groups & 0x20002000) copy(&S::multisample, &S::alpha_to_mask, &S::alpha_to_one, &S::sample_mask);
    if (groups & 0x20000000) copy(&S::mask_value, &S::mask_inverted, &S::sample_at);
    if (groups & 0x40)
        copy(&S::lights, &S::materials, &S::scene_ambient, &S::local_viewer, &S::two_sided, &S::lighting, &S::color_material,
             &S::color_material_face, &S::color_material_mode, &S::smooth);
    if (groups & 0x80) copy(&S::fog, &S::fog_mode, &S::fog_density, &S::fog_start, &S::fog_end, &S::fog_color);
    if (groups & 0x100) copy(&S::depth_test, &S::depth_func, &S::depth_write, &S::clear_depth);
    if (groups & 0x200) copy(&S::clear_accumulation);
    if (groups & 0x10000) copy(&S::auto_normal);
    if (groups & 0x400)
        copy(&S::stencil_test, &S::stencil_func, &S::stencil_ref, &S::stencil_mask, &S::stencil_write, &S::stencil_ops, &S::clear_stencil);
    if (groups & 0x800) copy(&S::viewport, &S::near, &S::far);
    if (groups & 0x1000) copy(&S::matrix_mode, &S::normalize, &S::clip_enabled, &S::clip_planes);
    if (groups & 0x4000)
        copy(&S::alpha_test, &S::alpha_func, &S::alpha_ref, &S::blend, &S::blend_source, &S::blend_dest, &S::blend_equation, &S::blend_color,
             &S::logic, &S::logic_op, &S::dither, &S::color_mask, &S::draw_buffer, &S::clear_color,
             &S::clear_index, &S::index_mask);
    if (groups & 0x40000) copy(&S::generators);
    if (groups & 0x80000) copy(&S::scissor, &S::scissor_on);
    if (groups & 0x2000) {
        std::array<bool, 8> lit;
        for (unsigned i = 0; i < 8; ++i) lit[i] = old.lights[i].on;
        copy(&S::alpha_test, &S::blend, &S::clip_enabled, &S::color_material, &S::cull, &S::depth_test, &S::dither, &S::fog, &S::lighting,
             &S::stipple_lines, &S::logic, &S::normalize, &S::stipple_polygons, &S::scissor_on, &S::stencil_test, &S::offset_on,
             &S::smooth_points, &S::smooth_lines, &S::smooth_polygons, &S::auto_normal);
        for (unsigned i = 0; i < 8; ++i) s_.lights[i].on = lit[i];
    }
    limits_changed();
}

VeniceGl::Matrix VeniceGl::inverse(Matrix m) {
    Matrix r = kIdentity;
    for (unsigned c = 0; c < 4; ++c) {
        unsigned best = c;
        for (unsigned i = c; i < 4; ++i) if (std::abs(m[c * 4 + i]) > std::abs(m[c * 4 + best])) best = i;
        if (m[c * 4 + best] == 0) break;
        for (unsigned k = 0; k < 4; ++k) std::swap(m[k * 4 + c], m[k * 4 + best]), std::swap(r[k * 4 + c], r[k * 4 + best]);
        const float d = m[c * 4 + c];
        for (unsigned k = 0; k < 4; ++k) m[k * 4 + c] /= d, r[k * 4 + c] /= d;
        for (unsigned i = 0; i < 4; ++i) {
            const float t = m[c * 4 + i];
            if (i != c) for (unsigned k = 0; k < 4; ++k) m[k * 4 + i] -= t * m[k * 4 + c], r[k * 4 + i] -= t * r[k * 4 + c];
        }
    }
    return r;
}

// Commands 126 (one image) and 12E (all levels): the levels' addresses and how to use them.
void VeniceGl::bind(std::span<const u32> w, bool levels) {
    if (w.size() < (levels ? 30 : 12)) return;
    const auto wraps = w.subspan(levels ? 8 : 5);
    const u32 size = w[levels ? 5 : 4], filter = w[levels ? 11 : 8], first = w[levels ? 12 : 9];
    texture_.on = true;
    texture_.levels = levels;
    texture_.min_filter = filter & 3;
    magnifier(filter);
    texture_.table_on = w[levels ? 1 : 0] & 0x30;
    texture_.clamp = {wraps[0] != 0, wraps[1] != 0, wraps[2] != 0};
    texture_.environment = w[levels ? 28 : 10];
    texture_.alpha_kept = w[levels ? 29 : 11] != 0;
    texture_.used = {f(w[levels ? 2 : 1]), f(w[levels ? 3 : 2])};
    texture_.images.clear();
    for (u32 i = 0; i <= (levels ? size >> 12 & 15 : 0) && i < 14; ++i) {  // the levels alternate between the banks
        const u32 at = levels ? (w[12 + i] & 0xFFFFF) | ((first ^ i << 20) & 0x100000) : first;
        const auto found = planes_->textures.find(at);
        if (found == planes_->textures.end()) break;
        texture_.images.push_back(found->second);
    }
    texture_.detail.reset();
    if (!levels || texture_.more != Texture::More::Detail) return;
    const auto found = planes_->textures.find((w[26] & 0xFFFFF) | (~first & 0x100000));  // in the other bank
    if (found != planes_->textures.end()) texture_.detail = found->second;
}

// How a texture is magnified: bits 2 to 6 say with what, 9 to 11 the size of the detail image's texels.
void VeniceGl::magnifier(u32 filter) {
    using More = Texture::More;
    texture_.more = filter & 0x10 ? More::Detail : filter & 0x08 ? More::Sharpen : More::Nothing;
    texture_.mag_linear = texture_.more != More::Nothing || (filter >> 2 & 1);
    texture_.more_color = (filter & 0x60) != 0x40, texture_.more_alpha = (filter & 0x60) != 0x20;
    texture_.detail_adds = filter & 4;
    texture_.detail_repeats = static_cast<float>(1u << (4 - std::min(filter >> 9 & 7, 4u)));
}

// Commands 1AF and 16F: 16 pairs of words with two values of 12 bits each. The upper eight pairs are for the first four halvings of
// a texel's size, from the end of each: the low half of the first word, its high half, then the second word. A value has eight bits
// and, in the lowest two of the others, its magnitude. The board scales the distance from the middle grey with a detail curve, and
// the distance to the next level with a sharpen curve.
void VeniceGl::curve(std::span<const u32> w, bool detail) {
    if (w.size() < 32) return;
    const auto value = [&](unsigned pair, unsigned level) {
        const u32 v = w[pair * 2 + level / 2] >> (level & 1) * 12;
        return static_cast<float>(static_cast<s8>(v >> 4)) * static_cast<float>(1u << (v & 3)) / 128;
    };
    Strengths& c = detail ? detail_ : sharpen_;
    for (unsigned i = 0; i < 32; ++i) c[i] = value(15 - i % 8, i / 8);
    c[32] = value(0, 3);
}

VeniceGl::Vec VeniceGl::sample(const VeniceTexels& image, const std::array<float, 3>& at, bool linear, const std::array<bool, 3>& clamps) const {
    const std::array<int, 3> size{image.width, image.height, image.depth};
    std::array<int, 3> x{}, next{};  // the nearest texels, and how much of the next ones
    std::array<float, 3> part{};
    const unsigned dimensions = image.depth > 1 ? 3 : 2;
    for (unsigned i = 0; i < dimensions; ++i) {
        const bool clamp = clamps[i];
        const auto wrap = [&](int v) { return clamp ? std::clamp(v, 0, size[i] - 1) : v & (size[i] - 1); };
        const float v = (clamp ? std::clamp(at[i], 0.0f, 1.0f) : at[i] - std::floor(at[i])) * static_cast<float>(size[i]);
        if (!linear) {
            x[i] = wrap(static_cast<int>(v));
            continue;
        }
        const float low = std::floor(v - 0.5f);
        x[i] = wrap(static_cast<int>(low)), next[i] = wrap(static_cast<int>(low) + 1), part[i] = v - 0.5f - low;
    }
    const auto texel = [&](int s, int t, int r) { return unpack(image.texels[static_cast<std::size_t>((r * size[1] + t) * size[0] + s)]); };
    if (!linear) return texel(x[0], x[1], x[2]);
    const auto slice = [&](int r) {
        const Vec a = texel(x[0], x[1], r), b = texel(next[0], x[1], r), c = texel(x[0], next[1], r), d = texel(next[0], next[1], r);
        Vec v;
        for (unsigned i = 0; i < 4; ++i) v[i] = (a[i] * (1 - part[0]) + b[i] * part[0]) * (1 - part[1]) + (c[i] * (1 - part[0]) + d[i] * part[0]) * part[1];
        return v;
    };
    Vec v = slice(x[2]);
    if (dimensions == 3) {
        const Vec far = slice(next[2]);
        for (unsigned i = 0; i < 4; ++i) v[i] += (far[i] - v[i]) * part[2];
    }
    return v;
}

void VeniceGl::texture(const std::array<float, 3>& at, float rho, float* color) const {
    if (texture_.images.empty() || !std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2])) return;
    Vec c;
    const auto& clamp = texture_.clamp;
    if (rho <= 1) {
        c = sample(*texture_.images[0], at, texture_.mag_linear, clamp);
        const bool sharpen = texture_.more == Texture::More::Sharpen && texture_.images.size() > 1, detail = texture_.more == Texture::More::Detail && texture_.detail;
        if (rho < 1 && (sharpen || detail)) {
            const float far = rho > 0 ? std::min(-std::log2(rho) * 8, 32.0f) : 32;
            const float strength = (sharpen ? sharpen_ : detail_)[static_cast<std::size_t>(far)];
            Vec other;
            if (sharpen) other = sample(*texture_.images[1], at, true, clamp);
            else {
                const std::array<float, 3> there{at[0] * static_cast<float>(texture_.images[0]->width) * texture_.detail_repeats / static_cast<float>(texture_.detail->width),
                                                 at[1] * static_cast<float>(texture_.images[0]->height) * texture_.detail_repeats / static_cast<float>(texture_.detail->height), 0};
                other = sample(*texture_.detail, there, true, {});
            }
            for (unsigned i = 0; i < 4; ++i) {
                if (!(i < 3 ? texture_.more_color : texture_.more_alpha)) continue;
                const float change = sharpen ? other[i] - c[i] : texture_.detail_adds ? other[i] - 0.5f : c[i] * (other[i] - 0.5f);
                c[i] = std::clamp(c[i] + strength * change, 0.0f, 1.0f);
            }
        }
    } else if (!texture_.levels) c = sample(*texture_.images[0], at, texture_.min_filter != 0, clamp);
    else {
        const float last = static_cast<float>(texture_.images.size() - 1), level = std::min(std::log2(rho), last);
        if (texture_.min_filter < 2) c = sample(*texture_.images[static_cast<std::size_t>(level + 0.5f)], at, texture_.min_filter == 1, clamp);
        else {
            const std::size_t low = static_cast<std::size_t>(level), high = std::min(low + 1, texture_.images.size() - 1);
            const float part = level - static_cast<float>(low);
            const Vec a = sample(*texture_.images[low], at, true, clamp), b = sample(*texture_.images[high], at, true, clamp);
            for (unsigned i = 0; i < 4; ++i) c[i] = a[i] + (b[i] - a[i]) * part;
        }
    }
    if (texture_.table_on && texture_.table)
        for (unsigned i = 0; i < 4; ++i) c[i] = unpack(texture_.table->texels[static_cast<std::size_t>(c[i] * 255 + 0.5f)])[i];
    const float alpha = texture_.alpha_kept ? 1 : c[3];
    switch (texture_.environment) {
        case 0x1C: for (unsigned i = 0; i < 3; ++i) color[i] = c[i]; return;  // DECAL with three components, and with four
        case 0x54: for (unsigned i = 0; i < 3; ++i) color[i] += (c[i] - color[i]) * c[3]; return;
        case 0x68: for (unsigned i = 0; i < 3; ++i) color[i] += (texture_.color[i] - color[i]) * c[i]; break;
        default: for (unsigned i = 0; i < 3; ++i) color[i] *= c[i]; break;
    }
    color[3] *= alpha;
}

void VeniceGl::generate(Vertex& v, const Vec& object, const std::array<float, 3>& n) {
    Vec c = s_.tex;
    for (unsigned i = 0; i < 4; ++i) {
        const auto& g = s_.generators[i];
        if (!g.on) continue;
        if (g.mode == 0x2402) {
            const auto u = unit({v.eye[0], v.eye[1], v.eye[2]});
            const float d = 2 * (n[0] * u[0] + n[1] * u[1] + n[2] * u[2]);
            const float x = u[0] - n[0] * d, y = u[1] - n[1] * d, z = u[2] - n[2] * d + 1, m = 2 * std::sqrt(x * x + y * y + z * z);
            c[i] = m > 0 ? (i == 0 ? x : y) / m + 0.5f : 0.5f;
        } else {
            const Vec &p = g.mode == 0x2401 ? g.object : g.eye, &at = g.mode == 0x2401 ? object : v.eye;
            c[i] = p[0] * at[0] + p[1] * at[1] + p[2] * at[2] + p[3] * at[3];
        }
    }
    v.tex = times(matrices_[2].back(), c);
    v.tex[0] *= texture_.used[0], v.tex[1] *= texture_.used[1];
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

void VeniceGl::prepare_lights() {
    lights_stale_ = false;
    lighting_stale_ = true;
    lamp_count_ = 0;
    for (const Light& l : s_.lights) {
        if (!l.on) continue;
        Lamp& lamp = lamps_[lamp_count_++];
        lamp.light = &l;
        lamp.to = unit({l.position[0], l.position[1], l.position[2]});
        lamp.half = unit({lamp.to[0], lamp.to[1], lamp.to[2] + 1});
        lamp.axis = unit({l.direction[0], l.direction[1], l.direction[2]});
        lamp.edge = std::cos(l.cutoff * 3.14159265f / 180);
    }
}

VeniceGl::Vec VeniceGl::light(const Vec& eye, const std::array<float, 3>& n, const Material& m) const {
    Vec c;
    for (unsigned i = 0; i < 3; ++i) c[i] = m.emission[i] + m.ambient[i] * s_.scene_ambient[i];
    c[3] = m.diffuse[3];
    for (unsigned lamp = 0; lamp < lamp_count_; ++lamp) {
        const Lamp& known = lamps_[lamp];
        const Light& l = *known.light;
        std::array<float, 3> to = known.to;
        float strength = 1;
        const bool near = l.position[3] != 0;
        if (near) {
            for (unsigned i = 0; i < 3; ++i) to[i] = l.position[i] / l.position[3] - eye[i];
            const float d2 = to[0] * to[0] + to[1] * to[1] + to[2] * to[2];
            strength = 1 / (l.attenuation[0] + l.attenuation[1] * std::sqrt(d2) + l.attenuation[2] * d2);
            to = unit(to);
        }
        if (l.cutoff != 180) {
            const float along = -(to[0] * known.axis[0] + to[1] * known.axis[1] + to[2] * known.axis[2]);
            if (along < known.edge) strength = 0;
            else if (l.exponent != 0) strength *= std::pow(along, l.exponent);
        }
        if (strength == 0) continue;
        const float facing = n[0] * to[0] + n[1] * to[1] + n[2] * to[2];
        float shine = 0;
        const bool shines = m.specular[0] * l.specular[0] != 0 || m.specular[1] * l.specular[1] != 0 || m.specular[2] * l.specular[2] != 0;
        if (facing > 0 && shines) {
            std::array<float, 3> half = known.half;
            if (s_.local_viewer) {
                const auto viewer = unit({-eye[0], -eye[1], -eye[2]});
                half = unit({to[0] + viewer[0], to[1] + viewer[1], to[2] + viewer[2]});
            } else if (near) {
                half = unit({to[0], to[1], to[2] + 1});
            }
            const float at = std::max(0.0f, n[0] * half[0] + n[1] * half[1] + n[2] * half[2]);
            shine = m.shininess == 0 ? 1.0f : at > 0 ? std::pow(at, m.shininess) : 0.0f;
        }
        for (unsigned i = 0; i < 3; ++i)
            c[i] += strength * (m.ambient[i] * l.ambient[i] + std::max(0.0f, facing) * m.diffuse[i] * l.diffuse[i] + shine * m.specular[i] * l.specular[i]);
    }
    for (float& x : c) x = std::clamp(x, 0.0f, 1.0f);
    return c;
}

namespace {

// How far inside a clipping plane a point is: six of the view volume, then the program's own.
float inside(unsigned plane, const VeniceGl::Vec& c, const VeniceGl::Vec& eye, const std::array<VeniceGl::Vec, 6>& own) {
    if (plane < 6) return plane & 1 ? c[3] - c[plane >> 1] : c[3] + c[plane >> 1];
    const VeniceGl::Vec& p = own[plane - 6];
    return p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2] + p[3] * eye[3];
}

}  // namespace

void VeniceGl::transform(const Vec& object, Vertex& v, bool with_texture) {
    if (lights_stale_) prepare_lights();
    v.eye = times(matrices_[1].back(), object);
    v.clip = times(matrices_[0].back(), v.eye);
    u32 outside = 0;
    for (unsigned i = 0; i < 3; ++i)
        outside |= (v.clip[3] + v.clip[i] < 0 ? 1u : 0) << 2 * i | (v.clip[3] - v.clip[i] < 0 ? 2u : 0) << 2 * i;
    for (u32 planes = s_.clip_enabled << 6; planes; planes &= planes - 1) {
        const unsigned p = static_cast<unsigned>(std::countr_zero(planes));
        if (inside(p, v.clip, v.eye, s_.clip_planes) < 0) outside |= 1u << p;
    }
    v.outside = outside;
    if (outside) v.x = v.y = v.z = 0, v.q = 1;
    else to_window(v);
    const bool generated = s_.generators[0].on || s_.generators[1].on || s_.generators[2].on || s_.generators[3].on;
    std::array<float, 3> n{};
    const bool shaded = lit();
    if ((shaded && !raw_) || (generated && with_texture)) n = eye_normal();
    if (with_texture) generate(v, object, n);
    else v.tex = {0, 0, 0, 1};
    v.raw = raw_;
    if (raw_) {
        v.color = s_.color, v.back = s_.normal, v.corner_batch = 0;
        return;
    }
    if (!shaded || indexed()) {
        v.color = v.back = indexed() ? Vec{s_.index, 0, 0, 1} : s_.color;
        if (iris_.on && s_.lighting && indexed()) v.color[0] = light_index(v.eye, eye_normal(), 0), v.back[0] = light_index(v.eye, eye_normal(), 1);
        if (iris_.cueing) cue(v);
        return;
    }
    v.color = light(v.eye, n, s_.materials[0]);
    if (s_.two_sided) v.back = light(v.eye, {-n[0], -n[1], -n[2]}, s_.materials[1]);
    else v.back = v.color;
}

bool VeniceGl::may_be_raw() const {
    const auto filled = [](u32 mode) { return mode != 0x1B00 && mode != 0x1B01; };
    return primitive_ >= 4 && primitive_ <= 8 && !iris_.on && mode_ == 0x1C00 && !everywhere_ && planes_->gpu && !indexed() &&
           filled(s_.polygon_mode[0]) && filled(s_.polygon_mode[1]) && (!s_.smooth_polygons || sampling());
}

VeniceGl::Vertex VeniceGl::settled(const Vertex& raw) {
    Vertex v = raw;
    if (!v.raw) return v;
    v.raw = false;
    if (!lit()) {
        v.back = v.color;
        return v;
    }
    if (lights_stale_) prepare_lights();
    const auto materials = s_.materials;
    const Vec color = s_.color, normal = std::exchange(s_.normal, v.back);
    if (s_.color_material) set_color(v.color);
    const auto n = eye_normal();
    v.color = light(v.eye, n, s_.materials[0]);
    v.back = s_.two_sided ? light(v.eye, {-n[0], -n[1], -n[2]}, s_.materials[1]) : v.color;
    s_.materials = materials, s_.color = color, s_.normal = normal;
    return v;
}

std::array<float, 3> VeniceGl::eye_normal() {
    const Matrix& m = matrices_[1].back();
    if (normal_stale_) {  // the inverse transpose of the upper left part
        const auto minor = [&](unsigned a, unsigned b, unsigned c, unsigned d) { return m[a] * m[d] - m[b] * m[c]; };
        normal_matrix_ = {minor(5, 6, 9, 10), minor(8, 10, 4, 6), minor(4, 5, 8, 9), minor(2, 1, 10, 9), minor(0, 2, 8, 10),
                          minor(1, 0, 9, 8), minor(1, 2, 5, 6), minor(2, 0, 6, 4), minor(0, 1, 4, 5)};
        const float det = m[0] * normal_matrix_[0] + m[1] * normal_matrix_[1] + m[2] * normal_matrix_[2];
        if (det != 0) for (float& x : normal_matrix_) x /= det;
        normal_stale_ = false;
        lighting_stale_ = true;
    }
    const auto& k = normal_matrix_;
    const Vec& o = s_.normal;
    std::array<float, 3> n{k[0] * o[0] + k[3] * o[1] + k[6] * o[2], k[1] * o[0] + k[4] * o[1] + k[7] * o[2], k[2] * o[0] + k[5] * o[1] + k[8] * o[2]};
    return s_.normalize ? unit(n) : n;
}

void VeniceGl::to_window(Vertex& v) const {
    v.q = v.clip[3] != 0 ? 1 / v.clip[3] : 1;
    v.x = s_.viewport[0] + (v.clip[0] * v.q + 1) * s_.viewport[2] * 0.5f;
    v.y = s_.viewport[1] + (v.clip[1] * v.q + 1) * s_.viewport[3] * 0.5f;
    v.z = s_.near + (v.clip[2] * v.q + 1) * (s_.far - s_.near) * 0.5f;
    if (iris_.on && !iris_.subpixel) v.x = std::floor(v.x) + 0.5f, v.y = std::floor(v.y) + 0.5f;
}

void VeniceGl::vertex(float x, float y, float z, float w) {
    if (primitive_ < 0) return;
    const bool with_texture = mode_ != 0x1C00 || textured();
    if (primitive_ > 8) return transform({x, y, z, w}, kept_.emplace_back(), with_texture);
    const unsigned n = count_++;
    Vertex& v = held(held_);
    transform({x, y, z, w}, v, with_texture);
    ++held_;
    const auto filled = [&](u32 edges, std::initializer_list<unsigned> corners) {
        std::array<const Vertex*, 4> p;
        unsigned count = 0;
        for (const unsigned i : corners) p[count++] = &held(i);
        polygon(std::span(p).first(count), edges, v);
    };
    // (The places change, not the vertices: this is where a strip goes on.)
    switch (primitive_) {
        case 0:
            held_ = 0;
            if (!v.outside) point(v);
            return;
        case 1:
            if (held_ == 2) stipple_at_ = 0, line(held(0), v), held_ = 0;
            return;
        case 2: case 3:
            if (n == 0) {
                first_ = v, stipple_at_ = 0;
                return;
            }
            line(held(0), v);
            std::swap(order_[0], order_[1]);
            held_ = 1;
            return;
        case 4:
            if (held_ == 3) filled(7, {0, 1, 2}), held_ = 0;
            return;
        case 5:
            if (held_ < 3) return;
            n & 1 ? filled(7, {1, 0, 2}) : filled(7, {0, 1, 2});
            std::rotate(order_.begin(), order_.begin() + 1, order_.begin() + 3);
            held_ = 2;
            return;
        case 6:
            if (held_ < 3) return;
            filled(7, {0, 1, 2});
            std::swap(order_[1], order_[2]);
            held_ = 2;
            return;
        case 7:
            if (held_ == 4) filled(15, {0, 1, 2, 3}), held_ = 0;
            return;
        default:
            if (held_ < 4) return;
            filled(15, {0, 1, 3, 2});
            std::swap(order_[0], order_[2]), std::swap(order_[1], order_[3]);
            held_ = 2;
            return;
    }
}

void VeniceGl::end() {
    if (primitive_ == 2 && count_ > 1) line(held(0), first_);
    if (primitive_ == 9 && kept_.size() > 3 && iris_.concave) iris_polygon();
    else if (primitive_ == 9 && kept_.size() > 2) polygon(kept_.data(), static_cast<unsigned>(kept_.size()), ~0u, kept_[0]);
    kept_.clear();
    held_ = 0;
    raw_ = false;
    primitive_ = -1;
    ++planes_->changes;
}

namespace {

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

float VeniceGl::polygon_offset(const Vertex& a, const Vertex& b, const Vertex& c) const {
    if (!s_.offset_on) return 0;
    float offset = 0;
    const float d = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (d != 0) {
        const float zx = ((b.z - a.z) * (c.y - a.y) - (c.z - a.z) * (b.y - a.y)) / d, zy = ((c.z - a.z) * (b.x - a.x) - (b.z - a.z) * (c.x - a.x)) / d;
        offset = s_.offset_factor * std::max(std::abs(zx), std::abs(zy));
    }
    return offset + s_.offset_bias;
}

// Filled polygons with no part outside need no copies of their vertices.
void VeniceGl::polygon(std::span<const Vertex* const> v, u32 edges, const Vertex& flat) {
    u32 outside = 0, everywhere = ~0u;
    for (const Vertex* x : v) outside |= x->outside, everywhere &= x->outside;
    if (everywhere) return;
    if (!outside && mode_ == 0x1C00 && (!s_.smooth_polygons || sampling())) {
        float area = 0;
        for (std::size_t i = 0; i < v.size(); ++i) {
            const Vertex &a = *v[i], &b = *v[i + 1 == v.size() ? 0 : i + 1];
            area += a.x * b.y - b.x * a.y;
        }
        if (area == 0) return;
        const bool back = faces_back(area);
        if (culled(back)) return;
        if (s_.polygon_mode[back] != 0x1B00 && s_.polygon_mode[back] != 0x1B01) {
            const float offset = polygon_offset(*v[0], *v[1], *v[2]);
            const bool other = back && s_.two_sided;
            if (v[0]->raw) {  // (all of a primitive's held vertices are, or none)
                for (std::size_t i = 2; i < v.size(); ++i) {
                    if (card_raw(*v[0], v[i - 1], v[i], s_.smooth ? nullptr : &flat, back, offset)) continue;
                    const auto color = [&](const Vertex& x) { const Vertex lit = settled(s_.smooth ? x : flat); return other ? lit.back : lit.color; };
                    triangle(*v[0], *v[i - 1], *v[i], offset, color(*v[0]), color(*v[i - 1]), color(*v[i]));
                }
                return;
            }
            const auto color = [&](std::size_t i) -> const Vec& {
                const Vertex& from = s_.smooth ? *v[i] : flat;
                return other ? from.back : from.color;
            };
            for (std::size_t i = 2; i < v.size(); ++i) triangle(*v[0], *v[i - 1], *v[i], offset, color(0), color(i - 1), color(i));
            return;
        }
    }
    std::array<Vertex, 4> copies;
    for (std::size_t i = 0; i < v.size(); ++i) copies[i] = settled(*v[i]);
    polygon(copies.data(), static_cast<unsigned>(v.size()), edges, s_.smooth ? flat : settled(flat));
}

void VeniceGl::polygon(const Vertex* v, unsigned n, u32 edges, const Vertex& flat) {
    u32 outside = 0, everywhere = ~0u;
    for (unsigned i = 0; i < n; ++i) outside |= v[i].outside, everywhere &= v[i].outside;
    if (everywhere) return;
    std::array<Vertex, 4> few;
    std::vector<Vertex> many, out;
    if (n > few.size() || outside) many.assign(v, v + n);
    else std::copy_n(v, n, few.begin());
    std::span<Vertex> in = many.empty() ? std::span(few).first(n) : std::span(many);
    if (!s_.smooth) for (Vertex& x : in) x.color = flat.color, x.back = flat.back;
    std::vector<bool> edge, edge_out;
    if (outside || edges == ~0u) for (unsigned i = 0; i < n; ++i) edge.push_back(i > 31 || (edges >> i & 1));  // from this vertex to the next
    const auto drawn = [&](std::size_t i) { return edge.empty() ? (edges >> i & 1) != 0 : static_cast<bool>(edge[i]); };
    for (unsigned p = 0; p < 12 && outside; ++p) {
        if (!(outside >> p & 1)) continue;
        out.clear();
        edge_out.clear();
        for (std::size_t i = 0; i < many.size(); ++i) {
            const std::size_t j = i + 1 == many.size() ? 0 : i + 1;
            const float a = inside(p, many[i].clip, many[i].eye, s_.clip_planes), b = inside(p, many[j].clip, many[j].eye, s_.clip_planes);
            if (a >= 0) out.push_back(many[i]), edge_out.push_back(edge[i]);
            if ((a >= 0) != (b >= 0)) out.push_back(between(many[i], many[j], a / (a - b))), edge_out.push_back(a < 0 && edge[i]);
        }
        many.swap(out);
        edge.swap(edge_out);
        if (many.size() < 3) return;
    }
    if (outside) {
        in = many;
        for (Vertex& x : in) to_window(x);
    }
    float area = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        const Vertex &a = in[i], &b = in[i + 1 == in.size() ? 0 : i + 1];
        area += a.x * b.y - b.x * a.y;
    }
    if (area == 0) return;
    const bool back = faces_back(area);
    if (culled(back)) return;
    if (back && s_.two_sided) for (Vertex& x : in) x.color = x.back;
    const u32 mode = s_.polygon_mode[back];
    if (mode == 0x1B00) {
        for (std::size_t i = 0; i < in.size(); ++i) if (drawn(i)) point(in[i]);
        return;
    }
    if (mode == 0x1B01) {
        stipple_at_ = 0;
        for (std::size_t i = 0; i < in.size(); ++i) if (drawn(i)) segment(in[i], in[i + 1 == in.size() ? 0 : i + 1]);
        return;
    }
    const float offset = polygon_offset(in[0], in[1], in[2]);
    if (mode_ != 0x1C00) return report(0x703, in);
    if (s_.smooth_polygons && !sampling()) return smooth_polygon(in, offset);
    for (std::size_t i = 2; i < in.size(); ++i) triangle(in[0], in[i - 1], in[i], offset, in[0].color, in[i - 1].color, in[i].color);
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

void VeniceGl::point(const Vertex& v) {
    if (mode_ != 0x1C00) return report(0x701, {&v, 1});
    target_changed();
    const int size = std::max(1, static_cast<int>(s_.point_size + 0.5f));
    const int x = static_cast<int>(std::floor(v.x - (size - 1) * 0.5f)), y = static_cast<int>(std::floor(v.y - (size - 1) * 0.5f));
    Vec color = v.color;
    if (textured()) texture({v.tex[0] / v.tex[3], v.tex[1] / v.tex[3], v.tex[2] / v.tex[3]}, 0, color.data());
    if (sampling()) return sampled_point(v, color);
    if (s_.smooth_points) return smooth_point(v, color);
    if (card_box(x, y, size, v.z, color, std::abs(v.eye[2]))) return;
    to_host(y, y + size);
    for (int j = 0; j < size; ++j) for (int i = 0; i < size; ++i) fragment(x + i, y + j, v.z, color.data(), std::abs(v.eye[2]));
}

void VeniceGl::segment(const Vertex& a, const Vertex& b) {
    if (mode_ != 0x1C00) return report(stipple_at_++ ? 0x702 : 0x707, std::array{a, b});
    target_changed();
    if (sampling() && !s_.stipple_lines) return sampled_line(a, b);
    const float dx = b.x - a.x, dy = b.y - a.y;
    const bool steep = std::abs(dy) > std::abs(dx);
    const float length = steep ? std::abs(dy) : std::abs(dx);
    const int width = std::max(1, static_cast<int>(s_.line_width + 0.5f));
    // Pixel centres along the major axis from the first end up to, not with, the last
    const float from = steep ? a.y : a.x, to = steep ? b.y : b.x;
    const int step = to >= from ? 1 : -1;
    const int first = static_cast<int>(step > 0 ? std::ceil(from - 0.5f) : std::floor(from - 0.5f));
    const int closed = iris_.on && !iris_.subpixel ? step : 0;  // (then with the last)
    const int last = static_cast<int>(step > 0 ? std::ceil(to - 0.5f) : std::floor(to - 0.5f)) + closed;
    const bool with_texture = textured();
    std::array<float, 3> before{};
    const auto texture_at = [&](float t) {  // the coordinates divided by w change evenly along the line
        std::array<float, 4> v;
        for (unsigned i = 0; i < 4; ++i) v[i] = a.tex[i] * a.q + (b.tex[i] * b.q - a.tex[i] * a.q) * t;
        return std::array<float, 3>{v[0] / v[3], v[1] / v[3], v[2] / v[3]};
    };
    if (with_texture) before = texture_at(length > 0 ? std::clamp((std::abs(static_cast<float>(first) + 0.5f - from) - 1) / length, 0.0f, 1.0f) : 0);
    if (s_.smooth_lines && !sampling()) {
        return smooth_segment(a, b, [&](float t, float* c) {
            for (unsigned i = 0; i < 4; ++i) c[i] = a.color[i] + (b.color[i] - a.color[i]) * t;
            if (with_texture) texture(texture_at(t), 0, c);
        });
    }
    if (card_line(a, b, steep, first, last, step, width)) {
        stipple_at_ += static_cast<unsigned>(std::abs(last - first));
        return;
    }
    to_host(static_cast<int>(std::floor(std::min(a.y, b.y))) - width - 1, static_cast<int>(std::floor(std::max(a.y, b.y))) + width + 2);
    for (int at = first; at != last; at += step, ++stipple_at_) {
        if (s_.stipple_lines && !(s_.line_pattern >> (stipple_at_ / std::max(1u, s_.line_factor) & 15) & 1)) continue;
        const float t = length > 0 ? std::clamp(std::abs(static_cast<float>(at) + 0.5f - from) / length, 0.0f, 1.0f) : 0;
        const float across = steep ? a.x + dx * t : a.y + dy * t;
        const int other = static_cast<int>(std::floor(across - (width - 1) * 0.5f));
        const float z = a.z + (b.z - a.z) * t, eye = std::abs(a.eye[2] + (b.eye[2] - a.eye[2]) * t);
        float c[4];
        for (unsigned i = 0; i < 4; ++i) c[i] = a.color[i] + (b.color[i] - a.color[i]) * t;
        if (with_texture) {
            const auto now = texture_at(t);
            const VeniceTexels& image = *texture_.images[0];
            texture(now, std::hypot((now[0] - before[0]) * static_cast<float>(image.width), (now[1] - before[1]) * static_cast<float>(image.height)), c);
            before = now;
        }
        for (int i = 0; i < width; ++i) steep ? fragment(other + i, at, z, c, eye) : fragment(at, other + i, z, c, eye);
    }
}

void VeniceGl::triangle(const Vertex& a, const Vertex& b0, const Vertex& c0, float offset, const Vec& ca, const Vec& cb0, const Vec& cc0) {
    target_changed();
    // Work with corners on a grid of 1/16 pixel, so that neighbours share edges exactly.
    const auto grid = [](float v) {  // (as lround does, which is a call)
        const double x = std::clamp(v, -32768.0f, 32767.0f) * 16;
        return static_cast<s64>(x + std::copysign(0.5, x));
    };
    const Vertex *b = &b0, *c = &c0;
    const Vec *cb = &cb0, *cc = &cc0;
    s64 ax = grid(a.x), ay = grid(a.y), bx = grid(b->x), by = grid(b->y), cx = grid(c->x), cy = grid(c->y);
    s64 area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
    if (area == 0) return;
    if (area < 0) {
        std::swap(b, c);
        std::swap(cb, cc);
        std::swap(bx, cx);
        std::swap(by, cy);
        area = -area;
    }
    const int x1 = std::max(x1_, static_cast<int>(std::min({ax, bx, cx}) >> 4)), x2 = std::min(x2_, static_cast<int>(std::max({ax, bx, cx}) >> 4) + 1);
    const int y1 = std::max(y1_, static_cast<int>(std::min({ay, by, cy}) >> 4)), y2 = std::min(y2_, static_cast<int>(std::max({ay, by, cy}) >> 4) + 1);
    if (x1 >= x2 || y1 >= y2) return;
    struct Edge {
        s64 dx, dy, at;
    };
    const s64 px = x1 * 16 + 8, py = y1 * 16 + 8;
    const auto edge = [&](s64 x, s64 y, s64 u, s64 v) {  // positive on the left of (x, y) to (u, v)
        Edge e{-(v - y) * 16, (u - x) * 16, (u - x) * (py - y) - (v - y) * (px - x)};
        if (!(v < y || (v == y && u < x))) --e.at;  // pixels exactly on it belong to one side
        return e;
    };
    Edge ea = edge(bx, by, cx, cy), eb = edge(cx, cy, ax, ay), ec = edge(ax, ay, bx, by);
    const float scale = 1 / static_cast<float>(area);
    const bool plain = ca == *cb && ca == *cc;
    // The texture coordinates divided by w are linear on the screen, and so is 1 / w.
    const bool textured = this->textured();
    std::array<std::array<float, 3>, 4> plane{};  // for s, t, r and 1 (all / w): at the first corner, and the steps along x and y
    std::array<float, 2> extent{};
    if (textured) {
        extent = {static_cast<float>(texture_.images[0]->width), static_cast<float>(texture_.images[0]->height)};
        const auto value = [](const Vertex& v, unsigned i) { return v.tex[i] * v.q; };
        for (unsigned i = 0; i < 4; ++i) {
            const float x = value(a, i), y = value(*b, i) - x, z = value(*c, i) - x;
            plane[i] = {x, (y * static_cast<float>(cy - ay) - z * static_cast<float>(by - ay)) * scale * 16,
                        (z * static_cast<float>(bx - ax) - y * static_cast<float>(cx - ax)) * scale * 16};
        }
    }
    if (card() && std::max({ax, bx, cx}) - std::min({ax, bx, cx}) < 32000 && std::max({ay, by, cy}) - std::min({ay, by, cy}) < 32000) {
        gpu::Item t;  // (clearing it first would take a tenth of the time)
        t.kind = gpu::kTriangle;
        t.f[0] = t.f[1] = t.f[2] = 0;
        const std::array<Edge, 3> edges{ea, eb, ec};
        for (unsigned i = 0; i < 3; ++i) {  // (the card counts rows downwards)
            t.at[i] = static_cast<int>(edges[i].at + edges[i].dy * (y2 - 1 - y1));
            t.dx[i] = static_cast<int>(edges[i].dx), t.dy[i] = static_cast<int>(-edges[i].dy);
        }
        t.ref[0] = static_cast<int>(ax), t.ref[1] = static_cast<int>(ay);
        t.scale = scale, t.offset = offset;
        for (unsigned i = 0; i < 4; ++i) t.c[i] = ca[i], t.c[4 + i] = (*cb)[i] - ca[i], t.c[8 + i] = (*cc)[i] - ca[i];
        t.z[0] = a.z, t.z[1] = b->z - a.z, t.z[2] = c->z - a.z;
        t.eye[0] = a.eye[2], t.eye[1] = b->eye[2] - a.eye[2], t.eye[2] = c->eye[2] - a.eye[2];
        for (unsigned i = 0; i < 4; ++i) for (unsigned k = 0; k < 3; ++k) t.tex[4 * k + i] = plane[i][k];
        const double work = std::min(static_cast<double>(area) / 512, static_cast<double>(x2 - x1) * (y2 - y1));
        if (card_add(t, x1, y1, x2, y2, kFragments, work)) return;
    }
    to_host(y1, y2);
    // How much more an edge is at each sample than in the middle of the pixel, and at most
    std::array<std::array<s64, 3>, VeniceSample::kMost> beside;
    std::array<s64, 3> reach{};
    const std::array<const Edge*, 3> edges{&ea, &eb, &ec};
    if (sampling())
        for (unsigned i = 0; i < samples_; ++i)
            for (unsigned k = 0; k < 3; ++k) {
                beside[i][k] = (edges[k]->dx * s_.sample_at[i][0] + edges[k]->dy * s_.sample_at[i][1]) / 16;
                reach[k] = std::max(reach[k], beside[i][k]);
            }
    for (int y = y1; y < y2; ++y) {
        s64 wa = ea.at, wb = eb.at, wc = ec.at;
        const u32 pattern = s_.stipple_polygons ? s_.polygon_pattern[y & 31] : ~0u;
        // The part of the row that is inside all three edges
        s64 from = 0, to = x2 - x1;
        for (unsigned k = 0; k < 3; ++k) {
            const Edge& e = *edges[k];
            const s64 at = e.at + reach[k];
            if (e.dx > 0) { if (at < 0) from = std::max(from, (-at + e.dx - 1) / e.dx); }
            else if (at < 0) to = 0;
            else if (e.dx < 0) to = std::min(to, at / -e.dx + 1);
        }
        wa += from * ea.dx, wb += from * eb.dx, wc += from * ec.dx;
        for (int x = x1 + static_cast<int>(from); x < x1 + static_cast<int>(to); ++x, wa += ea.dx, wb += eb.dx, wc += ec.dx) {
            if (!(pattern >> (31 - (x & 31)) & 1)) continue;
            const float u = static_cast<float>(wb) * scale, v = static_cast<float>(wc) * scale;
            const auto depth = [&](float on_b, float on_c) { return a.z + (b->z - a.z) * on_b + (c->z - a.z) * on_c + offset; };
            u32 samples = kAllSamples;
            std::array<float, VeniceSample::kMost> depths;
            if (sampling()) {
                samples = 0;
                for (unsigned i = 0; i < samples_; ++i) {
                    const s64 sb = wb + beside[i][1], sc = wc + beside[i][2];
                    if (wa + beside[i][0] >= 0 && sb >= 0 && sc >= 0) samples |= 1u << i;
                    depths[i] = depth(static_cast<float>(sb) * scale, static_cast<float>(sc) * scale);
                }
                if (!samples) continue;
            }
            float color[4] = {ca[0], ca[1], ca[2], ca[3]};
            if (!plain) for (unsigned i = 0; i < 4; ++i) color[i] += ((*cb)[i] - ca[i]) * u + ((*cc)[i] - ca[i]) * v;
            if (textured) {
                std::array<float, 4> at;
                const float dx = static_cast<float>(x * 16 + 8 - ax) / 16, dy = static_cast<float>(y * 16 + 8 - ay) / 16;
                for (unsigned i = 0; i < 4; ++i) at[i] = plane[i][0] + plane[i][1] * dx + plane[i][2] * dy;
                const float w = 1 / at[3], s = at[0] * w, t = at[1] * w;
                const float sx = (plane[0][1] - s * plane[3][1]) * w * extent[0], tx = (plane[1][1] - t * plane[3][1]) * w * extent[1];
                const float sy = (plane[0][2] - s * plane[3][2]) * w * extent[0], ty = (plane[1][2] - t * plane[3][2]) * w * extent[1];
                texture({s, t, at[2] * w}, std::sqrt(std::max(sx * sx + tx * tx, sy * sy + ty * ty)), color);
            }
            const float eye = s_.fog ? std::abs(a.eye[2] + (b->eye[2] - a.eye[2]) * u + (c->eye[2] - a.eye[2]) * v) : 0;
            fragment(x, y, depth(u, v), color, eye, samples, sampling() ? depths.data() : nullptr);
        }
        ea.at += ea.dy, eb.at += eb.dy, ec.at += ec.dy;
    }
}

void VeniceGl::fragment(int x, int y, float z, const float* given, float distance, u32 samples, const float* depths) {
    if (x < x1_ || x >= x2_ || y < y1_ || y >= y2_) return;
    if (spanning_) {
        if (y != span_y_ || x != span_x_ + static_cast<int>(span_.size() / gpu::kSpanWords)) span_flush(), span_x_ = x, span_y_ = y;
        span_.insert(span_.end(), {given[0], given[1], given[2], given[3], z, distance});
        return;
    }
    const std::size_t at = static_cast<std::size_t>(VenicePlanes::kHeight - 1 - (window_y_ + y)) * VenicePlanes::kWidth + static_cast<std::size_t>(window_x_ + x);
    if (!owns(at)) return;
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
    if (samples_) return sampled(at, samples, c, z, depths);
    if (!tested(z, planes_->depth[at], planes_->stencil[at])) return;
    for (unsigned t = 0; t < target_count_; ++t) {
        u32& pixel = (*targets_[t])[at];
        pixel = mixed(c, pixel);
    }
}

template <typename Stencil>
bool VeniceGl::tested(float z, float& depth, Stencil& stencil) const {
    z = std::clamp(z, 0.0f, 1.0f);
    const bool nearer = !s_.depth_test || compare(s_.depth_func, z, depth);
    if (s_.stencil_test) {
        const u8 value = static_cast<u8>(stencil);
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
        stencil = static_cast<u8>((value & ~s_.stencil_write) | (next & s_.stencil_write));
        if (!pass) return false;
    }
    if (nearer && s_.depth_test && s_.depth_write) depth = z;
    return nearer;
}

u32 VeniceGl::mixed(const Vec& color, u32 pixel) const {
    if (indexed()) {
        u32 out = static_cast<u32>(static_cast<s32>(color[0])) & 0xFFF;
        if (combines()) out = logic(s_.logic_op, out, pixel) & 0xFFF;
        return (pixel & ~s_.index_mask) | (out & s_.index_mask);
    }
    u32 out;
    if (blends()) {
        Vec c = color;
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
        out = pack(color.data());
        if (combines()) out = logic(s_.logic_op, out, pixel);
    }
    return (pixel & ~s_.color_mask) | (out & s_.color_mask);
}

// A fragment for some of a pixel's samples. The normal planes get the average colour at once, as the board has it.
void VeniceGl::sampled(std::size_t at, u32 samples, Vec color, float z, const float* depths) {
    if (s_.multisample) {
        if (s_.alpha_to_mask) samples &= part_of_samples(color[3]);
        if (s_.alpha_to_one) color[3] = 1;
        if (s_.sample_mask) samples &= masked_samples();
    }
    const auto all = samples_of(at);
    std::array<u32, 4> sums;
    sums.fill(samples_ / 2);
    for (unsigned i = 0; i < samples_; ++i) {
        VeniceSample& sample = all[i];
        if (samples >> i & 1 && tested(depths ? depths[i] : z, sample.depth, sample.stencil)) sample.color = mixed(color, sample.color);
        for (unsigned k = 0; k < 4; ++k) sums[k] += sample.color >> k * 8 & 0xFF;
    }
    planes_->depth[at] = all[0].depth, planes_->stencil[at] = static_cast<u8>(all[0].stencil);
    u32 average = 0;
    for (unsigned k = 0; k < 4; ++k) average |= sums[k] / samples_ << k * 8;
    for (unsigned t = 0; t < target_count_; ++t) (*targets_[t])[at] = average;
}

void VeniceGl::sample_window(unsigned count) {
    window_samples_ = std::min(count, VeniceSample::kMost);
    if (window_samples_ > window_planes_->sample_room) {  // (the windows that had some lose them; as with any new window, their programs draw again)
        window_planes_->sample_room = window_samples_;
        window_planes_->samples.assign(window_planes_->window.size() * window_samples_, {});
        if (window_planes_->gpu) window_planes_->gpu->sample_room(window_samples_);
    }
    choose_planes();
    // The library's own places, which it does not always send
    static constexpr std::array<u32, 4> kFour{0x2F, 0x19, 0x0D, 0x3B};
    static constexpr std::array<u32, 8> kEight{0x3F, 0x1A, 0x0C, 0x20, 0x2D, 0x01, 0x16, 0x33};
    static constexpr std::array<u32, 16> kSixteen{0x01, 0x25, 0x14, 0x2B, 0x1A, 0x3E, 0x0F, 0x30, 0x11, 0x2E, 0x0D, 0x32, 0x03, 0x3C, 0x1F, 0x20};
    sample_positions(window_samples_ > 8 ? std::span<const u32>(kSixteen) : window_samples_ > 4 ? std::span<const u32>(kEight) : std::span<const u32>(kFour));
}

// x and y in 1/8 of a pixel, three bits each
void VeniceGl::sample_positions(std::span<const u32> at) {
    for (std::size_t i = 0; i < std::min(at.size(), s_.sample_at.size()); ++i) s_.sample_at[i] = {static_cast<int>(at[i] >> 3 & 7) * 2 - 8, static_cast<int>(at[i] & 7) * 2 - 8};
}

// With samples a point is round, and a line a rectangle around it.
void VeniceGl::sampled_point(const Vertex& v, const Vec& color) {
    const float radius = std::max(s_.point_size, 1.0f) / 2;
    const int x1 = static_cast<int>(std::floor(v.x - radius)), x2 = static_cast<int>(std::floor(v.x + radius));
    const int y1 = static_cast<int>(std::floor(v.y - radius)), y2 = static_cast<int>(std::floor(v.y + radius));
    if (card_disc(v, radius, color, x1, y1, x2 + 1, y2 + 1)) return;
    to_host(y1, y2 + 1);
    for (int y = y1; y <= y2; ++y)
        for (int x = x1; x <= x2; ++x) {
            u32 samples = 0;
            for (unsigned i = 0; i < samples_; ++i) {
                const float dx = static_cast<float>(x * 16 + 8 + s_.sample_at[i][0]) / 16 - v.x, dy = static_cast<float>(y * 16 + 8 + s_.sample_at[i][1]) / 16 - v.y;
                if (dx * dx + dy * dy <= radius * radius) samples |= 1u << i;
            }
            if (samples) fragment(x, y, v.z, color.data(), std::abs(v.eye[2]), samples);
        }
}

void VeniceGl::sampled_line(const Vertex& a, const Vertex& b) {
    const float dx = b.x - a.x, dy = b.y - a.y, length = std::hypot(dx, dy);
    if (length == 0) return;
    const float across = std::max(s_.line_width, 1.0f) / 2 / length;
    std::array<Vertex, 4> corners{a, a, b, b};
    for (unsigned i = 0; i < 4; ++i) {
        const float side = i == 0 || i == 3 ? across : -across;
        corners[i].x -= dy * side, corners[i].y += dx * side;
    }
    const bool pattern = std::exchange(s_.stipple_polygons, false);  // (not for lines)
    card_stale_ |= pattern;
    for (unsigned i = 2; i < 4; ++i) triangle(corners[0], corners[i - 1], corners[i], 0, corners[0].color, corners[i - 1].color, corners[i].color);
    s_.stipple_polygons = pattern;
    card_stale_ |= pattern;
}

void VeniceGl::clear(u32 mask) {
    if (mode_ != 0x1C00) return;
    if (mask & 0x200) accumulate(0, 0);
    if (!(mask & 0x4500)) return;
    target_changed();
    const u32 color = indexed() ? static_cast<u32>(static_cast<s32>(s_.clear_index)) & 0xFFF : pack(s_.clear_color.data());
    const u32 writable = indexed() ? s_.index_mask : s_.color_mask;
    if (card_clear(mask, color)) {
        ++planes_->changes;
        return;
    }
    to_host(y1_, y2_);
    for (int y = y1_; y < y2_; ++y) {
        const std::size_t row = static_cast<std::size_t>(VenicePlanes::kHeight - 1 - (window_y_ + y)) * VenicePlanes::kWidth + static_cast<std::size_t>(window_x_);
        for (int x = x1_; x < x2_; ++x) {
            const std::size_t at = row + static_cast<std::size_t>(x);
            if (!owns(at)) continue;
            if (samples_) for (VeniceSample& sample : samples_of(at)) {
                if (mask & 0x4000) sample.color = (sample.color & ~writable) | (color & writable);
                if ((mask & 0x100) && s_.depth_write) sample.depth = s_.clear_depth;
                if (mask & 0x400) sample.stencil = static_cast<u8>((sample.stencil & ~s_.stencil_write) | (s_.clear_stencil & s_.stencil_write));
            }
            if (mask & 0x4000) for (unsigned t = 0; t < target_count_; ++t) {
                u32& p = (*targets_[t])[at];
                p = (p & ~writable) | (color & writable);
            }
            if ((mask & 0x100) && s_.depth_write) planes_->depth[at] = s_.clear_depth;
            if (mask & 0x400) planes_->stencil[at] = static_cast<u8>((planes_->stencil[at] & ~s_.stencil_write) | (s_.clear_stencil & s_.stencil_write));
        }
    }
    ++planes_->changes;
}

void VeniceGl::raster_position(const Vec& object) {
    Vertex v = transform(object);
    s_.raster_valid = !v.outside;
    to_window(v);
    s_.raster = {v.x, v.y, v.z, v.clip[3]};
    s_.raster_color = s_.color;
    s_.raster_index = s_.index;
    if (!indexed()) s_.raster_color = v.color;
    if ((mode_ == 0x1C02 || (mode_ == 0x1C01 && iris_.on)) && s_.raster_valid) report(0, {&v, 1});
}

void VeniceGl::bitmap(std::span<const u32> rows) {
    if (!s_.raster_valid || mode_ != 0x1C00) return;
    target_changed();
    const Vec color = indexed() ? Vec{s_.raster_index, 0, 0, 1} : s_.raster_color;
    const int x = static_cast<int>(std::floor(s_.raster[0] + tile_[2])), y = static_cast<int>(std::floor(s_.raster[1] + tile_[3]));
    if (!spans_begin()) to_host(y, y + static_cast<int>(tile_[1]));
    for (int j = 0; j < static_cast<int>(tile_[1]); ++j) {
        const std::size_t r = static_cast<std::size_t>(row_words_ ? j * row_words_ : j / 2);  // none: two rows share a word
        if (r + static_cast<std::size_t>(std::max(row_words_, 1)) > rows.size()) break;
        const u32 first = row_words_ ? rows[r] : j & 1 ? rows[r] << 16 : rows[r] & 0xFFFF0000;
        const u64 row = (static_cast<u64>(first) << 32 | (row_words_ == 2 ? rows[r + 1] : 0)) << row_skip_;
        for (int i = 0; i < static_cast<int>(tile_[0]) && i < 32; ++i)
            if (row << i >> 63) fragment(x + i, y + j, s_.raster[2], color.data(), 0);
    }
    spans_end();
    ++planes_->changes;
}

bool VeniceGl::data(std::span<const u32> words) {
    card_stale_ = lights_stale_ = true;
    switch (wants_) {
        case Wants::Bitmap: bitmap(words); return true;
        case Wants::Stipple:
            for (std::size_t i = 0; i < words.size() && i < 32; ++i) s_.polygon_pattern[i] = words[i];
            return true;
        case Wants::Texture:  // it can come in several parts
            loading_.insert(loading_.end(), words.begin(), words.end());
            if (loading_.size() < load_[35]) return true;
            load_texture();
            wants_ = Wants::Nothing;
            loading_.clear();
            return true;
        case Wants::Texels:
            loading_.insert(loading_.end(), words.begin(), words.end());
            if (loading_.size() < load_[9]) return true;
            texels_in();
            wants_ = Wants::Nothing;
            loading_.clear();
            return true;
        case Wants::Pixels:
            pixels_.insert(pixels_.end(), words.begin(), words.end());
            if (pixels_.size() < waiting_words_) return true;
            draw_pixels();
            if (std::exchange(iris_.placed, false)) s_.raster = iris_.raster;
            wants_ = Wants::Nothing;
            pixels_.clear();
            return true;
        default: return false;
    }
}

// (Not here: what answers, what data follows, the modes of drawing, and 19E, which leaves IRIS GL for a moment.)
const std::array<u8, 0x200> VeniceGl::kDraws = [] {
    std::array<u8, 0x200> draws{};
    for (const u32 cmd : {
        0x00A, 0x00B, 0x00C, 0x00D, 0x00E, 0x00F, 0x010, 0x011, 0x012, 0x013, 0x007, 0x001, 0x002, 0x048, 0x041, 0x042, 0x088, 0x07E,
        0x0BD, 0x0FE, 0x075, 0x0BE, 0x0FD, 0x0BC, 0x07D, 0x07C, 0x03D, 0x03C, 0x0F5, 0x0F4, 0x0B5, 0x003, 0x043, 0x0FC, 0x034, 0x0DB,
        0x03E, 0x0F3, 0x005, 0x019, 0x05C, 0x04A, 0x045, 0x09C, 0x1B2, 0x074, 0x1DC, 0x1F2, 0x0B4, 0x0DD, 0x135, 0x13D, 0x168, 0x1A8,
        0x1D3, 0x10D, 0x0DA, 0x11B, 0x1F5, 0x071, 0x0B1, 0x035, 0x0B2, 0x09D, 0x109, 0x1F0, 0x070, 0x072, 0x0D7, 0x14C, 0x18C, 0x0F1,
        0x031, 0x009, 0x1D2, 0x1B1, 0x171, 0x1C9, 0x13C, 0x134, 0x156, 0x172, 0x133, 0x15C, 0x1F6, 0x17D, 0x0F0, 0x01E, 0x192, 0x131,
        0x19F, 0x1DF, 0x01F, 0x05F, 0x05E, 0x09E, 0x09A, 0x057, 0x0DE, 0x137, 0x1F4, 0x0DF, 0x097, 0x092,
    }) draws[cmd] = 3;
    for (const u32 cmd : {
        0x10A, 0x14A, 0x18A, 0x1CA, 0x107, 0x187, 0x147, 0x047, 0x0CA, 0x087, 0x0C1, 0x03B, 0x008, 0x006, 0x021, 0x0BF, 0x084, 0x044,
        0x059, 0x0DC, 0x046, 0x061, 0x0C2, 0x03F, 0x07F, 0x0C7, 0x058, 0x01C, 0x07B, 0x004, 0x018, 0x0C8, 0x152, 0x118, 0x1C2, 0x198,
        0x158, 0x119, 0x1D8, 0x199, 0x159, 0x11A, 0x1D9, 0x0D9, 0x099, 0x19A, 0x15A, 0x05A, 0x01A, 0x19C, 0x0CE, 0x185, 0x113, 0x153,
        0x193, 0x0D2, 0x1A0, 0x11C, 0x144, 0x093, 0x149, 0x18B, 0x1C5, 0x10F, 0x14F, 0x0D3, 0x1F1, 0x04C, 0x08C, 0x177, 0x1C4, 0x105,
        0x184, 0x089, 0x13F, 0x1BF, 0x161, 0x12A, 0x02B, 0x06B, 0x08A, 0x08B, 0x1E1, 0x0CB, 0x146, 0x104, 0x145, 0x186,
    }) draws[cmd] |= 2;
    return draws;
}();

bool VeniceGl::command(u32 cmd, std::span<const u32> w) {
    const auto at = [&](std::size_t i) { return i < w.size() ? w[i] : 0; };
    const auto real = [&](std::size_t i) { return i < w.size() ? f(w[i]) : 0.0f; };
    wants_ = Wants::Nothing;
    switch (cmd) {  // what most of a picture consists of changes nothing that the card has to know, and no light
        case 0x007: case 0x001: case 0x002: case 0x048: case 0x041: case 0x042: case 0x088: case 0x006: case 0x008: case 0x021: case 0x087: case 0x0C1:
        case 0x07E: case 0x0BD: case 0x0FE: case 0x075: case 0x0BE: case 0x0FD: case 0x0BC: case 0x07D: case 0x07C: case 0x03D: case 0x03C: case 0x0F5:
        case 0x0F4: case 0x0B5: case 0x003: case 0x043: case 0x0C7: case 0x058: case 0x01C: case 0x018: case 0x0C8:
        case 0x0FC: case 0x034: case 0x0DB: case 0x03E: case 0x0C2:
        case 0x0F3: case 0x005: case 0x019: case 0x05C: case 0x04A: case 0x045: case 0x09C: case 0x0DC: case 0x059:
        case 0x10A: case 0x14A: case 0x18A: case 0x1CA: case 0x107: case 0x118: case 0x198: case 0x168: case 0x1A8: case 0x1D3: case 0x092: break;
        default:
            if (cmd >= 0x00A && cmd <= 0x013) break;
            if (raw_) settle_held(), raw_ = false;  // (within a primitive, seldom)
            card_stale_ = lights_stale_ = true;
            break;
    }
    if (iris_command(cmd, w)) return true;
    if (cmd >= 0x00A && cmd <= 0x013) {
        primitive_ = static_cast<int>(cmd - 0x00A);
        count_ = held_ = 0;
        kept_.clear();
        raw_ = may_be_raw();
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
            auto& stack = matrices_[std::clamp(s_.matrix_mode, 1u, 4u) - 1];
            if (stack.size() < 64) stack.push_back(stack.back());
            break;
        }
        case 0x10D: {
            auto& stack = matrices_[std::clamp(s_.matrix_mode, 1u, 4u) - 1];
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
        case 0x17E:  // the bias is a depth, or in steps of the depth buffer as OpenGL 1.1 counts it
            s_.offset_factor = real(0), s_.offset_bias = at(2) ? real(1) * 0x1p-23f : real(1);
            break;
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
            if (at(0) == 0x200) s_.clear_accumulation = {real(1), real(2), real(3), real(4)};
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
            const Matrix m = inverse(matrices_[1].back());
            Vec p;
            for (unsigned c = 0; c < 4; ++c) p[c] = real(1) * m[c * 4] + real(2) * m[c * 4 + 1] + real(3) * m[c * 4 + 2] + real(4) * m[c * 4 + 3];
            if (at(0) - 0x3000 < 6) s_.clip_planes[at(0) - 0x3000] = p;
            break;
        }

        case 0x126: bind(w, false); break;
        case 0x12E: bind(w, true); break;
        case 0x0CC: texture_.on = false; break;
        case 0x174:
            if (at(0) < 2) texture_.clamp[at(0)] = at(1) != 0;
            if (at(0) == 4) texture_.clamp[2] = at(1) != 0;
            if (at(0) == 2) texture_.min_filter = at(1) & 3;
            if (at(0) == 3) magnifier(at(1));
            break;
        case 0x1AF: curve(w, true); break;
        case 0x16F: curve(w, false); break;
        case 0x076: case 0x1CD: break;  // (the ends of these)
        case 0x12F: table_loading_.insert(table_loading_.end(), w.begin(), w.end()); break;
        case 0x18D: {  // the end of a table: 256 times red and alpha, then green and blue, two entries in a word with the first one low
            if (table_loading_.size() >= 256) {
                auto table = std::make_shared<VeniceTexels>();
                table->width = 256, table->height = 1;
                table->texels.resize(256);
                for (std::size_t i = 0; i < 256; ++i) {
                    const auto half = [&](std::size_t k) { return table_loading_[k / 2] >> (k & 1 ? 16 : 0); };
                    const u32 ra = half(i), gb = half(256 + i);
                    table->texels[i] = (ra & 0xFF) | (ra & 0xFF00) << 16 | (gb & 0xFFFF) << 8;
                }
                texture_.table = std::move(table);
            }
            table_loading_.clear();
            break;
        }
        case 0x032: texture_.environment = at(0), texture_.alpha_kept = at(1) != 0; break;
        case 0x015:  // a register of the raster memory
            if (at(0) >= 0x2D && at(0) <= 0x2F) texture_.color[at(0) - 0x2D] = integer(at(1)) / 4095;
            break;
        case 0x539:  // (of variable length) a texture's image follows
            if (w.size() < 39) break;
            load_.assign(w.begin(), w.end());
            loading_.clear();
            if (load_[6] - 1 < 4096 && load_[7] - 1 < 4096 && load_[8] <= 4096 && load_[35]) wants_ = Wants::Texture;
            break;
        case 0x138:
            if (w.size() >= 26) copy_texture(w);
            break;
        case 0x1F4: case 0x0DF: {
            if (at(0) < 0x2000 || at(0) > 0x2003) break;
            auto& g = s_.generators[at(0) & 3];
            const Vec v{real(2), real(3), real(4), real(5)};
            if (at(1) == 0x2500) g.mode = at(2) < 0x3000 ? at(2) : static_cast<u32>(real(2));
            if (at(1) == 0x2501) g.object = v;
            if (at(1) == 0x2502) {
                const Matrix m = inverse(matrices_[1].back());
                for (unsigned c = 0; c < 4; ++c) g.eye[c] = v[0] * m[c * 4] + v[1] * m[c * 4 + 1] + v[2] * m[c * 4 + 2] + v[3] * m[c * 4 + 3];
            }
            break;
        }

        case 0x1F9: report_raster(0x704); break;  // a bitmap begins; its pieces follow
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
            s_.draw_buffer = read_buffer_ = at(3) ? 0x405 : 0x404;  // double buffered?
            stereo_ = at(4) != 0;
            sample_window(at(5));
            break;
        case 0x1FD:  // IRIX 5.3's: 1 or 0, the planes as in IRIS GL's 1E2, 1 double buffered + 2 stereo + 4 several samples
            if (at(1) > 0xFF) return pixel_command(cmd, w);  // (6.5: a histogram, there is its format)
            s_.draw_buffer = read_buffer_ = at(2) & 1 ? 0x405 : 0x404;
            stereo_ = at(2) & 2;
            old_library_ = true;
            break;
        case 0x0E0:  // on?, 0, what alpha does (choose the samples; the same, and become 1; nothing), the mask (negative: its opposite), samples
            if (window_samples_ != w[4]) sample_window(w[4]);
            s_.multisample = w[0] != 0;
            s_.alpha_to_mask = w[2] < 2, s_.alpha_to_one = w[2] == 1;
            s_.sample_mask = true, s_.mask_value = std::abs(real(3)), s_.mask_inverted = std::signbit(real(3));
            break;
        case 0x09A: {  // glTagSampleBufferSGIX: all depths to the farthest, whatever the depth settings are
            const float depth = std::exchange(s_.clear_depth, 1.0f);
            const bool write = std::exchange(s_.depth_write, true);
            clear(0x100);
            s_.clear_depth = depth, s_.depth_write = write;
            break;
        }
        case 0x0B3: if (error_ == 0) error_ = at(0); break;  // an error that the library found
        case 0x0B6: if (at(0)) answer_({}); break;  // wait until all is drawn
        case 0x1BE:  // glSampleMask: inverted, value
            s_.mask_inverted = at(0), s_.mask_value = real(1);
            break;
        case 0x16A:  // where the samples are
            sample_positions(w.subspan(1));
            break;
        case 0x053: case 0x04B: case 0x132: break;  // settings that change nothing here
        default: return window_w_ > 0 && (pixel_command(cmd, w) || mode_command(cmd, w));  // (the X server has its own ways with images)
    }
    return true;
}

}  // namespace vb::ip19
