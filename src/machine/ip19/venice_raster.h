// SPDX-License-Identifier: GPL-2.0-or-later
// The drawing side of RealityEngine2 as the X server uses it: 2D commands on
// the raster memory, colour maps, window modes and the cursor, all in software.
#pragma once

#include <array>
#include <memory>
#include <span>
#include <vector>

#include "core/types.h"
#include "firmware/screen.h"
#include "machine/ip19/venice_gl.h"
#include "machine/machine.h"

namespace vb::ip19 {

class VeniceRaster final : public Display {
public:
    static constexpr u32 kWidth = 1280, kHeight = 1024;

    VeniceRaster();

    // Carries out a command; false if it means nothing here.
    bool command(u32 cmd, std::span<const u32> words);
    // The IO4 PROM loads programs of its own into the board, with a few commands for its text screen. True from 306, which
    // starts that screen, until the normal programs are loaded.
    bool text_screen() const { return text_screen_; }
    // IRIX's graphics start: until then the PROM's picture stays, whatever the kernel sets up.
    void end_text_screen() { text_screen_ = false; console_.reset(); arrow_registers_[0] = 0; ++starts_; }
    u64 starts() const { return starts_; }  // how often they have, or the kernel has begun to write
    // The IO4 PROM's cursor is in a chip of its own (like a Bt431): address low, high, shape, registers.
    void arrow_register(unsigned which, u8 value);
    bool text_screen_command(u32 cmd, std::span<const u32> words);
    // Data for the last command that wants some: through command 1C0, or by DMA.
    void data(std::span<const u32> words);
    // What the monitor shows of the raster memory, from its upper left corner; `first_pixel`: of a line, as the arrow counts.
    void show(int first_pixel, int width, int height);
    // The cursor's position on the screen (of its hot spot's glyph origin).
    void move_cursor(int x, int y) { cursor_x_ = x; cursor_y_ = y; ++changes_; }
    // The display board's list for the cursor, a word at a time: which of the loaded shapes it shows.
    void cursor_list(u32 word);
    // Its three colours, red in the lowest byte: of the background, of the foreground, of both.
    void cursor_color(unsigned which, u32 v) { cursor_colors_[which] = (v & 0xFF) << 16 | (v & 0xFF00) | (v >> 16 & 0xFF); ++changes_; }
    // Goes up whenever the picture may have changed.
    u64 changes() const { return changes_ + planes_gl.changes + overlay_gl.changes; }
    void window_mode(u32 id, u32 mode) { if (!(id & VeniceGl::kOverlay)) planes_gl.indexed[id & 0xFF] = (mode & 1) && modes_[id & 63][1] - 1 < 12; }  // (overlays always have indices)
    VenicePlanes planes_gl;
    // The second overlay: two bits a pixel, 0 is transparent. IDs 20 to 23 are its windows.
    VenicePlanes overlay_gl;
    // The popup planes (X's menus), above the second overlay, and the underlay, where the normal planes are 0
    VenicePlanes popup_gl{planes_gl}, underlay_gl{planes_gl};
    VenicePlanes& planes_of(u32 window) { return (window & 0x3C) == kOverlayWindow ? overlay_gl : planes_gl; }
    // The picture as a monitor would show it, 0xRRGGBB, width_ x height_.
    void compose(std::vector<u32>& out) const;

    u64 display_version() const override { return changes(); }
    bool render(std::vector<u32>& argb, unsigned& width, unsigned& height) override { return render_full(argb, width, height); }
    bool render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const override {
        if (console_) return console_->render_full(argb, width, height);
        compose(argb);
        width = static_cast<unsigned>(width_);
        height = static_cast<unsigned>(height_);
        return true;
    }
    bool cursor_position(int& x, int& y) const override;  // the X server's cursor, else the PROM's arrow
    u32 cursor_shape() const override;
    // The contents of a box, for reading back: rows from the top, packed as images are.
    std::vector<u32> read_back(std::span<const u32> words) const;

private:
    struct Box {
        int x1 = 0, y1 = 0, x2 = kWidth, y2 = kHeight;  // x2 and y2 exclusive
        Box cut(const Box& b) const;
    };
    struct Context {
        u32 plane_mask = ~0u, fg = 0, bg = 0, function = 3, line_width = 0, fill = 0;  // (fill as in X: 0 solid, 1 a tile of two colours, 2 a stipple, 3 an opaque one)
        u32 tile_fg = 0, tile_bg = 0;
        int x = 0, y = 0;  // the window
        int pattern_x = 0, pattern_y = 0;  // where the pattern begins, on the screen
        Box clip;
        std::size_t layer = 0;  // 0 the normal planes, else one of the overlays
        unsigned buffer = 0;    // of a window with two (X's double buffer extension): the one drawn into
    };
    enum class Sink { None, ColorMap, Gamma, Cursor, Stipple, Text, Glyph, Bitmap, Image, Letter };

    void put(int x, int y, u32 source);
    void paint(int x, int y);  // with the context's colour and fill style
    void fill(Box b);
    void line(int x1, int y1, int x2, int y2);
    void arc(int x, int y, int w, int h, bool filled);
    void copy(int w, int h, int sx, int sy, int dx, int dy);
    void text(std::span<const u32> words);
    void glyph(std::span<const u32> words);
    void bitmap(std::span<const u32> words);
    void image(std::span<const u32> words);
    void letter(std::span<const u32> words);
    void clip_changed() { limits_ = ctx_.clip.cut(extra_clip_).cut(Box{}); }

    // What X draws into and reads from: an overlay, or one of the colour buffers (named by the context or by command 095, mode 7).
    unsigned buffer() const { return ctx_.buffer | buffer_; }
    void host(int y1, int y2, bool write) const { if (!ctx_.layer) planes_gl.host(buffer(), y1, y2, write); }  // before rows of these are used
    std::vector<u32>& planes() { return ctx_.layer == 0 ? planes_gl.color[buffer()] : ctx_.layer == 1 ? popup_gl.color[0] : overlay_gl.color[0]; }
    const std::vector<u32>& planes() const { return const_cast<VeniceRaster*>(this)->planes(); }

    static constexpr u32 kMenuWindow = 0x28, kUnderlayWindow = 0x29, kOverlayWindow = 0x20;
    std::vector<u32> map_;                    // colour maps, 10 bits each of red, green, blue
    std::array<u32, 1024> gamma_{};
    std::array<std::array<u32, 2>, 64> modes_{};  // per window ID: colour map base, depth
    static constexpr u32 kGlyphRows = 64;
    std::array<std::array<u32, 4>, 32 * kGlyphRows> cursor_bits_{};  // 64 pixels a row, two bits each
    std::vector<Context> contexts_;
    std::vector<std::array<u32, 32>> stipples_;
    Context ctx_;
    int arrow_x() const { return (arrow_registers_[2] << 8 | arrow_registers_[1]) - first_pixel_; }
    int arrow_y() const { return arrow_registers_[4] << 8 | arrow_registers_[3]; }
    bool arrow_shown() const { return arrow_registers_[0] & 0x40; }

    Box extra_clip_, limits_;
    u32 stipple_ = 0;
    unsigned buffer_ = 0;
    std::array<u32, 256> transfer_{};  // settings of command 114

    // Where data goes, and how it is laid out
    Sink sink_ = Sink::None;
    u32 at_ = 0;
    struct Layout {
        int x = 0, y = 0, cell = 0, height = 0, count = 0, per_word = 1;
        u32 words = 0;
        bool opaque = false;
        u32 skip = 0;  // bits before the first pixel of a row
    } layout_;
    std::vector<u32> waiting_;
    bool text_screen_ = false;
    // The kernel's messages until then (command 307, a character each): SGI's program in the board draws them, here the
    // built-in PROM's text window does. In place of the picture from the first one on.
    std::unique_ptr<firmware::Screen> console_;
    std::array<u8, 512> arrow_{};
    std::array<u8, 16> arrow_registers_{};  // 0: 0x40 = shown; then x and y, low byte first
    u32 arrow_at_ = 0;
    int pen_x_ = 0, pen_y_ = 0;  // y from the bottom
    u32 arc_size_ = 0, arc_filled_ = 0;

    int first_pixel_ = 0, width_ = kWidth, height_ = kHeight;
    u64 changes_ = 0, starts_ = 0;
    int cursor_x_ = -64, cursor_y_ = -64;
    static constexpr u32 kNoGlyph = 32;
    std::array<u8, kNoGlyph + 1> glyph_rows_{};
    u32 glyph_ = kNoGlyph;  // the cursor shown
    bool crosshair_ = false;  // or lines across the whole screen, which meet here from the cursor's position:
    static constexpr int kCrosshairAt = 31;
    std::array<u32, 3> cursor_colors_{};
};

}  // namespace vb::ip19
