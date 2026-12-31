// SPDX-License-Identifier: GPL-2.0-or-later
// IMPACT: GL primitives handed to the host's graphics card (impact_gpu.h).
// Here they are only described; gpu/draw.comp does what impact_gl.cpp does
// with them.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/log.h"
#include "machine/ip22/impact.h"

namespace vb::ip22 {

namespace {

int half(u32 v) { return static_cast<s16>(v & 0xFFFF); }
float field12(u32 v) { return static_cast<float>(v & 0xFFF) / 4095.0f; }

// The texture's part of the state, as ImpactSampler works it out.
void set_texture(gpu::State& o, const GeTexture& t, const ImpactTram& tram) {
    using namespace gpu;
    const u32 m1 = t.mode1, m2 = t.mode2;
    auto on = [&](bool set, u32 flag) {
        if (set) o.flags |= flag;
    };
    const bool clamp_s = m2 & 1u << 11, clamp_t = m2 & 1u << 12, gl_clamp = m2 & 1u << 14;
    const bool mag = m2 & 1u << 7, min = m2 & 1u << 8;
    o.top = (m2 & 1u << 19) && (m2 & 1u << 5) ? static_cast<int>(t.lod & 0xF) : 0;
    on(true, kTex), on(t.fog, kFog);
    on(clamp_s, kClampS), on(clamp_t, kClampT), on(clamp_s && gl_clamp, kGlClampS), on(clamp_t && gl_clamp, kGlClampT);
    on(mag, kMagLinear), on(min, kMinLinear), on(m2 & 1u << 6, kMipLinear), on(m2 & 1u << 16, kNoBorder);
    on(o.top || mag != min || t.detail(), kFootprint);

    // Where the components are.
    const u32 nc = ((m1 >> 3) & 3) + 1, sel = (m1 >> 7) & 3, size = (m2 >> 2) & 3;
    o.comps = nc;
    o.depth = size == 0 ? 1 : size == 2 ? 3 : 2;
    o.cell = tram.cell_nibbles(o.depth, nc);
    for (u32 k = 0; k < nc; ++k) o.shift[k] = tram.comp_offset(sel, nc, k, o.depth);
    o.log_w = t.size & 0xF, o.log_h = (t.size >> 4) & 0xF;
    for (u32 lv = 0; lv < 16; ++lv) {
        const u32 w = 1u << (o.log_w > lv ? o.log_w - lv : 0), h = 1u << (o.log_h > lv ? o.log_h - lv : 0);
        o.base[lv] = static_cast<u32>(tram.level_base(t.pages[lv], w, h, o.cell));
        o.border[lv] = static_cast<u32>(tram.border_base(t.border_pages[lv], w, h, o.cell));
    }

    if (t.detail()) {
        on(true, kDetail);
        o.detail_base = static_cast<u32>(tram.detail_base(t, o.cell)), o.log_detail = t.log_detail();
        for (unsigned k = 0; k < 32; ++k) o.detail_weight[k] = t.detail_weight(k);
    }

    // The environment, by texel class.
    const u32 cls = (m1 >> 9) & 7;
    o.env_mode = (m1 >> 1) & 3;
    on(cls != 1, kHasColour), on(cls == 3, kIntensity);
    const bool rgb = cls != 1 && cls != 2 && cls != 3 && nc >= 3;
    on(rgb, kTexRgb);
    on(cls == 1 || cls == 3 || nc == (rgb ? 4u : 2u), kHasAlpha);
    o.alpha_from = cls == 1 || cls == 3 ? 0 : rgb ? 3 : 1;
    o.env_c[0] = field12(t.env_rg), o.env_c[1] = field12(t.env_rg >> 12), o.env_c[2] = field12(t.env_b);
    o.env_a = field12(t.env_b >> 12);
    for (unsigned k = 0; k < 3; ++k) o.fog_colour[k] = t.fog_colour[k];
    const float r = field12(t.bcolour_rg), g = field12(t.bcolour_rg >> 12), b = field12(t.bcolour_ba), a = field12(t.bcolour_ba >> 12);
    const std::array<float, 4> border = cls == 1   ? std::array<float, 4>{a, 0, 0, 0}
                                        : cls == 2 ? std::array<float, 4>{r, a, 0, 0}
                                        : cls == 3 ? std::array<float, 4>{r, 0, 0, 0}
                                                   : std::array<float, 4>{r, g, b, a};
    std::copy(border.begin(), border.end(), o.border_colour);
}

}  // namespace

bool Impact::use_gpu(std::string& error) {
    fifo_->drain();
    settle();
    own_pixels();
    ImpactGpu::Memory m;
    for (unsigned e = 0; e < 2; ++e) m.rows[e] = row_written_[e].data();
    zst_.resize(std::size_t{kFbSize} * kFbSize);
    m.zst = zst_.data();
    m.cid = cid_.data();
    gpu_state_ = GpuState{};
    gpu_ = ImpactGpu::create(m, error);
    if (!gpu_) return false;
    for (unsigned e = 0; e < 2; ++e) {
        std::copy(pixels_own_[e].begin(), pixels_own_[e].end(), gpu_->pixels(e));
        pixmem_[e] = {gpu_->pixels(e), pixels_own_[e].size()};
    }
    // What the board holds already.
    for (unsigned p = 0; p < kPages; ++p) gpu_->host_page(p, true);
    for (int y = 0; y < static_cast<int>(kFbSize); y += static_cast<int>(ImpactGpu::kZstRows)) gpu_->host_zst(y, true), gpu_->cid_changed(y);
    tram_.take_changed([this](unsigned page) { gpu_->tram_changed(tram_.data(), page); });
    return true;
}

void Impact::own_pixels() {
    for (unsigned e = 0; e < 2; ++e) {
        if (pixmem_[e].data() != pixels_own_[e].data()) std::copy(pixmem_[e].begin(), pixmem_[e].end(), pixels_own_[e].begin());
        pixmem_[e] = pixels_own_[e];
    }
}

ImpactGpu* Impact::gpu() {
    if (gpu_ && gpu_->failed()) {
        VB_LOG(Error, "impact", "the graphics card (%s) stopped answering: drawing on the processor from here on", gpu_->device().c_str());
        own_pixels();
        gpu_.reset();
    }
    return gpu_.get();
}

// Describes the state `d`, unless it is the last one still; whether the card can draw with it.
bool Impact::gpu_ready(const GeDraw& d) {
    using namespace gpu;
    GpuState& s = gpu_state_;
    if (!s.known || !(d.serial && s.d.serial ? d.serial == s.d.serial : d == s.d)) {
        s.d = d, s.plan = store_plan(gl_target(d)), s.known = true, s.batch = 0;
        const StorePlan& p = s.plan;
        s.usable = p.puts == 1 && !p.overlay && !p.unhandled && (!d.tex.on || d.tex.plain());
        if (s.usable) {
            State& o = s.state = State{};
            auto on = [&](bool set, u32 flag) {
                if (set) o.flags |= flag;
            };
            const unsigned field = (d.pp1 >> 14) & 0x7F;
            on(d.alpha_test, kAlphaTest), on(d.depth_test, kDepthTest), on(d.depth_write, kDepthWrite), on(d.stencil, kStencil);
            on(d.blend, kBlend), on(d.ci, kIndex), on(d.poly_stipple, kStipple);
            on(p.dither, kDither), on(p.size36, kSize36), on(p.logic, kLogic), on(field == 2 || field == 4, kPairB);
            o.ox = half(d.origin), o.oy = half(d.origin >> 16);
            o.type = p.type, o.op = p.op;
            o.mask_lo = static_cast<u32>(p.mask[0]), o.mask_hi = static_cast<u32>(p.mask[0] >> 32);
            o.alpha_func = d.alpha_func, o.alpha_ref = d.alpha_ref, o.depth_func = d.depth_func;
            o.blend_src = d.blend_src, o.blend_dst = d.blend_dst, o.blend_eq = d.blend_eq;
            std::copy(d.blend_color.begin(), d.blend_color.end(), o.blend_colour);
            o.st_func = d.st_func, o.st_ref = d.st_ref, o.st_cmask = d.st_cmask, o.st_wmask = d.st_wmask;
            std::copy(d.st_ops.begin(), d.st_ops.end(), o.st_ops);
            std::copy(d.stipple.begin(), d.stipple.end(), o.stipple);
            o.cid_match = (d.pp1winmode >> 4) & 0xF;
            for (unsigned n = 0; n < 4; ++n) {  // the masks that keep their inside are in the items' boxes
                if ((d.winmode & (0x11u << n)) != (1u << n)) continue;
                int* const q = o.outside + 4 * o.outs++;
                q[0] = half(d.masks[n][0] >> 16), q[1] = half(d.masks[n][0]);
                q[2] = half(d.masks[n][1] >> 16), q[3] = half(d.masks[n][1]);
            }
            if (d.tex.on) set_texture(o, d.tex, tram_);
        }
    }
    return s.usable;
}

// The place of that state in the batch that the next item goes to.
u32 Impact::gpu_place() {
    GpuState& s = gpu_state_;
    const u64 batch = gpu_->begin({s.plan.page[0], std::max(1u, (rss_[kDrbSize] >> 2) & 15), engines() == 2});
    if (s.batch != batch) s.batch = batch, s.index = gpu_->add_state(s.state);
    return s.index;
}

// An item in the state `d`, its box cut to what can be drawn. The kind, and
// what goes with it, is set already.
bool Impact::gpu_add(const GeDraw& d, gpu::Item& item, int xa, int xb, int ya, int yb, double work, bool clear_zst) {
    const int ox = half(d.origin), oy = half(d.origin >> 16);
    if (!gpu_ready(d) || (!clear_zst && !rows_apart(xb + ox, yb + oy))) return false;
    item.state = gpu_place();
    item.xa = xa, item.xb = xb, item.ya = ya, item.yb = yb;
    gpu_->add(item, ox, oy, !clear_zst, clear_zst || d.depth_test || d.stencil, work);
    pixels_drawn_ += static_cast<u64>(work);  // about
    return true;
}

bool Impact::gpu_triangle(const GeDraw& d, const GeVertex& a, const GeVertex& b, const GeVertex& c, float area, int xa, int xb,
                          int ya, int yb) {
    gpu::Item t{};
    t.kind = gpu::kTriangle;
    const std::array<const GeVertex*, 3> v{&a, area < 0 ? &c : &b, area < 0 ? &b : &c};  // counter-clockwise
    for (unsigned i = 0; i < 3; ++i) {
        const GeVertex& p = *v[i];
        const GeVertex& r = *v[(i + 1) % 3];
        t.x[i] = p.x, t.y[i] = p.y, t.z[i] = p.z, t.fog[i] = p.fog;
        for (unsigned k = 0; k < 4; ++k) t.c[4 * i + k] = p.c[k];
        t.tq[3 * i] = p.t[0] * p.w, t.tq[3 * i + 1] = p.t[1] * p.w, t.tq[3 * i + 2] = p.t[3] * p.w;
        t.ex[i] = r.x - p.x, t.ey[i] = r.y - p.y;
        // As in ge_triangle(): left and bottom edges.
        if (t.ey[i] < 0 || (t.ey[i] == 0 && t.ex[i] > 0)) t.u[0] |= 1u << i;
    }
    t.area = std::abs(area);
    return gpu_add(d, t, xa, xb, ya, yb, std::min(static_cast<double>(t.area) / 2, static_cast<double>(xb - xa + 1) * (yb - ya + 1)));
}

bool Impact::ge_takes_raw(const GeDraw& d) { return gpu() && gpu_ready(d); }

// As ge_triangle() and gpu_triangle(); gpu/geometry.comp does the rest.
bool Impact::ge_raw(const GeDraw& d, std::array<GeCorner*, 3> v, GeCorner* flat, bool back, float offset, GeLighting& lighting) {
    const auto &a = v[0]->at, &b = v[1]->at, &c = v[2]->at;
    const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (area == 0 || !std::isfinite(area)) return true;
    const int ox = half(d.origin), oy = half(d.origin >> 16);
    gpu::Raw t{};
    t.xa = static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))), t.xb = static_cast<int>(std::ceil(std::max({a.x, b.x, c.x})));
    t.ya = static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))), t.yb = static_cast<int>(std::ceil(std::max({a.y, b.y, c.y})));
    if (!gl_box(d, t.xa, t.xb, t.ya, t.yb)) return true;
    if (!gpu() || !gpu_ready(d) || !rows_apart(t.xb + ox, t.yb + oy)) return false;
    ++display_version_;
    t.state = gpu_place();
    const u64 batch = gpu_state_.batch;
    const auto place = [&](GeCorner& corner) {
        if (corner.batch == batch) return corner.place;
        corner.at.lighting = gpu::kUnlit;
        if (corner.lit) {
            if (lighting.batch != batch) lighting.batch = batch, lighting.place = gpu_->add_lighting(lighting.is);
            corner.at.lighting = lighting.place;
        }
        corner.batch = batch;
        return corner.place = gpu_->add_corner(corner.at);
    };
    if (area < 0) std::swap(v[1], v[2]);  // counter-clockwise
    for (unsigned i = 0; i < 3; ++i) t.corner[i] = place(*v[i]);
    t.flat_corner = flat ? place(*flat) : gpu::kNone, t.back = back, t.offset = offset;
    const double work = std::min(static_cast<double>(std::abs(area)) / 2, static_cast<double>(t.xb - t.xa + 1) * (t.yb - t.ya + 1));
    gpu_->add(t, ox, oy, d.depth_test || d.stencil, work);
    pixels_drawn_ += static_cast<u64>(work);  // about
    return true;
}

bool Impact::gpu_line(const GeDraw& d, const GeVertex& a, const GeVertex& b, float width, bool stipple, u32 pattern, u32 repeat,
                      u32& pos) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const bool xmajor = std::abs(dx) >= std::abs(dy);
    const float da = xmajor ? dx : dy, len2 = dx * dx + dy * dy;
    if (da == 0 || !std::isfinite(len2) || std::abs(da) > 8000 || repeat > 0xFFFF) return false;  // nothing, or not worth it
    gpu::Item t{};
    const std::array<const GeVertex*, 2> v{&a, &b};
    for (unsigned i = 0; i < 2; ++i) {
        const GeVertex& p = *v[i];
        t.x[i] = p.x, t.y[i] = p.y, t.z[i] = p.z, t.fog[i] = p.fog;
        for (unsigned k = 0; k < 4; ++k) t.c[4 * i + k] = p.c[k];
        t.tq[3 * i] = p.t[0] * p.w, t.tq[3 * i + 1] = p.t[1] * p.w, t.tq[3 * i + 2] = p.t[3] * p.w;
    }
    t.u[0] = pos, t.u[1] = stipple ? (pattern & 0xFFFF) | repeat << 16 : 0xFFFF, t.u[3] = xmajor;
    float reach;  // from the segment, across it
    u32 steps;
    if (d.line_smooth) {
        const float len = std::sqrt(len2), hw = std::max(width, 1.0f) / 2;
        t.kind = gpu::kSmoothLine;
        t.ex[0] = dx / len, t.ex[1] = dy / len, t.ex[2] = len, t.area = hw;
        reach = hw + 1;
        steps = static_cast<u32>(std::lround(std::abs(da)));
    } else {
        const float s0 = xmajor ? a.x : a.y, s1 = xmajor ? b.x : b.y;
        const float i0 = da > 0 ? std::ceil(s0 - 0.5f) : std::floor(s0 - 0.5f), i1 = da > 0 ? std::ceil(s1 - 0.5f) : std::floor(s1 - 0.5f);
        const int w = std::max(1, static_cast<int>(std::lround(width)));
        t.kind = gpu::kLine;
        t.ex[0] = i0, t.ex[1] = i1, t.ex[2] = (xmajor ? dy : dx) / da;
        t.ey[0] = da, t.ey[1] = s0, t.ey[2] = xmajor ? a.y : a.x;
        t.u[2] = static_cast<u32>(w);
        reach = static_cast<float>(w) + 1;
        steps = static_cast<u32>(std::abs(i1 - i0));
    }
    auto at = [](float c) { return static_cast<int>(std::clamp(c, -1.0e6f, 1.0e6f)); };
    int xa = at(std::floor(std::min(a.x, b.x) - reach)), xb = at(std::ceil(std::max(a.x, b.x) + reach));
    int ya = at(std::floor(std::min(a.y, b.y) - reach)), yb = at(std::ceil(std::max(a.y, b.y) + reach));
    if (gl_box(d, xa, xb, ya, yb) && !gpu_add(d, t, xa, xb, ya, yb, std::abs(da) * std::max(width, 1.0f))) return false;
    pos += steps;
    ++display_version_;
    return true;
}

bool Impact::gpu_point(const GeDraw& d, const GeVertex& v, float size) {
    if (!(std::abs(v.x) < 1e5f) || !(std::abs(v.y) < 1e5f) || !(size < 1e4f)) return false;
    gpu::Item t{};
    std::array<float, 4> c = v.c;
    if (d.tex.on) gl_shade(d, c.data(), v.t[0], v.t[1], v.t[3], 0, v.fog, v.t[2]);
    std::copy(c.begin(), c.end(), t.c);
    t.z[0] = v.z;
    int xa, xb, ya, yb;
    if (d.point_smooth) {
        const float r = std::max(size, 1.0f) / 2;
        t.kind = gpu::kSmoothPoint;
        t.x[0] = v.x, t.y[0] = v.y, t.area = r;
        xa = static_cast<int>(std::floor(v.x - r)), xb = static_cast<int>(std::ceil(v.x + r)) - 1;
        ya = static_cast<int>(std::floor(v.y - r)), yb = static_cast<int>(std::ceil(v.y + r)) - 1;
    } else {  // as in ge_point()
        const int n = std::max(1, static_cast<int>(std::lround(size)));
        auto start = [&](float at) {
            return n & 1 ? static_cast<int>(std::floor(at)) - (n - 1) / 2 : static_cast<int>(std::floor(at + 0.5f)) - n / 2;
        };
        t.kind = gpu::kQuad;
        xa = start(v.x), xb = xa + n - 1, ya = start(v.y), yb = ya + n - 1;
    }
    if (gl_box(d, xa, xb, ya, yb) && !gpu_add(d, t, xa, xb, ya, yb, static_cast<double>(xb - xa + 1) * (yb - ya + 1))) return false;
    ++display_version_;
    return true;
}

// Single fragments (images, bitmaps) go where their pixel is: only what the
// card has drawn already is worth its while.
bool Impact::gpu_fragment(const GeDraw& d, int x, int y, const std::array<float, 4>& colour, float z) {
    int xa = x, xb = x, ya = y, yb = y;
    if (!gl_box(d, xa, xb, ya, yb)) return true;
    const int fx = x + half(d.origin), fy = y + half(d.origin >> 16);
    const unsigned row = static_cast<unsigned>(fy) >> (engines() == 2);
    const u32 page_a = d.drb & 0x3FF, page_b = (d.drb >> 10) & 0x3FF;
    auto drawn = [&](u32 page) { return gpu_->page_on_card(static_cast<unsigned>(word_index(page, fx, row) / (kTileWidth * kTileRows))); };
    if (!drawn(page_a) && !drawn(page_b) && !((d.depth_test || d.stencil) && gpu_->zst_on_card(fy))) return false;
    gpu::Item t{};
    t.kind = gpu::kQuad;
    std::copy(colour.begin(), colour.end(), t.c);
    t.z[0] = z;
    if (!gpu_add(d, t, xa, xb, ya, yb, 1)) return false;
    ++display_version_;
    return true;
}

// Clears: items of their own, in a state that has only the window.
bool Impact::gpu_clear_colour(const GeDraw& d, u32 colour, int x0, int x1, int y0, int y1) {
    const StorePlan plan = store_plan(gl_target(d));
    if (plan.overlay || plan.unhandled || !rows_apart(x1, y1)) return false;
    GeDraw w = d;
    w.serial = 0;
    w.tex.on = w.alpha_test = w.stencil = w.depth_test = w.blend = w.poly_stipple = w.scissor = false;
    const int ox = half(d.origin), oy = half(d.origin >> 16);
    int xa = x0 - ox, xb = x1 - ox, ya = y0 - oy, yb = y1 - oy;
    if (!gl_box(w, xa, xb, ya, yb)) return true;
    gpu::Item t{};
    t.kind = gpu::kClearColour;
    t.u[0] = colour;
    // Both buffers: one after the other, each as the only one.
    const u32 field = (d.pp1 >> 14) & 0x7F;
    for (unsigned k = 0; k < plan.puts; ++k) {
        if (plan.puts == 2) w.pp1 = (d.pp1 & ~(0x7Fu << 14)) | (k ? field - 1 : 1) << 14;
        gpu_add(w, t, xa, xb, ya, yb, static_cast<double>(xb - xa + 1) * (yb - ya + 1));
    }
    return true;
}

void Impact::gpu_clear_zst(const GeDraw& d, u32 value, u32 mask, int x0, int x1, int y0, int y1) {
    GeDraw w;
    w.origin = d.origin, w.winmode = d.winmode, w.masks = d.masks, w.pp1winmode = d.pp1winmode;
    w.drb = d.drb;
    const int ox = half(d.origin), oy = half(d.origin >> 16);
    int xa = x0 - ox, xb = x1 - ox, ya = y0 - oy, yb = y1 - oy;
    if (!gl_box(w, xa, xb, ya, yb)) return;
    gpu::Item t{};
    t.kind = gpu::kClearZst;
    t.u[0] = value, t.u[1] = mask;
    gpu_add(w, t, xa, xb, ya, yb, static_cast<double>(xb - xa + 1) * (yb - ya + 1), true);
}

void Impact::host_area(const StorePlan& plan, int x0, int x1, int y0, int y1) {
    const unsigned two = engines() == 2;
    for (int fy = y0; fy <= y1; ++fy) {
        gpu_->host_zst(fy, true);
        for (unsigned k = 0; k < plan.puts && !plan.overlay; ++k)
            for (int fx = x0; fx <= x1; fx += kTileWidth - fx % static_cast<int>(kTileWidth))
                gpu_->host_page(static_cast<unsigned>(word_index(plan.page[k], fx, static_cast<unsigned>(fy) >> two) / (kTileWidth * kTileRows)), true);
    }
}

}  // namespace vb::ip22
