// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL on RealityEngine2. The library sends its calls nearly unchanged: one
// command a call, with GL's own enums and floats. The board transforms, lights,
// clips and draws. Here all of that is done in software, or the drawing by the
// host's graphics card (venice_gpu.h).
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "core/types.h"
#include "machine/ip19/venice_gpu.h"

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace vb::ip19 {

// One level of a texture in the board's texture memory.
struct VeniceTexels {
    int width = 0, height = 0, depth = 1;
    std::vector<u32> texels;  // R in the low byte, then G, B, A
};

// Pixels that programs share: colour buffers, depth and stencil. Rows from the top. The normal ones, and an overlay.
// A window can have several samples to a pixel. The normal planes then keep their average colour, and the first one's depth
// and stencil.
struct VeniceSample {
    static constexpr unsigned kMost = 16;
    u32 color = 0;
    float depth = 0;
    u32 stencil = 0;
};

struct VenicePlanes {
    static constexpr int kWidth = 1280, kHeight = 1024;
    VenicePlanes();
    explicit VenicePlanes(VenicePlanes& windows);  // more planes in the same windows
    VenicePlanes(const VenicePlanes&) = delete;
    VenicePlanes& operator=(const VenicePlanes&) = delete;
    // Two for the left eye, which is the one on the screen, then two for the right. R in the low byte, then G, B, A; or an index
    std::array<std::vector<u32>, VeniceGpu::kColors> color;
    std::vector<float> depth;
    std::vector<std::array<float, 4>> accumulation;  // empty until used
    std::vector<u8> stencil;
    std::vector<VeniceSample> samples;  // empty until used; room for sample_room to a pixel
    unsigned sample_room = 0;
    std::span<u8> window;  // the ID of the window that owns the pixel
    VenicePlanes *popup = nullptr, *underlay = nullptr;  // the others in the same windows: indices, for IRIS GL's draw modes
    std::array<u8, 256> shown{};  // per window ID: the colour buffer on the screen
    std::array<bool, 256> indexed{};  // per window ID: the buffers hold colour map indices
    u64 changes = 0;
    std::map<u32, std::shared_ptr<const VeniceTexels>> textures;  // by address; bit 20 is the bank

    // With the host's graphics card the newest pixels can be there. Before rows (from the top, y2 exclusive) of a plane
    // are read or written here (the numbers are VeniceGpu's):
    void host(unsigned plane, int y1, int y2, bool write) const {
        if (!gpu) return;
        for (int c = y1 / kChunk; c * kChunk < y2; ++c) gpu->host(plane, static_cast<unsigned>(c), write);
    }
    void windows_changing(int y1, int y2);  // before rows of `window` are written
    void show() const;                      // before the picture is made
    std::unique_ptr<VeniceGpu> gpu;         // null: everything is drawn here

private:
    std::vector<u8> owned_;  // what `window` shows, unless it is another's
    static constexpr int kChunk = static_cast<int>(VeniceGpu::kChunkRows);
    // Which window IDs each stretch of rows has
    mutable std::array<std::bitset<256>, VeniceGpu::kChunks> ids_;
    mutable std::array<bool, VeniceGpu::kChunks> ids_known_{};
};

class VeniceGl {
public:
    using Vec = std::array<float, 4>;
    using Matrix = std::array<float, 16>;  // by columns, as GL has them
    static constexpr u32 kOverlay = 0x20;  // in the ID of a window: it is in an overlay
    static constexpr Matrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    VeniceGl(VenicePlanes& planes, std::function<void(std::span<const u32>)> answer);

    // Carries out a command; false if it is not one of OpenGL's.
    bool command(u32 cmd, std::span<const u32> words);
    // Whether a command now does nothing but draw or change this object: no answer, nothing for the program's memory, and it is known.
    // What this looks at is changed only by commands for which it is false.
    bool only_draws(u32 cmd) const { return mode_ == 0x1C00 && cmd < kDraws.size() && (kDraws[cmd] & (iris_.on ? 2 : 1)); }
    // The number of words of a command that only IRIS GL sends; 0 for the others.
    static u32 iris_words(u32 cmd);
    bool iris() const { return iris_.on; }
    // Data (command 1C0) for the last command, if that wants some.
    bool data(std::span<const u32> words);
    // The window: its planes, its lower left corner from the screen's lower left, its size, its ID.
    void set_window(VenicePlanes& planes, int x, int y, int w, int h, u32 id);
    // Takes what goes into the program's memory: selection, feedback, textures in the board's own form.
    std::function<void(std::span<const u32>)> to_program;
    bool has_window() const { return window_w_ > 0; }
    // The pixels of a box of the window, from its lower left, in the form that command 114 has set.
    std::vector<u32> read_shorts(u32 count, u32 width, int x, int y) const;  // IRIS GL's: two pixels in a word
    std::vector<u32> read_pixels(u32 width, u32 height, int x, int y) const;

private:
    static const std::array<u8, 0x200> kDraws;  // 1: in OpenGL, 2: in IRIS GL
    struct Vertex {
        Vec clip{}, color{}, back{}, tex{}, eye{};
        float x = 0, y = 0, z = 0, q = 1;  // in the window; 1 / w
        u32 outside = 0;                    // of which clipping planes
        // Raw: left for the card to light. `color` is what the program gave, `back` the normal.
        bool raw = false;
        mutable u32 corner = 0;             // where the card has it, in this batch:
        mutable u64 corner_batch = 0;
    };
    struct Light {
        Vec ambient{0, 0, 0, 1}, diffuse{}, specular{}, position{0, 0, 1, 0}, direction{0, 0, -1, 0};
        float exponent = 0, cutoff = 180;
        std::array<float, 3> attenuation{1, 0, 0};
        bool on = false;
    };
    struct Material {
        Vec ambient{0.2f, 0.2f, 0.2f, 1}, diffuse{0.8f, 0.8f, 0.8f, 1}, specular{0, 0, 0, 1}, emission{0, 0, 0, 1};
        float shininess = 0;
    };
    // What glPushAttrib keeps
    struct State {
        Vec color{1, 1, 1, 1}, normal{0, 0, 1, 0}, tex{0, 0, 0, 1};
        Vec raster{0, 0, 0, 1}, raster_color{1, 1, 1, 1};
        bool raster_valid = true;
        float index = 1, raster_index = 1, clear_index = 0;
        u32 index_mask = ~0u;
        std::array<Light, 8> lights;
        std::array<Material, 2> materials;
        Vec scene_ambient{0.2f, 0.2f, 0.2f, 1};
        bool local_viewer = false, two_sided = false;
        bool lighting = false, normalize = false, color_material = false;
        u32 color_material_face = 0x408, color_material_mode = 0x1602;
        std::array<Vec, 6> clip_planes{};
        u32 clip_enabled = 0;
        std::array<float, 4> viewport{};
        float near = 0, far = 1;
        std::array<int, 4> scissor{};
        bool scissor_on = false, smooth = true, cull = false, stipple_polygons = false, stipple_lines = false;
        u32 cull_face = 0x405, front_face = 0x901;
        std::array<u32, 2> polygon_mode{0x1B02, 0x1B02};
        float line_width = 1, point_size = 1;
        u32 line_factor = 1, line_pattern = 0xFFFF;
        std::array<u32, 32> polygon_pattern{};
        bool offset_on = false;
        float offset_factor = 0, offset_bias = 0;
        bool depth_test = false, depth_write = true, stencil_test = false, alpha_test = false, blend = false, logic = false, fog = false;
        bool dither = true;
        u32 depth_func = 1, stencil_func = 7, stencil_ref = 0, stencil_mask = ~0u, stencil_write = ~0u;
        std::array<u32, 3> stencil_ops{0x1E00, 0x1E00, 0x1E00};
        u32 alpha_func = 7, blend_source = 1, blend_dest = 0, blend_equation = 0x8006, logic_op = 0x1503;
        float alpha_ref = 0;
        Vec blend_color{};
        u32 color_mask = ~0u;
        u32 draw_buffer = 0x404;
        Vec clear_color{}, clear_accumulation{};
        bool smooth_points = false, smooth_lines = false, smooth_polygons = false, auto_normal = false;
        float clear_depth = 1;
        u32 clear_stencil = 0;
        u32 fog_mode = 0x800;
        float fog_density = 1, fog_start = 0, fog_end = 1;
        Vec fog_color{};
        struct Generator {
            bool on = false;
            u32 mode = 0x2400;
            Vec eye{}, object{};
        };
        std::array<Generator, 4> generators{{{false, 0x2400, {1, 0, 0, 0}, {1, 0, 0, 0}}, {false, 0x2400, {0, 1, 0, 0}, {0, 1, 0, 0}}, {}, {}}};
        bool multisample = true, alpha_to_mask = false, alpha_to_one = false, sample_mask = false, mask_inverted = false;
        float mask_value = 1;
        std::array<std::array<int, 2>, VeniceSample::kMost> sample_at{};  // from the pixel's centre, in 1/16
        u32 matrix_mode = 2;  // 1 projection, 2 modelview, 3 texture
        bool filter = false, filter_parted = false, histogram = false, extremes = false;  // for images
    };

    // How a program's image lies in the words that arrive
    struct Image {
        u32 width = 0, height = 0, type = 0, format = 2;
        std::array<u32, 4> at{}, size{};  // the bits of R, G, B, A in a pixel; size 0: not there
        u32 pixel = 0;                    // bits from one pixel to the next
        u32 skip = 0;                     // bits before the first
        bool packed = false;              // rows follow each other without a gap
        // Bits from row to row, when the image has this many words in all
        std::size_t row(u32 words) const {
            const std::size_t tight = std::size_t{width} * pixel;
            return packed || (tight * height + 31) / 32 >= words || height == 0 ? tight : std::size_t{words} / height * 32;
        }
        Vec operator()(std::span<const u32> words, std::size_t bit) const;
    };
    static Image described(u32 width, u32 height, u32 type, bool reversed, u32 sizes, u32 steps);
    static Image named(u32 width, u32 height, u32 format, u32 type);
    bool pixel_command(u32 cmd, std::span<const u32> words);
    void draw_pixels();
    void copy_pixels(int width, int height, int x, int y);
    void copy_texture(std::span<const u32> words);
    static std::vector<u32> texels_out(const VeniceTexels& image, u32 format);
    void texels_in();
    template <typename F>
    void spread(int width, int height, F&& draw);
    void draw_value(int x, int y, u32 format, const Vec& c);
    void write_stencil(int x, int y, u32 value);
    std::optional<std::size_t> place_of(int x, int y) const;
    const std::vector<u32>& read_plane() const;
    u32 read_pixel(std::size_t at) const;  // of that
    Vec fetch(int x, int y, u32 format, bool whole = false) const;  // whole: only as far as before a filter
    Vec transferred(Vec c) const { return after_filter(before_filter(c)); }
    Vec before_filter(Vec c) const;
    Vec after_filter(Vec c) const;
    // An image as a whole goes through the filter and is counted; false if that was all.
    bool whole_images() const { return s_.filter || s_.filter_parted || s_.histogram || s_.extremes; }
    bool through(std::vector<Vec>& image, int& width, int& height);
    float transferred_index(float index, bool stencil) const;
    float shifted(float index) const;
    Vec from_index(float index) const;

    // Of an evaluator: what a vertex gets from one or two parameters
    struct Map {
        bool on = false;
        std::array<u32, 2> orders{1, 1};
        std::array<float, 4> range{0, 1, 0, 1};
        std::vector<Vec> points;
        std::size_t filled = 0;
        Vec at(float u, float v, Vec* along_u = nullptr, Vec* along_v = nullptr) const;
    };
    bool mode_command(u32 cmd, std::span<const u32> words);
    void send_hit();
    void report(u32 token, std::span<const Vertex> vertices);
    void iris_report(u32 token, std::span<const Vertex> vertices);
    void report_raster(u32 token);
    void evaluate(unsigned dimensions, float u, float v);
    void accumulate(u32 what, float value);  // 0: clear
    void smooth_point(const Vertex& v, const Vec& color);
    void smooth_segment(const Vertex& a, const Vertex& b, const std::function<void(float, float*)>& shade);
    void smooth_polygon(std::span<const Vertex> v, float offset);

    bool iris_command(u32 cmd, std::span<const u32> words);
    void iris_begin(int primitive);
    void iris_color(const Vec& c);
    void iris_move(const Vec& object);
    void iris_draw(const Vec& object);
    void iris_polygon();
    bool iris_pixels(u32 cmd, std::span<const u32> words);
    void iris_clear(std::span<const u32> words);
    bool iris_draws() const { return planes_ != window_planes_ || iris_.draw_mode == (window_id_ & kOverlay ? 0x40u : 0x10u); }  // else the planes meant are not there
    void iris_light(std::span<const u32> words);
    void iris_material(std::span<const u32> words, bool back);
    bool lit() const;
    void cue(Vertex& v) const;
    float light_index(const Vec& eye, const std::array<float, 3>& normal, unsigned side) const;

    Matrix& matrix();
    static Matrix product(const Matrix& a, const Matrix& m);
    void restore(u32 groups, const State& old);
    void multiply(const Matrix& m);
    void enable(u32 what, bool on);
    bool enabled(u32 what) const;
    void vertex(float x, float y, float z, float w);
    Vertex transform(const Vec& object) {
        Vertex v;
        transform(object, v, true);
        return v;
    }
    void transform(const Vec& object, Vertex& v, bool with_texture);  // sets all of `v`
    void prepare_lights();
    Vec light(const Vec& eye, const std::array<float, 3>& normal, const Material& m) const;
    void set_color(const Vec& c);
    bool may_be_raw() const;  // the corners of the primitive that begins
    Vertex settled(const Vertex& v);  // a raw one, lit here
    void settle_held() { for (unsigned i = 0; i < held_; ++i) held(i) = settled(held(i)); }
    void describe_lighting();
    void raster_position(const Vec& object);
    void end();
    void polygon(std::span<const Vertex* const> v, u32 edges, const Vertex& flat);
    void polygon(const Vertex* v, unsigned n, u32 edges, const Vertex& flat);  // the same, for any kind
    bool faces_back(float area) const { return (area > 0) == (s_.front_face == 0x900); }
    bool culled(bool back) const { return s_.cull && (s_.cull_face == 0x408 || (s_.cull_face == 0x405) == back); }
    float polygon_offset(const Vertex& a, const Vertex& b, const Vertex& c) const;
    void line(Vertex a, Vertex b);
    void point(const Vertex& v);
    void to_window(Vertex& v) const;
    void triangle(const Vertex& a, const Vertex& b, const Vertex& c, float offset, const Vec& color_a, const Vec& color_b, const Vec& color_c);
    void segment(const Vertex& a, const Vertex& b);
    static constexpr u32 kAllSamples = (1u << VeniceSample::kMost) - 1;
    void sample_positions(std::span<const u32> at);
    void sample_window(unsigned count);
    void choose_planes();
    std::span<VeniceSample> samples_of(std::size_t pixel) { return {&planes_->samples[pixel * planes_->sample_room], samples_}; }
    // `depths`: of every sample, if they differ
    void fragment(int x, int y, float z, const float* color, float fog, u32 samples = kAllSamples, const float* depths = nullptr);
    u32 part_of_samples(float value) const { return (1u << static_cast<unsigned>(std::clamp(value, 0.0f, 1.0f) * static_cast<float>(samples_) + 0.5f)) - 1; }
    u32 masked_samples() const { return part_of_samples(s_.mask_value) ^ (s_.mask_inverted ? kAllSamples : 0); }
    template <typename Stencil>
    bool tested(float z, float& depth, Stencil& stencil) const;  // the stencil and depth tests, and what they write
    u32 mixed(const Vec& color, u32 pixel) const;           // what a pixel becomes
    void sampled(std::size_t at, u32 samples, Vec color, float z, const float* depths);
    void sampled_point(const Vertex& v, const Vec& color);
    void sampled_line(const Vertex& a, const Vertex& b);
    bool sampling() const { return samples_ && s_.multisample; }
    void clear(u32 mask);

    // Drawing on the host's graphics card, in venice_gl_gpu.cpp. What returns false has to be drawn here.
    VeniceGpu* card();
    bool card_state(VeniceGpu& gpu);
    bool card_add(gpu::Item& item, int x1, int y1, int x2, int y2, u32 planes, double work, unsigned span = 0);  // in the window
    static constexpr u32 kFragments = ~0u;  // the planes that the state needs
    u32 card_planes() const;
    bool card_raw(const Vertex& a, const Vertex* b, const Vertex* c, const Vertex* flat, bool back, float offset);
    u32 card_corner(VeniceGpu& gpu, const Vertex& v);
    bool card_line(const Vertex& a, const Vertex& b, bool steep, int first, int last, int step, int width);
    bool card_disc(const Vertex& v, float radius, const Vec& color, int x1, int y1, int x2, int y2);
    bool card_box(int x, int y, int size, float z, const Vec& color, float distance);
    bool card_clear(u32 mask, u32 color);
    void to_host(int y1, int y2, bool stencil = false);  // rows of the window that are drawn here
    bool spans_begin();  // from here on fragments go to the card, neighbours together
    void spans_end();
    void span_flush();
    void bitmap(std::span<const u32> rows);
    void get(u32 what);
    void bind(std::span<const u32> words, bool levels);
    void load_texture();
    void generate(Vertex& v, const Vec& object, const std::array<float, 3>& normal);
    std::array<float, 3> eye_normal();
    void texture(const std::array<float, 3>& at, float rho, float* color) const;
    Vec sample(const VeniceTexels& image, const std::array<float, 3>& at, bool linear, const std::array<bool, 3>& clamp) const;
    void magnifier(u32 filter);
    void curve(std::span<const u32> words, bool detail);
    void light_parameter(std::span<const u32> w, bool integers);
    void material_parameter(std::span<const u32> w, bool integers);
    void limits_changed();
    void target_changed();
    static Matrix inverse(Matrix m);
    static float dot(const Matrix& m, unsigned row, const Vec& v) {
        return m[row] * v[0] + m[4 + row] * v[1] + m[8 + row] * v[2] + m[12 + row] * v[3];
    }
    static Vec times(const Matrix& m, const Vec& v) {
#if defined(__SSE2__)
        const auto part = [&](unsigned i) { return _mm_mul_ps(_mm_loadu_ps(m.data() + 4 * i), _mm_set1_ps(v[i])); };
        Vec r;
        _mm_storeu_ps(r.data(), _mm_add_ps(_mm_add_ps(_mm_add_ps(part(0), part(1)), part(2)), part(3)));
        return r;
#else
        return {dot(m, 0, v), dot(m, 1, v), dot(m, 2, v), dot(m, 3, v)};
#endif
    }

    VenicePlanes* planes_;  // that are drawn into
    VenicePlanes* window_planes_;  // that the window is in
    std::function<void(std::span<const u32>)> answer_;
    State s_;
    std::vector<std::pair<u32, State>> saved_;
    std::array<std::vector<Matrix>, 4> matrices_;  // projection, modelview, texture, colour
    std::array<float, 9> normal_matrix_{};
    bool normal_stale_ = true;

    int window_x_ = 0, window_y_ = 0, window_w_ = 0, window_h_ = 0;
    u32 window_id_ = 0;
    int x1_ = 0, y1_ = 0, x2_ = 0, y2_ = 0;  // where may be drawn, from the window's lower left; ends exclusive
    std::array<std::vector<u32>*, VeniceGpu::kColors> targets_{};
    u32 target_set_ = 0;  // the same as bits, and whose they are
    const VenicePlanes* target_planes_ = nullptr;
    unsigned number_of(const std::vector<u32>& color) const { return static_cast<unsigned>(&color - planes_->color.data()); }
    unsigned target_count_ = 0;
    bool indexed() const { return planes_->indexed[window_id_ & 0xFF]; }
    // GL_EXT_blend_logic_op: a logic operation as a way of blending (IRIX 5.3 has no other for colours).
    bool blends_by_logic() const { return s_.blend && s_.blend_equation == 0x0BF1; }
    bool blends() const { return s_.blend && !blends_by_logic(); }
    bool combines() const { return s_.logic || blends_by_logic(); }
    bool textured() const { return texture_.on && !indexed() && !texture_.images.empty(); }

    gpu::State card_state_{};
    // What stays the same about a light from vertex to vertex
    struct Lamp {
        const Light* light;
        std::array<float, 3> to, half, axis;  // directions: to the light, half way to the viewer, of the spot
        float edge;                           // the cosine of the spot's cutoff
    };
    std::array<Lamp, 8> lamps_;
    unsigned lamp_count_ = 0;
    bool lights_stale_ = true;
    bool raw_ = false;  // the vertices that come now
    bool lighting_stale_ = true;  // what the card is told about the light, and where that is in the batch
    gpu::Lighting lighting_{};
    u64 lighting_batch_ = 0;
    u32 lighting_index_ = 0;

    bool card_stale_ = true, card_usable_ = false, spanning_ = false;
    u64 card_batch_ = 0, card_forgotten_ = 0;
    u32 card_index_ = 0;
    std::vector<float> span_;
    int span_x_ = 0, span_y_ = 0;

    int primitive_ = -1;
    unsigned count_ = 0;
    std::vector<Vertex> kept_;  // of a polygon; the other primitives need four at most:
    std::array<Vertex, 4> slots_;
    std::array<u8, 4> order_{0, 1, 2, 3};
    unsigned held_ = 0;
    Vertex& held(unsigned i) { return slots_[order_[i]]; }
    Vertex first_;
    unsigned stipple_at_ = 0;

    struct Texture {
        bool on = false, levels = false, mag_linear = false, alpha_kept = false;
        u32 min_filter = 0, environment = 8;
        std::array<bool, 3> clamp{};
        std::vector<std::shared_ptr<const VeniceTexels>> images;
        Vec color{};  // for the environment
        std::array<float, 2> used{1, 1};  // the part of the image that the coordinates 0 to 1 cover
        // Magnified textures can get more contrast from the level below, or a second image that repeats on them.
        enum class More : u32 { Nothing = 0, Sharpen = 1, Detail = 2 } more = More::Nothing;
        bool more_color = true, more_alpha = true, detail_adds = false;
        float detail_repeats = 1;  // texels of the detail image to one of the other
        std::shared_ptr<const VeniceTexels> detail;
        bool table_on = false;
        std::shared_ptr<const VeniceTexels> table;  // 256 colours: a filtered texel's parts each look up their own
    } texture_;
    // How strong these are, by an eighth of a halving of the texel's size on the screen, and beyond four halvings
    using Strengths = std::array<float, gpu::kCurve>;
    Strengths sharpen_{}, detail_{};
    std::vector<u32> table_loading_;
    std::vector<u32> load_, loading_;  // a load command and its data so far

    enum class Wants { Nothing, Bitmap, Stipple, Texture, Texels, Pixels } wants_ = Wants::Nothing;
    std::array<float, 4> tile_{};  // a bitmap's piece: width, height, offsets from the raster position
    int row_words_ = 1;
    u32 row_skip_ = 0;
    u32 error_ = 0;

    std::array<u32, 16> settings_{};  // of command 114
    bool old_library_ = false;        // the program has IRIX 5.3's OpenGL
    struct {
        Vec scale{1, 1, 1, 1}, bias{};
        float depth_scale = 1, depth_bias = 0;
        Vec matrix_scale{1, 1, 1, 1}, matrix_bias{};  // after the colour matrix
        Vec filter_scale{1, 1, 1, 1}, filter_bias{};  // after a filter
        bool map_color = false, map_stencil = false;
    } transfer_;
    struct Filter {
        int width = 0, height = 0;
        u32 format = 0;  // GL's
        std::vector<float> weights;  // as they arrive; width times height, or a row and a column
        std::vector<Vec> by_part;    // for R, G, B, A, once all are there
        bool alpha() const { return format == 0x1908 || format == 0x190A || format == 0x8049; }  // else that stays as it is
    };
    std::array<Filter, 2> filters_;  // the plain one, and the one of a row and a column
    void filter_words(std::span<const u32> words);
    struct {
        u32 width = 0;
        std::vector<u8> parts;    // which of R, G, B, A are counted
        std::vector<u32> counts;  // all of the first part, then the next
        bool sink = false;        // the image ends here
    } histogram_;
    struct {
        std::vector<u8> parts;
        Vec low{}, high{};
        bool sink = false;
    } extremes_;
    std::array<std::vector<float>, 10> maps_{};  // in the order of GL's names, from I_TO_I to A_TO_A
    std::size_t map_ = 0, map_at_ = 0;
    std::array<float, 2> zoom_{1, 1};
    bool everywhere_ = false;  // draws whoever owns the pixel (IRIS GL's fullscrn)
    bool owns(std::size_t pixel) const { return everywhere_ || planes_->window[pixel] == (window_id_ & 0xFF); }
    unsigned samples_ = 0;  // that the planes have to a pixel
    unsigned window_samples_ = 0;  // that the window has
    u32 read_buffer_ = 0x404;
    bool stereo_ = false;  // the window has buffers for the right eye
    Image image_;  // being drawn
    u32 waiting_words_ = 0;
    std::vector<u32> pixels_;

    u32 mode_ = 0x1C00, feedback_ = 0x600;  // GL's render mode, and what a vertex looks like in feedback
    std::vector<u32> names_;
    bool hit_ = false;  // something was in view since the names changed
    float hit_low_ = 0, hit_high_ = 0;
    u32 hits_ = 0;
    std::array<Map, 4> curves_, surfaces_;  // vertex, texture coordinates, colour, normal
    Map* filling_ = nullptr;

    // What only IRIS GL has
    struct {
        bool on = false;
        u32 color_sets = 0;        // what a colour changes while lighting is on: nothing special, parts of the material, nothing
        bool normal_last = false;  // no colour came after the normal
        bool back_bound = false;
        bool subpixel = false;  // else vertices move to the centres of pixels
        bool concave = false;
        std::array<std::array<float, 3>, 2> indices{};  // a material's: ambient, and how far it is to diffuse and specular
        bool cueing = false;
        float cue_from = 0, cue_to = 0;
        std::array<float, 3> cue_slope{}, cue_offset{};
        bool placed = false;       // the image that comes has a place of its own; the raster position returns to raster afterwards
        Vec raster{};
        u32 draw_mode = 0x10, buffers = 1, read_buffer = 0;  // the first is a constant of the library, the second has a bit for each
        Vec here{0, 0, 0, 1};  // the current position
        Vertex here_seen;
    } iris_;
};

}  // namespace vb::ip19
