// SPDX-License-Identifier: GPL-2.0-or-later
// GR2: GL primitives handed to the host's graphics card (gr2_gpu.h). Here
// they are only described; gr2_gpu/draw.comp does with them what gr2_gl.cpp
// has gr2_raster.cpp do.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "machine/ip22/gr2_engine.h"

namespace vb::ip22 {

using namespace gr2gpu;

// (The overlay and popup planes are drawn here: rarely, and little.)
Gr2Gpu* Gr2Engine::card() {
    Gr2Gpu* const gpu = re_.gpu();
    if (!gpu || gl_.aux_draw) return nullptr;
    if (!std::exchange(card_.stale, false)) return gpu;
    const GlState& g = gl_;
    State o{};
    const auto on = [&](bool set, u32 flag) { if (set) o.flags |= flag; };
    bool parts = false;
    card_.bounds = visible_bounds(parts);
    on(g.smooth, kSmooth), on(ci(), kIndex), on(blending() && !ci(), kBlend), on(g.stipple_on, kStipple), on(g.dither, kDither);
    on(g.ztest, kDepthTest), on(g.stencil[0] & 1, kStencil), on(window_test(), kWindow), on(parts, kParts);
    o.format = g.format, o.mask = g.masks[g.swap & 1], o.op = g.logic_op;
    o.depth_func = g.zfunc, o.depth_mask = g.zmask;
    o.st_ref = g.stencil[1] & 0xFF, o.st_func = g.stencil[2] & 7, o.st_cmask = g.stencil[3] & 0xFF, o.st_wmask = g.stencil_write;
    for (unsigned k = 0; k < 3; ++k) o.st_ops[k] = g.stencil[4 + k] & 0xF;
    o.blend_src = g.blend_fast ? 4 : g.blend_src, o.blend_dst = g.blend_fast ? 5 : g.blend_dst;
    o.window = g.clip_wid & 0xF, o.ox = g.win_x, o.oy = g.win_y;
    if (parts) {
        o.parts = std::min(g.clip_n, 4u);
        for (u32 k = 0; k < o.parts; ++k) {
            const Rect& r = g.clip[k];
            const int edge[] = {r.x0, r.y0, r.x1, r.y1};
            std::copy_n(edge, 4, o.part + 4 * k);
        }
    }
    if (g.stipple_on) std::copy(g.stipple.begin(), g.stipple.end(), o.stipple);
    if (std::memcmp(&o, &card_.state, sizeof o)) card_.state = o, card_.batch = 0;
    return gpu;
}

// Room for an item, and the state in its batch.
void Gr2Engine::card_place(Gr2Gpu& gpu) {
    const u64 batch = gpu.begin();
    if (card_.batch != batch) card_.batch = batch, card_.place = gpu.add_state(card_.state);
}

void Gr2Engine::card_add(Gr2Gpu& gpu, Item& item, Rect box, bool pixels, bool depth, double work) {
    const Rect& r = card_.bounds;
    box = {std::max(box.x0, r.x0), std::max(box.y0, r.y0), std::min(box.x1, r.x1), std::min(box.y1, r.y1)};
    if (box.x0 >= box.x1 || box.y0 >= box.y1) return;
    card_place(gpu);
    item.state = card_.place;
    item.xa = box.x0, item.xb = box.x1 - 1, item.ya = box.y0, item.yb = box.y1 - 1;
    gpu.add(item, pixels, depth, work);
    if (pixels) re_.card_drew(item.ya, item.yb, work);
}

u32 Gr2Engine::card_corner(Gr2Gpu& gpu, Vertex& v) {
    if (v.batch == card_.batch) return v.corner;
    Corner c;
    c.x = v.x, c.y = v.y, c.z = v.z, c.q = 1;
    const auto eye = v.seen_from();
    std::copy(eye.begin(), eye.end(), c.eye);
    std::copy(v.c.begin(), v.c.end(), c.colour);
    std::copy(v.normal.begin(), v.normal.end(), c.normal);
    std::fill(std::begin(c.tex), std::end(c.tex), 0.0f);
    c.lighting = kUnlit, c.fog = v.fog;
    if (v.dark) {
        if (lighting_batch_ != card_.batch) lighting_batch_ = card_.batch, lighting_place_ = gpu.add_lighting(lighting_);
        c.lighting = lighting_place_;
    }
    v.batch = card_.batch;
    return v.corner = gpu.add_corner(c);
}

// The first part of fill_polygon(); gr2_gpu/geometry.comp does the rest. The corners are on the screen; `flat` (or null)
// gives it its colour as a whole, `back`: its back is seen.
bool Gr2Engine::card_triangle(Vertex& a, Vertex& b, Vertex& c, Vertex* flat, bool back) {
    Gr2Gpu* const gpu = card();
    if (!gpu) return false;
    std::array<Vertex*, 3> v{&a, &b, &c};
    // The light by colour index is worked out here, and so may be that on some of its vertices.
    if (ci()) for (Vertex* p : v) light(*p);
    if (ci() && flat) light(*flat);
    if (back && gl_.light.two_sided && gl_.light.on && !(a.dark && b.dark && c.dark && (!flat || flat->dark))) return false;
    std::array<int, 3> x, y;
    for (unsigned k = 0; k < 3; ++k) {
        if (!(std::abs(v[k]->x) < 2000 && std::abs(v[k]->y) < 2000)) return false;  // (more might not fit the shader's integers)
        x[k] = static_cast<int>(v[k]->x * 16), y[k] = static_cast<int>(v[k]->y * 16);
    }
    const int area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    if (!area) return true;
    if (area < 0) std::swap(v[1], v[2]);
    // The pixels whose centres can be inside.
    const auto first = [](int at) { return (at + 7) >> 4; };
    const Rect& r = card_.bounds;
    const int x0 = std::max(first(std::min({x[0], x[1], x[2]})), r.x0), x1 = std::min(first(std::max({x[0], x[1], x[2]})), r.x1);
    const int y0 = std::max(first(std::min({y[0], y[1], y[2]})), r.y0), y1 = std::min(first(std::max({y[0], y[1], y[2]})), r.y1);
    if (x0 >= x1 || y0 >= y1) return true;
    card_place(*gpu);
    Raw t{};
    t.state = card_.place;
    t.xa = x0, t.xb = x1 - 1, t.ya = y0, t.yb = y1 - 1;
    for (unsigned k = 0; k < 3; ++k) t.corner[k] = card_corner(*gpu, *v[k]);
    t.flat_corner = flat ? card_corner(*gpu, *flat) : kNone, t.back = back;
    const double work = std::min(std::abs(static_cast<double>(area)) / 512, static_cast<double>(x1 - x0) * (y1 - y0));
    gpu->add(t, depth_stencil(), work);
    re_.card_drew(y0, y1 - 1, work + 1);
    return true;
}

void Gr2Engine::card_box(Gr2Gpu& gpu, const Rect& box, u32 pattern, const std::array<u32, 3>& c, float alpha, float z, bool tests) {
    Item t{};
    t.kind = kFlat;
    t.x[0] = box.x0, t.u[0] = pattern, t.u[1] = tests;
    for (unsigned k = 0; k < 3; ++k) t.c[k] = static_cast<float>(c[k] >> 11);
    t.c[3] = std::clamp(alpha, 0.0f, 1.0f) * 255, t.z[0] = z;
    card_add(gpu, t, box, true, tests && depth_stencil(), static_cast<double>(box.x1 - box.x0) * (box.y1 - box.y0));
}

bool Gr2Engine::card_run(int x, int y, int n, u32 pattern, const V4& c) {
    if (y < 0 || y >= kHeight) return false;
    Gr2Gpu* const gpu = card();
    if (!gpu || !gpu->on_card(y)) return false;
    card_box(*gpu, {x, y, x + n, y + 1}, pattern, fixed(c), 1, 0, false);
    return true;
}

}  // namespace vb::ip22
