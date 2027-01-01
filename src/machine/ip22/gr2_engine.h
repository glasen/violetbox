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
// The GR2's command engine (HQ2) and geometry engines (GE7), as their
// microcode behaves. The microcode the system loads is stored but not run:
// a word's place in the command FIFO is the address of the routine that
// handles it, so each command is recognised by it and turned into raster
// engine register writes here. Three programs share the numbering: the
// PROM's text port, X's 2D commands and the GL.
#pragma once

#include <array>
#include <initializer_list>
#include <span>
#include <vector>

#include "core/types.h"
#include "graphics/lighting.h"
#include "graphics/vectors.h"
#include "machine/ip22/gr2_raster.h"

namespace vb::ip22 {

// What the command engine shares with the host.
struct Gr2Host {
    static constexpr u32 kSharedWords = 32768;
    std::array<u32, 3> fin{};  // finish flags 1, 2 and 3
    std::vector<u32> shared = std::vector<u32>(kSharedWords);
    // Words for the host to read at the GE DMA port, and how many it has.
    std::vector<u32> dma_out;
    std::size_t dma_taken = 0;

    void put(u32 word, u32 value) {
        if (word < kSharedWords) shared[word] = value;
    }
};

// How far the geometry goes: lights as the GE7 keeps them. The specular
// and spot powers come as tables.
struct Gr2Lighting {
    static constexpr int kLights = 8;
    struct Material {
        std::array<float, 3> emission{}, ambient{}, specular{};
        std::array<float, 4> diffuse{};
        std::array<float, 3> index{};    // ambient; from there to diffuse and to specular
        float table_scale = 0, table_start = 0;
        std::array<float, 128> table{};  // specular power
    };
    struct Light {
        std::array<float, 3> ambient{}, diffuse{}, specular{};
        std::array<float, 4> position{};  // eye space; w 0: the direction to it
        std::array<float, 3> spot_dir{};
        std::array<float, 3> atten{};     // linear, quadratic, constant
        s32 next = -1;
        u32 spot = 0;
        float table_scale = 0, table_start = 0;
        std::array<float, 32> table{};    // spot power
    };
    u32 on = 0, two_sided = 0, normalize = 0, local_viewer = 0;
    u32 fog_on = 0, fog_mode = 0;
    float fog_a = 0, fog_b = 0;
    std::array<float, 3> fog_colour{};
    std::array<float, 3> ambient{};       // the scene's
    u32 colour_material = 0, colour_material_param = 0, colour_material_face = 0;
    std::array<float, 9> normal_matrix{};
    std::array<Material, 2> material{};   // front, back
    std::array<Light, kLights> light{};
    s32 first = -1;                       // the enabled lights are a list
    u32 count = 0;
    // Where the loads go.
    s32 current = -1, table = 0, table_at = 0, spot_light = -1;

    void init();
    void track_colour(const std::array<float, 4>& c);
    // For the layer that all boards share: all of it, and a side's material when the colour is `c`.
    gpu::Lighting describe() const;
    gl::Material side(unsigned which, const std::array<float, 4>& c) const;
    float fog(const std::array<float, 4>& eye) const;  // 1: none
};

class Gr2Engine {
public:
    enum Fin : unsigned { kFin1 = 0, kFin2 = 1, kFin3 = 2 };

    Gr2Engine(Gr2Raster& raster, Gr2Host& host);
    void reset();

    // One word written to the command FIFO at word `index`, or one of these.
    static constexpr u32 kDmaData = 0x10000;  // a word written to the GE DMA port
    static constexpr u32 kUnstall = 0x10001;  // the microcode was started
    void push(u32 index, u32 value);

    // FIFO words nothing here handles, in the order first seen (for tests).
    const std::vector<u32>& unknown() const { return unknown_; }

private:
    using V4 = gl::Vec4;
    using Mat4 = gl::Matrix;
    using R = Gr2Raster;

    static constexpr unsigned kMaxArgs = 72;
    static constexpr u32 kOpen = ~0u;        // takes words until the next command
    static constexpr u32 kStream = ~0u - 1;  // the same, handling each as it comes
    static constexpr unsigned kTileWords = 0x1308;
    static constexpr unsigned kRowWords = 1280;
    static constexpr unsigned kPixWords = 64;

    static u32 arg_count(u32 cmd);
    void complete();
    void execute(u32 cmd);
    void finish(Fin f) { host_.fin[f] = 1; }

    // ---- text port and 2D ----
    struct State2d {
        u32 mode = 0, aux_mask = 0, fg = 0, on = 0, off = 0, planes = 0, op = 0, flag = 0;
        u32 cid = 0;                          // window ID writes
        u32 image_format = 0, image_skip = 0;  // 2: 8-bit pixels, 1: 16, 0: 32; the first one's place in its word, in bytes
    };
    void init_drawing();
    void full_screen();
    void span(int x, int y, int n);
    void span(int x, int y, int n, u32 pattern);  // bit 31 leftmost
    void draw_char();
    void port_pixels(u32 value);
    void stream_word(u32 value);
    void end_stream();
    void tile_word(u32 value);
    void setup2d(u32 colour);
    void value2d(u32 v);
    void colour2d(u32 pixel);
    void image2d(u32 pixel);
    void rgb2d(u32 pixel);
    void rect2d(int x1, int y1, int x2, int y2);
    void mono_image(unsigned words);
    void image_word(u32 value);
    void image_row(int x, int y, u32 w, u32 format, u32 skip, u32 words);
    void line2d(int x0, int y0, int x1, int y1, bool last);
    void line_run(int x, int y, int error, int dx, int dy, int length, u32 pattern);
    void stippled_span(int x, int y, int w, u32 pattern);
    void stipple_rect(int ox, int oy, int x1, int y1, int x2, int y2);
    void tile_rect(int ox, int oy, int x1, int y1, int x2, int y2);
    u32 read_value2d(u32 pixel) const;

    // ---- screen to host ----
    enum class Decode { Planes2d, Overlay, Popup, Rgb24, Rgb12, Ci12, Ci8, Rgb8, Rgb4, Depth };
    struct Read {
        int x = 0, top = 0;  // the top row, counted from the bottom of the screen
        u32 w = 0, rows = 0, words = 0;  // words a row
        u32 format = 0, skip = 0;
        Decode decode = Decode::Planes2d;
        u32 bank = 0;
        bool bottom_up = false;
    };
    u32 decode(const Read& r, u32 pixel) const;
    std::vector<u32> read_pixels(const Read& r) const;
    void read_to_shared(const Read& r, u32 word);
    void read_to_dma(const Read& r);

    // ---- GL ----
    static constexpr unsigned kVertices = 32, kRing = 8;
    static constexpr u32 kNoVertex = ~0u;

    struct Vertex {
        float x = 0, y = 0, z = 0;  // window
        u32 ok = 0;                 // in front of the eye
        V4 c{}, cb{};               // colours, front and back
        V4 clip{}, eye{};
        u32 out = 0;                // the planes it is outside of (gl::outside())
        u32 edge = 1;               // the side from it to the next is the polygon's own
        // Until it is lit (light()), c is the colour it was given.
        u32 dark = 0;
        gl::Vec3 normal{};
        float fog = 1;              // how much of the colour the fog leaves
        u64 batch = 0;              // where it is a corner already on the graphics card, in the batch of that number
        u32 corner = 0;
        void fogged(const gl::Vec3& fog_colour);
        gl::Vec3 seen_from() const {  // its place, with the eye at 0
            const float w = eye[3] != 0 ? eye[3] : 1;
            return {eye[0] / w, eye[1] / w, eye[2] / w};
        }
        Vertex between(const Vertex& to, float t) const;  // its place in the window is still to come
    };
    struct Rect {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // x1, y1 exclusive
    };
    struct Run {
        int a = 0, b = 0;
    };
    template <class T, unsigned N> struct List {
        unsigned n = 0;
        std::array<T, N> v{};
        void add(const T& t) {
            if (n < N) v[n++] = t;
        }
        const T* begin() const { return v.data(); }
        const T* end() const { return v.data() + n; }
    };
    using Rects = List<Rect, 32>;
    using Runs = List<Run, 4>;

    static constexpr u32 kCurveOrder = 8;
    struct Curve {
        u32 order = 0, across = 1;  // across: a surface's second order
        float offset = 0, scale = 0, offset_across = 0, scale_across = 0;
        std::array<V4, kCurveOrder * kCurveOrder> point{};
    };

    // The GL state of a context. The kernel saves and restores it as an
    // image in its own memory, so it is plain data.
    struct GlState {
        u32 inited = 0;
        u32 clip_wid = 0, clip_obscured = 0, clip_n = 0;
        std::array<Rect, 4> clip{};
        int win_x = 0, win_y = 0, win_w = 0, win_h = 0;  // on the screen, y up
        float vp_x0 = 0, vp_x1 = 0, vp_y0 = 0, vp_y1 = 0, vp_zscale = 0, vp_zcentre = 0;
        Mat4 mv{}, proj{}, mvp{};
        u32 mvp_stale = 0;
        u32 smooth = 0;
        V4 colour{};
        std::array<s32, 4> scissor{};  // in the window, inclusive
        std::array<u32, 2> masks{};    // plane mask by swap state
        u32 swap = 0, format = 0;
        u32 cull_front = 0, cull_back = 0, dither = 0;
        u32 stipple_on = 0;
        std::array<u32, 32> stipple{};
        u32 ztest = 0, zfunc = 0, zmask = 0;
        std::array<u32, 7> stencil{};  // enable, reference, function, mask, fail, zfail, zpass
        u32 stencil_write = 0, stencil_bits = 0;
        u32 blend_on = 0, blend_src = 0, blend_dst = 0, blend_fast = 0;
        u32 logic_op = 0;
        std::array<float, 3> normal{};
        Gr2Lighting light;
        u32 unlit = 0;
        u32 front_ccw = 0, polygon_mode = 0;
        u32 port = 0, port_n = 0;
        std::array<u32, 40> port_buf{};
        u32 routine = 0, nv = 0;
        std::array<Vertex, kVertices> vb{};
        std::array<u32, 3> pv{};
        u32 vfirst = 0, vhead = 0, pn = 0, pcont = 0;
        s32 char_x = 0, char_y = 0;
        u32 char_invalid = 0;
        V4 raster_colour{};
        std::array<float, 2> raster{};
        u32 pen = 0, relative = 0;  // the line goes on from pen_at; its next point counts from there
        Vertex pen_at;
        u32 flip = 0;
        std::array<float, 2> zoom{};
        std::array<V4, 6> user_plane{};
        u32 user_on = 0;
        std::array<u32, 2> read_source{};
        u32 packing = 0;
        u32 aux_draw = 0, aux_mask = 0;
        u32 edge_flag = 0;
        std::array<Curve, 2> curve{};  // places, colours
        u32 curve_colour = 0;          // which one the points are for
        std::array<float, 2> curve_row{};  // a surface's strip lies between these
        u32 line_width = 1, line_smooth = 0, dashes = 0xFFFF, dash_repeat = 1, dash_at = 0;
        std::array<double, 6> software_span{};
    };
    static constexpr u32 kImageWords = 2 + (sizeof(GlState) + 3) / 4;

    // How many words a command takes; 0: it is none of these. By FIFO word index.
    struct WordCounts {
        std::array<u8, 0x8000> port, command;
        WordCounts();
    };
    static const WordCounts kWords;
    static u32 find_port_words(u32 index);
    static u32 find_gl_arg_count(u32 cmd);
    static u32 port_words(u32 index) { return index < 0x8000 ? kWords.port[index] : 0; }
    static u32 gl_arg_count(u32 cmd) { return cmd < 0x8000 ? kWords.command[cmd] : 0; }
    u32 answers() const { return old_numbers_ ? 0x3C00 : 0x4022; }  // small answers, in shared memory
    void gl_init();
    void gl_port(u32 index, u32 value);
    bool gl_execute(u32 cmd);
    void gl_light_port(u32 token, const u32* d);
    void curve_at(float u, float v = 0);
    void gl_light_param(int address, float value);
    void switch_context(u32 id, u32 state);
    std::vector<u32> context_image() const;
    void restore_context();

    void update_mvp();
    void transform(const V4& p, Vertex& v);  // all of v but its edge and normal
    Vertex transform(const V4& p) { Vertex v; return transform(p, v), v; }
    void from_pen(Vertex& v) const;
    void project(Vertex& v) const;

    bool window_test() const { return gl_.clip_n > 4 || (gl_.clip_n == 0 && gl_.clip_obscured); }
    Rect clip_rect() const;
    Rect visible_bounds(bool& parts) const;
    Rects visible_rects() const;
    Runs visible_runs(int y, int x0, int x1) const;
    bool visible(int x, int y) const { return visible_runs(y, x, x + 1).n != 0; }

    bool ci() const { return gl_.format == R::kCi8 || gl_.format == R::kCi12; }
    float colour_scale() const { return ci() ? 255.0f : 256.0f; }
    float colour_top(unsigned k) const;
    std::array<u32, 3> fixed(const V4& c) const;
    u32 aux_value(u32 index) const;
    bool blending() const { return gl_.blend_fast || gl_.blend_on; }
    bool depth_stencil() const { return gl_.ztest || (gl_.stencil[0] & 1); }
    void gl_setup();
    void gl_done();
    void gl_colour(const std::array<u32, 3>& c);
    void gl_span(int x, int y, u32 n, u32 instruction, bool patterned, u32 pattern);
    void clear_iterators();
    void visible_span(int y, int x0, int x1);

    unsigned vertex_slot();
    void vertex(u32 at);  // made at next_vertex()
    u32 next_vertex();
    void light(Vertex& v);
    void light_changing();
    void flush_polygon(bool last);
    void polygon(std::initializer_list<u32> index, u32 provoking);
    void polygon(std::span<Vertex* const> v, Vertex& provoking);
    void draw_polygon(Vertex* v, unsigned n, const V4& flat_front, const V4& flat_back);
    void fill_polygon(const Vertex* v, unsigned n, const V4& flat);
    void line(Vertex a, Vertex b, const V4& colour);
    void point(const Vertex& v, const V4& colour);

    // ---- drawing on the host's graphics card (gr2_gl_gpu.cpp) ----
    Gr2Gpu* card();  // null: draw here
    void card_place(Gr2Gpu& gpu);
    void card_add(Gr2Gpu& gpu, gr2gpu::Item& item, Rect box, bool pixels, bool depth, double work);
    u32 card_corner(Gr2Gpu& gpu, Vertex& v);
    bool card_triangle(Vertex& a, Vertex& b, Vertex& c, Vertex* flat, bool back);
    // One colour: a box, or with a pattern up to 32 pixels of a row. `tests`: with depth, stencil and blending.
    void card_box(Gr2Gpu& gpu, const Rect& box, u32 pattern, const std::array<u32, 3>& c, float alpha, float z, bool tests);
    bool card_run(int x, int y, int n, u32 pattern, const V4& c);  // a row that is on the card already

    void fragment(int x, int y, u32 z, const V4& c);
    void clear(const V4& c, bool patterned = false);
    u32 stipple_from(int x, int y) const;
    void clear_depth(u32 value, u32 mask);
    void box_outline(bool ints);
    void box(bool ints);
    void bitmap(u32 cmd);
    void character(u32 token, const u32* b, unsigned n);
    void letter_row();
    void glyph_rows(int x0, int top, int w, int h, const std::vector<u32>& rows, const V4& colour);
    enum class Zoom { None, X, Both };
    void pixel_row(int x, int y, u32 row, u32 w, u32 h, u32 format, const u32* words, unsigned n, Zoom zoom);
    void place_pixels();
    void copy_pixels();
    void read_source(Read& r) const;
    void mailbox_read();
    void dma_read();

    Gr2Raster& re_;
    Gr2Host& host_;
    std::vector<u32> unknown_;

    u32 cmd_ = 0, need_ = 0, nargs_ = 0, last_nargs_ = 0;
    std::array<u32, kMaxArgs> args_{};
    bool started_ = false;      // the next word is the microcode's start argument
    bool old_numbers_ = false;  // IRIX 4's microcode: its GL commands are numbered differently
    u32 stream_words_ = 0, stream_items_ = 0;

    int cx_ = 0, cy_ = 0;  // where the text port's next character goes
    std::vector<Vertex> polygon_, clip_room_;  // being drawn
    gpu::Lighting lighting_{};  // what gl_.light comes to,
    bool light_stale_ = true;   // unless it has changed
    u64 lighting_batch_ = 0;    // where the card has it
    u32 lighting_place_ = 0;
    struct {
        gr2gpu::State state{};  // what gl_ comes to for the card,
        bool stale = true;      // unless it has changed
        Rect bounds;
        u64 batch = 0;
        u32 place = 0;
    } card_;
    bool pattern_on_ = false;
    State2d s2_;
    u32 tile_w_ = 0, tile_h_ = 0, tile_len_ = 0, tile_format_ = 0;
    std::array<u32, kTileWords> tile_{};
    bool stipple_opaque_ = false;
    std::array<int, 4> line_clip_{};  // x1, x2, y1, y2, inclusive
    int prev_x_ = 0, prev_y_ = 0;
    bool have_prev_ = false;
    std::array<u32, 7> image_{};
    std::array<u32, kRowWords> image_row_{};
    u32 image_rows_ = 0;

    GlState gl_;
    bool depth_sent_ = false, blend_sent_ = false, window_sent_ = false;
    std::array<u32, kPixWords> pix_{};
    unsigned pix_n_ = 0;
    u32 letter_origin_ = 0;  // of the large letter under way, x << 16 | y
    int letter_row_ = 0, letter_width_ = 0;
    u32 context_ = 0;
    bool have_context_ = false;
    std::vector<u32> saved_, restoring_;
    u32 restore_left_ = 0;
    bool restore_counted_ = false;
};

}  // namespace vb::ip22
