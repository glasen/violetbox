// SPDX-License-Identifier: GPL-2.0-or-later AND BSD-3-Clause
// Written after the GR2 board of the IRIS emulator
// (https://github.com/techomancer/iris), which is under this licence:
//
// Copyright (c) 2026, Dominik Behr
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice, this
//    list of conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright notice,
//    this list of conditions and the following disclaimer in the documentation
//    and/or other materials provided with the distribution.
//
// 3. Neither the name of the copyright holder nor the names of its
//    contributors may be used to endorse or promote products derived from
//    this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
// DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
// FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
// CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
// OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// GR2 geometry: the GL microcode's commands (gr2_engine.h). A FIFO word
// index is a command (bits 8:0) and how its words are to be taken: as a
// vertex or colour of so many components (13:11), as integers (14), as a
// vertex to draw (9) or as the kind of primitive to make (10). OpenGL and
// IRIS GL share the microcode, each with some commands of its own.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

#include "core/log.h"
#include "graphics/clipping.h"
#include "machine/ip22/gr2_engine.h"

namespace vb::ip22 {

namespace {

constexpr int kW = Gr2Raster::kWidth, kH = Gr2Raster::kHeight;

// Modifiers
constexpr u32 kUseVertex = 0x200, kLoadRoutine = 0x400, kInteger = 0x4000;

enum : u32 {
    // state
    kAuxWriteMask = 0x003, kMakeCurrent = 0x004, kIrisWriteMask = 0x005, kIrisReadSource = 0x008, kDepthMask = 0x00A,
    kStencilBits = 0x00E, kStencilMode = 0x00F, kStencilWriteMask = 0x010, kDither = 0x011, kFullScreen = 0x012,
    kShadeModel = 0x013, kDepthTest = 0x014, kLineStipplePattern = 0x016, kLineWidth = 0x017, kLineStipple = 0x018,
    kLogicOp = 0x01A, kCullFront = 0x01B, kCullBack = 0x01C, kStippleOff = 0x01E, kStippleOn = 0x01F, kPointSize = 0x020,
    kPointSmooth = 0x021, kLineSmooth = 0x022, kDepthFunc = 0x024, kBlendFactor = 0x025, kBlendMode = 0x026,
    kClipPlaneOn = 0x02E, kClipPlane = 0x02F, kIrisMatrix = 0x036, kModelview = 0x037, kProjection = 0x038,
    kNormalMatrix = 0x039, kTextureMatrix = 0x03A, kViewport = 0x03B, kScissor = 0x03C, kPolygonMode = 0x0E2,
    kPolygonOffset = 0x0E4, kContextFlush = 0x0E6, kEdgeFlag = 0x0F6, kSetRasterPos = 0x106, kFrontFace = 0x108,
    kColourMask = 0x10B, kWindow = 0x1E5, kSwapBuffers = 0x1E7,
    // the current vertex's
    kIrisIndex = 0x030, kIrisNormal = 0x035, kIndex = 0x0FE, kNormal = 0x10D, kIrisColour = 0x113, kColour = 0x182,
    kIris4Colour = 0x031, kIrisTexture = 0x032,
    kVertex = 0x063, kIrisPolyPoint = 0x045, kIrisPolyPointRel = 0x064,
    // drawing
    kSpanSetup = 0x029, kSpanColour = 0x02A, kSpanColourB = 0x02C, kSpanSkip = 0x02D, kFragment = 0x402B,
    kIrisPolyEnd = 0x041, kIrisPolyClose = 0x042, kIrisPolyMove = 0x044, kSwapTmesh = 0x04B, kIrisSbox = 0x052,
    kIrisSboxI = 0x4052, kIrisSboxF = 0x053, kIrisSboxFi = 0x4053, kIrisMove = 0x05B, kIrisMoveRel = 0x05C,
    kIrisDraw = 0x05D, kIrisRelative = 0x05E,
    kIrisCharPos = 0x066, kIrisChar16 = 0x069, kIrisChar16Tall = 0x06A, kCharList = 0x06C, kIrisChar32 = 0x06D, kIrisChar32Tall = 0x06E,
    kIrisLetter = 0x06F, kIrisLetterRow = 0x070, kIrisLetterRowEnd = 0x072, kIrisLetterEnd = 0x073,  // a large one, row by row
    kIrisSetCharPos = 0x0D0,
    kIrisPolyBegin = 0x1A4, kRasterPos = 0x105, kBitmap = 0x18C, kBitmapTall = 0x18D, kBitmapHuge = 0x18E,
    // clears
    kIrisClear = 0x09E, kIrisZClear = 0x09F, kClearColourDepth = 0x0A0, kClearStencil = 0x0A1, kClearColour = 0x104,
    kClearIndex = 0x3104, kClearIndexDepth = 0x30A0, kClearIndexDepthI = 0x70A0, kClearPackedDepth = 0x68A0,
    // pixels
    kPixData = 0x071, kPacking = 0x0A7, kReadSetupB = 0x0A8, kReadRect = 0x0AD, kPixStart = 0x0B1, kPixPlace = 0x0B2,
    kPixEnd = 0x0B3, kCopyPixels = 0x0BA, kPixelZoom = 0x0BB, kReadMode = 0x0BC, kReadDone = 0x0BD, kReadBuffer = 0x10A,
    // questions
    kGetCharPos = 0x068, kGetOrigin = 0x0CD, kGetPosition = 0x0CE, kIrisGetColour = 0x0CF, kGetColour = 0x0E9,
    kGetNormal = 0x0EA, kGetRasterPos = 0x107,
    // IRIS GL's curves: the control points, then the places to draw a line through
    kCurveMap = 0x088, kCurvePoint3 = 0x08A, kCurvePoint4 = 0x08B, kCurveMapEnd = 0x08D, kCurveBegin = 0x087, kCurveLine = 0x09A,
    kCurveLineEnd = 0x09C, kCurveEnd = 0x09D,
    // and its surfaces: strips between two rows, and strips of single places
    kSurfaceRow = 0x08E, kSurfaceRowKept = 0x08F, kSurfaceStrip = 0x090, kSurfaceAt = 0x091, kSurfaceAtNext = 0x092, kSurfaceStripEnd = 0x093,
    kSurfaceMesh = 0x094, kSurfacePlace = 0x095, kSurfacePlaceLast = 0x097, kSurfaceSwap = 0x098, kSurfaceMeshEnd = 0x099,
    // lighting and fog
    kFogOn = 0x027, kFog = 0x028, kSpecularTable = 0x074, kSceneAmbient = 0x075, kMaterial = 0x076, kMaterialLast = 0x07D,
    kIrisLightColour = 0x07E, kLightPosition = 0x07F, kLightParam = 0x080, kColourMaterial = 0x081, kNormalizeB = 0x082,
    kMaterialDone = 0x083, kSpotDirection = 0x084, kModelParam = 0x085, kSpotTable = 0x086, kTwoSided = 0x0D4,
    kIrisLighting = 0x0DB, kNormalize = 0x0E3, kLightAmbient = 0x0E5, kLightDiffuse = 0x101, kLightSpecular = 0x102,
    kAttenuation = 0x109, kLighting = 0x10E,
};

// What to make of vertices.
enum : u32 {
    kTriStrip = 0x047, kQuadStrip = 0x04D, kLineStrip = 0x056, kLineLoop = 0x059, kLines = 0x0EB, kTriFan = 0x0ED,
    kTriangles = 0x0F2, kQuads = 0x0F5, kPolygon = 0x0F8, kPoints = 0x123, kIrisPolygon = 0x1AE,
    kIris4Polygon = 0x040, kIris4Points = 0x060,  // IRIX 4's
};
constexpr u32 kEndLineLoop = 0x05A;
// The other begins and ends: the routine says it all.
constexpr u32 kBeginEnd[] = {0x03F, 0x055, 0x05F, 0x061, 0x11D, 0x17C, 0x058, 0x0F0, 0x046, 0x0F3, 0x04C, 0x0F7, 0x168,  // (the first four: IRIX 4)
                             0x057, 0x05A, 0x0F1, 0x04A, 0x0F4, 0x051, 0x0FC, 0x0FD};

// Software fragments and spans count from here.
constexpr int kFragmentBias = 6144;
constexpr unsigned kBitmapHeader = 6;
constexpr u32 kImageMagic = 0x47523247;

float f(u32 v) { return std::bit_cast<float>(v); }
u32 bits(float v) { return std::bit_cast<u32>(v); }
int s(u32 v) { return static_cast<int>(v); }

// To integers without the surprises of values out of range.
int to_int(float v) {
    if (!(v > -2.0e9f)) return -2000000000;
    return v < 2.0e9f ? static_cast<int>(v) : 2000000000;
}
int ifloor(float v) {
    const int i = to_int(v);
    return i - (v < static_cast<float>(i) ? 1 : 0);
}
int iceil(float v) {
    const int i = to_int(v);
    return i + (v > static_cast<float>(i) ? 1 : 0);
}
u32 to_u32(float v) { return v > 0 ? static_cast<u32>(to_int(v)) : 0; }

using V3 = gl::Vec3;
using gl::unit, gl::kIdentity;

// The specular and spot powers come as tables: x to the power y for x from `start` on, `scale` to 1. This is y; none if the table is empty.
std::optional<float> exponent_of(std::span<const float> t, float scale, float start) {
    if (!(t.back() > 0) || !(scale > 0)) return std::nullopt;
    for (std::size_t i = 0; i < t.size(); ++i) {
        const float x = start + static_cast<float>(i) / scale;
        if (x > 1e-3f && x < 0.999f && t[i] > 1e-4f) return t[i] < 0.9999f ? std::log(t[i]) / std::log(x) : 0.0f;
    }
    return 0.0f;
}

void sort_few(int* v, unsigned n) {
    for (unsigned i = 1; i < n; ++i)
        for (unsigned k = i; k > 0 && v[k - 1] > v[k]; --k) std::swap(v[k - 1], v[k]);
}

int whole_zoom(float v) { return v >= 1 ? std::min(to_int(std::round(v)), 4096) : 1; }

}  // namespace

// ---- lighting -------------------------------------------------------------------

void Gr2Lighting::init() {
    *this = Gr2Lighting{};
    normal_matrix = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (Material& m : material) m.ambient = {0.2f, 0.2f, 0.2f}, m.diffuse = {0.8f, 0.8f, 0.8f, 1};
    for (Light& l : light) l.position = {0, 0, 1, 0}, l.spot_dir = {0, 0, -1}, l.atten = {0, 0, 1};
    colour_material_param = 5;  // ambient and diffuse
}

// Colour material: the current colour goes to the material.
void Gr2Lighting::track_colour(const std::array<float, 4>& c) {
    if (!colour_material) return;
    for (unsigned side = 0; side < 2; ++side) {
        if (colour_material_face != 2 && colour_material_face != side) continue;
        Material& m = material[side];
        const V3 rgb{c[0], c[1], c[2]};
        switch (colour_material_param) {
            case 1: m.emission = rgb; break;
            case 2: m.ambient = rgb; break;
            case 3: m.diffuse = c; break;
            case 4: m.specular = rgb; break;
            case 5: m.ambient = rgb, m.diffuse = c; break;
            default: break;
        }
    }
}

gl::Material Gr2Lighting::side(unsigned which, const std::array<float, 4>& c) const {
    const Material& m = material[which];
    const auto wide = [](const V3& v) { return gl::Vec4{v[0], v[1], v[2], 1}; };
    gl::Material to{.ambient = wide(m.ambient), .diffuse = m.diffuse, .specular = wide(m.specular), .emission = wide(m.emission),
                    .shininess = 0, .indexes = m.index};
    if (const auto exponent = exponent_of(m.table, m.table_scale, m.table_start)) to.shininess = *exponent;
    else to.specular = {};
    if (colour_material && (colour_material_face == 2 || colour_material_face == which)) switch (colour_material_param) {
        case 1: to.emission = c; break;
        case 2: to.ambient = c; break;
        case 3: to.diffuse = c; break;
        case 4: to.specular = c; break;
        case 5: to.ambient = to.diffuse = c; break;
        default: break;
    }
    return to;
}

gpu::Lighting Gr2Lighting::describe() const {
    gpu::Lighting to{};
    std::copy(normal_matrix.begin(), normal_matrix.end(), to.normal);
    to.flags = (normalize ? gpu::kNormalize : 0) | (two_sided ? gpu::kTwoSided : 0) | (local_viewer ? gpu::kLocalViewer : 0) | (fog_on ? gpu::kFogged : 0);
    std::copy(ambient.begin(), ambient.end(), to.scene);
    std::copy(fog_colour.begin(), fog_colour.end(), to.fog);
    constexpr u32 kParts[] = {0, 8, 1, 2, 4, 3};  // of the material that are the colour, as in gpu::Side::from_colour
    for (unsigned i = 0; i < 2; ++i) {
        const bool tracks = colour_material && (colour_material_face == 2 || colour_material_face == i) && colour_material_param < std::size(kParts);
        to.side[i] = gl::describe_side(side(i, {}), tracks ? kParts[colour_material_param] : 0);
    }
    // libGL adds the lights' ambient light to the scene's itself, unless
    // something makes it depend on the vertex.
    bool each = local_viewer || two_sided;
    std::array<const Light*, kLights> lit;
    s32 i = first;
    for (; to.lamps < lit.size() && i >= 0 && i < kLights; i = lit[to.lamps++]->next) {
        lit[to.lamps] = &light[static_cast<unsigned>(i)];
        each = each || lit[to.lamps]->position[3] != 0;
    }
    to.lamps = std::min(to.lamps, count);
    for (u32 k = 0; k < to.lamps; ++k) {
        const Light& l = *lit[k];
        const auto wide = [](const V3& v) { return gl::Vec4{v[0], v[1], v[2], 1}; };
        gl::Light as{.ambient = each ? wide(l.ambient) : gl::Vec4{}, .diffuse = wide(l.diffuse), .specular = wide(l.specular), .position = l.position,
                     .direction = l.spot_dir, .exponent = 0, .cutoff = 180, .attenuation = {l.atten[2], l.atten[0], l.atten[1]}};
        if (l.spot && l.position[3] != 0) {
            as.cutoff = std::acos(std::clamp(l.table_start, -1.0f, 1.0f)) * 180 / 3.14159265f;
            as.exponent = exponent_of(l.table, l.table_scale, l.table_start).value_or(0);
        }
        to.lamp[k] = gl::describe_lamp(as);
    }
    return to;
}

float Gr2Lighting::fog(const std::array<float, 4>& eye) const {
    if (!fog_on) return 1;
    const float z = std::abs(eye[3] != 0 ? eye[2] / eye[3] : eye[2]);
    float v;
    switch (fog_mode) {
        case 0: v = (fog_a - z) * fog_b; break;  // linear: the end, 1 / (end - start)
        case 2: v = std::exp(-(fog_a * z) * (fog_a * z)); break;
        default: v = std::exp(-fog_a * z); break;
    }
    return std::clamp(v, 0.0f, 1.0f);
}

void Gr2Engine::gl_light_param(int address, float value) {
    Gr2Lighting& l = gl_.light;
    const int v = to_int(value);
    auto at = [&l](s32 i) { return i >= 0 && i < Gr2Lighting::kLights ? &l.light[static_cast<unsigned>(i)] : nullptr; };
    switch (address) {
        case 2: l.material[0].table_scale = value; break;
        case 3: l.material[0].table_start = value; break;
        case 18: case 19: case 20: l.material[0].index[static_cast<unsigned>(address - 18)] = value; break;
        case 21: case 22: case 23: l.material[1].index[static_cast<unsigned>(address - 21)] = value; break;
        case 24: l.material[1].table_scale = value; break;
        case 25: l.material[1].table_start = value; break;
        case 4: l.first = v; break;
        case 5: l.current = v; break;
        case 6:
            if (auto* p = at(l.current)) p->next = v;
            break;
        case 7: l.table = v, l.table_at = 0; break;
        case 10:
            l.count = v > 0 ? static_cast<u32>(v) : 0;
            if (old_numbers_) l.on = l.count != 0;  // IRIX 4 does not say it otherwise
            break;
        case 29:
            if (auto* p = at(l.spot_light)) p->table_scale = value;
            break;
        case 30:
            if (auto* p = at(l.spot_light)) p->table_start = value;
            break;
        case 31:  // the light the spot table is for; none: the current one is no spot
            l.spot_light = v;
            if (auto* p = at(v < 0 ? l.current : v)) p->spot = v >= 0;
            break;
        default: break;
    }
}

void Gr2Engine::gl_light_port(u32 token, const u32* d) {
    light_changing();
    Gr2Lighting& l = gl_.light;
    const V3 v{f(d[0]), f(d[1]), f(d[2])};
    if (token >= kMaterial && token <= kMaterialLast) {
        Gr2Lighting::Material& m = l.material[(token - kMaterial) & 1];
        switch ((token - kMaterial) / 2) {
            case 0: m.emission = v; break;
            case 1: m.ambient = v; break;
            case 2: m.diffuse = {v[0], v[1], v[2], f(d[3])}; break;
            default: m.specular = v; break;
        }
        return;
    }
    Gr2Lighting::Light* const cur =
        l.current >= 0 && l.current < Gr2Lighting::kLights ? &l.light[static_cast<unsigned>(l.current)] : nullptr;
    switch (token) {
        case kLightParam: gl_light_param(to_int(v[0]), v[1]); return;
        case kModelParam:
            if (to_int(v[0]) == 6) l.local_viewer = v[1] != 0;
            return;
        case kSceneAmbient: l.ambient = v; return;
        case kColourMaterial:
            l.colour_material_param = d[0], l.colour_material_face = d[1], l.colour_material = d[2] & 1;
            l.track_colour(gl_.colour);
            return;
        case kFog:
            l.fog_mode = d[0];
            l.fog_a = d[0] ? v[1] / 0.18046426f : v[1];  // libGL scales the density
            l.fog_b = v[2];
            l.fog_colour = {f(d[3]), f(d[4]), f(d[5])};
            return;
        case kSpecularTable: case kSpotTable: {
            const u32 n = static_cast<u32>(l.table_at++), slot = static_cast<u32>(l.table);
            if (token == kSpecularTable) {
                if (slot < 2 && n < 128) l.material[slot].table[n] = v[0];
            } else if (slot >= 2 && slot < 2 + Gr2Lighting::kLights && n < 32) {
                l.light[slot - 2].table[n] = v[0];
            }
            return;
        }
        default: break;
    }
    if (!cur) return;
    switch (token) {
        case kLightAmbient: cur->ambient = v; break;
        case kLightDiffuse: cur->diffuse = v; break;
        case kLightSpecular: cur->specular = v; break;
        case kIrisLightColour: cur->diffuse = cur->specular = v; break;
        case kLightPosition: cur->position = {v[0], v[1], v[2], f(d[3])}; break;
        case kSpotDirection: cur->spot_dir = unit(v); break;
        case kAttenuation: cur->atten = v; break;
        default: break;
    }
}

// ---- contexts -------------------------------------------------------------------

// Context switches (Gr2PcxSwap in the kernel): the new context's number and
// whether it is new (0), here already (1), about to be restored (2) or
// leaving for good (3). Shared memory tells the kernel how many words the
// outgoing one's state has and whose it is.
void Gr2Engine::switch_context(u32 id, u32 state) {
    constexpr u32 kSize = 0x302, kOwner = 0x303;
    const bool outgoing = have_context_ && (context_ == id) == (state == 3);
    if (outgoing) {
        saved_ = context_image();
        host_.put(kOwner, context_);
    }
    host_.put(kSize, outgoing ? kImageWords : 0);
    if (state == 3) {
        have_context_ = false;
        return;
    }
    if (state == 0) gl_ = GlState{};
    light_stale_ = card_.stale = true;
    context_ = id;
    have_context_ = true;
}

std::vector<u32> Gr2Engine::context_image() const {
    static_assert(std::is_trivially_copyable_v<GlState>);
    std::vector<u32> image(kImageWords);
    image[0] = kImageMagic, image[1] = sizeof(GlState);
    std::memcpy(&image[2], &gl_, sizeof(GlState));
    return image;
}

void Gr2Engine::restore_context() {
    light_stale_ = card_.stale = true;
    const bool ours = restoring_.size() == kImageWords && restoring_[0] == kImageMagic && restoring_[1] == sizeof(GlState);
    if (!ours) {
        VB_LOG(Info, "gr2", "a context image of %zu words is not one of ours", restoring_.size());
        gl_ = GlState{};
        return;
    }
    std::memcpy(static_cast<void*>(&gl_), &restoring_[2], sizeof(GlState));
    // It has been through the guest's memory.
    if (gl_.port_n > gl_.port_buf.size()) gl_.port_n = 0;
    gl_.pn = std::min(gl_.pn, kVertices);
    for (u32& p : gl_.pv)
        if (p >= kRing) p = kNoVertex;
    if (gl_.vfirst >= kRing) gl_.vfirst = kNoVertex;
    gl_.vhead %= kRing;
    for (Vertex& v : gl_.vb) v.batch = 0;
    gl_.pen_at.batch = 0;
}

void Gr2Engine::gl_init() {
    if (gl_.inited) return;
    gl_ = GlState{};
    light_stale_ = card_.stale = true;
    gl_.inited = 1;
    gl_.mv = gl_.proj = gl_.mvp = kIdentity;
    gl_.colour = {1, 1, 1, 1};
    gl_.smooth = 1;
    gl_.masks = {0xFFFFFF, 0xFFFFFF};
    gl_.logic_op = R::kCopy;
    gl_.light.init();
    gl_.blend_src = 1;
    gl_.normal = {0, 0, 1};
    gl_.front_ccw = gl_.polygon_mode = gl_.edge_flag = 1;
    gl_.scissor = {0, 0, 0x7FF, 0x7FF};
    gl_.win_w = kW, gl_.win_h = kH;
    gl_.vp_x1 = kW - 1, gl_.vp_y1 = kH - 1;
    gl_.vp_zscale = 1;
    gl_.pv = {kNoVertex, kNoVertex, kNoVertex};
    gl_.vfirst = kNoVertex;
}

// ---- ports: matrices, vertices, colours -------------------------------------------

const Gr2Engine::WordCounts Gr2Engine::kWords;

Gr2Engine::WordCounts::WordCounts() {
    for (u32 i = 0; i < port.size(); ++i) port[i] = static_cast<u8>(find_port_words(i)), command[i] = static_cast<u8>(find_gl_arg_count(i));
}

u32 Gr2Engine::find_port_words(u32 index) {
    const u32 t = index & 0x1FF, form = (index >> 11) & 7;  // 1: x y z, 2: x y, 3: r g b, 4: r g b a, 5: packed, 6: one
    const bool bare = !(index & ~0x1FFu);
    const u32 vertex = form == 1 ? 3 : form == 2 ? 2 : 4, colour = form == 3 ? 3 : form == 4 ? 4 : 1;
    switch (t) {
        case kSpanColour: case kSpanColourB: return form == 5 ? 1 : form == 0 || form == 4 ? 4 : 0;
        case kSpanSetup: return bare ? 6 : 0;
        case kSpanSkip: return bare ? 1 : 0;
        case kVertex: case kIrisPolyPoint: return (index & (kUseVertex | kLoadRoutine)) || form ? vertex : 0;
        case kIrisIndex: case kIndex: return form == 6 ? 1 : 0;
        case kIrisDraw: case kIrisPolyPointRel: return form || !(index & (kUseVertex | kLoadRoutine)) ? vertex : 0;
        case kIrisCharPos: return form ? vertex : 0;
        case kColour: case kIris4Colour: return bare ? 0 : colour;
        case kIrisColour: return colour;
        default: break;
    }
    if (!bare) return 0;
    switch (t) {
        case kModelview: case kProjection: case kTextureMatrix: case kIrisMatrix: return 16;
        case kNormalMatrix: return 9;
        case kIrisTexture: return 2;
        case kIrisChar16: case kCharList: return 13;
        case kIrisChar16Tall: case kIrisChar32: return 21;
        case kIrisChar32Tall: return 37;
        case kNormal: case kIrisNormal: case kBlendFactor: return 3;
        case kColourMask: case kReadBuffer: case kLineWidth: case kLineStipplePattern: case kPolygonOffset: return 2;
        case kLightParam: case kModelParam: return 2;
        case kSceneAmbient: case kLightAmbient: case kLightDiffuse: case kLightSpecular: case kSpotDirection: case kAttenuation:
        case kColourMaterial: case kIrisLightColour: return 3;
        case kLightPosition: case kMaterial + 4: case kMaterial + 5: return 4;
        case kFog: return 6;
        case kSpecularTable: case kSpotTable: return 1;
        default: return t >= kMaterial && t <= kMaterialLast ? 3 : 0;
    }
}

void Gr2Engine::gl_port(u32 index, u32 value) {
    gl_init();
    GlState& g = gl_;
    const u32 n = port_words(index);
    if (!n) return;
    if (g.port != index || g.port_n >= n) g.port = index, g.port_n = 0;
    g.port_buf[g.port_n++] = value;
    if (old_numbers_ && index == kColourMaterial && g.port_n == 2)  // IRIX 4's two words: on or off, for which part
        g.port_buf[2] = std::exchange(g.port_buf[0], g.port_buf[1]), g.port_buf[1] = 0, g.port_n = n;
    if (g.port_n < n) return;
    const auto& b = g.port_buf;
    const u32 t = index & 0x1FF, form = (index >> 11) & 7;
    const bool ints = index & kInteger;
    auto num = [ints](u32 w) { return ints ? static_cast<float>(static_cast<s32>(w)) : f(w); };
    auto unit_num = [ints](u32 w) { return ints ? static_cast<float>(static_cast<s32>(w)) / 255.0f : f(w); };
    auto byte = [&b](unsigned shift) { return static_cast<float>((b[0] >> shift) & 0xFF) / 255.0f; };
    auto point_at = [&]() -> V4 {
        return {num(b[0]), num(b[1]), form == 2 ? 0 : num(b[2]), form == 0 || form > 2 ? num(b[3]) : 1};
    };
    switch (t) {
        case kModelview: case kProjection: case kIrisMatrix: {
            Mat4& m = t == kModelview ? g.mv : t == kProjection ? g.proj : g.mvp;
            for (unsigned i = 0; i < 16; ++i) m[i] = f(b[i]);
            g.mvp_stale = t != kIrisMatrix;  // IRIS GL can send the product itself
            break;
        }
        case kLineWidth: g.line_width = b[0]; break;
        case kLineStipplePattern: g.dashes = b[0] & 0xFFFF; break;
        case kTextureMatrix: case kIrisTexture: case kPolygonOffset: break;  // (the boards have no textures)
        case kNormalMatrix:
            light_changing();
            for (unsigned i = 0; i < 9; ++i) g.light.normal_matrix[i] = f(b[i]);
            break;
        case kSpanSetup:
            for (unsigned i = 0; i < 6; ++i) g.software_span[i] = f(b[i]);
            g.software_span[0] -= kFragmentBias, g.software_span[2] -= kFragmentBias;
            break;
        case kSpanColour: case kSpanColourB: case kSpanSkip: {
            const auto at = g.software_span;  // x, y and depth, each with its step
            g.software_span[0] += at[1], g.software_span[2] += at[3], g.software_span[4] += at[5];
            if (t == kSpanSkip) break;
            const V4 c = form == 5 ? V4{byte(0), byte(8), byte(16), byte(24)}
                                   : V4{unit_num(b[0]), unit_num(b[1]), unit_num(b[2]), unit_num(b[3])};
            const float z = std::clamp(static_cast<float>(std::round(at[4])), -8388608.0f, 8388607.0f);
            fragment(ifloor(static_cast<float>(at[0])), ifloor(static_cast<float>(at[2])), static_cast<u32>(to_int(z)) & 0xFFFFFF, c);
            break;
        }
        case kColour:
            if (form == 3 || form == 4) g.colour = {unit_num(b[0]), unit_num(b[1]), unit_num(b[2]), form == 4 ? unit_num(b[3]) : 1};
            else if (form == 5) g.colour = {byte(24), byte(16), byte(8), byte(0)};
            g.light.track_colour(g.colour);
            break;
        case kIrisColour: case kIris4Colour:
            // IRIS GL: a colour after the last normal means "not lit",
            // unless the colour goes to the material.
            g.unlit = !g.light.colour_material && !g.light.colour_material_param;
            if (form == 3 || form == 4) g.colour = {unit_num(b[0]), unit_num(b[1]), unit_num(b[2]), form == 4 ? unit_num(b[3]) : 1};
            else g.colour = {byte(0), byte(8), byte(16), byte(24)};
            g.light.track_colour(g.colour);
            break;
        case kIrisIndex: case kIndex: g.colour = {num(b[0]) / 255.0f, 0, 0, 1}; break;
        case kNormal: g.normal = {f(b[0]), f(b[1]), f(b[2])}; break;
        case kIrisNormal: g.normal = {f(b[0]), f(b[1]), f(b[2])}, g.unlit = 0; break;
        case kIrisCharPos: {
            const Vertex v = transform(point_at());
            g.char_x = ifloor(v.x - static_cast<float>(g.win_x));
            g.char_y = ifloor(v.y - static_cast<float>(g.win_y));
            g.char_invalid = !v.ok;
            break;
        }
        case kIrisChar16: case kIrisChar16Tall: case kCharList: case kIrisChar32: case kIrisChar32Tall: character(t, b.data(), n); break;
        case kIrisDraw: {
            Vertex v = transform(point_at());
            const Vertex from = g.pen_at;
            const bool draws = g.pen;
            if (g.relative) from_pen(v);
            g.relative = 0;
            g.pen_at = v, g.pen = 1;
            if (draws) line(from, v, v.c);
            break;
        }
        case kVertex: case kIrisPolyPoint: case kIrisPolyPointRel: {
            const u32 at = next_vertex();
            Vertex& v = g.vb[at];
            transform(point_at(), v);
            if (t == kIrisPolyPointRel) from_pen(v);
            if (t != kVertex) g.pen_at = v;
            const Gr2Lighting& l = g.light;
            if (l.fog_on) v.fog = l.fog(v.eye);
            if (l.on && !g.unlit) {
                if (light_stale_) lighting_ = l.describe(), light_stale_ = false, lighting_batch_ = 0;
                v.dark = 1, v.normal = g.normal;
            } else if (l.fog_on) {
                v.fogged(l.fog_colour);
            }
            vertex(at);
            break;
        }
        case kBlendFactor: card_.stale = true, g.blend_on = b[0] & 1, g.blend_src = b[1] & 7, g.blend_dst = b[2] & 7; break;
        case kReadBuffer: g.read_source = {b[0], b[1]}; break;
        case kColourMask: card_.stale = true, g.masks = {b[0] & 0xFFFFFF, b[1] & 0xFFFFFF}; break;
        default: gl_light_port(t, b.data()); break;
    }
}

// ---- commands -----------------------------------------------------------------------

u32 Gr2Engine::find_gl_arg_count(u32 cmd) {
    switch (cmd) {
        case kViewport: case kFragment: case kReadRect: case kCopyPixels: case kStencilMode: return 7;
        case kScissor: case kClearColour: case kClearIndex: case kRasterPos: case kIrisSbox: case kIrisSboxI: case kIrisSboxF:
        case kIrisSboxFi: return 4;
        case kClearColourDepth: case kClearIndexDepth: case kClearIndexDepthI: return 6;
        case kWindow: return 15;
        case kLighting: case kTwoSided: case kIrisLighting: case kClearStencil: case kIrisReadSource: case kClipPlaneOn:
        case kIrisLetterEnd: return 2;
        case kNormalize: case kNormalizeB: case kFogOn: case kMaterialDone: case kShadeModel: case kFrontFace: case kMakeCurrent:
        case kCullFront: case kCullBack: case kPolygonMode: case kSwapBuffers: case kDither: case kStippleOff: case kDepthTest:
        case kDepthFunc: case kDepthMask: case kStencilWriteMask: case kStencilBits: case kBlendMode: case kLogicOp: case kGetColour:
        case kGetNormal: case kGetRasterPos: case kReadDone: case kPacking: case kReadSetupB: case kReadMode: case kLineStipple:
        case kPointSize: case kPointSmooth: case kLineSmooth: case kContextFlush: case kEdgeFlag: case kIrisWriteMask: case kIrisClear:
        case kIrisZClear: case kIrisPolyBegin: case kIrisPolyEnd: case kIrisPolyMove: case kIrisPolyClose: case kIrisMove: case kIrisMoveRel:
        case kIrisRelative:
        case kGetCharPos: case kGetOrigin: case kIrisGetColour: case kGetPosition: case kPixStart: case kPixEnd: case kAuxWriteMask:
        case kSwapTmesh: case kFullScreen: case kIrisLetter: case kIrisLetterRowEnd: return 1;
        case kSetRasterPos: return 10;
        case kClearPackedDepth: case kIrisSetCharPos: case kPixelZoom: case kIrisLetterRow: return 3;
        case kPixPlace: case kClipPlane: case kCurvePoint4: return 5;
        case kCurveMap: return 7;
        case kCurvePoint3: return 4;
        case kCurveBegin: case kCurveMapEnd: case kCurveLine: case kCurveLineEnd: case kCurveEnd: return 1;
        case kSurfaceRow: case kSurfaceRowKept: case kSurfaceStrip: case kSurfaceAt: case kSurfaceAtNext: case kSurfaceStripEnd:
        case kSurfaceMesh: case kSurfaceSwap: case kSurfaceMeshEnd: return 1;
        case kSurfacePlace: case kSurfacePlace + 1: case kSurfacePlaceLast: return 2;
        case kBitmap: return kBitmapHeader + 9;
        case kBitmapTall: return kBitmapHeader + 17;
        case kBitmapHuge: return kBitmapHeader + 33;
        case kStippleOn: return 33;
        default: break;
    }
    if (std::find(std::begin(kBeginEnd), std::end(kBeginEnd), cmd) != std::end(kBeginEnd)) return 1;
    return (cmd & ~0x1FFu) == kLoadRoutine ? 1 : 0;
}

bool Gr2Engine::gl_execute(u32 cmd) {
    if (!gl_arg_count(cmd) && cmd != kPixData) return false;
    gl_init();
    GlState& g = gl_;
    const auto& a = args_;
    const u32 answer = answers();
    if (cmd & kLoadRoutine && cmd < 0x800) {
        // The end of the primitive before, too: a polygon is drawn now.
        flush_polygon(true);
        g.routine = cmd & 0x1FF;
        if (g.routine == kIris4Polygon) g.routine = kIrisPolygon;
        if (g.routine == kIris4Points) g.routine = kPoints;
        g.nv = g.flip = g.pn = g.pcont = 0;
        g.pv = {kNoVertex, kNoVertex, kNoVertex};
        g.vfirst = kNoVertex;
        return true;
    }
    if (cmd != kFragment) card_.stale = true;  // (what is no state makes little work)
    switch (cmd) {
        case kWindow: {
            // From the kernel: where the window is, its ID, and what can be
            // seen of it, up to four rectangles.
            g.win_x = s(a[0]), g.win_y = s(a[1]), g.win_w = s(a[2]), g.win_h = s(a[3]);
            g.clip_wid = a[4], g.clip_obscured = a[5] & 1, g.clip_n = a[6];
            const u32 n = !g.clip_n && g.clip_obscured ? 1 : std::min(g.clip_n, 4u);
            for (u32 k = 0; k < n; ++k) {
                const u32 x = a[7 + 2 * k], y = a[8 + 2 * k];
                g.clip[k] = {s(x & 0x7FF), s(y & 0x3FF), s((x >> 11) & 0x7FF) + 1, s((y >> 10) & 0x3FF) + 1};
            }
            break;
        }
        case kViewport:
            g.vp_x0 = f(a[1]), g.vp_x1 = f(a[2]), g.vp_y0 = f(a[3]), g.vp_y1 = f(a[4]), g.vp_zscale = f(a[5]), g.vp_zcentre = f(a[6]);
            break;
        case kScissor: g.scissor = {s(a[0]), s(a[1]), s(a[2]), s(a[3])}; break;
        case kShadeModel: g.smooth = a[0] & 1; break;
        case kFrontFace: g.front_ccw = a[0] & 1; break;
        case kCullFront: g.cull_front = a[0] & 1; break;
        case kCullBack: g.cull_back = a[0] & 1; break;
        case kPolygonMode: g.polygon_mode = a[0]; break;
        case kSwapBuffers: g.swap = a[0] & 1; break;
        case kDither: g.dither = a[0] & 1; break;
        case kEdgeFlag: g.edge_flag = a[0] & 1; break;
        case kStippleOn:
            // Rows from the top in pairs, the left halves and then the right.
            g.stipple_on = 1;
            for (unsigned r = 0; r < 32; ++r) {
                const unsigned i = (31 - r) / 2;
                auto half = [r](u32 v) { return r & 1 ? v & 0xFFFF : v >> 16; };
                g.stipple[r] = half(a[1 + i]) << 16 | half(a[17 + i]);
            }
            break;
        case kStippleOff: g.stipple_on = 0; break;
        case kBlendMode: g.blend_fast = a[0] & 1; break;
        case kLogicOp: g.logic_op = a[0] & 0xF; break;
        case kIrisReadSource: g.read_source = {a[0], a[1]}; break;
        case kIrisWriteMask: g.masks = {a[0] & 0xFFFFFF, a[0] & 0xFFFFFF}; break;
        case kAuxWriteMask: g.aux_mask = a[0] & 0xF; break;
        case kDepthTest: g.ztest = a[0] & 1; break;
        case kDepthFunc: g.zfunc = a[0] & 7; break;
        case kDepthMask: g.zmask = a[0] & 0xFFFFFF; break;
        case kLineSmooth: g.line_smooth = a[0]; break;
        case kLineStipple: g.dash_repeat = a[0]; break;
        case kStencilMode: std::copy_n(a.begin(), 7, g.stencil.begin()); break;
        case kStencilWriteMask: g.stencil_write = a[0] & 0xFF; break;
        case kStencilBits: g.stencil_bits = a[0] & 0xFF; break;
        case kLighting: case kIrisLighting: light_changing(), g.light.on = a[1] & 1; break;
        case kTwoSided: light_changing(), g.light.two_sided = a[1] & 1; break;
        case kNormalize: case kNormalizeB: light_changing(), g.light.normalize = a[0] & 1; break;
        case kFogOn: light_changing(), g.light.fog_on = a[0] & 1; break;
        case kClipPlaneOn:
            if (a[1] < 6) g.user_on = (g.user_on & ~(1u << a[1])) | (a[0] & 1) << a[1];
            break;
        case kClipPlane:
            if (a[0] < 6) g.user_plane[a[0]] = {f(a[1]), f(a[2]), f(a[3]), f(a[4])};
            break;
        case kMakeCurrent:  // the window's visual, numbered as X's 2D modes are
            light_changing();
            g.aux_draw = 0;
            switch (a[0]) {
                case 0: g.format = R::kRgb4; break;
                case 1: g.format = R::kRgb8; break;
                case 2: g.format = R::kRgb12; break;
                case 4: g.format = R::kRgb24; break;
                case 8: case 11: g.format = R::kCi8, g.aux_draw = a[0]; break;  // overlay and popup planes
                case 9: g.format = R::kCi8; break;
                case 10: g.format = R::kCi12; break;
                default: break;
            }
            break;

        case kIrisClear: clear(g.colour, g.stipple_on); break;  // IRIS GL's, unlike OpenGL's, in the fill pattern
        case kIrisZClear: clear_depth(0x7FFFFF, a[0] & 0xFFFFFF); break;
        case kClearColour: case kClearColourDepth:
            clear({f(a[0]), f(a[1]), f(a[2]), 1});
            if (cmd == kClearColourDepth) clear_depth(a[4] & 0xFFFFFF, 0xFFFFFF);
            break;
        case kClearIndex: clear({f(a[0]) / 255.0f, 0, 0, 1}); break;
        case kClearIndexDepth: case kClearIndexDepthI:
            clear({(cmd == kClearIndexDepthI ? static_cast<float>(s(a[0])) : f(a[0])) / 255.0f, 0, 0, 1});
            clear_depth(a[4] & 0xFFFFFF, 0xFFFFFF);
            break;
        case kClearPackedDepth:  // a packed colour, the depth, the colour's plane mask
            if (const u32 planes = a[2] & 0xFFFFFF) {
                const auto masks = g.masks;
                auto byte = [&a](unsigned shift) { return static_cast<float>((a[0] >> shift) & 0xFF) / 255.0f; };
                g.masks = {planes, planes};
                clear({byte(0), byte(8), byte(16), byte(24)});
                g.masks = masks, card_.stale = true;
            }
            clear_depth(a[1] & 0xFFFFFF, 0xFFFFFF);
            break;
        case kClearStencil: clear_depth((a[0] & 0xFF) << 24, (a[1] & 0xFF) << 24); break;

        case kGetColour:
            for (u32 k = 0; k < 4; ++k) host_.put(answer + k, bits(g.colour[k]));
            break;
        case kGetNormal:
            for (u32 k = 0; k < 3; ++k) host_.put(answer + k, bits(g.normal[k]));
            break;
        case kGetRasterPos:
            for (u32 k = 0; k < 4; ++k) host_.put(answer + k, bits(g.raster_colour[k]));
            break;
        case kIrisGetColour: {
            const auto c = fixed(g.colour);
            for (u32 k = 0; k < 3; ++k) host_.put(answer + k, c[k]);
            break;
        }
        case kGetPosition:
            for (u32 k = 0; k < 4; ++k) host_.put(answer + k, bits(g.pen_at.clip[k]));
            break;
        case kGetOrigin:
            host_.put(answer, static_cast<u32>(g.win_x));
            host_.put(answer + 1, static_cast<u32>(g.win_y));
            break;
        case kGetCharPos:  // on the screen, and whether it is valid
            host_.put(answer, static_cast<u32>(g.win_x + g.char_x));
            host_.put(answer + 1, static_cast<u32>(g.win_y + g.char_y));
            host_.put(answer + 2, g.char_invalid ? 0x80000000u : 1);
            break;
        case kIrisSetCharPos:
            g.char_x = s(a[0]) - g.win_x, g.char_y = s(a[1]) - g.win_y;
            g.raster = {static_cast<float>(g.char_x), static_cast<float>(g.char_y)};
            break;

        case kIrisMove: g.pen = 0; break;
        case kIrisMoveRel: g.pen = 0, g.relative = 1; break;
        case kIrisRelative: g.relative = 1; break;
        case kSwapTmesh: case kSurfaceSwap: std::swap(g.pv[0], g.pv[1]), g.flip ^= 1; break;
        case kIrisSbox: case kIrisSboxI: box_outline(cmd == kIrisSboxI); break;
        case kIrisSboxF: case kIrisSboxFi: box(cmd == kIrisSboxFi); break;
        case kEndLineLoop:
            if (g.routine == kLineLoop && g.nv > 1 && g.pv[0] != kNoVertex && g.vfirst != kNoVertex)
                light(g.vb[g.pv[0]]), light(g.vb[g.vfirst]), line(g.vb[g.pv[0]], g.vb[g.vfirst], g.vb[g.vfirst].c);
            break;
        case kFragment:
            fragment(s(a[0]) - kFragmentBias, s(a[1]) - kFragmentBias, a[2], {f(a[3]), f(a[4]), f(a[5]), f(a[6])});
            break;
        case kRasterPos: {
            const Vertex v = transform({f(a[0]), f(a[1]), f(a[2]), f(a[3])});
            g.raster = {v.x - static_cast<float>(g.win_x), v.y - static_cast<float>(g.win_y)};
            g.char_x = ifloor(g.raster[0]), g.char_y = ifloor(g.raster[1]);
            g.char_invalid = !v.ok || v.out;
            g.raster_colour = g.colour;
            break;
        }
        case kSetRasterPos:  // as the library worked it out: whether it is valid, the place, distance, and the colour
            g.raster = {f(a[1]) - kFragmentBias, f(a[2]) - kFragmentBias};
            g.char_x = ifloor(g.raster[0]), g.char_y = ifloor(g.raster[1]);
            g.char_invalid = !(a[0] & 1);
            g.raster_colour = {f(a[6]), f(a[7]), f(a[8]), f(a[9])};
            break;
        case kBitmap: case kBitmapTall: case kBitmapHuge: bitmap(cmd); break;

        case kCurveMap:  // type, order, and what makes the places 0 to 1: added after the product
            g.curve_colour = (a[0] & 0xC0) == 0xC0;
            g.curve[g.curve_colour] = {std::min(a[1], kCurveOrder), std::clamp(a[4], 1u, kCurveOrder), f(a[2]), f(a[3]), f(a[5]), f(a[6]), {}};
            break;
        case kCurvePoint3: case kCurvePoint4:
            if (a[0] < kCurveOrder * kCurveOrder) g.curve[g.curve_colour].point[a[0]] = {f(a[1]), f(a[2]), f(a[3]), cmd == kCurvePoint4 ? f(a[4]) : 1};
            break;
        case kCurveBegin: g.curve = {}; break;
        case kSurfaceRow: g.curve_row = {g.curve_row[1], f(a[0])}; break;
        case kSurfaceStrip: case kSurfaceMesh:
            g.routine = kTriStrip, g.nv = g.flip = 0, g.pv = {kNoVertex, kNoVertex, kNoVertex};
            break;
        case kSurfaceAt: case kSurfaceAtNext:
            for (float row : g.curve_row) curve_at(f(a[0]), row);
            break;
        case kSurfacePlace: case kSurfacePlace + 1: case kSurfacePlaceLast: curve_at(f(a[0]), f(a[1])); break;
        case kSurfaceRowKept: case kSurfaceStripEnd: case kSurfaceMeshEnd: break;
        case kCurveMapEnd: case kCurveLineEnd: case kCurveEnd: break;
        case kCurveLine: g.routine = kLineStrip, g.nv = 0, g.pv = {kNoVertex, kNoVertex, kNoVertex}; break;

        case kPixelZoom: g.zoom = {f(a[1]), f(a[2])}; break;
        case kPacking: g.packing = a[0] & 3; break;
        case kPixStart: case kPixEnd: pix_n_ = 0; break;
        case kPixData:
            for (u32 k = 0; k < last_nargs_ && pix_n_ < kPixWords; ++k) pix_[pix_n_++] = a[k];
            break;
        case kPixPlace: place_pixels(); break;
        case kIrisLetter: letter_origin_ = a[0], letter_row_ = 0; break;
        case kIrisLetterRow: letter_width_ = a[0] >> 16, pix_n_ = 0; break;  // its words come as pixels do
        case kIrisLetterRowEnd: letter_row(); break;
        case kIrisLetterEnd: g.char_x += s(a[0]) >> 16, g.char_y += static_cast<s16>(a[0]); break;
        case kCopyPixels: copy_pixels(); break;
        case kReadRect: mailbox_read(); break;
        default: break;  // nothing to do for it: the library draws wide and smooth points itself
    }
    return true;
}

// The next place on a curve or surface.
void Gr2Engine::curve_at(float u, float v) {
    // The points between the points, until one is left; along: the last two.
    const auto between = [](auto& p, u32 n, float t, V4* along) {
        for (; n > 1; --n) {
            if (n == 2 && along)
                for (unsigned k = 0; k < 4; ++k) (*along)[k] = p[1][k] - p[0][k];
            for (u32 i = 0; i + 1 < n; ++i)
                for (unsigned k = 0; k < 4; ++k) p[i][k] += (p[i + 1][k] - p[i][k]) * t;
        }
        return p[0];
    };
    const auto at = [&](const Curve& c, V4* along, V4* across) {
        const float t = u * c.scale + c.offset, s = v * c.scale_across + c.offset_across;
        std::array<V4, kCurveOrder> rows{}, slopes{};
        for (u32 i = 0; i < c.order; ++i) {
            std::array<V4, kCurveOrder> row{};
            std::copy_n(&c.point[i * c.across], c.across, row.begin());
            rows[i] = between(row, c.across, s, across ? &slopes[i] : nullptr);
        }
        if (across) *across = between(slopes, c.order, t, nullptr);
        return between(rows, c.order, t, along);
    };
    if (gl_.curve[1].order) gl_.colour = at(gl_.curve[1], nullptr, nullptr);
    const Curve& places = gl_.curve[0];
    if (!places.order) return;
    V4 along{}, across{};
    const V4 p = at(places, &along, &across);
    if (places.across > 1 && gl_.light.on) {  // a surface's light falls on its own normal
        const auto slope = [&p](const V4& d, unsigned k) { return d[k] * p[3] - p[k] * d[3]; };
        for (unsigned k = 0; k < 3; ++k) {
            const unsigned l = (k + 1) % 3, m = (k + 2) % 3;
            gl_.normal[k] = slope(along, l) * slope(across, m) - slope(along, m) * slope(across, l);
        }
        gl_.normal = unit(gl_.normal), gl_.unlit = 0;
    }
    for (float c : p) gl_port(kVertex | kUseVertex, bits(c));
}

// ---- transform and clipping ---------------------------------------------------------

void Gr2Engine::update_mvp() {
    if (!gl_.mvp_stale) return;
    gl_.mvp_stale = 0;
    gl_.mvp = gl::product(gl_.proj, gl_.mv);
}

void Gr2Engine::transform(const V4& p, Vertex& v) {
    update_mvp();
    v.c = v.cb = gl_.colour;
    v.dark = 0, v.batch = 0, v.fog = 1;
    v.clip = gl::times(gl_.mvp, p);
    v.eye = gl::times(gl_.mv, p);
    v.out = gl::outside(v, gl_.user_plane, gl_.user_on);
    project(v);
}

Gr2Engine::Vertex Gr2Engine::Vertex::between(const Vertex& to, float t) const {
    Vertex v;
    for (unsigned k = 0; k < 4; ++k) {
        v.c[k] = c[k] + (to.c[k] - c[k]) * t;
        v.cb[k] = cb[k] + (to.cb[k] - cb[k]) * t;
        v.clip[k] = clip[k] + (to.clip[k] - clip[k]) * t;
        v.eye[k] = eye[k] + (to.eye[k] - eye[k]) * t;
    }
    return v;
}

// To the screen, to a sixteenth of a pixel. The viewport is given by its
// first and last pixels and goes from edge to edge.
// IRIS GL counts some points from the last one.
void Gr2Engine::from_pen(Vertex& v) const {
    for (unsigned i = 0; i < 4; ++i) v.clip[i] += gl_.pen_at.clip[i], v.eye[i] += gl_.pen_at.eye[i];
    v.out = gl::outside(v, gl_.user_plane, gl_.user_on);
    project(v);
}

void Gr2Engine::project(Vertex& v) const {
    v.ok = v.clip[3] > 0;
    if (!v.ok) return;
    const float w = 1 / v.clip[3];
    auto map = [w](float c, float lo, float hi, int origin) {
        const float at = lo + (c * w + 1) * 0.5f * (hi - lo + 1) + static_cast<float>(origin);
        return std::floor(at * 16 + 0.5f) / 16;
    };
    v.x = map(v.clip[0], gl_.vp_x0, gl_.vp_x1, gl_.win_x);
    v.y = map(v.clip[1], gl_.vp_y0, gl_.vp_y1, gl_.win_y);
    v.z = v.clip[2] * w * gl_.vp_zscale + gl_.vp_zcentre;
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) v.ok = 0;
}

// ---- what can be seen of the window ---------------------------------------------------

Gr2Engine::Rect Gr2Engine::clip_rect() const {
    const GlState& g = gl_;
    Rect r{g.win_x, g.win_y, g.win_x + g.win_w, g.win_y + g.win_h};
    const auto& c = g.scissor;
    if (c[0] || c[1] || c[2] < 0x7FF || c[3] < 0x7FF)
        r = {std::max(r.x0, g.win_x + c[0]), std::max(r.y0, g.win_y + c[1]), std::min(r.x1, g.win_x + c[2] + 1),
             std::min(r.y1, g.win_y + c[3] + 1)};
    return {std::max(r.x0, 0), std::max(r.y0, 0), std::min(r.x1, kW), std::min(r.y1, kH)};
}

// The rectangle everything that shows is in, and whether only parts of it do.
Gr2Engine::Rect Gr2Engine::visible_bounds(bool& parts) const {
    const GlState& g = gl_;
    const Rect r = clip_rect();
    // One part, the usual case, is a rectangle like any other.
    const bool one = g.clip_n == 1 || (!g.clip_n && g.clip_obscured);
    parts = !one && g.clip_n && !window_test();
    if (!one) return r;
    const Rect& b = g.clip[0];
    return {std::max(r.x0, b.x0), std::max(r.y0, b.y0), std::min(r.x1, b.x1), std::min(r.y1, b.y1)};
}

// A pixel shows when an odd number of the kernel's rectangles have it: X
// sends the parts that show, or the whole window and the hole in it. With
// more than four parts the window IDs tell.
Gr2Engine::Runs Gr2Engine::visible_runs(int y, int x0, int x1) const {
    const GlState& g = gl_;
    Runs out;
    bool parts = false;
    const Rect r = visible_bounds(parts);
    if (y < r.y0 || y >= r.y1) return out;
    x0 = std::max(x0, r.x0), x1 = std::min(x1, r.x1);
    if (x0 >= x1) return out;
    if (!parts) {
        out.add({x0, x1});
        return out;
    }
    std::array<int, 8> edge{};
    unsigned n = 0;
    for (u32 k = 0; k < std::min(g.clip_n, 4u); ++k) {
        const Rect& p = g.clip[k];
        if (y >= p.y0 && y < p.y1 && p.x0 < p.x1) edge[n++] = p.x0, edge[n++] = p.x1;
    }
    sort_few(edge.data(), n);
    for (unsigned k = 0; k + 1 < n; k += 2) {
        const Run run{std::max(edge[k], x0), std::min(edge[k + 1], x1)};
        if (run.a < run.b) out.add(run);
    }
    return out;
}

Gr2Engine::Rects Gr2Engine::visible_rects() const {
    const Rect r = clip_rect();
    Rects out;
    if (r.x0 >= r.x1 || r.y0 >= r.y1) return out;
    // Bands of rows alike.
    std::array<int, 10> edge{r.y0, r.y1};
    unsigned n = 2;
    for (u32 k = 0; k < std::clamp(gl_.clip_n, 1u, 4u); ++k)
        for (int y : {gl_.clip[k].y0, gl_.clip[k].y1})
            if (y > r.y0 && y < r.y1) edge[n++] = y;
    sort_few(edge.data(), n);
    for (unsigned k = 0; k + 1 < n; ++k) {
        if (edge[k] >= edge[k + 1]) continue;
        for (const Run& run : visible_runs(edge[k], r.x0, r.x1)) out.add({run.a, edge[k], run.b, edge[k + 1]});
    }
    return out;
}

// ---- the raster engine's state for GL ---------------------------------------------------

float Gr2Engine::colour_top(unsigned k) const {
    if (ci()) return k == 0 && gl_.format == R::kCi12 ? 4095.0f : 255.0f;
    return 255.0f + 2047.0f / 2048.0f;
}

// A colour as the iterators take it. The real board makes 0..1 of a channel
// floor(v * 256), at most 255 (IRIS measured an Indy XZ).
std::array<u32, 3> Gr2Engine::fixed(const V4& c) const {
    std::array<u32, 3> out;
    for (unsigned k = 0; k < 3; ++k) {
        const float v = std::max(c[k], 0.0f);
        out[k] = ci() ? to_u32(std::min(v * 255.0f, colour_top(k)) + 0.5f) << 11 : std::min(to_u32(std::min(v, 1.0f) * 256.0f), 255u) << 11;
    }
    return out;
}

u32 Gr2Engine::aux_value(u32 index) const {
    if (gl_.aux_draw == 8) return index & 0xF;
    return gl_.aux_mask & 0xC ? (index << 2) & 0xC : index & 3;
}

void Gr2Engine::gl_setup() {
    const GlState& g = gl_;
    re_.reg(R::kFunc, g.logic_op);
    if (blending()) {
        re_.set_blend(true, g.blend_fast ? 4 : g.blend_src, g.blend_fast ? 5 : g.blend_dst);
        blend_sent_ = true;
    }
    re_.reg(R::kNoPup, 1);
    re_.reg(R::kAuxMask, g.aux_draw ? g.aux_mask : 0);
    re_.reg(R::kAuxData, g.aux_draw ? aux_value(to_u32(std::round(g.colour[0] * 255.0f))) : 0);
    if (window_test()) {
        re_.reg(R::kCurWid, g.clip_wid & 0xF);
        re_.reg(R::kFbOption, 1);
        re_.reg(R::kEnabWid, 1);
        window_sent_ = true;
    }
    re_.reg(R::kAlignPat, 0);
    re_.reg(R::kPixMask, g.aux_draw ? 0 : g.masks[g.swap & 1]);
    re_.set_format(g.format);
    if (g.format) re_.reg(R::kEnabDith, g.dither);
    if (depth_stencil()) {
        auto u = [](u32 v) { return static_cast<u8>(v); };
        const auto& st = g.stencil;
        re_.set_depth(g.ztest, g.zfunc, g.zmask);
        re_.set_stencil({(st[0] & 1) != 0, u(st[2] & 7), u(st[1]), u(st[3]), u(g.stencil_write), u(st[4] & 0xF), u(st[5] & 0xF), u(st[6] & 0xF)});
        depth_sent_ = true;
    }
    full_screen();
}

// Back to what the 2D commands expect.
void Gr2Engine::gl_done() {
    if (gl_.aux_draw) re_.reg(R::kAuxMask, 0), re_.reg(R::kAuxData, 0);
    if (gl_.format) re_.set_format(R::kRgb24), re_.reg(R::kEnabDith, 0);
    if (depth_sent_) re_.set_depth(false, 0, 0), re_.set_stencil({}), depth_sent_ = false;
    if (blend_sent_) re_.set_blend(false, 0, 0), blend_sent_ = false;
    if (gl_.logic_op != R::kCopy) re_.reg(R::kFunc, R::kCopy);
    if (window_sent_) re_.reg(R::kEnabWid, 0), re_.reg(R::kFbOption, 0), window_sent_ = false;
}

void Gr2Engine::gl_colour(const std::array<u32, 3>& c) {
    if (gl_.aux_draw) re_.reg(R::kAuxData, aux_value(c[0] >> 11));
    re_.reg(R::kR, c[0]);
    re_.reg(R::kG, c[1]);
    re_.reg(R::kB, c[2]);
}

void Gr2Engine::gl_span(int x, int y, u32 n, u32 instruction, bool patterned, u32 pattern) {
    if (pattern_on_ != patterned) re_.reg(R::kEnabPat, patterned), pattern_on_ = patterned;
    if (patterned) re_.reg(R::kPatHigh, pattern >> 16), re_.reg(R::kPatLow, pattern);
    re_.reg(R::kX, static_cast<u32>(x));
    re_.reg(R::kY, static_cast<u32>(y));
    re_.reg(R::kNumPix, n);
    re_.reg(R::kIr, instruction);
}

// Flat spans step them too.
void Gr2Engine::clear_iterators() {
    for (unsigned r : {R::kDr, R::kDg, R::kDb, R::kDzi, R::kDzf, R::kDx, R::kDy, R::kXyFrac}) re_.reg(r, 0);
}

void Gr2Engine::visible_span(int y, int x0, int x1) {
    for (const Run& r : visible_runs(y, x0, x1)) span(r.a, y, r.b - r.a);
}

// ---- primitives -----------------------------------------------------------------------

void Gr2Engine::Vertex::fogged(const gl::Vec3& fog_colour) {
    for (unsigned i = 0; i < 3; ++i) c[i] = c[i] * fog + fog_colour[i] * (1 - fog), cb[i] = cb[i] * fog + fog_colour[i] * (1 - fog);
}

// The light on a vertex that does not go to the card as it is.
void Gr2Engine::light(Vertex& v) {
    if (!v.dark) return;
    v.dark = 0, v.batch = 0;
    const V4 given = v.c;
    const auto& m = lighting_.normal;
    const V3& o = v.normal;
    V3 n{m[0] * o[0] + m[3] * o[1] + m[6] * o[2], m[1] * o[0] + m[4] * o[1] + m[7] * o[2], m[2] * o[0] + m[5] * o[1] + m[8] * o[2]};
    if (lighting_.flags & gpu::kNormalize) n = unit(n);
    const V3 eye = v.seen_from();
    const auto shade = [&](unsigned side) -> V4 {
        const gl::Material material = gl_.light.side(side, given);
        const V3 towards = side ? V3{-n[0], -n[1], -n[2]} : n;
        if (!ci()) return gl::light(lighting_, material, eye, towards);
        const gl::Brightness b = gl::brightness(lighting_, material.shininess, eye, towards);
        const float shine = std::clamp(b.specular, 0.0f, 1.0f), diffuse = std::clamp(b.diffuse, 0.0f, 1.0f);
        const V3& index = material.indexes;
        return {(index[0] + diffuse * (1 - shine) * index[1] + shine * index[2]) / 255.0f, 0, 0, 1};
    };
    v.c = shade(0);
    v.cb = lighting_.flags & gpu::kTwoSided ? shade(1) : v.c;
    if (lighting_.flags & gpu::kFogged) v.fogged({lighting_.fog[0], lighting_.fog[1], lighting_.fog[2]});
}

// The vertices there are belong to the old light.
void Gr2Engine::light_changing() {
    if (light_stale_) return;
    for (unsigned i = 0; i < gl_.pn; ++i) light(gl_.vb[i]);
    for (const u32 i : {gl_.pv[0], gl_.pv[1], gl_.pv[2], gl_.vfirst}) if (i < kVertices) light(gl_.vb[i]);
    light_stale_ = true;
}

// A place for a strip's next vertex: not one still in use.
unsigned Gr2Engine::vertex_slot() {
    GlState& g = gl_;
    for (unsigned i = 0; i < kRing; ++i) {
        const u32 at = (g.vhead + i) % kRing;
        if (at == g.vfirst || std::find(g.pv.begin(), g.pv.end(), at) != g.pv.end()) continue;
        g.vhead = (at + 1) % kRing;
        return at;
    }
    return 0;
}

u32 Gr2Engine::next_vertex() {
    if (gl_.routine != kPolygon && gl_.routine != kIrisPolygon) return vertex_slot();
    if (gl_.pn >= kVertices) flush_polygon(false);
    return gl_.pn;
}

void Gr2Engine::vertex(u32 at) {
    GlState& g = gl_;
    g.vb[at].edge = g.edge_flag;
    const u32 n = g.nv++;
    if (g.routine == kPolygon || g.routine == kIrisPolygon) {  // drawn whole at its end
        ++g.pn;
        return;
    }
    if (n == 0) g.vfirst = at;
    const u32 p0 = g.pv[0], p1 = g.pv[1], p2 = g.pv[2], now = at, first = g.vfirst;
    g.pv = {at, g.pv[0], g.pv[1]};
    auto draw = [&](std::initializer_list<u32> index) { polygon(index, now); };
    switch (g.routine) {
        case kPoints: light(g.vb[at]), point(g.vb[at], g.vb[at].c); break;
        case kLines: case kLineStrip: case kLineLoop:
            light(g.vb[at]);
            if (n == 0 || g.routine == kLines) g.dash_at = 0;
            if ((g.routine == kLines ? n % 2 == 1 : n >= 1) && p0 < kVertices) line(g.vb[p0], g.vb[at], g.vb[at].c);
            break;
        case kTriangles:
            if (n % 3 == 2) draw({p1, p0, now});
            break;
        case kTriStrip:
            if (n < 2) break;
            if (g.flip) draw({p0, p1, now});
            else draw({p1, p0, now});
            g.flip ^= 1;
            break;
        case kTriFan:
            if (n >= 2) draw({first, p0, now});
            break;
        case kQuads:
            if (n % 4 == 3) draw({p2, p1, p0, now});
            break;
        case kQuadStrip:
            if (n >= 3 && n % 2 == 1) draw({p2, p1, now, p0});
            break;
        default: break;
    }
}

// The polygon collected so far. More than fit are drawn in parts that
// share the first vertex.
void Gr2Engine::flush_polygon(bool last) {
    GlState& g = gl_;
    if ((g.routine != kPolygon && g.routine != kIrisPolygon) || g.pn < 3) return;
    const unsigned n = g.pn;
    const u32 first = g.vb[0].edge, end = g.vb[n - 1].edge;
    if (!last) g.vb[n - 1].edge = 0;
    if (g.pcont) g.vb[0].edge = 0;
    std::array<Vertex*, kVertices> v;
    for (unsigned i = 0; i < n; ++i) v[i] = &g.vb[i];
    polygon(std::span(v).first(n), g.vb[0]);
    g.vb[0].edge = first, g.vb[n - 1].edge = end;
    if (!last) {
        g.vb[1] = g.vb[n - 1];
        g.pn = 2, g.pcont = 1;
    }
}

void Gr2Engine::polygon(std::initializer_list<u32> index, u32 provoking) {
    std::array<Vertex*, 4> v;
    unsigned n = 0;
    for (const u32 i : index) {
        if (i >= kVertices) return;  // a state restored half way
        v[n++] = &gl_.vb[i];
    }
    polygon(std::span(v).first(n), gl_.vb[provoking]);
}

namespace {

// Twice the area, counter-clockwise; `at(k)`: a corner.
template <class At> float area_of(unsigned n, At&& at) {
    float area = 0;
    for (unsigned k = 1; k + 1 < n; ++k)
        area += (at(k).x - at(0).x) * (at(k + 1).y - at(0).y) - (at(k + 1).x - at(0).x) * (at(k).y - at(0).y);
    return area;
}

}  // namespace

void Gr2Engine::polygon(std::span<Vertex* const> v, Vertex& provoking) {
    const unsigned n = static_cast<unsigned>(v.size());
    u32 all = ~0u, any = 0;
    for (const Vertex* p : v) all &= p->out, any |= p->out;
    if (all) return;
    if (!any) {
        for (const Vertex* p : v) if (!p->ok) return;
        const float area = area_of(n, [&](unsigned k) -> const Vertex& { return *v[k]; });
        if (!(std::abs(area) >= 1e-6f)) return;
        const bool front = (area > 0) == (gl_.front_ccw != 0);
        if (front ? gl_.cull_front : gl_.cull_back) return;
        // As they are to the card, if it can take them.
        if (gl_.polygon_mode != 2 && gl_.polygon_mode != 3) {
            unsigned k = 1;
            while (k + 1 < n && card_triangle(*v[0], *v[k], *v[k + 1], gl_.smooth ? nullptr : &provoking, !front)) ++k;
            if (k + 1 >= n) return;
        }
    }
    light(provoking);
    polygon_.clear();
    for (Vertex* p : v) light(*p), polygon_.push_back(*p);
    if (any) {
        gl::clip_polygon(polygon_, clip_room_, any, gl_.user_plane, false);
        for (Vertex& p : polygon_) project(p);
    }
    if (polygon_.empty()) return;
    for (const Vertex& p : polygon_) if (!p.ok) return;
    draw_polygon(polygon_.data(), static_cast<unsigned>(polygon_.size()), provoking.c, provoking.cb);
}

// Its vertices are lit already, and may be changed.
void Gr2Engine::draw_polygon(Vertex* v, unsigned n, const V4& flat_front, const V4& flat_back) {
    const GlState& g = gl_;
    const float area = area_of(n, [&](unsigned k) -> const Vertex& { return v[k]; });
    if (!(std::abs(area) >= 1e-6f)) return;
    const bool front = (area > 0) == (g.front_ccw != 0);
    if (front ? g.cull_front : g.cull_back) return;
    const bool back = !front && g.light.two_sided && g.light.on;
    const V4& flat = back ? flat_back : flat_front;
    for (unsigned k = 0; k < n; ++k) {
        if (!g.smooth) v[k].c = flat;
        else if (back) v[k].c = v[k].cb;
        v[k].cb = v[k].c, v[k].batch = 0;
    }
    if (g.polygon_mode == 2) {
        for (unsigned k = 0; k < n; ++k) v[k].out = 0, point(v[k], v[k].c);
        return;
    }
    if (g.polygon_mode == 3) {
        for (unsigned k = 0; k < n; ++k) v[k].out = 0;
        for (unsigned k = 0; k < n; ++k)
            if (v[k].edge) line(v[k], v[(k + 1) % n], v[(k + 1) % n].c);
        return;
    }
    unsigned done = 1;
    while (done + 1 < n && card_triangle(v[0], v[done], v[done + 1], nullptr, false)) ++done;
    if (done + 1 >= n) return;
    // The real board shades polygons as triangles from the first vertex.
    if (n > 3 && (g.smooth || depth_stencil())) {
        for (unsigned k = done; k + 1 < n; ++k) {
            const Vertex t[3] = {v[0], v[k], v[k + 1]};
            fill_polygon(t, 3, flat);
        }
        return;
    }
    fill_polygon(v, n, flat);
}

// Fills a convex polygon on the screen: the pixels whose centres are inside
// it, a span a row, with colour and depth interpolated down the sides and
// then along the span.
void Gr2Engine::fill_polygon(const Vertex* v, unsigned n, const V4& flat) {
    const GlState& g = gl_;
    const bool smooth = g.smooth, zs = depth_stencil(), mix = blending(), iterate = smooth || zs || mix;
    bool parts = false;
    const Rect clip = visible_bounds(parts);
    unsigned top = 0;
    float ymin = v[0].y;
    for (unsigned k = 1; k < n; ++k) {
        if (v[k].y > v[top].y) top = k;
        ymin = std::min(ymin, v[k].y);
    }
    const int y0 = std::max(iceil(ymin - 0.5f), clip.y0), y1 = std::min(iceil(v[top].y - 0.5f), clip.y1);
    if (y0 >= y1) return;
    gl_setup();
    const std::array<u32, 3> flat_fixed = fixed(flat);
    if (iterate) re_.reg(R::kDx, 1 << 14), re_.reg(R::kDy, 0);
    else gl_colour(flat_fixed);
    const float scale = colour_scale();

    // Colours first: loops over four that the compiler can do at once.
    enum { kAtR, kAtG, kAtB, kAtA, kAtX, kAtZ, kAttributes };
    using At = std::array<float, kAttributes>;
    const std::array<float, 4> unit_to{scale, scale, scale, 255.0f};
    const std::array<float, 4> top_of{colour_top(0), colour_top(1), colour_top(2), 255.0f};
    auto along = [&](const Vertex& a, const Vertex& b, float y) {
        const float t = (y - b.y) / (a.y - b.y);
        auto mixed = [t](float p, float q) { return q + (p - q) * t; };
        At r{};
        r[kAtX] = mixed(a.x, b.x);
        r[kAtZ] = mixed(a.z, b.z);
        if (smooth) {
            for (unsigned k = 0; k < 4; ++k) r[kAtR + k] = mixed(a.c[k], b.c[k]) * unit_to[k];
        }
        return r;
    };
    // Both sides from the top down: the one of ascending vertices and the other.
    struct Side {
        unsigned a, b, step, walked = 0;
    } side[2] = {{top, (top + 1) % n, 1}, {top, (top + n - 1) % n, n - 1}};
    for (int y = y1 - 1; y >= y0; --y) {
        const float yc = static_cast<float>(y) + 0.5f;
        At at[2];
        bool ok = true;
        for (unsigned k = 0; k < 2 && ok; ++k) {
            Side& d = side[k];
            while (v[d.b].y > yc && d.walked < n) d.a = d.b, d.b = (d.b + d.step) % n, ++d.walked;
            ok = d.walked < n && v[d.a].y > yc;
            if (ok) at[k] = along(v[d.a], v[d.b], yc);
        }
        if (!ok) continue;
        const At &l = at[0][kAtX] <= at[1][kAtX] ? at[0] : at[1], &r = &l == &at[0] ? at[1] : at[0];
        const float w = r[kAtX] - l[kAtX];
        auto draw = [&](const Run& run) {
            const u32 count = static_cast<u32>(run.b - run.a);
            u32 pattern = 0;
            if (g.stipple_on)
                pattern = stipple_from(run.a, y);
            if (!iterate) {
                gl_span(run.a, y, count, R::kFlat, g.stipple_on, pattern);
                return;
            }
            const float from = static_cast<float>(run.a) + 0.5f - l[kAtX];
            std::array<u32, 3> start = flat_fixed, step{};
            std::array<float, 4> first{}, each{};
            if (smooth) {
                // The first values and the steps, held within range at both ends.
                const float steps = static_cast<float>(count - 1), over = count > 1 ? steps : 1.0f;
                for (unsigned k = 0; k < 4; ++k) {
                    const float by = w > 1e-6f ? (r[k] - l[k]) / w : 0.0f;
                    const float c = l[k] + by * from, at0 = c < 0.0f ? 0.0f : top_of[k] < c ? top_of[k] : c;
                    const float d = at0 + by * steps, at1 = d < 0.0f ? 0.0f : top_of[k] < d ? top_of[k] : d;
                    first[k] = at0 * 2048.0f;
                    each[k] = (count > 1 ? (at1 - at0) / over : 0.0f) * 2048.0f;
                }
                for (unsigned k = 0; k < 3; ++k) start[k] = to_u32(first[k]), step[k] = static_cast<u32>(to_int(each[k]));
            }
            if (mix) {
                if (smooth) re_.set_alpha(to_u32(first[kAtA]), to_int(each[kAtA]));
                else re_.set_alpha(to_u32(std::clamp(flat[3], 0.0f, 1.0f) * 255.0f * 2048.0f), 0);
            }
            if (zs) {
                const float dz = w > 1e-6f ? (r[kAtZ] - l[kAtZ]) / w : 0.0f;
                const float z = std::clamp(l[kAtZ] + dz * from, -8388608.0f, 8388607.0f);
                const double scaled = std::clamp(static_cast<double>(dz), -1.6e7, 1.6e7) * 16384.0;
                const s64 fixed_dz = static_cast<s64>(scaled + (scaled < 0 ? -0.5 : 0.5));  // to the nearest
                re_.reg(R::kZ, static_cast<u32>(to_int(z)));
                re_.reg(R::kDzi, static_cast<u32>(fixed_dz >> 14));
                re_.reg(R::kDzf, static_cast<u32>(fixed_dz));
            }
            if (g.aux_draw || g.stipple_on || pattern_on_) {
                gl_colour(start);
                re_.reg(R::kDr, step[0]);
                re_.reg(R::kDg, step[1]);
                re_.reg(R::kDb, step[2]);
                gl_span(run.a, y, count, R::kShaded, g.stipple_on, pattern);
            } else {
                re_.span(run.a, y, count, start, step);
            }
        };
        const int xa = iceil(l[kAtX] - 0.5f), xb = iceil(r[kAtX] - 0.5f);
        if (parts) {
            for (const Run& run : visible_runs(y, xa, xb)) draw(run);
        } else {
            const Run run{std::max(xa, clip.x0), std::min(xb, clip.x1)};
            if (run.a < run.b) draw(run);
        }
    }
    if (iterate) clear_iterators();
    gl_done();
}

// A line one pixel wide: the raster engine steps along the longer axis. The
// last point is left for the next line.
void Gr2Engine::line(Vertex a, Vertex b, const V4& flat) {
    if (a.out & b.out) return;
    if (a.out | b.out) {
        if (!gl::clip_line(a, b, gl_.user_plane, gl_.user_on)) return;
        project(a), project(b);
    }
    if (!a.ok || !b.ok) return;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const bool along_x = std::abs(dx) >= std::abs(dy);
    const float from = along_x ? a.x : a.y, to = along_x ? b.x : b.y, minor = along_x ? a.y : a.x;
    const float length = to - from;
    if (length == 0) return;
    const int dir = length > 0 ? 1 : -1;
    const float steps = std::abs(length), slope = (along_x ? dy : dx) / steps;
    const int first = dir > 0 ? iceil(from - 0.5f) : ifloor(from - 0.5f), end = dir > 0 ? iceil(to - 0.5f) : ifloor(to - 0.5f);
    const int major_size = along_x ? kW : kH, minor_size = along_x ? kH : kW;
    auto minor_at = [&](int p) { return minor + slope * (static_cast<float>(p) + 0.5f - from) * static_cast<float>(dir); };
    // The part on the screen.
    int i0 = 0, i1 = (end - first) * dir;
    if (dir > 0) i0 = std::max(i0, -first), i1 = std::min(i1, major_size - first);
    else i0 = std::max(i0, first - (major_size - 1)), i1 = std::min(i1, first + 1);
    Gr2Gpu* const gpu = card();
    auto piece = [&](int p0, int p1, float aside, u32 instruction) {
        const int major = first + dir * p0, m16 = ifloor((minor_at(major) + aside) * 16);
        const float t0 = std::clamp((static_cast<float>(major) + 0.5f - from) / length, 0.0f, 1.0f);
        const V4 &ca = gl_.smooth ? a.c : flat, &cb = gl_.smooth ? b.c : flat;
        std::array<u32, 3> start, step;
        const float scale = colour_scale();
        for (unsigned k = 0; k < 3; ++k) {
            start[k] = to_u32(std::clamp((ca[k] + (cb[k] - ca[k]) * t0) * scale, 0.0f, colour_top(k)) * 2048.0f);
            step[k] = static_cast<u32>(to_int((cb[k] - ca[k]) * scale / steps * 2048.0f));
        }
        const u32 whole = static_cast<u32>(dir * 16384), part = static_cast<u32>(to_int(std::round(slope * 16384.0f)));
        if (gpu) {
            gr2gpu::Item t{};
            t.kind = gr2gpu::kLine;
            t.x[0] = major, t.y[0] = m16, t.ex[0] = dir, t.ey[0] = s(part), t.ex[1] = p1 - p0;
            t.u[0] = along_x, t.u[1] = instruction == R::kTopLine ? 1 : instruction == R::kBotLine ? 2 : 0;
            for (unsigned k = 0; k < 3; ++k) t.c[k] = static_cast<float>(start[k]) / 2048, t.c[4 + k] = static_cast<float>(s(step[k])) / 2048;
            t.c[3] = std::clamp(ca[3] + (cb[3] - ca[3]) * t0, 0.0f, 1.0f) * 255, t.c[7] = (cb[3] - ca[3]) * 255 / steps;
            t.z[0] = a.z + (b.z - a.z) * t0, t.z[1] = (b.z - a.z) / steps;
            const int last = first + dir * (p1 - 1), end16 = m16 + s(part) * (p1 - 1 - p0) / 1024;
            const Run along{std::min(major, last), std::max(major, last) + 1}, across{(std::min(m16, end16) >> 4) - 1, (std::max(m16, end16) >> 4) + 2};
            card_add(*gpu, t, along_x ? Rect{along.a, across.a, along.b, across.b} : Rect{across.a, along.a, across.b, along.b}, true, depth_stencil(), p1 - p0);
            return;
        }
        gl_colour(start);
        re_.reg(R::kDr, step[0]);
        re_.reg(R::kDg, step[1]);
        re_.reg(R::kDb, step[2]);
        if (depth_stencil()) {
            const float z = std::clamp(a.z + (b.z - a.z) * t0, -8388608.0f, 8388607.0f);
            const s64 dz = std::llround(std::clamp(static_cast<double>((b.z - a.z) / steps), -1.6e7, 1.6e7) * 16384.0);
            re_.reg(R::kZ, static_cast<u32>(to_int(z)));
            re_.reg(R::kDzi, static_cast<u32>(dz >> 14));
            re_.reg(R::kDzf, static_cast<u32>(dz));
        }
        re_.reg(R::kDx, along_x ? whole : part);
        re_.reg(R::kDy, along_x ? part : whole);
        re_.reg(R::kXyFrac, static_cast<u32>(m16 & 15));
        for (const Rect& r : visible_rects()) {
            re_.reg(R::kXMin, static_cast<u32>(r.x0));
            re_.reg(R::kXMax, static_cast<u32>(r.x1 - 1));
            re_.reg(R::kYMin, static_cast<u32>(r.y0));
            re_.reg(R::kYMax, static_cast<u32>(r.y1 - 1));
            if (blending())
                re_.set_alpha(to_u32(std::clamp(ca[3] + (cb[3] - ca[3]) * t0, 0.0f, 1.0f) * 255.0f * 2048.0f),
                              to_int((cb[3] - ca[3]) * 255.0f / steps * 2048.0f));
            gl_span(along_x ? major : m16 >> 4, along_x ? m16 >> 4 : major, static_cast<u32>(p1 - p0), instruction, false, 0);
        }
    };
    const u32 dash_start = gl_.dash_at;
    gl_.dash_at += static_cast<u32>(std::max((end - first) * dir, 0));
    if (i0 >= i1) return;
    // As many side by side as it is wide; a smooth line lies between two pixels everywhere, its outer ones cover it in part.
    const bool smooth = gl_.line_smooth;
    const int width = s(std::clamp(gl_.line_width, 1u, 256u)), rows = smooth ? width + 1 : width;
    if (!gpu) gl_setup();
    for (int k = 0; k < rows; ++k) {
        const u32 instruction = !smooth || (k > 0 && k < width) ? R::kShaded : k ? R::kTopLine : R::kBotLine;
        const float aside = static_cast<float>(k) - static_cast<float>(rows - 1) / 2;
        auto inside = [&](int i) {
            const float m = minor_at(first + dir * i) + aside;
            return m >= 0 && m < static_cast<float>(minor_size);
        };
        int from_i = i0, to_i = i1;
        while (from_i < to_i && !inside(from_i)) ++from_i;
        while (to_i > from_i && !inside(to_i - 1)) --to_i;
        // The pattern begins with its lowest bit.
        auto on = [&](int i) { return (gl_.dashes >> ((dash_start + static_cast<u32>(i)) / std::max(gl_.dash_repeat, 1u) & 15)) & 1; };
        while (from_i < to_i) {
            int stop = to_i;
            if (gl_.dashes != 0xFFFF) {
                while (from_i < to_i && !on(from_i)) ++from_i;
                for (stop = from_i; stop < to_i && on(stop);) ++stop;
            }
            if (from_i < stop) piece(from_i, stop, aside, instruction);
            from_i = stop;
        }
    }
    if (gpu) return;
    full_screen();
    clear_iterators();
    gl_done();
}

void Gr2Engine::point(const Vertex& v, const V4& colour) {
    if (!v.ok || v.out) return;
    const int x = ifloor(v.x), y = ifloor(v.y);
    if (Gr2Gpu* const gpu = card()) return card_box(*gpu, {x, y, x + 1, y + 1}, ~0u, fixed(colour), colour[3], v.z, true);
    if (!visible(x, y)) return;
    if (depth_stencil() || blending()) {
        const float z = std::clamp(v.z, -8388608.0f, 8388607.0f);
        gl_setup();
        gl_colour(fixed(colour));
        re_.reg(R::kZ, static_cast<u32>(to_int(z)));
        re_.set_alpha(to_u32(std::clamp(colour[3], 0.0f, 1.0f) * 255.0f * 2048.0f), 0);
        gl_span(x, y, 1, R::kShaded, false, 0);
    } else {
        gl_setup();
        gl_colour(fixed(colour));
        span(x, y, 1);
    }
    gl_done();
}

// A pixel the GL library worked out itself, in the window.
void Gr2Engine::fragment(int x, int y, u32 z, const V4& c0) {
    x += gl_.win_x, y += gl_.win_y;
    if (!visible(x, y)) return;
    V4 c = c0;
    if (ci()) c = {static_cast<float>(ifloor(c[0]) & (gl_.format == R::kCi12 ? 0xFFF : 0xFF)) / 255.0f, 0, 0, 1};
    // Single pixels go where theirs is: only what the card has drawn already is worth its while.
    if (Gr2Gpu* const gpu = card(); gpu && gpu->on_card(y))
        return card_box(*gpu, {x, y, x + 1, y + 1}, ~0u, fixed(c), c[3] + 0.5f / 255, static_cast<float>(static_cast<s32>(z << 8) >> 8), true);
    gl_setup();
    gl_colour(fixed(c));
    re_.reg(R::kZ, z);
    re_.set_alpha(to_u32(std::clamp(c[3], 0.0f, 1.0f) * 255.0f + 0.5f) << 11, 0);
    gl_span(x, y, 1, R::kShaded, false, 0);
    gl_done();
}

// The fill pattern's row from a pixel on (bit 31).
u32 Gr2Engine::stipple_from(int x, int y) const {
    return std::rotl(gl_.stipple[static_cast<unsigned>(y - gl_.win_y) & 31], (x - gl_.win_x) & 31);
}

void Gr2Engine::clear(const V4& c, bool patterned) {
    card_.stale = true;
    if (Gr2Gpu* const gpu = card()) {
        const Rect box = card_.bounds;
        if (!patterned) return card_box(*gpu, box, ~0u, fixed(c), 1, 0, false);
        for (int y = box.y0; y < box.y1; ++y)
            card_box(*gpu, {box.x0, y, box.x1, y + 1}, stipple_from(box.x0, y), fixed(c), 1, 0, false);
        return;
    }
    const Rects rects = visible_rects();
    if (!rects.n) return;
    gl_setup();
    gl_colour(fixed(c));
    for (const Rect& r : rects)
        for (int y = r.y0; y < r.y1; ++y) gl_span(r.x0, y, static_cast<u32>(r.x1 - r.x0), R::kFlat, patterned, patterned ? stipple_from(r.x0, y) : 0);
    gl_done();
}

void Gr2Engine::clear_depth(u32 value, u32 mask) {
    if (Gr2Gpu* const gpu = card()) {
        gr2gpu::Item t{};
        t.kind = gr2gpu::kClearDepth, t.u[0] = value, t.u[1] = mask;
        const Rect& r = card_.bounds;
        return card_add(*gpu, t, r, false, true, static_cast<double>(r.x1 - r.x0) * (r.y1 - r.y0));
    }
    for (const Rect& r : visible_rects()) re_.fill_depth(r.x0, r.y0, r.x1, r.y1, value, mask);
}

// IRIS GL's boxes between two corners, square to the screen: outlined ...
void Gr2Engine::box_outline(bool ints) {
    auto num = [ints](u32 w) { return ints ? static_cast<float>(s(w)) : f(w); };
    const Vertex p = transform({num(args_[0]), num(args_[1]), 0, 1}), q = transform({num(args_[2]), num(args_[3]), 0, 1});
    if (!p.ok || !q.ok) return;
    const int x0 = ifloor(std::min(p.x, q.x)), x1 = ifloor(std::max(p.x, q.x));
    const int y0 = ifloor(std::min(p.y, q.y)), y1 = ifloor(std::max(p.y, q.y));
    gl_setup();
    gl_colour(fixed(gl_.colour));
    visible_span(y0, x0, x1 + 1);
    if (y1 > y0) visible_span(y1, x0, x1 + 1);
    for (int y = std::max(y0 + 1, 0); y < std::min(y1, kH); ++y) {
        visible_span(y, x0, x0 + 1);
        if (x1 > x0) visible_span(y, x1, x1 + 1);
    }
    gl_done();
}

// ... and filled, with the pixels at both ends.
void Gr2Engine::box(bool ints) {
    auto num = [ints](u32 w) { return ints ? static_cast<float>(s(w)) : f(w); };
    const Vertex p = transform({num(args_[0]), num(args_[1]), 0, 1}), q = transform({num(args_[2]), num(args_[3]), 0, 1});
    if (!p.ok || !q.ok) return;
    std::array<Vertex, 4> v;
    v.fill(p);
    const float x0 = std::floor(std::min(p.x, q.x)), x1 = std::floor(std::max(p.x, q.x)) + 1;
    const float y0 = std::floor(std::min(p.y, q.y)), y1 = std::floor(std::max(p.y, q.y)) + 1;
    v[0].x = v[3].x = x0, v[1].x = v[2].x = x1;
    v[0].y = v[1].y = y0, v[2].y = v[3].y = y1;
    const u32 front = std::exchange(gl_.cull_front, 0), back = std::exchange(gl_.cull_back, 0);
    draw_polygon(v.data(), 4, p.c, p.cb);
    gl_.cull_front = front, gl_.cull_back = back;
}

// ---- characters and pixels --------------------------------------------------------------

// Rows from the top, bit 31 leftmost.
void Gr2Engine::glyph_rows(int x0, int top, int w, int h, const std::vector<u32>& rows, const V4& colour) {
    const u32 mask = w >= 32 ? ~0u : ~(~0u >> w);
    gl_setup();
    gl_colour(fixed(colour));
    for (int r = 0; r < h && static_cast<std::size_t>(r) < rows.size(); ++r) {
        const u32 bits = rows[static_cast<std::size_t>(r)] & mask;
        if (!bits || card_run(x0, top - r, std::min(w, 32), bits, colour)) continue;
        for (const Run& run : visible_runs(top - r, x0, x0 + std::min(w, 32)))
            span(run.a, top - r, run.b - run.a, bits << (run.a - x0));
    }
    gl_done();
}

// glBitmap: size, origin and advance, then the rows in a block of 9, 17 or 33.
void Gr2Engine::bitmap(u32 cmd) {
    GlState& g = gl_;
    const auto& a = args_;
    const int w = s(a[0] >> 16), h = s(a[0] & 0xFFFF);
    const float x = g.raster[0], y = g.raster[1];
    g.raster = {x + f(a[3]), y + f(a[4])};
    g.char_x = ifloor(g.raster[0]), g.char_y = ifloor(g.raster[1]);
    const int block = cmd == kBitmapHuge ? 33 : cmd == kBitmapTall ? 17 : 9, rows = std::min(h, block);
    if (g.char_invalid || w <= 0 || rows <= 0) return;
    glyph_rows(g.win_x + ifloor(x - f(a[1])), g.win_y + ifloor(y - f(a[2])) + rows - 1, w, rows,
               std::vector<u32>(a.begin() + kBitmapHeader, a.begin() + kBitmapHeader + block), g.raster_colour);
}

// IRIS GL's characters: size, origin, advance (16 bits each), flags, rows.
void Gr2Engine::character(u32 token, const u32* b, unsigned n) {
    GlState& g = gl_;
    auto high = [](u32 v) { return static_cast<int>(static_cast<s16>(v >> 16)); };
    auto low = [](u32 v) { return static_cast<int>(static_cast<s16>(v)); };
    const int w = high(b[0]), h = low(b[0]);
    const int x0 = g.win_x + g.char_x - high(b[1]), top = g.win_y + g.char_y - low(b[1]) + h - 1;
    g.char_x += high(b[2]), g.char_y += low(b[2]);
    if (g.char_invalid || w <= 0 || h <= 0) return;
    std::vector<u32> rows;
    if (token == kCharList || token == kIrisChar32 || token == kIrisChar32Tall) {
        rows.assign(b + 4, b + n);
    } else {  // two rows a word, the lower half first; the flag says the first is one
        for (unsigned k = 4; k < n; ++k) rows.push_back(b[k] << 16), rows.push_back(b[k] & 0xFFFF0000u);
        if (!(b[3] & 1)) rows.erase(rows.begin());
    }
    glyph_rows(x0, top, w, h, rows, token == kCharList ? g.raster_colour : g.colour);
}

// A row of a letter too large for one command; the bottom one comes first.
void Gr2Engine::letter_row() {
    const GlState& g = gl_;
    const int x = g.win_x + g.char_x - (s(letter_origin_) >> 16), y = g.win_y + g.char_y - static_cast<s16>(letter_origin_) + letter_row_++;
    if (!g.char_invalid)
        for (int k = 0; k < static_cast<int>(pix_n_) && 32 * k < letter_width_; ++k)
            glyph_rows(x + 32 * k, y, std::min(letter_width_ - 32 * k, 32), 1, {pix_[static_cast<std::size_t>(k)]}, g.colour);
    pix_n_ = 0;
}

// One row of an image whose lower left corner is at (x, y) in the window.
// The rows come from the top, but zoomed ones from the bottom.
void Gr2Engine::pixel_row(int x, int y, u32 row, u32 w, u32 h, u32 format, const u32* words, unsigned n, Zoom zoom) {
    gl_init();
    const GlState& g = gl_;
    const u32 per = format == 2 ? 4 : format == 1 ? 2 : 1, wide = 32 / per;
    auto pixel = [&](u32 k) -> u32 {
        if (k / per >= n) return 0;
        const u32 v = words[k / per];
        return per == 1 ? v : (v >> (32 - wide * (1 + k % per))) & ((1u << wide) - 1);
    };
    const bool index = ci() || per > 1;
    auto colour = [&](u32 v) -> V4 {
        if (index) return {static_cast<float>(v) / 255.0f, 0, 0, 1};
        auto byte = [v](unsigned shift) { return static_cast<float>((v >> shift) & 0xFF) / 255.0f; };
        return {byte(0), byte(8), byte(16), byte(24)};
    };
    const int zx = zoom == Zoom::None ? 1 : whole_zoom(g.zoom[0]), zy = zoom == Zoom::Both ? whole_zoom(g.zoom[1]) : 1;
    const int up = zoom == Zoom::Both ? s(row) : s(h) - 1 - s(row);
    x += g.win_x, y += g.win_y + up * zy;
    w = std::min(w, 4096u);
    gl_setup();
    for (u32 k = 0; k < w;) {
        const u32 v = pixel(k);
        u32 e = k + 1;
        while (e < w && pixel(e) == v) ++e;
        const V4 c = colour(v);
        gl_colour(fixed(c));
        for (int j = 0; j < zy; ++j) {
            if (!blending()) {
                visible_span(y + j, x + s(k) * zx, x + s(e) * zx);
                continue;
            }
            re_.reg(R::kDx, 1 << 14);
            for (const Run& r : visible_runs(y + j, x + s(k) * zx, x + s(e) * zx)) {
                re_.set_alpha(to_u32(c[3] * 255.0f + 0.5f) << 11, 0);
                gl_span(r.a, y + j, static_cast<u32>(r.b - r.a), R::kShaded, false, 0);
            }
            re_.reg(R::kDx, 0);
        }
        k = e;
    }
    gl_done();
}

// The words collected, at x; y, pixels, words, whether right to left.
void Gr2Engine::place_pixels() {
    const auto& a = args_;
    const u32 format = gl_.packing == 2 ? 2 : gl_.packing == 1 ? 1 : 0, per = format == 2 ? 4 : format == 1 ? 2 : 1, wide = 32 / per;
    const u32 w = std::min<u32>(a[2], pix_n_ * per);
    std::vector<u32> pixels(w);
    for (u32 k = 0; k < w; ++k) {
        const u32 v = pix_[k / per];
        pixels[k] = per == 1 ? v : (v >> (32 - wide * (1 + k % per))) & ((1u << wide) - 1);
    }
    if (a[4]) std::reverse(pixels.begin(), pixels.end());
    pixel_row(s(a[0]), s(a[1]), 0, w, 1, 0, pixels.data(), w, Zoom::X);
    pix_n_ = 0;
}

// 0; source y, destination y, height, source x, destination x, width.
void Gr2Engine::copy_pixels() {
    const GlState& g = gl_;
    const auto& a = args_;
    unsigned depth = 0;
    switch (g.format) {
        case R::kRgb12: case R::kCi12: depth = 12; break;
        case R::kRgb8: case R::kCi8: depth = 8; break;
        case R::kRgb4: depth = 4; break;
        default: break;
    }
    gl_setup();
    for (const Rect& r : visible_rects()) {
        re_.reg(R::kXMin, static_cast<u32>(r.x0));
        re_.reg(R::kXMax, static_cast<u32>(r.x1 - 1));
        re_.reg(R::kYMin, static_cast<u32>(r.y0));
        re_.reg(R::kYMax, static_cast<u32>(r.y1 - 1));
        re_.copy_gl(g.win_x + s(a[4]), g.win_y + s(a[1]), s(a[6]), s(a[3]), g.win_x + s(a[5]), g.win_y + s(a[2]),
                    static_cast<unsigned>(whole_zoom(g.zoom[0])), static_cast<unsigned>(whole_zoom(g.zoom[1])), depth,
                    (g.swap ^ g.read_source[1]) & 1);
    }
    full_screen();
    gl_done();
}

// Which planes a read takes: after a swap to state s, buffer s is in front.
void Gr2Engine::read_source(Read& r) const {
    r.bank = (gl_.swap ^ gl_.read_source[1]) & 1;
    if (gl_.read_source[0] == 2) {
        r.decode = Decode::Depth;
        return;
    }
    if (gl_.read_source[0] == 1) {
        r.decode = gl_.read_source[1] & 1 ? Decode::Overlay : Decode::Popup;
        return;
    }
    switch (gl_.format) {
        case R::kRgb12: r.decode = Decode::Rgb12; break;
        case R::kCi12: r.decode = Decode::Ci12; break;
        case R::kCi8: r.decode = Decode::Ci8; break;
        case R::kRgb8: r.decode = Decode::Rgb8; break;
        case R::kRgb4: r.decode = Decode::Rgb4; break;
        default: r.decode = Decode::Rgb24; break;
    }
}

// x; y (of the bottom row), width, height, words a row. IRIS GL says one
// word whatever the width, so believe it for packed pixels only.
void Gr2Engine::mailbox_read() {
    const auto& a = args_;
    Read r;
    read_source(r);
    r.w = std::min(a[2], 2048u);
    r.words = gl_.packing && a[4] ? std::min(a[4], 2048u) : r.w;
    r.rows = std::min(a[3], (Gr2Host::kSharedWords - answers()) / std::max(r.words, 1u));
    r.x = gl_.win_x + s(a[0]), r.top = gl_.win_y + s(a[1]) + s(r.rows) - 1;
    r.format = gl_.packing;
    r.bottom_up = true;
    read_to_shared(r, answers());
}

void Gr2Engine::dma_read() {
    gl_init();
    const auto& a = args_;
    Read r;
    read_source(r);
    r.w = a[2], r.rows = a[3], r.words = std::max(a[4], 1u);
    const u32 per = (r.w + r.words - 1) / r.words;
    r.format = gl_.packing ? gl_.packing : per == 4 ? 2 : per == 2 ? 1 : 0;
    r.x = gl_.win_x + s(a[0]), r.top = gl_.win_y + s(a[1]) + s(r.rows) - 1;
    read_to_dma(r);
}

}  // namespace vb::ip22
