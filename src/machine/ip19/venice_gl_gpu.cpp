// SPDX-License-Identifier: GPL-2.0-or-later
// RealityEngine2: primitives handed to the host's graphics card
// (venice_gpu.h). Here they are only described; gpu/draw.comp does with them
// what venice_gl.cpp does.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/log.h"
#include "machine/ip19/venice_gl.h"

namespace vb::ip19 {

static constexpr u32 kDepthBit = 1u << VeniceGpu::kDepths, kStencilBit = 1u << VeniceGpu::kStencils;

void VenicePlanes::windows_changing(int y1, int y2) {
    for (int c = y1 / kChunk; c * kChunk < y2; ++c) {
        if (gpu) gpu->windows_changing(static_cast<unsigned>(c));
        ids_known_[static_cast<unsigned>(c)] = false;
    }
}

// Only rows with a window that shows the buffer have to come here.
void VenicePlanes::show() const {
    if (!gpu) return;
    std::array<std::bitset<256>, 2> in;
    for (unsigned id = 0; id < 256; ++id) in[shown[id] & 1].set(id);
    std::vector<std::pair<unsigned, unsigned>> wanted;
    for (unsigned c = 0; c < VeniceGpu::kChunks; ++c) {
        if (!ids_known_[c]) {
            constexpr std::size_t kSize = std::size_t{kWidth} * kChunk;
            ids_[c].reset();
            for (std::size_t i = c * kSize; i < (c + 1) * kSize; ++i) ids_[c].set(window[i]);
            ids_known_[c] = true;
        }
        for (unsigned b = 0; b < 2; ++b) if (gpu->on_card(b, c) && (ids_[c] & in[b]).any()) wanted.emplace_back(b, c);
    }
    gpu->fetch(wanted);
}

VeniceGpu* VeniceGl::card() {
    if (everywhere_) return nullptr;  // (rare, and seldom much)
    if (planes_->gpu && planes_->gpu->failed()) {
        VB_LOG(Error, "venice", "the graphics card (%s) stopped answering: drawing on the processor from here on", planes_->gpu->device().c_str());
        planes_->gpu.reset();
    }
    return planes_->gpu.get();
}

// What a fragment can need or change
u32 VeniceGl::card_planes() const {
    if (samples_) return card_state_.targets | kDepthBit | kStencilBit | 1u << VeniceGpu::kSamplesAt;
    return card_state_.targets | (s_.depth_test ? kDepthBit : 0) | (s_.stencil_test ? kStencilBit : 0);
}

bool VeniceGl::card_state(VeniceGpu& gpu) {
    target_changed();
    const u32 targets = target_set_;
    if (!card_stale_ && targets == card_state_.targets && indexed() == ((card_state_.flags & gpu::kIndex) != 0) && card_forgotten_ == gpu.forgotten())
        return card_usable_;
    gpu::State o{};
    const auto on = [&](bool set, u32 flag) { if (set) o.flags |= flag; };
    on(s_.fog, gpu::kFog), on(s_.alpha_test, gpu::kAlphaTest), on(s_.depth_test, gpu::kDepthTest), on(s_.depth_write, gpu::kDepthWrite);
    on(s_.stencil_test, gpu::kStencil), on(blends(), gpu::kBlend), on(combines(), gpu::kLogic), on(indexed(), gpu::kIndex);
    on(s_.stipple_polygons, gpu::kStipple);
    o.window = window_id_ & 0xFF, o.targets = targets;
    o.ox = window_x_, o.oy = VenicePlanes::kHeight - 1 - window_y_;
    o.mask = indexed() ? s_.index_mask : s_.color_mask;
    o.alpha_func = s_.alpha_func, o.alpha_ref = s_.alpha_ref, o.depth_func = s_.depth_func;
    o.st_func = s_.stencil_func, o.st_ref = s_.stencil_ref, o.st_mask = s_.stencil_mask, o.st_write = s_.stencil_write;
    std::copy(s_.stencil_ops.begin(), s_.stencil_ops.end(), o.st_ops);
    o.blend_src = s_.blend_source, o.blend_dst = s_.blend_dest, o.blend_eq = s_.blend_equation, o.logic_op = s_.logic_op;
    std::copy(s_.blend_color.begin(), s_.blend_color.end(), o.blend_colour);
    o.fog_mode = s_.fog_mode, o.fog_density = s_.fog_density, o.fog_start = s_.fog_start, o.fog_end = s_.fog_end;
    std::copy_n(s_.fog_color.begin(), 3, o.fog_colour);
    if (s_.stipple_polygons) std::copy(s_.polygon_pattern.begin(), s_.polygon_pattern.end(), o.stipple);
    o.samples = samples_, o.sample_mask = kAllSamples;
    if (sampling()) {
        on(true, gpu::kMultisample), on(s_.alpha_to_mask, gpu::kAlphaToMask), on(s_.alpha_to_one, gpu::kAlphaToOne);
        if (s_.sample_mask) o.sample_mask = masked_samples();
        for (u32 i = 0; i < samples_; ++i) o.sample_x[i] = s_.sample_at[i][0], o.sample_y[i] = s_.sample_at[i][1];
    }
    card_usable_ = true;
    if (textured()) {
        const auto& t = texture_;
        on(true, gpu::kTex), on(t.clamp[0], gpu::kClampS), on(t.clamp[1], gpu::kClampT), on(t.clamp[2], gpu::kClampR);
        on(t.mag_linear, gpu::kMagLinear), on(t.levels, gpu::kMipmaps), on(t.alpha_kept, gpu::kAlphaKept);
        o.min_filter = t.min_filter, o.environment = t.environment;
        std::copy_n(t.color.begin(), 3, o.env_colour);
        o.levels = static_cast<u32>(std::min<std::size_t>(t.images.size(), gpu::kLevels));
        using More = Texture::More;
        const bool sharpen = t.more == More::Sharpen && o.levels > 1, detail = t.more == More::Detail && t.detail, table = t.table_on && t.table;
        on(sharpen, gpu::kSharpen), on(detail, gpu::kDetail), on(t.detail_adds, gpu::kDetailAdds), on(table, gpu::kTable);
        on(t.more_color, gpu::kMoreColour), on(t.more_alpha, gpu::kMoreAlpha);
        if (sharpen || detail) std::copy_n((sharpen ? sharpen_ : detail_).begin(), gpu::kCurve, o.curve);
        if (detail) {
            o.detail_repeats[0] = static_cast<float>(t.images[0]->width) * t.detail_repeats / static_cast<float>(t.detail->width);
            o.detail_repeats[1] = static_cast<float>(t.images[0]->height) * t.detail_repeats / static_cast<float>(t.detail->height);
        }
        std::array<std::shared_ptr<const VeniceTexels>, gpu::kImages> images;
        std::copy_n(t.images.begin(), o.levels, images.begin());
        if (detail) images[gpu::kLevels] = t.detail;
        if (table) images[gpu::kLevels + 1] = t.table;
        for (u32 i = 0; i < gpu::kImages; ++i)
            if (images[i]) o.tw[i] = static_cast<u32>(images[i]->width), o.th[i] = static_cast<u32>(images[i]->height), o.td[i] = static_cast<u32>(images[i]->depth);
        card_usable_ = gpu.textures(images, o.tat);
    }
    card_forgotten_ = gpu.forgotten();
    card_stale_ = false;
    if (std::memcmp(&o, &card_state_, sizeof o) == 0) return card_usable_;
    card_state_ = o;
    card_batch_ = 0;
    return card_usable_;
}

bool VeniceGl::card_add(gpu::Item& item, int x1, int y1, int x2, int y2, u32 planes, double work, unsigned span) {
    VeniceGpu* const gpu = card();
    if (!gpu || !card_state(*gpu)) return false;
    if (planes == kFragments) planes = card_planes();
    x1 = std::max(x1, x1_), y1 = std::max(y1, y1_), x2 = std::min(x2, x2_), y2 = std::min(y2, y2_);
    if (x1 >= x2 || y1 >= y2 || !planes) return true;
    const u64 batch = gpu->begin(span);
    if (card_batch_ != batch) card_batch_ = batch, card_index_ = gpu->add_state(card_state_);
    item.state = card_index_;
    item.xa = card_state_.ox + x1, item.xb = card_state_.ox + x2 - 1;
    item.ya = card_state_.oy - (y2 - 1), item.yb = card_state_.oy - y1;
    if (span) std::memcpy(gpu->span(span, item.ref[0]), span_.data(), span_.size() * sizeof(float));
    gpu->add(item, planes, work * std::max(1u, samples_));
    return true;
}

// Of the light, what is the same for all corners until something about it changes.
void VeniceGl::describe_lighting() {
    lighting_stale_ = false;
    lighting_batch_ = 0;
    gpu::Lighting& to = lighting_;
    const auto put = [](const auto& from, float* at) { std::copy_n(from.begin(), 3, at); };
    std::copy(normal_matrix_.begin(), normal_matrix_.end(), to.normal);
    to.flags = (s_.normalize ? gpu::kNormalize : 0) | (s_.two_sided ? gpu::kTwoSided : 0) | (s_.local_viewer ? gpu::kLocalViewer : 0);
    put(s_.scene_ambient, to.scene);
    for (u32 i = 0; i < 2; ++i) {
        const Material& m = s_.materials[i];
        gpu::Side& side = to.side[i];
        put(m.ambient, side.ambient), put(m.specular, side.specular), put(m.emission, side.emission);
        std::copy(m.diffuse.begin(), m.diffuse.end(), side.diffuse);
        side.shininess = m.shininess;
        side.from_colour = 0;
        if (!s_.color_material || (s_.color_material_face != 0x408 && s_.color_material_face != 0x404 + i)) continue;
        switch (s_.color_material_mode) {
            case 0x1200: side.from_colour = 1; break;
            case 0x1201: side.from_colour = 2; break;
            case 0x1202: side.from_colour = 4; break;
            case 0x1600: side.from_colour = 8; break;
            case 0x1602: side.from_colour = 3; break;
            default: break;
        }
    }
    to.lamps = lamp_count_;
    for (unsigned i = 0; i < lamp_count_; ++i) {
        const Lamp& known = lamps_[i];
        const Light& l = *known.light;
        gpu::Lamp& lamp = to.lamp[i];
        const bool near = l.position[3] != 0;
        lamp.kind = (near ? gpu::kNear : 0) | (l.cutoff != 180 ? gpu::kSpot : 0);
        put(l.ambient, lamp.ambient), put(l.diffuse, lamp.diffuse), put(l.specular, lamp.specular);
        for (unsigned k = 0; k < 3; ++k) lamp.to[k] = near ? l.position[k] / l.position[3] : known.to[k];
        put(known.half, lamp.middle), put(known.axis, lamp.axis), put(l.attenuation, lamp.attenuation);
        lamp.edge = known.edge, lamp.exponent = l.exponent;
    }
}

u32 VeniceGl::card_corner(VeniceGpu& gpu, const Vertex& v) {
    if (v.corner_batch == card_batch_) return v.corner;
    gpu::Corner c;
    c.x = v.x, c.y = v.y, c.z = v.z, c.q = v.q;
    std::copy_n(v.eye.begin(), 3, c.eye);
    std::copy(v.color.begin(), v.color.end(), c.colour);
    std::copy(v.tex.begin(), v.tex.end(), c.tex);
    std::copy_n(v.back.begin(), 3, c.normal);
    c.lighting = gpu::kUnlit, c.unused = 0;
    if (lit()) {
        if (lights_stale_) prepare_lights();
        if (normal_stale_) eye_normal();
        if (lighting_stale_) describe_lighting();
        if (lighting_batch_ != card_batch_) lighting_batch_ = card_batch_, lighting_index_ = gpu.add_lighting(lighting_);
        c.lighting = lighting_index_;
    }
    v.corner_batch = card_batch_;
    return v.corner = gpu.add_corner(c);
}

// The first part of triangle(); gpu/geometry.comp does the rest.
bool VeniceGl::card_raw(const Vertex& a, const Vertex* b, const Vertex* c, const Vertex* flat, bool back, float offset) {
    VeniceGpu* const gpu = card();
    if (!gpu || !card_state(*gpu)) return false;
    const auto grid = [](float v) {
        const double x = std::clamp(v, -32768.0f, 32767.0f) * 16;
        return static_cast<int>(x + std::copysign(0.5, x));
    };
    const int ax = grid(a.x), ay = grid(a.y), bx = grid(b->x), by = grid(b->y), cx = grid(c->x), cy = grid(c->y);
    const auto [left, right] = std::minmax({ax, bx, cx});
    const auto [low, high] = std::minmax({ay, by, cy});
    if (right - left >= 32000 || high - low >= 32000) return false;
    const int area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
    if (area == 0) return true;
    if (area < 0) std::swap(b, c);
    const int x1 = std::max(x1_, left >> 4), x2 = std::min(x2_, (right >> 4) + 1), y1 = std::max(y1_, low >> 4), y2 = std::min(y2_, (high >> 4) + 1);
    const u32 planes = card_planes();
    if (x1 >= x2 || y1 >= y2 || !planes) return true;
    const u64 batch = gpu->begin();
    if (card_batch_ != batch) card_batch_ = batch, card_index_ = gpu->add_state(card_state_);
    gpu::Raw t;
    t.state = card_index_;
    t.xa = card_state_.ox + x1, t.xb = card_state_.ox + x2 - 1, t.ya = card_state_.oy - (y2 - 1), t.yb = card_state_.oy - y1;
    t.corner[0] = card_corner(*gpu, a), t.corner[1] = card_corner(*gpu, *b), t.corner[2] = card_corner(*gpu, *c);
    t.flat_corner = flat ? card_corner(*gpu, *flat) : gpu::kNone, t.back = back;
    t.offset = offset;
    const double work = std::min(std::abs(static_cast<double>(area)) / 512, static_cast<double>(x2 - x1) * (y2 - y1));
    gpu->add(t, planes, work * std::max(1u, samples_));
    return true;
}

bool VeniceGl::card_line(const Vertex& a, const Vertex& b, bool steep, int first, int last, int step, int width) {
    VeniceGpu* const gpu = card();
    if (!gpu || !card_state(*gpu) || std::abs(last) > 16384 || std::abs(first) > 16384 || width > 1024) return false;
    if (first == last) return true;
    const float from = steep ? a.y : a.x, to = steep ? b.y : b.x, across = steep ? a.x : a.y, end = steep ? b.x : b.y;
    gpu::Item t{};
    t.kind = gpu::kLine;
    t.at[0] = first, t.at[1] = last;
    t.dx[0] = step, t.dx[1] = width, t.dx[2] = steep;
    t.ref[0] = static_cast<int>(stipple_at_);
    t.ref[1] = static_cast<int>(s_.stipple_lines ? (s_.line_pattern & 0xFFFF) | std::clamp(s_.line_factor, 1u, 0x7FFFu) << 16 : 0x1FFFF);
    t.scale = std::abs(to - from);
    t.offset = to != from ? (end - across) / (to - from) : 0;
    t.f[0] = from, t.f[1] = across, t.f[2] = end - across;
    for (unsigned i = 0; i < 4; ++i) {
        t.c[i] = a.color[i], t.c[4 + i] = b.color[i] - a.color[i];
        t.tex[i] = a.tex[i] * a.q, t.tex[4 + i] = b.tex[i] * b.q - a.tex[i] * a.q;
    }
    t.z[0] = a.z, t.z[1] = b.z - a.z;
    t.eye[0] = a.eye[2], t.eye[1] = b.eye[2] - a.eye[2];
    const int low = std::min(first, last - step), high = std::max(first, last - step) + 1;
    const auto cell = [](float v) { return static_cast<int>(std::floor(std::clamp(v, -16384.0f, 16384.0f))); };
    const int near = cell(std::min(across, end)) - width - 1, far = cell(std::max(across, end)) + width + 2;
    const double work = static_cast<double>(high - low) * width;
    return steep ? card_add(t, near, low, far, high, kFragments, work) : card_add(t, low, near, high, far, kFragments, work);
}

bool VeniceGl::card_box(int x, int y, int size, float z, const Vec& color, float distance) {
    VeniceGpu* const gpu = card();
    if (!gpu || !card_state(*gpu)) return false;
    gpu::Item t{};
    t.kind = gpu::kBox;
    std::copy(color.begin(), color.end(), t.c);
    t.z[0] = z, t.eye[0] = distance;
    return card_add(t, x, y, x + size, y + size, kFragments, static_cast<double>(size) * size);
}

bool VeniceGl::card_disc(const Vertex& v, float radius, const Vec& color, int x1, int y1, int x2, int y2) {
    gpu::Item t{};
    t.kind = gpu::kDisc;
    std::copy(color.begin(), color.end(), t.c);
    t.z[0] = v.z, t.eye[0] = std::abs(v.eye[2]);
    t.f[0] = v.x, t.f[1] = v.y, t.f[2] = radius;
    return card_add(t, x1, y1, x2, y2, kFragments, static_cast<double>(x2 - x1) * (y2 - y1));
}

bool VeniceGl::card_clear(u32 mask, u32 color) {
    VeniceGpu* const gpu = card();
    if (!gpu || !card_state(*gpu)) return false;
    gpu::Item t{};
    t.kind = gpu::kClear;
    const u32 which = (mask & 0x4000 ? 1u : 0) | ((mask & 0x100) && s_.depth_write ? 2u : 0) | (mask & 0x400 ? 4u : 0);
    t.at[0] = static_cast<int>(color), t.at[1] = static_cast<int>(which), t.at[2] = static_cast<int>(s_.clear_stencil);
    t.z[0] = s_.clear_depth;
    const u32 planes = samples_ ? kFragments : (which & 1 ? card_state_.targets : 0) | (which & 2 ? kDepthBit : 0) | (which & 4 ? kStencilBit : 0);
    return card_add(t, x1_, y1_, x2_, y2_, planes, static_cast<double>(std::max(0, x2_ - x1_)) * std::max(0, y2_ - y1_));
}

void VeniceGl::to_host(int y1, int y2, bool stencil) {
    if (!planes_->gpu) return;
    y1 = std::max(y1, y1_), y2 = std::min(y2, y2_);
    if (y1 >= y2) return;
    const int top = VenicePlanes::kHeight - (window_y_ + y2), bottom = VenicePlanes::kHeight - (window_y_ + y1);
    for (unsigned t = 0; t < target_count_; ++t) planes_->host(number_of(*targets_[t]), top, bottom, true);
    if (samples_) planes_->host(VeniceGpu::kSamplesAt, top, bottom, true);
    if (s_.depth_test || samples_) planes_->host(VeniceGpu::kDepths, top, bottom, true);
    if (s_.stencil_test || stencil || samples_) planes_->host(VeniceGpu::kStencils, top, bottom, true);
}

bool VeniceGl::spans_begin() {
    VeniceGpu* const gpu = card();
    span_.clear();
    return spanning_ = gpu && card_state(*gpu);
}

void VeniceGl::spans_end() {
    if (spanning_) span_flush();
    spanning_ = false;
}

void VeniceGl::span_flush() {
    if (span_.empty()) return;
    gpu::Item t{};
    t.kind = gpu::kSpan;
    const int n = static_cast<int>(span_.size() / gpu::kSpanWords);
    card_add(t, span_x_, span_y_, span_x_ + n, span_y_ + 1, kFragments, n, static_cast<unsigned>(n));
    span_.clear();
}

}  // namespace vb::ip19
