// SPDX-License-Identifier: GPL-2.0-or-later
// IRIS GL on RealityEngine2: the older library, with commands of its own beside
// those that it shares with OpenGL. Its values are its own as well: Z runs over
// the range of an integer, colours may be 0 to 255, and tests have small numbers.
#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "machine/ip19/venice_color.h"
#include "machine/ip19/venice_gl.h"

namespace sg::ip19 {

namespace {

float real(u32 v) { return std::bit_cast<float>(v); }
u32 bits(float v) { return std::bit_cast<u32>(v); }
float integer(u32 v) { return static_cast<float>(static_cast<s32>(v)); }
float high(u32 v) { return static_cast<float>(static_cast<s16>(v >> 16)); }  // of two shorts in a word
float low(u32 v) { return static_cast<float>(static_cast<s16>(v)); }

float depth(double z) { return static_cast<float>(std::clamp((z + 2147483648.0) / 4294967295.0, 0.0, 1.0)); }

// BF_ZERO to BF_MCC as OpenGL's factors; the third and fourth mean the other side's colour
u32 factor_name(u32 v, bool source) {
    constexpr std::array<u32, 13> kNames{0, 1, 0x306, 0x307, 0x302, 0x303, 0x304, 0x305, 0x308, 0x8003, 0x8004, 0x8001, 0x8002};
    if (v == 2 || v == 3) return (source ? 0x306 : 0x300) + (v & 1);
    return v < kNames.size() ? kNames[v] : 1;
}

constexpr u32 kFront = 0x404, kBack = 0x405;

}  // namespace

// The number of words of IRIS GL's own commands; 0 for the others.
u32 VeniceGl::iris_words(u32 cmd) {
    switch (cmd) {
        case 0x10A: case 0x14A: case 0x18A: case 0x1CA: case 0x107: case 0x147: case 0x047: case 0x0CA: case 0x087: case 0x0BF: case 0x03F:
        case 0x07F: case 0x0C7: case 0x152: case 0x089: case 0x149: case 0x18B: case 0x10F: case 0x08A: case 0x08B: case 0x093: case 0x113:
        case 0x153: case 0x193: case 0x08E: case 0x0CD: case 0x04D: case 0x08D: case 0x10E: case 0x14E: case 0x18E: case 0x1CE: case 0x13F:
        case 0x1BF: case 0x0CB: case 0x0D2: case 0x0D3: case 0x1F1: case 0x04C: case 0x08C: return 1;
        case 0x0C1: case 0x03B: case 0x07B: case 0x004: case 0x084: case 0x044: case 0x184: case 0x1C4: case 0x105: case 0x1C5: case 0x144:
        case 0x104: case 0x145: case 0x154: case 0x194: return 2;
        case 0x0C2: case 0x058: case 0x018: case 0x059: case 0x09A: case 0x118: case 0x1C2: case 0x198: case 0x158: case 0x119: case 0x1D8:
        case 0x199: case 0x159: case 0x11A: case 0x1D9: case 0x0D9: case 0x099: case 0x19A: case 0x15A: case 0x05A: case 0x01A: return 3;
        case 0x008: case 0x01C: case 0x0C8: case 0x0DC: case 0x11C: case 0x19C: case 0x15C: return 4;
        case 0x177: return 5;
        case 0x006: case 0x046: case 0x146: case 0x186: case 0x1C6: return 6;
        case 0x1A0: case 0x0E0: return 7;
        case 0x021: case 0x061: case 0x1E1: case 0x161: case 0x1E2: case 0x0A1: return 8;
        case 0x125: return 10;
        case 0x0A8: return 16;
        case 0x12A: return 17;
        case 0x02B: case 0x06B: return 18;
        case 0x02F: return 32;
        default: return 0;
    }
}

void VeniceGl::iris_begin(int primitive) {
    primitive_ = primitive;
    count_ = held_ = 0;
    kept_.clear();
}

// A colour command. With lighting it can change the material instead.
void VeniceGl::iris_color(const Vec& c) {
    iris_.normal_last = false;
    if (s_.lighting && iris_.color_sets == 6) return;
    s_.color = c;
    if (!s_.lighting || iris_.color_sets < 1 || iris_.color_sets > 5) return;
    constexpr std::array<u32, 6> kModes{0, 0x1600, 0x1200, 0x1201, 0x1202, 0x1602};
    material_parameter(std::array<u32, 6>{iris_.back_bound ? kFront : 0x408, kModes[iris_.color_sets], bits(c[0]), bits(c[1]), bits(c[2]), bits(c[3])}, false);
}

// In the plain mode a vertex is lit if a normal came after the last colour.
bool VeniceGl::lit() const { return s_.lighting && (!iris_.on || iris_.color_sets != 0 || iris_.normal_last); }

// Colours that follow from the distance: the range of Z, slopes and offsets.
void VeniceGl::cue(Vertex& v) const {
    const float w = v.clip[3] != 0 ? v.clip[2] / v.clip[3] : 0;
    const float z = (s_.near + (std::clamp(w, -1.0f, 1.0f) + 1) * 0.5f * (s_.far - s_.near)) * 4294967295.0f - 2147483648.0f;
    const float at = std::clamp(z, iris_.cue_from, std::max(iris_.cue_from, iris_.cue_to));
    for (unsigned i = 0; i < 3; ++i) v.color[i] = (iris_.cue_slope[i] * at + iris_.cue_offset[i]) / (indexed() ? 1 : 255.0f);
    v.back = v.color;
}

// Indexed colours have a lighting of their own: from an ambient to a diffuse and a specular index.
float VeniceGl::light_index(const Vec& eye, const std::array<float, 3>& normal, unsigned side) const {
    Material m;
    m.ambient = m.emission = {0, 0, 0, 0};
    m.diffuse = {1, 0, 0, 0};
    m.specular = {0, 1, 0, 0};
    m.shininess = s_.materials[side].shininess;
    const Vec c = light(eye, normal, m);
    const auto& index = iris_.indices[side];
    const float shine = std::min(c[1], 1.0f);
    return std::min(index[0] + std::min(c[0], 1.0f) * (1 - shine) * index[1] + shine * index[2], index[0] + std::max(index[1], index[2]));
}

// A polygon that may have dents: cuts off one corner after the other that no other vertex lies in.
void VeniceGl::iris_polygon() {
    std::array<double, 3> normal{};
    for (std::size_t i = 0; i < kept_.size(); ++i) {
        const Vec &a = kept_[i].eye, &b = kept_[(i + 1) % kept_.size()].eye;
        for (unsigned k = 0; k < 3; ++k) normal[k] += (static_cast<double>(a[(k + 1) % 3]) - b[(k + 1) % 3]) * (static_cast<double>(a[(k + 2) % 3]) + b[(k + 2) % 3]);
    }
    unsigned along = 0;  // the direction that the polygon faces most
    for (unsigned k = 1; k < 3; ++k) if (std::abs(normal[k]) > std::abs(normal[along])) along = k;
    const double sign = normal[along] < 0 ? -1 : 1;
    const auto turn = [&](std::size_t a, std::size_t b, std::size_t c) {
        const auto at = [&](std::size_t v, unsigned k) { return static_cast<double>(kept_[v].eye[(along + k) % 3]); };
        return sign * ((at(b, 1) - at(a, 1)) * (at(c, 2) - at(a, 2)) - (at(b, 2) - at(a, 2)) * (at(c, 1) - at(a, 1)));
    };
    std::vector<std::size_t> left(kept_.size());
    for (std::size_t i = 0; i < left.size(); ++i) left[i] = i;
    const auto next_to = [&](std::size_t a, std::size_t b) { return b == (a + 1) % kept_.size(); };  // an edge of the polygon itself
    while (left.size() > 2) {
        std::size_t best = 0;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const std::size_t a = left[(i + left.size() - 1) % left.size()], b = left[i], c = left[(i + 1) % left.size()];
            if (turn(a, b, c) <= 0) continue;
            const bool free = std::none_of(left.begin(), left.end(), [&](std::size_t p) {
                return p != a && p != b && p != c && turn(a, b, p) >= 0 && turn(b, c, p) >= 0 && turn(c, a, p) >= 0;
            });
            if (free) {
                best = i;
                break;
            }
        }
        const std::size_t a = left[(best + left.size() - 1) % left.size()], b = left[best], c = left[(best + 1) % left.size()];
        const std::array<Vertex, 3> corner{kept_[a], kept_[b], kept_[c]};
        if (turn(a, b, c) != 0) polygon(corner.data(), 3, (next_to(a, b) ? 1u : 0u) | (next_to(b, c) ? 2u : 0u) | (next_to(c, a) ? 4u : 0u), kept_[0]);
        left.erase(left.begin() + static_cast<std::ptrdiff_t>(best));
    }
}

void VeniceGl::iris_move(const Vec& object) {
    iris_.here = object;
    iris_.here_seen = transform(object);
    stipple_at_ = 0;
}

void VeniceGl::iris_draw(const Vec& object) {
    const Vertex v = transform(object);
    line(iris_.here_seen, v);
    iris_.here = object;
    iris_.here_seen = v;
    ++planes_->changes;
}

void VeniceGl::iris_clear(std::span<const u32> w) {
    const u32 what = w[0];
    if (!iris_draws()) return;
    const Vec kept = s_.clear_color;
    const float kept_index = s_.clear_index;
    const bool given = what == 4 || w[1] == 1;
    const u32 value = what == 4 ? w[1] : w[2];
    s_.clear_color = given ? unpack_color(value) : s_.color;
    s_.clear_index = given ? static_cast<float>(value & 0xFFF) : s_.index;
    s_.clear_depth = what == 4 ? depth(static_cast<s32>(w[2])) : 1;
    s_.clear_stencil = w[2];
    if (what == 1) clear(0x400);
    if (what == 2) clear(0x100);
    if (what == 3) clear(0x4000);
    if (what == 4) clear(0x4100);
    s_.clear_color = kept;
    s_.clear_index = kept_index;
}

void VeniceGl::iris_light(std::span<const u32> w) {
    Light& l = s_.lights[w[0] & 7];
    const auto at = [&](unsigned i) { return real(w[i]); };
    l.on = true;
    l.ambient = {at(1), at(2), at(3), 1};
    l.diffuse = l.specular = {at(4), at(5), at(6), 1};
    l.position = times(matrices_[1].back(), {at(7), at(8), at(9), at(10)});
    l.exponent = at(11);
    l.cutoff = at(12);
    l.direction = times(matrices_[1].back(), {at(13), at(14), at(15), 0});
}

void VeniceGl::iris_material(std::span<const u32> w, bool back) {
    const auto at = [&](unsigned i) { return real(w[i]); };
    Material m;
    m.emission = {at(0), at(1), at(2), 1};
    m.ambient = {at(3), at(4), at(5), 1};
    m.diffuse = {at(6), at(7), at(8), at(9)};
    m.specular = {at(10), at(11), at(12), at(13)};
    m.shininess = at(14);
    const std::array<float, 3> index{at(15), at(16), at(17)};
    if (back) iris_.back_bound = true;
    for (unsigned side = 0; side < 2; ++side) {
        if (back ? side == 0 : side == 1 && iris_.back_bound) continue;  // without one of their own, backs have the front's
        s_.materials[side] = m;
        iris_.indices[side] = index;
    }
}

bool VeniceGl::iris_command(u32 cmd, std::span<const u32> w) {
    if (cmd == 0x08E) {  // the start of a program
        iris_ = {};
        iris_.on = true;
        s_ = {};
        s_.polygon_pattern.fill(~0u);
        s_.normalize = s_.scissor_on = true;
        s_.scissor = {0, 0, window_w_, window_h_};
        s_.viewport = {0, 0, static_cast<float>(window_w_), static_cast<float>(window_h_)};
        s_.smooth = true;
        s_.matrix_mode = 0;
        s_.depth_func = 3;
        limits_changed();
        answer_(std::array<u32, 1>{0});
        return true;
    }
    if (!iris_.on) return false;
    if (w.size() < iris_words(cmd)) return iris_words(cmd) != 0;
    const auto r = [&](unsigned i) { return real(w[i]); };
    const auto n = [&](unsigned i) { return integer(w[i]); };
    const auto d = [&](unsigned i) { return static_cast<float>(std::bit_cast<double>(u64{w[i * 2]} << 32 | w[i * 2 + 1])); };
    const auto whole = [&] { return Vec{n(0), n(1), n(2), 1}; };
    const auto part = [&] { return Vec{r(0), r(1), r(2), 1}; };
    const auto from_here = [&](const Vec& v) { return Vec{iris_.here[0] + v[0], iris_.here[1] + v[1], iris_.here[2] + v[2], 1}; };
    const auto put = [&](const Vec& v) { vertex(v[0], v[1], v[2], v[3]); };
    const auto old_polygon = [&](const Vec& v, bool first) {  // pmv, pdr and their kin
        if (first) iris_begin(9);
        put(v);
        iris_.here = v;
    };
    const auto turn = [&](unsigned axis) {
        const float angle = r(0) * 3.14159265358979f / 180, c = std::cos(angle), s = std::sin(angle);
        const unsigned a = (axis + 1) % 3, b = (axis + 2) % 3;
        Matrix m = kIdentity;
        m[a * 4 + a] = m[b * 4 + b] = c;
        m[a * 4 + b] = s;
        m[b * 4 + a] = -s;
        multiply(m);
    };
    const auto tell = [&](const Matrix& m) {
        std::array<u32, 16> out;
        for (unsigned i = 0; i < 16; ++i) out[i] = bits(m[i]);
        answer_(out);
    };
    switch (cmd) {
        // Primitives; one of them closes itself, and in a mesh the last two vertices can change places
        case 0x10A: iris_begin(0); break;
        case 0x14A: iris_begin(3); break;
        case 0x18A: iris_begin(2); break;
        case 0x1CA: iris_begin(9); break;
        case 0x107: case 0x187: iris_begin(5); break;
        case 0x147: iris_begin(8); break;
        case 0x047:
            if (primitive_ != 5) break;
            if (held_ == 2) std::swap(order_[0], order_[1]);
            ++count_;
            break;
        case 0x0CA: end(); break;  // a polygon of four corners (others end with 007)

        case 0x087: vertex(high(w[0]), low(w[0]), 0, 1); break;
        case 0x0C1: vertex(high(w[0]), low(w[0]), high(w[1]), 1); break;
        case 0x03B: vertex(high(w[0]), low(w[0]), high(w[1]), low(w[1])); break;
        case 0x008: vertex(d(0), d(1), 0, 1); break;
        case 0x006: vertex(d(0), d(1), d(2), 1); break;
        case 0x021: vertex(d(0), d(1), d(2), d(3)); break;
        case 0x0BF: s_.tex = {high(w[0]), low(w[0]), 0, 1}; break;
        case 0x084: s_.tex = {high(w[0]), low(w[0]), high(w[1]), 1}; break;
        case 0x044: s_.tex = {high(w[0]), low(w[0]), high(w[1]), low(w[1])}; break;
        case 0x059: s_.tex = whole(); break;
        case 0x0DC: s_.tex = {d(0), d(1), 0, 1}; break;
        case 0x046: s_.tex = {d(0), d(1), d(2), 1}; break;
        case 0x061: s_.tex = {d(0), d(1), d(2), d(3)}; break;
        case 0x0C2:
            s_.normal = {r(0), r(1), r(2), 0};
            iris_.normal_last = true;
            break;

        case 0x03F: s_.index = integer(w[0]); break;
        case 0x07F: s_.index = r(0); break;
        case 0x0C7: iris_color(unpack_color(w[0])); break;
        case 0x058: iris_color({n(0) / 255, n(1) / 255, n(2) / 255, 1}); break;
        case 0x01C: iris_color({n(0) / 255, n(1) / 255, n(2) / 255, n(3) / 255}); break;
        case 0x07B: iris_color({high(w[0]) / 255, low(w[0]) / 255, high(w[1]) / 255, 1}); break;
        case 0x004: iris_color({high(w[0]) / 255, low(w[0]) / 255, high(w[1]) / 255, low(w[1]) / 255}); break;
        case 0x018: iris_color(part()); break;
        case 0x0C8: iris_color({r(0), r(1), r(2), r(3)}); break;
        case 0x152: s_.color_mask = w[0]; break;

        // Drawing from the current position: move, draw, and polygons; also by a distance
        case 0x118: iris_move(whole()); break;
        case 0x1C2: iris_move(part()); break;
        case 0x198: iris_draw(whole()); break;
        case 0x158: iris_draw(part()); break;
        case 0x119: iris_move(from_here(whole())); break;
        case 0x1D8: iris_move(from_here(part())); break;
        case 0x199: iris_draw(from_here(whole())); break;
        case 0x159: iris_draw(from_here(part())); break;
        case 0x11A: old_polygon(whole(), true); break;
        case 0x1D9: old_polygon(part(), true); break;
        case 0x0D9: old_polygon(whole(), false); break;
        case 0x099: old_polygon(part(), false); break;
        case 0x19A: old_polygon(from_here(whole()), true); break;
        case 0x15A: old_polygon(from_here(part()), true); break;
        case 0x05A: old_polygon(from_here(whole()), false); break;
        case 0x01A: old_polygon(from_here(part()), false); break;

        // Text: a position, a start, glyphs with their data, and how far it went
        case 0x19C: raster_position({r(0), r(1), r(2), 1}); break;
        case 0x0CE:
            s_.raster_color = s_.color;
            s_.raster_index = s_.index;
            break;
        case 0x1B7:  // the rows are 32 bits wide or 16; size and place follow
            if (w.size() < 5) break;
            tile_ = {n(1), n(2), n(3), n(4)};
            row_words_ = w[0] ? 1 : 0;
            row_skip_ = 0;
            wants_ = Wants::Bitmap;
            break;
        case 0x185:
            if (w.size() >= 2) s_.raster[0] += n(0), s_.raster[1] += n(1);
            break;

        case 0x092:
            s_.matrix_mode = w[0];
            if (w[0] == 0) matrices_[1].assign(1, kIdentity), normal_stale_ = true;  // one matrix for all
            break;
        case 0x113: turn(0); break;
        case 0x153: turn(1); break;
        case 0x193: turn(2); break;
        case 0x0D2: break;  // (normals always get their length)
        case 0x1A0: {
            const double middle = r(6), half = r(5);
            s_.viewport = {r(1), r(3), r(2) - r(1) + 1, r(4) - r(3) + 1};
            s_.near = depth(middle - half);
            s_.far = depth(middle + half);
            break;
        }
        case 0x11C:  // the last column and row are inside
            s_.scissor = {static_cast<int>(w[0]), static_cast<int>(w[1]), static_cast<int>(w[2] - w[0]) + 1, static_cast<int>(w[3] - w[1]) + 1};
            s_.scissor_on = true;
            limits_changed();
            break;

        case 0x144:
            s_.cull = w[0] != 0 || w[1] != 0;
            s_.cull_face = w[0] && w[1] ? 0x408 : w[1] ? kFront : kBack;
            break;
        case 0x093: iris_.concave = w[0] != 0; break;
        case 0x149: {
            constexpr std::array<u32, 6> kModes{0x1B02, 0x1B02, 0x1B00, 0x1B01, 0x1B01, 0x1B01};
            s_.polygon_mode.fill(kModes[std::min(w[0], 5u)]);
            break;
        }
        case 0x18B:
            s_.offset_factor = r(0);
            s_.offset_on = r(0) != 0;
            break;
        case 0x1C5: s_.stipple_lines = w[0] != 0, s_.line_pattern = w[1]; break;
        case 0x10F: s_.line_factor = std::clamp(w[0], 1u, 256u); break;
        case 0x189: break;
        case 0x02F: std::copy_n(w.begin(), 32, s_.polygon_pattern.begin()); break;
        case 0x14F: s_.stipple_polygons = !w.empty() && w[0] != 0; break;
        case 0x0D3: iris_.subpixel = w[0] != 0; break;
        case 0x1F1: s_.smooth_lines = w[0] != 0; break;
        case 0x04C: s_.smooth_points = w[0] != 0; break;
        case 0x08C: s_.smooth_polygons = w[0] != 0; break;

        case 0x177:  // bits of depth and stencil, whether to test
            s_.depth_test = w[2] != 0;
            break;
        case 0x1C4:
            s_.alpha_test = (w[1] & 7) != 7;
            s_.alpha_func = w[1];
            s_.alpha_ref = integer(w[0]) / 255;
            break;
        case 0x105:
            s_.stencil_mask = w[0] >> 24;
            s_.stencil_ref = w[0] >> 16 & 0xFF;
            s_.stencil_func = w[0] & 7;
            for (unsigned i = 0; i < 3; ++i) {
                constexpr std::array<u32, 8> kOps{0x1E00, 0, 0x1E01, 0x1E02, 0x1E03, 0x150A, 0x1E00, 0x1E00};
                s_.stencil_ops[i] = kOps[w[0] >> (3 + 3 * i) & 7];
            }
            s_.stencil_test = w[1] != 0;
            break;
        case 0x184:
            s_.blend = w[0] != 1 || w[1] != 0;
            s_.blend_equation = w[0] == 13 ? 0x8007 : w[0] == 14 ? 0x8008 : 0x8006;
            s_.blend_source = factor_name(w[0], true);
            s_.blend_dest = factor_name(w[1], false);
            break;
        case 0x089:
            s_.logic = (w[0] & 15) != 3;
            s_.logic_op = w[0] & 15;
            break;
        case 0x09A: iris_clear(w); break;

        case 0x1E2: {  // what is drawn into: the mode, how many buffers and which, and which one is read
            iris_.draw_mode = w[1];
            iris_.buffers = 0;
            for (unsigned i = 0; i < std::min(w[2], 4u); ++i) if (w[3 + i] < 4) iris_.buffers |= 1u << w[3 + i];
            iris_.read_buffer = w[7];
            choose_planes();
            break;
        }

        case 0x13F: s_.lighting = r(0) != 0; break;
        case 0x17F: break;
        case 0x12A: iris_light(w); break;
        case 0x1BF: s_.lights[w[0] & 7].on = false; break;
        case 0x02B: case 0x06B: iris_material(w, cmd == 0x06B); break;
        case 0x161:
            s_.scene_ambient = {r(0), r(1), r(2), 1};
            s_.local_viewer = w[3] != 0;
            s_.two_sided = w[4] != 0;
            for (Light& l : s_.lights) l.attenuation = {r(5), r(6), r(7)};
            break;
        case 0x08A: iris_.color_sets = w[0]; break;

        case 0x08B: iris_.cueing = w[0] != 0; break;
        case 0x1E1:
            iris_.cue_from = r(0), iris_.cue_to = r(1);
            for (unsigned i = 0; i < 3; ++i) iris_.cue_slope[i] = r(2 + i), iris_.cue_offset[i] = r(5 + i);
            break;
        case 0x0CB: s_.fog = r(0) != 0; break;
        case 0x146:  // the exponents have a factor, so that a density of 1 hides all at a distance of 1
            s_.fog_color = {r(3), r(4), r(5), 1};
            if (w[0] == 3 || w[0] == 5) s_.fog_mode = 0x2601, s_.fog_start = r(1), s_.fog_end = r(2);
            else if (w[0] == 6 || w[0] == 7) s_.fog_mode = 0x801, s_.fog_density = r(1) * std::sqrt(5.5f);
            else s_.fog_mode = 0x800, s_.fog_density = r(1) * 5.5f;
            break;

        case 0x104:
            if (w[1] < 6) s_.clip_enabled = r(0) != 0 ? s_.clip_enabled | 1u << w[1] : s_.clip_enabled & ~(1u << w[1]);
            break;
        case 0x19E: {
            if (w.size() < 5) break;
            std::array<u32, 5> plane;
            std::copy_n(w.begin(), 5, plane.begin());
            plane[0] += 0x3000;
            iris_.on = false;  // the same as OpenGL's from here
            command(cmd, plane);
            iris_.on = true;
            break;
        }
        case 0x145: s_.generators[w[0] & 3].on = w[1] != 0; break;
        case 0x186: {
            auto& g = s_.generators[w[0] & 3];
            const Vec p{r(2), r(3), r(4), r(5)};
            g.mode = w[1] == 2 ? 0x2400 : w[1] == 3 ? 0x2401 : 0x2402;
            if (w[1] == 3) g.object = p;
            if (w[1] == 2) {
                const Matrix m = inverse(matrices_[1].back());
                for (unsigned c = 0; c < 4; ++c) g.eye[c] = p[0] * m[c * 4] + p[1] * m[c * 4 + 1] + p[2] * m[c * 4 + 2] + p[3] * m[c * 4 + 3];
            }
            break;
        }

        // Questions
        case 0x10E: tell(product(matrices_[0].back(), matrices_[1].back())); break;  // the whole way to the window; in the mode with one matrix just that
        case 0x14E: tell(matrices_[1].back()); break;
        case 0x18E: tell(matrices_[0].back()); break;
        case 0x1CE: tell(matrices_[2].back()); break;
        case 0x04D: answer_(std::array<u32, 1>{indexed() ? static_cast<u32>(static_cast<s32>(s_.index)) : pack_color(s_.color.data())}); break;
        case 0x08D: {
            const Vec& c = iris_.here_seen.clip;
            answer_(std::array<u32, 4>{bits(c[0]), bits(c[1]), bits(c[2]), bits(c[3])});
            break;
        }
        case 0x0CD:  // on the screen, not in the window
            answer_(std::array<u32, 2>{static_cast<u32>(static_cast<s32>(std::floor(s_.raster[0])) + window_x_), static_cast<u32>(static_cast<s32>(std::floor(s_.raster[1])) + window_y_)});
            break;

        case 0x1FB:  // the accumulation buffer: clear, add, load, return, multiply, add a value
            if (w.size() >= 2 && w[0] < 6) {
                const float value = r(1);
                accumulate(w[0] ? 0xFF + w[0] : 0, value);
            }
            break;
        case 0x14B:  // picking and selecting
            mode_command(0x0B0, std::array<u32, 1>{!w.empty() && w[0] ? 0x1C02u : 0x1C00u});
            names_.clear();
            break;
        case 0x1DB:  // a register, its bits, which of them: here only bit 0 of this one, clipping by window
            if (w.size() >= 3 && w[0] == 0x39 && (w[2] & 1)) everywhere_ = !(w[1] & 1);
            break;
        case 0x10B: mode_command(0x0B0, std::array<u32, 1>{!w.empty() && w[0] ? 0x1C01u : 0x1C00u}); break;  // feedback
        case 0x18F:  // passthrough: the program's own number between the rest
            if (mode_ == 0x1C01 && to_program && !w.empty()) to_program(std::array<u32, 3>{bits(176), bits(1), bits(static_cast<float>(static_cast<s16>(w[0])))});
            break;
        case 0x0E0:  // on?, 0, what alpha does (choose the samples; the same, and become 1; nothing), the mask (negative: its opposite), samples
            if (w.size() < 5) break;
            if (window_samples_ != w[4]) sample_window(w[4]);
            s_.multisample = w[0] != 0;
            s_.alpha_to_mask = w[2] < 2, s_.alpha_to_one = w[2] == 1;
            s_.sample_mask = true, s_.mask_value = std::abs(r(3)), s_.mask_inverted = std::signbit(r(3));
            break;
        case 0x16A: sample_positions(w.subspan(1)); break;
        case 0x049: case 0x10C: case 0x1CB: case 0x1CC: case 0x15B: break;
        case 0x0A8: case 0x054: break;
        default: return iris_pixels(cmd, w);
    }
    return true;
}

}  // namespace sg::ip19
