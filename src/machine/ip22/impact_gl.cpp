// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// IMPACT: the raster side of GL drawing. The geometry engines hand over
// triangles, lines, points and clears in window coordinates; here they are
// scan converted and each fragment goes through the per-fragment stages
// (window masks and clip ID, scissor, polygon stipple, alpha test, stencil
// and depth, blending or the logic op, plane masks) into pixel memory. The
// depth and stencil (ZST) buffer is kept as its own plane: where the pixel
// processors place it in RDRAM is not known, and nothing but GL reads it.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "core/worker_pool.h"
#include "machine/ip22/impact.h"
#include "machine/ip22/impact_pp1.h"
#include "machine/ip22/impact_sampler.h"
#include "machine/ip22/smooth_line.h"

namespace vb::ip22 {

namespace {

int half(u32 v) { return static_cast<s16>(v & 0xFFFF); }

bool compare(u32 func, double a, double b) {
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

// A colour as RGBA 8888, each component rounded half up (in single
// precision the fraction left by the conversion is exact, where adding the
// half first would not be).
u32 pack(const float* c) {
#if defined(VB_IMPACT_SSE2)
    const __m128 x = _mm_mul_ps(_mm_min_ps(_mm_max_ps(_mm_loadu_ps(c), _mm_setzero_ps()), _mm_set1_ps(1.0f)), _mm_set1_ps(255.0f));
    __m128i v = _mm_cvttps_epi32(x);
    v = _mm_sub_epi32(v, _mm_castps_si128(_mm_cmpge_ps(_mm_sub_ps(x, _mm_cvtepi32_ps(v)), _mm_set1_ps(0.5f))));
    v = _mm_packs_epi32(v, v);
    return static_cast<u32>(_mm_cvtsi128_si32(_mm_packus_epi16(v, v)));
#else
    s32 v[4];
    for (unsigned k = 0; k < 4; ++k) {
        float x = c[k] < 0.0f ? 0.0f : c[k];
        x = (1.0f < x ? 1.0f : x) * 255.0f;
        const s32 i = static_cast<s32>(x);
        v[k] = i + (x - static_cast<float>(i) >= 0.5f);
    }
    return static_cast<u32>(v[0] | v[1] << 8 | v[2] << 16) | static_cast<u32>(v[3]) << 24;
#endif
}
// A depth in buffer units as the stored 24 bits, rounded half up. (From 2^23
// up a float has no room for the half: added first, it would take the odd
// depths one too far, and the greatest around to 0, the nearest.)
u32 depth_value(float z) {
    z = std::clamp(z, 0.0f, ImpactGe::kZMax);
    const s32 i = static_cast<s32>(z);
    return static_cast<u32>(i + (z - static_cast<float>(i) >= 0.5f));
}

// The part of framebuffer row fy, cut to [x0, x1], inside every screen mask
// that keeps its inside; false if there is none.
bool mask_span(const GeDraw& d, int fy, int& x0, int& x1) {
    for (unsigned n = 0; n < 4; ++n) {
        if ((d.winmode & (0x11u << n)) != (0x11u << n)) continue;
        const u32 mx = d.masks[n][0], my = d.masks[n][1];
        if (fy < half(my >> 16) || fy > half(my)) return false;
        x0 = std::max(x0, half(mx >> 16)), x1 = std::min(x1, half(mx));
    }
    return x0 <= x1;
}

// What gl_visible() asks of a pixel of one framebuffer row beyond
// mask_span(): the clip-ID match, and the spans that screen masks keeping
// their outside take away.
struct RowTest {
    const u8* cid = nullptr;  // the row's clip IDs, when there is a match
    u32 match = 0;
    int out[4][2] = {};
    unsigned outs = 0;
    bool any() const { return cid || outs; }
    bool operator()(int fx) const {
        if (cid && !((match >> cid[fx]) & 1)) return false;
        for (unsigned i = 0; i < outs; ++i)
            if (fx >= out[i][0] && fx <= out[i][1]) return false;
        return true;
    }
};

RowTest row_test(const GeDraw& d, const u8* cid_row, int fy) {
    RowTest r;
    r.match = (d.pp1winmode >> 4) & 0xF;
    if (r.match) r.cid = cid_row;
    for (unsigned n = 0; n < 4; ++n) {
        if ((d.winmode & (0x11u << n)) != (1u << n)) continue;
        const u32 mx = d.masks[n][0], my = d.masks[n][1];
        if (fy < half(my >> 16) || fy > half(my)) continue;
        r.out[r.outs][0] = half(mx >> 16), r.out[r.outs][1] = half(mx);
        ++r.outs;
    }
    return r;
}

float blend_factor(u32 f, unsigned k, const float* s, const float* d, const std::array<float, 4>& kc) {
    switch (f) {
        case 0: return 0;
        case 1: return 1;
        case 0x300: return s[k];
        case 0x301: return 1 - s[k];
        case 0x302: return s[3];
        case 0x303: return 1 - s[3];
        case 0x304: return d[3];
        case 0x305: return 1 - d[3];
        case 0x306: return d[k];
        case 0x307: return 1 - d[k];
        case 0x308: return k == 3 ? 1.0f : std::min(s[3], 1 - d[3]);
        case 0x8001: return kc[k];
        case 0x8002: return 1 - kc[k];
        case 0x8003: return kc[3];
        case 0x8004: return 1 - kc[3];
        default: return 1;
    }
}

// The stencil and depth tests of a fragment at depth `z`, and what they
// leave in the buffer; whether it goes on.
bool zst_test(const GeDraw& d, u32& zst, float z) {
    const u32 s_old = zst >> 24, zold = zst & 0xFFFFFF;
    const u32 zv = depth_value(z);
    const bool spass = !d.stencil || compare(d.st_func, d.st_ref & d.st_cmask, s_old & d.st_cmask);
    const bool zpass = spass && (!d.depth_test || compare(d.depth_func, zv, zold));
    u32 n = zst;
    if (d.stencil) {
        const u32 op = !spass ? d.st_ops[0] : !zpass ? d.st_ops[1] : d.st_ops[2];
        u32 s_new = s_old;
        switch (op) {
            case 1: s_new = 0; break;
            case 2: s_new = d.st_ref; break;
            case 3: s_new = std::min(s_old + 1, 0xFFu); break;
            case 4: s_new = s_old ? s_old - 1 : 0; break;
            case 5: s_new = ~s_old & 0xFF; break;
            default: break;
        }
        const u32 s = (s_old & ~d.st_wmask) | (s_new & d.st_wmask);
        n = (n & 0xFFFFFF) | (s & 0xFF) << 24;
    }
    if (zpass && d.depth_test && d.depth_write) n = (n & 0xFF000000u) | zv;
    zst = n;
    return zpass;
}

// A fragment's colour as it is written: an index, or RGBA 8888, blended with
// the buffer's `dst`.
u32 fragment_colour(const GeDraw& d, const float* c, u32 dst) {
    if (d.ci) return static_cast<u32>(std::lround(std::clamp(c[0], 0.0f, 1.0f) * 4095.0f)) & 0xFFF;
    if (!d.blend) return pack(c);
    const float dc[4] = {(dst & 0xFF) / 255.0f, ((dst >> 8) & 0xFF) / 255.0f, ((dst >> 16) & 0xFF) / 255.0f, (dst >> 24) / 255.0f};
    float sc[4];
    for (unsigned k = 0; k < 4; ++k) sc[k] = std::clamp(c[k], 0.0f, 1.0f);
    float o[4];
    if (d.blend_src == 0x302 && d.blend_dst == 0x303 && d.blend_eq == 0) {  // plain transparency
        for (unsigned k = 0; k < 4; ++k) o[k] = sc[k] * sc[3] + dc[k] * (1 - sc[3]);
        return pack(o);
    }
    for (unsigned k = 0; k < 4; ++k) {
        const float fs = blend_factor(d.blend_src, k, sc, dc, d.blend_color), fd = blend_factor(d.blend_dst, k, sc, dc, d.blend_color);
        switch (d.blend_eq) {
            case 0x8007: o[k] = std::min(sc[k], dc[k]); break;
            case 0x8008: o[k] = std::max(sc[k], dc[k]); break;
            case 0x800A: o[k] = sc[k] * fs - dc[k] * fd; break;
            case 0x800B: o[k] = dc[k] * fd - sc[k] * fs; break;
            default: o[k] = sc[k] * fs + dc[k] * fd; break;
        }
    }
    return pack(o);
}

// The colour (8-8-8-8, or an index) in a word of pixel type `type`; `b`: in
// a pair, the second buffer's.
u32 word_colour(unsigned type, bool b, u64 w) {
    auto widen = [](u32 v, unsigned n) { return n >= 8 ? v : n == 1 ? v * 255 : ((v << (8 - n)) | (v >> (2 * n - 8))) & 0xFF; };
    switch (type) {
        case 0:
        case 1: {
            const unsigned n = type == 0 ? 4 : 5;
            const u32 c = static_cast<u32>(b ? w >> (3 * n) : w);
            u32 rgb = 0;
            for (unsigned k = 0; k < 3; ++k) rgb |= widen((c >> (n * k)) & ((1u << n) - 1), n) << (8 * k);
            const unsigned apos = type == 0 ? (b ? 28 : 24) : (b ? 31 : 30), aw = type == 0 ? 4 : 1;
            return rgb | widen(static_cast<u32>(w >> apos) & ((1u << aw) - 1), aw) << 24;
        }
        case 2: return static_cast<u32>(w);
        case 3: return (static_cast<u32>(w) & 0xFFFFFF) | 0xFF000000u;
        default: return static_cast<u32>(b ? w >> 12 : w) & 0xFFF;
    }
}

// Runs rows(first, last) over the rows [y0, y1] of `width` pixels each: at
// once on several threads where they are `apart` and there is enough to do.
template <typename Rows>
void share_rows(int y0, int y1, int width, bool apart, Rows rows) {
    constexpr int kSharedPixels = 100000;
    if (!apart || (y1 - y0 + 1) * width < kSharedPixels) return rows(y0, y1);
    WorkerPool::shared().run(static_cast<unsigned>(y1 - y0 + 1), [&](unsigned first, unsigned last) {
        rows(y0 + static_cast<int>(first), y0 + static_cast<int>(last) - 1);
    });
}

// Work, in untextured pixels, that makes sharing rows among threads worth
// waking them, and what a triangle costs besides its pixels.
constexpr double kSharedWork = 4000, kTriangleWork = 60;
// A batch is drawn when it holds this many triangles or drawing states.
constexpr unsigned kBatchTriangles = 1024, kBatchStates = 64;
// Batches that may wait or be drawn at once, the one being filled included,
// and the work that is handed over early when the drawing thread has none.
constexpr unsigned kBatches = 6;
constexpr double kEarlyWork = 16000;

}  // namespace

Impact::PixelTarget Impact::gl_target(const GeDraw& d) const {
    PixelTarget t;
    t.pp1 = d.pp1;
    t.drb = d.drb;
    t.lsb_a = t.lsb_b = d.mask_lsb;
    t.msbs = d.mask_msb;
    return t;
}

// Window coordinates (y up) to the framebuffer.
bool Impact::gl_to_framebuffer(const GeDraw& d, int x, int y, int& fx, int& fy) const {
    fx = half(d.origin) + x;
    fy = half(d.origin >> 16) + y;
    return fx >= 0 && fx < static_cast<int>(kFbSize) && fy >= 0 && fy < static_cast<int>(kFbSize);
}

u32& Impact::zst_at(int fx, int fy) {
    if (zst_.empty()) zst_.assign(std::size_t{kFbSize} * kFbSize, 0);
    if (gpu_) gpu_->host_zst(fy, true);
    return zst_[std::size_t{static_cast<unsigned>(fy)} * kFbSize + static_cast<unsigned>(fx)];
}

// The destination colour (8-8-8-8, or an index) of the buffer `t` draws.
u32 Impact::target_colour(const PixelTarget& t, int fx, int fy) const {
    const unsigned type = (t.pp1 >> 8) & 7, field = (t.pp1 >> 14) & 0x7F;
    const unsigned page_a = t.drb & 0x3FF;
    const bool b = field == 2 || field == 4;
    const unsigned page_b = (t.drb >> 10) & 0x3FF ? (t.drb >> 10) & 0x3FF : page_a;
    const bool same_word = type <= 1 || type >= 4;
    return word_colour(type, b, *word_at(b && !same_word ? page_b : page_a, fx, fy));
}

bool Impact::gl_visible(const GeDraw& d, int fx, int fy) const {
    const u32 match = (d.pp1winmode >> 4) & 0xF;
    if (match && !((match >> cid_[std::size_t{static_cast<unsigned>(fy)} * kFbSize + static_cast<unsigned>(fx)]) & 1)) return false;
    for (unsigned n = 0; n < 4; ++n) {
        if (!(d.winmode & (1u << n))) continue;
        const u32 mx = d.masks[n][0], my = d.masks[n][1];
        const bool inside = fx >= half(mx >> 16) && fx <= half(mx) && fy >= half(my >> 16) && fy <= half(my);
        if (inside != ((d.winmode & (0x10u << n)) != 0)) return false;
    }
    return true;
}

// One fragment at window (x, y): colour RGBA 0..1 (an index in red), depth
// in buffer units.
void Impact::gl_fragment(const GeDraw& d, const StorePlan& plan, int x, int y, const float* c, float z) {
    if (d.scissor && (x < d.scissor_box[0] || x > d.scissor_box[1] || y < d.scissor_box[2] || y > d.scissor_box[3])) return;
    int fx, fy;
    if (!gl_to_framebuffer(d, x, y, fx, fy) || !gl_visible(d, fx, fy)) return;
    gl_fragment_at(d, plan, x, y, fx, fy, c, z);
}

// The rest of a fragment's stages, once it is known to be in the
// framebuffer, the scissor box and the window.
void Impact::gl_fragment_at(const GeDraw& d, const StorePlan& plan, int x, int y, int fx, int fy, const float* c, float z) {
    if (d.poly_stipple && !((d.stipple[static_cast<unsigned>(y) & 31] >> (31 - (static_cast<unsigned>(x) & 31))) & 1)) return;
    if (d.alpha_test && !d.ci && !compare(d.alpha_func, c[3], d.alpha_ref)) return;
    if ((d.stencil || d.depth_test) && !zst_test(d, zst_at(fx, fy), z)) return;
    const u32 dst = d.blend && !d.ci ? target_colour(plan.t, fx, fy) : 0;
    store_planned(plan, fx, fy, fragment_colour(d, c, dst));
}

// A textured fragment's colour: the texel at (s, t) / q (level of detail
// `lambda`) through the texture environment, then fog (factor `fog`).
void Impact::gl_shade(const GeDraw& d, float* c, float s, float t, float q, float lambda, float fog, float r) const {
    const GeTexture& tx = d.tex;
    if (q != 0) s /= q, t /= q, r /= q;
    const std::array<float, 4> f{c[0], c[1], c[2], c[3]};
    const auto o = ImpactTram::environment(tx, f, tram_.sample(tx, s, t, lambda, r));
    for (unsigned k = 0; k < 4; ++k) c[k] = o[k];
    if (tx.fog) {
        fog = std::clamp(fog, 0.0f, 1.0f);
        for (unsigned k = 0; k < 3; ++k) c[k] = fog * c[k] + (1 - fog) * tx.fog_colour[k];
    }
}

// The level of detail for texture coordinate derivatives (per pixel, in
// level-0 texels): log2 of the larger footprint.
static float tex_lambda(const GeTexture& t, float dsdx, float dtdx, float dsdy, float dtdy) {
    const float w = static_cast<float>(1u << t.log_w()), h = static_cast<float>(1u << t.log_h());
    const float px = std::hypot(dsdx * w, dtdx * h), py = std::hypot(dsdy * w, dtdy * h);
    const float rho = std::max(px, py);
    return rho > 0 && std::isfinite(rho) ? std::log2(rho) : 0;
}

// A triangle's set-up: everything its rows share.
struct Impact::Triangle {
    const GeDraw& d;
    std::array<const GeVertex*, 3> v;  // counter-clockwise
    float A;                           // twice the area
    std::array<float, 3> ex, ey;       // edge i runs from v[i] to v[i+1]; inside is to its left
    std::array<bool, 3> incl;          // pixel centres on the edge are inside
    float tq[3][4];                    // s/w, t/w, q/w, r/w a vertex
    int xa, xb;                        // the columns that may be touched
    int ox, oy;
    const StorePlan& plan;
    const ImpactSampler* tex;          // null: not textured
    // Pixel memory's layout (see word_at).
    bool two, pair_b;
};

namespace {

// A row's fragments as they go through the stages.
struct Span {
    std::vector<float> f;
    std::vector<s32> i;
    std::vector<u32> z, at;
    // The rows: edge weights here and one row up, texture coordinates here
    // and one row up, and the footprint.
    enum Row { kL0, kL1, kL2, kS, kT, kSUp, kTUp, kRho, kRows };
    std::size_t stride = 0;
    void size(std::size_t n) {
        if (n <= stride) return;
        stride = n;
        f.resize(kRows * n), i.resize(n), z.resize(n), at.resize(n);
    }
    float* row(Row r) { return f.data() + r * stride; }
};

// The depth test for a row, `in` keeping the fragments that pass.
template <typename Compare>
void depth_row(u32* zst, const u32* z, s32* in, unsigned n, bool write, Compare pass) {
    const u32 w = write ? 0xFFFFFFu : 0;
    for (unsigned j = 0; j < n; ++j) {
        const u32 old = zst[j];
        const s32 ok = in[j] & -static_cast<s32>(pass(static_cast<s32>(z[j]), static_cast<s32>(old & 0xFFFFFF)));
        const u32 m = static_cast<u32>(ok) & w;
        in[j] = ok;
        zst[j] = (old & ~m) | (z[j] & m);
    }
}

void depth_row(u32 func, u32* zst, const u32* z, s32* in, unsigned n, bool write) {
    switch (func & 7) {
        case 0: std::fill(in, in + n, 0); break;
        case 1: depth_row(zst, z, in, n, write, [](s32 a, s32 b) { return a < b; }); break;
        case 2: depth_row(zst, z, in, n, write, [](s32 a, s32 b) { return a == b; }); break;
        case 3: depth_row(zst, z, in, n, write, [](s32 a, s32 b) { return a <= b; }); break;
        case 4: depth_row(zst, z, in, n, write, [](s32 a, s32 b) { return a > b; }); break;
        case 5: depth_row(zst, z, in, n, write, [](s32 a, s32 b) { return a != b; }); break;
        case 6: depth_row(zst, z, in, n, write, [](s32 a, s32 b) { return a >= b; }); break;
        default: depth_row(zst, z, in, n, write, [](s32, s32) { return true; }); break;
    }
}

}  // namespace

u64 Impact::triangle_rows(const Triangle& tri, int ya, int yb) {
    static thread_local Span span;
    const GeDraw& d = tri.d;
    const auto& v = tri.v;
    const auto& ex = tri.ex;
    const auto& ey = tri.ey;
    const float A = tri.A;
    const bool zst_used = d.stencil || d.depth_test, plain = !tri.plan.overlay && !tri.plan.unhandled;
    const bool alpha_test = d.alpha_test && !d.ci, blend = d.blend && !d.ci;
    // The texel has no say in the depth test unless its alpha can drop the
    // fragment first, so hidden fragments need no texel.
    const bool early = zst_used && !alpha_test;
    const bool footprint = tri.tex && tri.tex->needs_footprint();
    const float tw = static_cast<float>(1u << d.tex.log_w()), th = static_cast<float>(1u << d.tex.log_h());
    u64 drawn = 0;
    for (int y = ya; y <= yb; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        const int fy = y + tri.oy;
        int xa = tri.xa, xb = tri.xb;
        int fa = xa + tri.ox, fz = xb + tri.ox;
        if (!mask_span(d, fy, fa, fz)) continue;
        xa = fa - tri.ox, xb = fz - tri.ox;
        // Each edge's crossing of the row bounds the span, widened by more
        // than the rounding of the edge test below, which still decides.
        // (A few pixels are tested as fast as they are ruled out.)
        for (unsigned i = 0; i < 3 && xb - xa >= 8; ++i) {
            if (ey[i] == 0) continue;
            const GeVertex& p = *v[i];
            const double dy = static_cast<double>(py) - p.y;
            const double cross = p.x + ex[i] * dy / ey[i];
            const double far = std::max(std::abs(xa + 0.5 - p.x), std::abs(xb + 0.5 - p.x));
            const double margin = 1e-6 * (std::abs(ex[i] * dy) + std::abs(ey[i]) * far) / std::abs(ey[i]) + 1;
            if (!(margin < 1e6) || !(std::abs(cross) < 1e6)) continue;
            if (ey[i] > 0) xb = std::min(xb, static_cast<int>(std::floor(cross + margin - 0.5)));
            else xa = std::max(xa, static_cast<int>(std::ceil(cross - margin - 0.5)));
        }
        if (xa > xb) continue;
        // Each stage for the whole span, in plain loops the compiler can run
        // several pixels at a time. One pixel more than the span has: the
        // texture's footprint is taken from the next one.
        const unsigned n = static_cast<unsigned>(xb - xa + 1);
        span.size(std::size_t{n} + 1);
        float* const L0 = span.row(Span::kL0);
        float* const L1 = span.row(Span::kL1);
        float* const L2 = span.row(Span::kL2);
        s32* const in = span.i.data();
        // The weights of the row at height `qy`: edge i's value weights the
        // vertex opposite it, i+2.
        auto edges = [&](float qy, unsigned count, auto&& each) {
            const float r0 = ex[0] * (qy - v[0]->y), r1 = ex[1] * (qy - v[1]->y), r2 = ex[2] * (qy - v[2]->y);
            const float x0 = v[0]->x, x1 = v[1]->x, x2 = v[2]->x, y0 = ey[0], y1 = ey[1], y2 = ey[2];
            for (unsigned j = 0; j < count; ++j) {
                const float px = static_cast<float>(xa + static_cast<int>(j)) + 0.5f;
                each(j, r0 - y0 * (px - x0), r1 - y1 * (px - x1), r2 - y2 * (px - x2));
            }
        };
        {
            const s32 i0 = tri.incl[0], i1 = tri.incl[1], i2 = tri.incl[2];
            edges(py, n + 1, [=](unsigned j, float e0, float e1, float e2) {
                in[j] = -((s32{e0 > 0} | (s32{e0 == 0} & i0)) & (s32{e1 > 0} | (s32{e1 == 0} & i1)) & (s32{e2 > 0} | (s32{e2 == 0} & i2)));
                L0[j] = e1 / A, L1[j] = e2 / A, L2[j] = e0 / A;
            });
        }
        const RowTest visible = row_test(d, &cid_[std::size_t{static_cast<unsigned>(fy)} * kFbSize], fy);
        if (visible.any())
            for (unsigned j = 0; j < n; ++j)
                if (in[j] && !visible(xa + static_cast<int>(j) + tri.ox)) in[j] = 0;
        if (d.poly_stipple) {
            const u32 row = d.stipple[static_cast<unsigned>(y) & 31];
            for (unsigned j = 0; j < n; ++j) in[j] &= -static_cast<s32>((row >> (31 - (static_cast<unsigned>(xa + static_cast<int>(j)) & 31))) & 1);
        }
        const float z0 = v[0]->z, z1 = v[1]->z, z2 = v[2]->z;
        u32* const zst = zst_used ? &zst_at(xa + tri.ox, fy) : nullptr;  // a row is contiguous
        if (early && !d.stencil) {
            u32* const z = span.z.data();
            for (unsigned j = 0; j < n; ++j) {
                float f = L0[j] * z0 + L1[j] * z1 + L2[j] * z2;
                f = f < 0.0f ? 0.0f : f;
                f = ImpactGe::kZMax < f ? ImpactGe::kZMax : f;
                const s32 i = static_cast<s32>(f);  // as depth_value()
                z[j] = static_cast<u32>(i + (f - static_cast<float>(i) >= 0.5f));
            }
            depth_row(d.depth_func, zst, z, in, n, d.depth_write);
        } else if (early) {
            for (unsigned j = 0; j < n; ++j)
                if (in[j] && !zst_test(d, zst[j], L0[j] * z0 + L1[j] * z1 + L2[j] * z2)) in[j] = 0;
        }
        // The fragments left.
        u32* const at = span.at.data();
        unsigned left = 0;
        for (unsigned j = 0; j < n; ++j) {
            at[left] = j;
            left += static_cast<u32>(in[j]) & 1;
        }
        if (!left) continue;
        float* const S = span.row(Span::kS);
        float* const T = span.row(Span::kT);
        float* const rho = span.row(Span::kRho);
        if (tri.tex) {
            const auto& tq = tri.tq;
            const unsigned lo = at[0], hi = at[left - 1] + 1;  // what the texture is wanted for
            auto coordinates = [&tq](float m0, float m1, float m2, float& s, float& t) {
                const float qs = 0.0f + m0 * tq[0][0] + m1 * tq[1][0] + m2 * tq[2][0], qt = 0.0f + m0 * tq[0][1] + m1 * tq[1][1] + m2 * tq[2][1];
                const float qq = 0.0f + m0 * tq[0][2] + m1 * tq[1][2] + m2 * tq[2][2], by = qq != 0 ? qq : 1.0f;
                s = qs / by, t = qt / by;
            };
            for (unsigned j = lo; j < hi + footprint; ++j) coordinates(L0[j], L1[j], L2[j], S[j], T[j]);
            if (footprint) {
                float* const Su = span.row(Span::kSUp);
                float* const Tu = span.row(Span::kTUp);
                edges(py + 1, hi, [&](unsigned j, float e0, float e1, float e2) { coordinates(e1 / A, e2 / A, e0 / A, Su[j], Tu[j]); });
                for (unsigned j = lo; j < hi; ++j) {
                    const double ax = (S[j + 1] - S[j]) * tw, ay = (T[j + 1] - T[j]) * th, bx = (Su[j] - S[j]) * tw, by = (Tu[j] - T[j]) * th;
                    const float p = static_cast<float>(std::sqrt(ax * ax + ay * ay)), q = static_cast<float>(std::sqrt(bx * bx + by * by));
                    rho[j] = p < q ? q : p;
                }
                for (unsigned j = lo; j < hi; ++j)
                    if (!std::isfinite(rho[j])) rho[j] = 0;
            } else {
                std::fill(rho + lo, rho + hi, 0.0f);
            }
        }
        // Pixel memory: a tile's stretch of the row at a time.
        const unsigned engine = tri.two ? static_cast<unsigned>(fy) & 1 : 0;
        const unsigned mem_row = tri.two ? static_cast<unsigned>(fy) >> 1 : static_cast<unsigned>(fy);
        std::array<u64*, 2> tile{};
        int tile_end = -1;
        const StorePlan& plan = tri.plan;
        const bool logic = plan.logic;
        for (unsigned k = 0; k < left; ++k) {
            const unsigned j = at[k];
            const int fx = xa + static_cast<int>(j) + tri.ox;
            const float l0 = L0[j], l1 = L1[j], l2 = L2[j];
            float col[4];
            for (unsigned c = 0; c < 4; ++c) col[c] = l0 * v[0]->c[c] + l1 * v[1]->c[c] + l2 * v[2]->c[c];
            if (tri.tex) {
                float r = 0;
                if (d.tex.volume()) {
                    const auto& tq = tri.tq;
                    const float q = l0 * tq[0][2] + l1 * tq[1][2] + l2 * tq[2][2];
                    r = (l0 * tq[0][3] + l1 * tq[1][3] + l2 * tq[2][3]) / (q != 0 ? q : 1);
                }
                tri.tex->shade(col, S[j], T[j], rho[j], l0 * v[0]->fog + l1 * v[1]->fog + l2 * v[2]->fog, r);
            }
            if (alpha_test) {
                if (!compare(d.alpha_func, col[3], d.alpha_ref)) continue;
                if (zst_used && !zst_test(d, zst[j], l0 * z0 + l1 * z1 + l2 * z2)) continue;
            }
            if (!plain) {
                store_planned(plan, fx, fy, fragment_colour(d, col, blend ? target_colour(plan.t, fx, fy) : 0));
                continue;
            }
            if (fx >= tile_end) {
                const int first = fx - fx % static_cast<int>(kTileWidth);
                tile_end = first + static_cast<int>(kTileWidth);
                for (unsigned b = 0; b < plan.puts; ++b) {
                    const std::size_t w = word_index(plan.page[b], first, mem_row);
                    row_written_[engine][w / kTileWidth] = 1;
                    tile[b] = &pixmem_[engine][w];
                }
            }
            const unsigned in_tile = static_cast<unsigned>(fx - (tile_end - static_cast<int>(kTileWidth)));
            const u32 colour = fragment_colour(d, col, blend ? word_colour(plan.type, tri.pair_b, tile[0][in_tile]) : 0);
            const u64 w = pp1::format(plan.type, plan.dither, plan.size36, fx, fy, colour);
            for (unsigned b = 0; b < plan.puts; ++b) {
                u64& q = tile[b][in_tile];
                q = ((q & ~plan.mask[b]) | ((logic ? pp1::logic_op(plan.op, w, q) : w) & plan.mask[b])) & pp1::kWord36;
            }
            ++drawn;
        }
    }
    return drawn;
}

// The triangles waiting to be drawn, in order, and the states they are drawn
// with: consecutive ones mostly share theirs, worked out once. Or a clear.
struct Impact::Batch {
    enum class Kind { Triangles, ClearColour, ClearZst } kind = Kind::Triangles;
    GeDraw clear;  // the state of a clear, its value and (depth, stencil) mask
    u32 value = 0, mask = 0;
    struct State {
        GeDraw d;
        StorePlan plan;
        std::optional<ImpactSampler> tex;
        bool shareable = false;  // its rows touch nothing of one another's
    };
    struct Item {
        std::array<GeVertex, 3> v;
        std::optional<Triangle> tri;
        int ya = 0, yb = 0;  // window rows
    };
    struct Rows {
        int first, last;  // framebuffer rows
    };
    std::vector<State> states = std::vector<State>(kBatchStates);
    std::vector<Item> items = std::vector<Item>(kBatchTriangles);
    std::vector<Rows> rows = std::vector<Rows>(kBatchTriangles);
    unsigned count = 0, state_count = 0;
    int first = 0, last = 0;  // framebuffer rows of all of them
    double work = 0;
    void restart() { kind = Kind::Triangles, count = state_count = 0, work = 0; }
};

// The drawing thread and its queue: a ring of batches, of which it draws
// [done, queued) in order and the machine's thread fills the one at `queued`.
struct Impact::Drawer {
    std::array<Batch, kBatches> ring;
    std::mutex mutex;
    std::condition_variable work, finished;
    u64 queued = 0;             // written by the machine's thread, with the mutex held
    std::atomic<u64> done{0};   // by the drawing thread, likewise
    std::atomic<u64> drawn{0};  // pixels, not in pixels_drawn_ yet
    bool quit = false;
    std::thread thread;  // none on a host with a single processor
    Batch& filling() { return ring[queued % kBatches]; }
    bool idle() const { return done.load(std::memory_order_acquire) == queued; }
};

// Whether framebuffer rows up to `fy`, as far as column `fx`, are in different
// words of one buffer: it runs neither past its tiles to a row nor around
// the end of pixel memory.
bool Impact::rows_apart(int fx, int fy) const {
    const bool two = engines() == 2 && !pixmem_[1].empty();
    const unsigned tiles = std::max(1u, (rss_[kDrbSize] >> 2) & 15);
    return static_cast<unsigned>(fx) < tiles * kTileWidth && (static_cast<unsigned>(fy) >> two) / kTileRows * tiles + tiles <= kPages;
}

Impact::~Impact() {  // while what the threads draw into is still there
    fifo_.reset();
    drawer_.reset();
}

void Impact::DrawerDelete::operator()(Drawer* d) const {
    if (d->thread.joinable()) {
        {
            std::lock_guard<std::mutex> lock(d->mutex);
            d->quit = true;
        }
        d->work.notify_one();
        d->thread.join();
    }
    delete d;
}

Impact::Drawer& Impact::drawer() {
    if (drawer_) return *drawer_;
    drawer_.reset(new Drawer);
    if (std::thread::hardware_concurrency() == 1) return *drawer_;
    drawer_->thread = std::thread([this, &q = *drawer_] {
        std::unique_lock<std::mutex> lock(q.mutex);
        for (;;) {
            q.work.wait(lock, [&] { return q.quit || q.done != q.queued; });
            if (q.quit) return;
            const Batch& b = q.ring[q.done % kBatches];
            lock.unlock();
            u64 drawn = 0;
            draw(b, drawn);
            q.drawn += drawn;
            lock.lock();
            q.done.store(q.done + 1, std::memory_order_release);
            q.finished.notify_one();
        }
    });
    return *drawer_;
}

void Impact::draw(const Batch& b, u64& drawn) {
    if (b.kind == Batch::Kind::ClearColour) drawn += clear_colour(b.clear, b.value);
    else if (b.kind == Batch::Kind::ClearZst) clear_zst(b.clear, b.value, b.mask);
    if (b.kind != Batch::Kind::Triangles || !b.count) return;
    // The framebuffer rows [ya, yb] of every triangle, in order.
    auto rows = [&](int ya, int yb) {
        u64 n = 0;
        for (unsigned i = 0; i < b.count; ++i) {
            if (b.rows[i].first > yb || b.rows[i].last < ya) continue;
            const Triangle& t = *b.items[i].tri;
            n += triangle_rows(t, std::max(b.items[i].ya, ya - t.oy), std::min(b.items[i].yb, yb - t.oy));
        }
        return n;
    };
    if (b.work < kSharedWork) {
        drawn += rows(b.first, b.last);
        return;
    }
    std::atomic<u64> total{0};
    WorkerPool::shared().run(static_cast<unsigned>(b.last - b.first + 1), [&](unsigned first, unsigned last) {
        total += rows(b.first + static_cast<int>(first), b.first + static_cast<int>(last) - 1);
    });
    drawn += total;
}

void Impact::submit() {
    Drawer& q = *drawer_;
    unsettled_ = true;
    if (!q.thread.joinable()) {
        draw(q.filling(), pixels_drawn_);
        q.filling().restart();
        return;
    }
    {
        std::unique_lock<std::mutex> lock(q.mutex);
        ++q.queued;
        q.work.notify_one();
        q.finished.wait(lock, [&] { return q.queued - q.done < kBatches; });
    }
    q.filling().restart();
    pixels_drawn_ += q.drawn.exchange(0);
}

void Impact::finish_drawing() {
    Drawer& q = *drawer_;
    unsettled_ = false;
    if (!q.idle()) {
        if (q.filling().count) submit();
        std::unique_lock<std::mutex> lock(q.mutex);
        q.finished.wait(lock, [&] { return q.done == q.queued; });
        unsettled_ = false;
    } else if (q.filling().count) {  // nothing to wait for: drawn here
        draw(q.filling(), pixels_drawn_);
    }
    q.filling().restart();
    pixels_drawn_ += q.drawn.exchange(0);
}

bool Impact::gl_box(const GeDraw& d, int& xa, int& xb, int& ya, int& yb) {
    const int fb = static_cast<int>(kFbSize), ox = half(d.origin), oy = half(d.origin >> 16);
    xa = std::max({-4096, xa, -ox}), xb = std::min({4096, xb, fb - 1 - ox});
    ya = std::max({-4096, ya, -oy}), yb = std::min({4096, yb, fb - 1 - oy});
    if (d.scissor) {
        ya = std::max(ya, d.scissor_box[2]), yb = std::min(yb, d.scissor_box[3]);
        xa = std::max(xa, d.scissor_box[0]), xb = std::min(xb, d.scissor_box[1]);
    }
    for (unsigned n = 0; n < 4; ++n) {
        if ((d.winmode & (0x11u << n)) != (0x11u << n)) continue;
        const u32 mx = d.masks[n][0], my = d.masks[n][1];
        xa = std::max(xa, half(mx >> 16) - ox), xb = std::min(xb, half(mx) - ox);
        ya = std::max(ya, half(my >> 16) - oy), yb = std::min(yb, half(my) - oy);
    }
    return ya <= yb && xa <= xb;
}

// Triangles: pixel centres inside, edges shared by two triangles drawn once
// (left and bottom edges inclusive); colour and depth interpolated linearly
// in window space, texture coordinates perspective correct (s/w, t/w, q/w
// linear in window space).
void Impact::ge_triangle(const GeDraw& d, const GeVertex& a, const GeVertex& b, const GeVertex& c) {
    const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (area == 0 || !std::isfinite(area)) return;
    ++display_version_;
    // Only the rows and spans of the framebuffer, the scissor box and the
    // window are visited (what gl_fragment would turn away).
    const int ox = half(d.origin), oy = half(d.origin >> 16);
    int xa = static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))), xb = static_cast<int>(std::ceil(std::max({a.x, b.x, c.x})));
    int ya = static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))), yb = static_cast<int>(std::ceil(std::max({a.y, b.y, c.y})));
    if (!gl_box(d, xa, xb, ya, yb)) return;
    if (gpu() && gpu_triangle(d, a, b, c, area, xa, xb, ya, yb)) return;

    Drawer& queue = drawer();
    const auto same = [&d](const GeDraw& last) { return d.serial && last.serial ? d.serial == last.serial : d == last; };
    if (queue.filling().count == kBatchTriangles) submit();
    const bool same_state = queue.filling().state_count && same(queue.filling().states[queue.filling().state_count - 1].d);
    StorePlan plan;
    if (!same_state) {
        plan = store_plan(gl_target(d));
        // Buffers at different pages may overlay one another's rows.
        const Batch& last = queue.filling();
        if (last.state_count == kBatchStates || (last.count && (plan.puts != 1 || plan.page[0] != last.states[0].plan.page[0]))) submit();
    }
    Batch& q = queue.filling();
    if (!same_state) {
        Batch::State& s = q.states[q.state_count++];
        s.d = d;
        s.plan = plan;
        s.tex.reset();
        if (d.tex.on) s.tex.emplace(tram_, s.d.tex);
        s.shareable = plan.puts == 1 && !plan.overlay && !plan.unhandled && !(gpu_ && d.tex.on && !d.tex.plain());
    }
    Batch::State& s = q.states[q.state_count - 1];
    const bool apart = s.shareable && rows_apart(xb + ox, yb + oy);
    if (!apart) settle();  // (a batch with something in it may be another now, but this one's state is still there)
    if ((d.stencil || d.depth_test) && zst_.empty()) zst_at(0, 0);  // made here, not by the rows
    Batch::Item& item = q.items[apart ? q.count : 0];
    item.v = {a, b, c};
    if (area < 0) std::swap(item.v[1], item.v[2]);
    item.ya = ya, item.yb = yb;
    const unsigned field = (d.pp1 >> 14) & 0x7F;
    Triangle& tri = item.tri.emplace(Triangle{s.d, {&item.v[0], &item.v[1], &item.v[2]}, std::abs(area), {}, {}, {}, {}, xa, xb, ox, oy,
                                              s.plan, s.tex ? &*s.tex : nullptr, engines() == 2 && !pixmem_[1].empty(), field == 2 || field == 4});
    for (unsigned i = 0; i < 3; ++i) {
        const GeVertex& p = item.v[i];
        const GeVertex& r = item.v[(i + 1) % 3];
        tri.ex[i] = r.x - p.x, tri.ey[i] = r.y - p.y;
        // A left edge runs downwards; a bottom edge runs to the right.
        tri.incl[i] = tri.ey[i] < 0 || (tri.ey[i] == 0 && tri.ex[i] > 0);
        tri.tq[i][0] = p.t[0] * p.w, tri.tq[i][1] = p.t[1] * p.w, tri.tq[i][2] = p.t[3] * p.w, tri.tq[i][3] = p.t[2] * p.w;
    }
    if (!apart) {  // on its own, here
        if (gpu_) host_area(tri.plan, xa + ox, xb + ox, ya + oy, yb + oy);
        pixels_drawn_ += triangle_rows(tri, ya, yb);
        q.restart();
        return;
    }
    const double box = static_cast<double>(xb - xa + 1) * (yb - ya + 1);
    q.rows[q.count] = {ya + oy, yb + oy};
    q.first = q.count ? std::min(q.first, ya + oy) : ya + oy;
    q.last = q.count ? std::max(q.last, yb + oy) : yb + oy;
    q.work += kTriangleWork + std::min(static_cast<double>(tri.A) / 2, box) * (d.tex.on ? 4 : 1);
    ++q.count;
    unsettled_ = true;
    if (q.work >= kEarlyWork && queue.idle()) submit();
}

// Lines: along the major axis, the pixels whose centres lie in [start, end)
// in the direction of travel; `width` pixels across the minor axis.
void Impact::ge_line(const GeDraw& d, const GeVertex& a, const GeVertex& b, float width, bool stipple, u32 pattern, u32 repeat,
                     u32& pos) {
    settle_pixels();
    if (gpu() && gpu_line(d, a, b, width, stipple, pattern, repeat, pos)) return;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const bool xmajor = std::abs(dx) >= std::abs(dy);
    const float da = xmajor ? dx : dy;
    if (da == 0 || !std::isfinite(da)) return;
    const float s0 = xmajor ? a.x : a.y, s1 = xmajor ? b.x : b.y;
    const float m0 = xmajor ? a.y : a.x, dm = (xmajor ? dy : dx) / da;
    if (d.line_smooth) {
        smooth_line(d, a, b, width, stipple, pattern, repeat, pos);
        return;
    }
    const int w = std::max(1, static_cast<int>(std::lround(width)));
    int i0, i1, step;
    if (da > 0) i0 = static_cast<int>(std::ceil(s0 - 0.5f)), i1 = static_cast<int>(std::ceil(s1 - 0.5f)), step = 1;
    else i0 = static_cast<int>(std::floor(s0 - 0.5f)), i1 = static_cast<int>(std::floor(s1 - 0.5f)), step = -1;
    if (step > 0 && i1 - i0 > 8192) return;
    if (step < 0 && i0 - i1 > 8192) return;
    const StorePlan plan = store_plan(gl_target(d));
    for (int i = i0; i != i1; i += step) {
        const float sc = static_cast<float>(i) + 0.5f, t = (sc - s0) / da;
        const unsigned p = pos++;
        if (stipple && !((pattern >> (15 - ((p / (repeat + 1)) & 15))) & 1)) continue;
        const int j = static_cast<int>(std::floor(m0 + (sc - s0) * dm));
        float col[4];
        for (unsigned k = 0; k < 4; ++k) col[k] = a.c[k] + (b.c[k] - a.c[k]) * t;
        const float z = a.z + (b.z - a.z) * t;
        if (d.tex.on) {
            auto st = [&](float u, float& s, float& tt) {
                const float qs = a.t[0] * a.w + (b.t[0] * b.w - a.t[0] * a.w) * u, qt = a.t[1] * a.w + (b.t[1] * b.w - a.t[1] * a.w) * u;
                const float qq = a.t[3] * a.w + (b.t[3] * b.w - a.t[3] * a.w) * u;
                s = qq != 0 ? qs / qq : qs, tt = qq != 0 ? qt / qq : qt;
            };
            float s, tt, sn, tn;
            const float q = a.t[3] * a.w + (b.t[3] * b.w - a.t[3] * a.w) * t, r = a.t[2] * a.w + (b.t[2] * b.w - a.t[2] * a.w) * t;
            st(t, s, tt);
            st(t + 1 / std::abs(da), sn, tn);
            gl_shade(d, col, s, tt, 1, tex_lambda(d.tex, sn - s, tn - tt, 0, 0), a.fog + (b.fog - a.fog) * t,
                     q != 0 ? r / q : r);
        }
        for (int k = j - (w - 1) / 2; k <= j + w / 2; ++k) {
            if (xmajor) gl_fragment(d, plan, i, k, col, z);
            else gl_fragment(d, plan, k, i, col, z);
        }
    }
    ++display_version_;
}

// Coverage of pixel (px, py) by an area, from 4 x 4 samples: 0..16.
template <typename Inside>
static unsigned coverage(int px, int py, Inside inside) {
    unsigned n = 0;
    for (unsigned k = 0; k < 16; ++k)
        n += inside(static_cast<float>(px) + ((k % 4) + 0.5f) / 4, static_cast<float>(py) + ((k / 4) + 0.5f) / 4);
    return n;
}

// An antialiased line (GL_LINE_SMOOTH): the rectangle `width` wide (not
// rounded) along the segment; each pixel it touches is drawn with its
// coverage multiplying alpha, which the application's blending turns into
// soft edges (OpenGL 1.1 3.4.2). Colour index has no alpha: a pixel at least
// half covered is drawn. How the GE11 computes coverage is not known; the
// stipple counts pixels along the major axis, as for aliased lines.
void Impact::smooth_line(const GeDraw& d, const GeVertex& a, const GeVertex& b, float width, bool stipple, u32 pattern,
                         u32 repeat, u32& pos) {
    const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    if (len2 == 0 || !std::isfinite(len2)) return;
    const SmoothLine line(a.x, a.y, b.x, b.y, width);
    const float len = line.length(), ux = line.ux(), uy = line.uy();
    const float major = std::max(std::abs(dx), std::abs(dy));
    if (major > 8192) return;
    const bool xmajor = std::abs(dx) >= std::abs(dy);
    const StorePlan plan = store_plan(gl_target(d));
    for (int y = line.first_row(); y < line.end_row(); ++y) {
        int first, end;
        line.row(y, first, end);
        for (int x = first; x < end; ++x) {
            const unsigned n = line.coverage(x, y);
            if (n == 0 || (d.ci && n < 8)) continue;
            const float cx = static_cast<float>(x) + 0.5f, cy = static_cast<float>(y) + 0.5f;
            const float t = std::clamp(((cx - a.x) * ux + (cy - a.y) * uy) / len, 0.0f, 1.0f);
            if (stipple) {
                const unsigned p = pos + static_cast<unsigned>(std::abs(xmajor ? cx - a.x : cy - a.y));
                if (!((pattern >> (15 - ((p / (repeat + 1)) & 15))) & 1)) continue;
            }
            float col[4];
            for (unsigned k = 0; k < 4; ++k) col[k] = a.c[k] + (b.c[k] - a.c[k]) * t;
            if (d.tex.on) {
                const float qs = a.t[0] * a.w + (b.t[0] * b.w - a.t[0] * a.w) * t, qt = a.t[1] * a.w + (b.t[1] * b.w - a.t[1] * a.w) * t;
                const float qq = a.t[3] * a.w + (b.t[3] * b.w - a.t[3] * a.w) * t;
                const float qr = a.t[2] * a.w + (b.t[2] * b.w - a.t[2] * a.w) * t;
                gl_shade(d, col, qs, qt, qq, 0, a.fog + (b.fog - a.fog) * t, qr);
            }
            if (!d.ci) col[3] *= static_cast<float>(n) / 16;
            gl_fragment(d, plan, x, y, col, a.z + (b.z - a.z) * t);
        }
    }
    pos += static_cast<unsigned>(std::lround(major));
    ++display_version_;
}

void Impact::ge_zst_put(const GeDraw& d, int x, int y, bool depth, u32 v) {
    settle_pixels();
    if (d.scissor && (x < d.scissor_box[0] || x > d.scissor_box[1] || y < d.scissor_box[2] || y > d.scissor_box[3])) return;
    int fx, fy;
    if (!gl_to_framebuffer(d, x, y, fx, fy) || !gl_visible(d, fx, fy)) return;
    u32& zst = zst_at(fx, fy);
    if (depth) zst = (zst & 0xFF000000u) | (v & 0xFFFFFF);
    else zst = (zst & ~(d.st_wmask << 24)) | (v & d.st_wmask) << 24;
}

void Impact::ge_fragment(const GeDraw& d, int x, int y, const std::array<float, 4>& colour, float z) {
    settle_pixels();
    if (gpu() && gpu_fragment(d, x, y, colour, z)) return;
    gl_fragment(d, store_plan(gl_target(d)), x, y, colour.data(), z);
    ++display_version_;
}

// A GL pixel operation's registers: the X server's are kept aside and the
// window's loaded (origin, Y up, screen masks, clip-ID match, the buffer
// and pixel mode); they come back when it ends.
void Impact::ge_bracket(bool enter, const GeDraw* d) {
    settle_pixels();
    if (!enter) {
        if (gl_saved_rss_) rss_ = *gl_saved_rss_;
        gl_saved_rss_.reset();
        gl_read_zst_ = 0;
        return;
    }
    if (!gl_saved_rss_) gl_saved_rss_ = rss_;
    if (!d) return;
    rss_[kXyWin] = d->origin;
    rss_[kConfig] &= ~8u;
    for (unsigned n = 0; n < 4; ++n) rss_[kScrMask1X + 2 * n] = d->masks[n][0], rss_[kScrMask1X + 2 * n + 1] = d->masks[n][1];
    rss_[kWinMode] = d->winmode;
    rss_[kPp1WinMode] = d->pp1winmode;
    rss_[kDrbPointers] = d->drb;
    rss_[kPp1FillMode] = d->pp1;
}

// glReadPixels: a read block (DMA or PIO) over the pixel block in the
// buffer the GE names (the read field of PP1FILLMODE); the host's transfer
// reads it out.
void Impact::ge_read_pixels(const GeDraw& d, u32 block_start, u32 block_end, u32 xfrmode, bool pio, u32 drb, u32 field,
                            unsigned zst) {
    settle_pixels();
    (void)d;
    rss_[kDrbPointers] = drb;
    rss_[kPp1FillMode] = (rss_[kPp1FillMode] & ~(0x1Fu << 21)) | field << 21;
    rss_[kXfrMode] = xfrmode;
    rss_[kFillMode] = pio ? 2u << 22 : 4u << 22;
    rss_[kBlockStart] = block_start;
    rss_[kBlockEnd] = block_end;
    gl_read_zst_ = zst;
    block();
}

std::vector<u32> Impact::ge_read_words() {
    std::vector<u32> out;
    xfer_.width = static_cast<unsigned>(std::abs(xfer_.x1 - xfer_.x0) + 1);  // (the host's transfer size is of its own transfers)
    while (xfer_.armed && xfer_.line < xfer_.lines) {
        std::vector<u8> l = transfer_line_out();
        l.resize((l.size() + 3) / 4 * 4);
        for (std::size_t i = 0; i < l.size(); i += 4) out.push_back(u32{l[i]} << 24 | u32{l[i + 1]} << 16 | u32{l[i + 2]} << 8 | l[i + 3]);
    }
    xfer_ = {};
    return out;
}

// A texture readback: its rows go to the host's DMA reads.
void Impact::ge_tex_read(const GeTexture& t, u32 xfrmode, bool raw, unsigned rows, unsigned w) {
    settle_pixels();
    if (!w || w > 8192 || rows > 8192) return;
    te_out_.clear();
    for (unsigned r = 0; r < rows; ++r) {
        const std::vector<u8> l = raw ? tram_.read_raw(t, xfrmode, r, w) : tram_.read_line(t, xfrmode, r, w);
        te_out_.insert(te_out_.end(), l.begin(), l.end());
    }
    if (dma_read_pending_) dma_run(std::exchange(dma_read_pending_, 0));
}

void Impact::ge_read_data(const u32* words, unsigned n) {
    te_out_.clear();
    for (unsigned i = 0; i < n; ++i)
        for (unsigned b = 0; b < 4; ++b) te_out_.push_back(static_cast<u8>(words[i] >> (24 - 8 * b)));
    if (dma_read_pending_) dma_run(std::exchange(dma_read_pending_, 0));
}

// Points: a square of the point's size (rounded) about its position. An
// antialiased point (GL_POINT_SMOOTH) is a disc of the size's diameter (not
// rounded), each pixel drawn with its coverage multiplying alpha (at least
// half covered in colour index); the GE11's own coverage is not known.
void Impact::ge_point(const GeDraw& d, const GeVertex& v, float size) {
    settle_pixels();
    if (gpu() && gpu_point(d, v, size)) return;
    if (d.point_smooth) {
        const float r = std::max(size, 1.0f) / 2;
        std::array<float, 4> c = v.c;
        if (d.tex.on) gl_shade(d, c.data(), v.t[0], v.t[1], v.t[3], 0, v.fog, v.t[2]);
        const StorePlan plan = store_plan(gl_target(d));
        for (int y = static_cast<int>(std::floor(v.y - r)); y < static_cast<int>(std::ceil(v.y + r)); ++y)
            for (int x = static_cast<int>(std::floor(v.x - r)); x < static_cast<int>(std::ceil(v.x + r)); ++x) {
                const unsigned n = coverage(x, y, [&](float sx, float sy) {
                    return (sx - v.x) * (sx - v.x) + (sy - v.y) * (sy - v.y) <= r * r;
                });
                if (n == 0 || (d.ci && n < 8)) continue;
                std::array<float, 4> f = c;
                if (!d.ci) f[3] *= static_cast<float>(n) / 16;
                gl_fragment(d, plan, x, y, f.data(), v.z);
            }
        ++display_version_;
        return;
    }
    const int n = std::max(1, static_cast<int>(std::lround(size)));
    auto start = [&](float c) { return n & 1 ? static_cast<int>(std::floor(c)) - (n - 1) / 2 : static_cast<int>(std::floor(c + 0.5f)) - n / 2; };
    const int x0 = start(v.x), y0 = start(v.y);
    std::array<float, 4> c = v.c;
    if (d.tex.on) gl_shade(d, c.data(), v.t[0], v.t[1], v.t[3], 0, v.fog, v.t[2]);
    const StorePlan plan = store_plan(gl_target(d));
    for (int y = y0; y < y0 + n; ++y)
        for (int x = x0; x < x0 + n; ++x) gl_fragment(d, plan, x, y, c.data(), v.z);
    ++display_version_;
}

// A clear covers the window's first screen mask (its rectangle in the
// framebuffer), cut to the scissor box.
bool Impact::gl_clear_rect(const GeDraw& d, int& x0, int& x1, int& y0, int& y1) const {
    const int ox = half(d.origin), oy = half(d.origin >> 16);
    x0 = half(d.masks[0][0] >> 16), x1 = half(d.masks[0][0]);
    y0 = half(d.masks[0][1] >> 16), y1 = half(d.masks[0][1]);
    if (d.scissor) {
        x0 = std::max(x0, ox + d.scissor_box[0]), x1 = std::min(x1, ox + d.scissor_box[1]);
        y0 = std::max(y0, oy + d.scissor_box[2]), y1 = std::min(y1, oy + d.scissor_box[3]);
    }
    x0 = std::max(x0, 0), y0 = std::max(y0, 0);
    x1 = std::min(x1, static_cast<int>(kFbSize) - 1), y1 = std::min(y1, static_cast<int>(kFbSize) - 1);
    return x0 <= x1 && y0 <= y1;
}

void Impact::ge_clear_colour(const GeDraw& d, u32 colour) {
    int x0, x1, y0, y1;
    if (!gl_clear_rect(d, x0, x1, y0, y1)) return;
    const StorePlan plan = store_plan(gl_target(d));
    ++display_version_;
    if (gpu() && gpu_clear_colour(d, colour, x0, x1, y0, y1)) return;
    if (plan.overlay || plan.unhandled) {
        settle_pixels();
        for (int fy = y0; fy <= y1; ++fy) {
            int a = x0, b = x1;
            if (!mask_span(d, fy, a, b)) continue;
            const RowTest visible = row_test(d, &cid_[std::size_t{static_cast<unsigned>(fy)} * kFbSize], fy);
            for (int fx = a; fx <= b; ++fx)
                if (visible(fx)) store_planned(plan, fx, fy, colour);
        }
        return;
    }
    if (gpu_) {  // (rows that are not apart: on one thread)
        pixels_drawn_ += clear_colour(d, colour);
        return;
    }
    if (drawer().filling().count) submit();
    Batch& b = drawer_->filling();
    b.kind = Batch::Kind::ClearColour;
    b.clear = d;
    b.value = colour;
    submit();
}

// The clears themselves, on the drawing thread; the pixels written.
u64 Impact::clear_colour(const GeDraw& d, u32 colour) {
    int x0, x1, y0, y1;
    gl_clear_rect(d, x0, x1, y0, y1);
    const StorePlan plan = store_plan(gl_target(d));
    std::atomic<u64> drawn{0};
    share_rows(y0, y1, x1 - x0 + 1, plan.puts == 1 && rows_apart(x1, y1), [&](int first, int last) {
        u64 count = 0;
        for (int fy = first; fy <= last; ++fy) {
            int a = x0, b = x1;
            if (!mask_span(d, fy, a, b)) continue;
            const RowTest visible = row_test(d, &cid_[std::size_t{static_cast<unsigned>(fy)} * kFbSize], fy);
            const bool checks = visible.any();
            // Dither repeats every four pixels; a tile's stretch of the row,
            // as far as it is visible, at a time.
            std::array<u64, 4> word;
            for (int k = 0; k < 4; ++k) word[static_cast<unsigned>(k)] = pp1::format(plan.type, plan.dither, plan.size36, k, fy, colour);
            for (int fx = a; fx <= b;) {
                int end = std::min(b + 1, fx - fx % static_cast<int>(kTileWidth) + static_cast<int>(kTileWidth));
                if (checks) {
                    if (!visible(fx)) {
                        ++fx;
                        continue;
                    }
                    int x = fx + 1;
                    while (x < end && visible(x)) ++x;
                    end = x;
                }
                for (unsigned k = 0; k < plan.puts; ++k) {
                    u64* const q = word_at(plan.page[k], fx, fy);
                    const u64 m = plan.mask[k] & pp1::kWord36, keep = pp1::kWord36 & ~plan.mask[k];
                    if (plan.logic)
                        for (int x = fx; x < end; ++x) q[x - fx] = (q[x - fx] & keep) | (pp1::logic_op(plan.op, word[x & 3], q[x - fx]) & m);
                    else
                        for (int x = fx; x < end; ++x) q[x - fx] = (q[x - fx] & keep) | (word[x & 3] & m);
                }
                count += static_cast<u64>(end - fx);
                fx = end;
            }
        }
        drawn += count;
    });
    return drawn;
}

void Impact::ge_clear_zst(const GeDraw& d, bool depth, u32 value, u32 mask) {
    int x0, x1, y0, y1;
    if (!gl_clear_rect(d, x0, x1, y0, y1)) return;
    mask = depth ? mask & 0xFFFFFF : (mask & 0xFF) << 24;
    value = depth ? value & 0xFFFFFF : (value & 0xFF) << 24;
    if (gpu()) return gpu_clear_zst(d, value, mask, x0, x1, y0, y1);
    if (zst_.empty()) zst_at(0, 0);  // made here, not by the drawing thread
    if (drawer().filling().count) submit();
    Batch& b = drawer_->filling();
    b.kind = Batch::Kind::ClearZst;
    b.clear = d;
    b.mask = mask;
    b.value = value;
    submit();
}

// `v` where `m` has bits set, in the buffer's own layout.
void Impact::clear_zst(const GeDraw& d, u32 v, u32 m) {
    int x0, x1, y0, y1;
    gl_clear_rect(d, x0, x1, y0, y1);
    share_rows(y0, y1, x1 - x0 + 1, true, [&](int first, int last) {
        for (int fy = first; fy <= last; ++fy) {
            int a = x0, b = x1;
            if (!mask_span(d, fy, a, b)) continue;
            const RowTest visible = row_test(d, &cid_[std::size_t{static_cast<unsigned>(fy)} * kFbSize], fy);
            u32* row = &zst_at(a, fy);  // a row is contiguous
            if (!visible.any()) {
                for (int fx = a; fx <= b; ++fx, ++row) *row = (*row & ~m) | (v & m);
                continue;
            }
            for (int fx = a; fx <= b; ++fx, ++row)
                if (visible(fx)) *row = (*row & ~m) | (v & m);
        }
    });
}

}  // namespace vb::ip22
