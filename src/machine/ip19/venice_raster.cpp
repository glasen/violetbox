// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice_raster.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <utility>

namespace vb::ip19 {

namespace {
constexpr int high(u32 v) { return static_cast<s16>(v >> 16); }
constexpr int low(u32 v) { return static_cast<s16>(v); }
constexpr int kW = VeniceRaster::kWidth, kH = VeniceRaster::kHeight;

// The X protocol's sixteen ways to combine source and destination.
constexpr u32 combine(u32 function, u32 s, u32 d) {
    switch (function & 15) {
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
}  // namespace

VeniceRaster::Box VeniceRaster::Box::cut(const Box& b) const {
    return {std::max(x1, b.x1), std::max(y1, b.y1), std::min(x2, b.x2), std::min(y2, b.y2)};
}

VeniceRaster::VeniceRaster() : map_(0x10000), contexts_(512), stipples_(1024) {
    planes_gl.popup = &popup_gl, planes_gl.underlay = &underlay_gl;
    std::fill(overlay_gl.window.begin(), overlay_gl.window.end(), u8{kOverlayWindow});
    overlay_gl.indexed.fill(true);
    for (u32 i = 0; i < 1024; ++i) gamma_[i] = (i >> 2) * 0x010101;
}

void VeniceRaster::put(int x, int y, u32 source) {
    if (x < limits_.x1 || x >= limits_.x2 || y < limits_.y1 || y >= limits_.y2) return;
    host(y, y + 1, true);
    u32& d = planes()[static_cast<u32>(y * kW + x)];
    d = (d & ~ctx_.plane_mask) | (combine(ctx_.function, source, d) & ctx_.plane_mask);
}

void VeniceRaster::paint(int x, int y) {
    if (ctx_.fill == 0) return put(x, y, ctx_.fg);
    const bool on = stipples_[stipple_][(y - ctx_.pattern_y) & 31] << ((x - ctx_.pattern_x) & 31) >> 31;
    if (ctx_.fill == 1) put(x, y, on ? ctx_.tile_fg : ctx_.tile_bg);
    else if (on) put(x, y, ctx_.fg);
    else if (ctx_.fill == 3) put(x, y, ctx_.bg);
}

void VeniceRaster::fill(Box b) {
    b = b.cut(limits_);
    if (b.x1 >= b.x2) return;
    if (ctx_.fill == 0 && ctx_.function == 3 && ctx_.plane_mask == ~0u) {
        host(b.y1, b.y2, true);
        for (int y = b.y1; y < b.y2; ++y) std::fill_n(&planes()[static_cast<u32>(y * kW + b.x1)], b.x2 - b.x1, ctx_.fg);
        return;
    }
    for (int y = b.y1; y < b.y2; ++y)
        for (int x = b.x1; x < b.x2; ++x) paint(x, y);
}

void VeniceRaster::line(int x1, int y1, int x2, int y2) {
    const int dx = std::abs(x2 - x1), dy = -std::abs(y2 - y1), sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1;
    if (dx > 0x8000 || dy < -0x8000) return;
    for (int e = dx + dy;;) {
        paint(x1, y1);
        if (x1 == x2 && y1 == y2) return;
        const int e2 = 2 * e;
        if (e2 >= dy) e += dy, x1 += sx;
        if (e2 <= dx) e += dx, y1 += sy;
    }
}

// An ellipse in a box of w by h, as X's zero-width arcs: outline pixels are those with a neighbour outside.
void VeniceRaster::arc(int x, int y, int w, int h, bool filled) {
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return;
    const auto inside = [&](int px, int py) {
        const double u = 2.0 * (px - x) / w - 1, v = 2.0 * (py - y) / h - 1;
        return u * u + v * v <= 1.0 + 1e-9;
    };
    for (int py = y; py <= y + h; ++py)
        for (int px = x; px <= x + w; ++px)
            if (inside(px, py) && (filled || !inside(px - 1, py) || !inside(px + 1, py) || !inside(px, py - 1) || !inside(px, py + 1)))
                paint(px, py);
}

void VeniceRaster::copy(int w, int h, int sx, int sy, int dx, int dy) {
    if (w <= 0 || h <= 0 || sx < 0 || sy < 0 || sx + w > kW || sy + h > kH) return;
    std::vector<u32> box(static_cast<u32>(w * h));
    host(sy, sy + h, false);
    for (int y = 0; y < h; ++y) std::copy_n(&planes()[static_cast<u32>((sy + y) * kW + sx)], w, &box[static_cast<u32>(y * w)]);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) put(dx + x, dy + y, box[static_cast<u32>(y * w + x)]);
}

// A glyph of a proportional font: rows of 16 bits, two to a word, or of whole words if it is wider.
void VeniceRaster::glyph(std::span<const u32> words) {
    const Layout& l = layout_;
    const u32 row = l.count ? 16 : (static_cast<u32>(l.cell) + 31) / 32 * 32;
    for (int y = 0; y < l.height; ++y)
        for (int x = 0; x < l.cell; ++x) {
            const u32 bit = static_cast<u32>(y) * row + static_cast<u32>(x);
            if (bit / 32 >= words.size()) return;
            if (words[bit / 32] << (bit & 31) >> 31) put(l.x + x, l.y + y, ctx_.fg);
        }
}

// A bitmap: rows of whole words; their first bits can be unused.
void VeniceRaster::bitmap(std::span<const u32> words) {
    const Layout& l = layout_;
    for (int y = 0; y < l.height; ++y)
        for (int x = 0; x < l.cell; ++x) {
            const u32 bit = l.skip + static_cast<u32>(x), at = static_cast<u32>(y * l.per_word) + bit / 32;
            if (at >= words.size()) return;
            if (words[at] << (bit & 31) >> 31) put(l.x + x, l.y + y, ctx_.fg);
            else if (l.opaque) put(l.x + x, l.y + y, ctx_.bg);
        }
}

// Text of a font with one width: columns one word wide, each holding as many cells as fit.
void VeniceRaster::text(std::span<const u32> words) {
    const Layout& l = layout_;
    for (int i = 0; i < l.count; ++i) {
        const std::size_t column = static_cast<std::size_t>(i / l.per_word) * static_cast<u32>(l.height);
        const int shift = i % l.per_word * l.cell;
        for (int y = 0; y < l.height; ++y) {
            if (column + static_cast<u32>(y) >= words.size()) return;
            const u32 bits = words[column + static_cast<u32>(y)] << shift;
            for (int x = 0; x < l.cell; ++x) {
                if (bits << x >> 31) put(l.x + i * l.cell + x, l.y + y, ctx_.fg);
                else if (l.opaque) put(l.x + i * l.cell + x, l.y + y, ctx_.bg);
            }
        }
    }
}

// Rows of whole words; their first bits can be unused, as the image lay in the program's memory.
void VeniceRaster::image(std::span<const u32> words) {
    const u32 row = layout_.words / static_cast<u32>(std::max(layout_.height, 1));
    for (int y = 0; y < layout_.height; ++y)
        for (int x = 0; x < layout_.cell; ++x) {
            const u32 bit = layout_.skip + static_cast<u32>(x) * layout_.count, at = static_cast<u32>(y) * row + bit / 32;
            if (at >= words.size()) return;
            const u32 depth = static_cast<u32>(layout_.count);
            const u32 v = depth == 32 ? words[at] : words[at] >> (32 - depth - bit % 32) & ((1u << depth) - 1);
            put(layout_.x + x, layout_.y + y, v);
        }
}

std::vector<u32> VeniceRaster::read_back(std::span<const u32> w) const {
    const u32 width = w[0], height = w[1], depth = std::clamp(transfer_[5], 1u, 32u);
    if (width > kWidth || height > kHeight) return {};
    const u32 row = (width * depth + 31) / 32;
    const int left = static_cast<int>(w[2]), top = kH - static_cast<int>(w[3] + height);
    std::vector<u32> out(row * height);
    host(std::clamp(top, 0, kH), std::clamp(top + static_cast<int>(height), 0, kH), false);
    for (u32 y = 0; y < height; ++y)
        for (u32 x = 0; x < width; ++x) {
            const int px = left + static_cast<int>(x), py = top + static_cast<int>(y);
            if (px < 0 || py < 0 || px >= kW || py >= kH) continue;
            const u32 bit = x * depth, v = planes()[static_cast<u32>(py * kW + px)];
            out[y * row + bit / 32] |= (depth == 32 ? v : v & ((1u << depth) - 1)) << (32 - depth - bit % 32);
        }
    return out;
}

void VeniceRaster::data(std::span<const u32> words) {
    ++changes_;
    switch (sink_) {
        case Sink::ColorMap:
            for (const u32 w : words) map_[at_++ & 0xFFFF] = w;
            return;
        case Sink::Gamma:
            for (std::size_t i = 0; i < words.size() && i < gamma_.size(); ++i) gamma_[i] = words[i];
            return;
        case Sink::Cursor:
            for (std::size_t i = 0; i < words.size(); ++i) cursor_bits_[(at_ + i / 4) % cursor_bits_.size()][i & 3] = words[i];
            glyph_rows_[at_ / kGlyphRows % kNoGlyph] = static_cast<u8>(std::min<std::size_t>(words.size() / 4, kGlyphRows));
            return;
        case Sink::Stipple:
            for (std::size_t i = 0; i < words.size() && i < 32; ++i) stipples_[at_][i] = words[i];
            break;
        case Sink::Text: text(words); break;
        case Sink::Glyph: glyph(words); break;
        case Sink::Bitmap: bitmap(words); break;
        case Sink::Letter: letter(words); break;
        case Sink::Image:  // a large one comes in several parts
            waiting_.insert(waiting_.end(), words.begin(), words.end());
            if (waiting_.size() < layout_.words) return;
            image(waiting_);
            break;
        default: return;
    }
    sink_ = Sink::None;
}

// A part of a character or picture of the PROM's: rows from the bottom, of 16 or 32 pixels.
void VeniceRaster::letter(std::span<const u32> words) {
    const bool wide = layout_.per_word == 1;
    for (int row = 0; row < layout_.height; ++row) {
        const std::size_t at = static_cast<std::size_t>(wide ? row : row / 2);
        if (at >= words.size()) return;
        const u32 bits = wide || row % 2 == 0 ? words[at] : words[at] << 16;
        for (int i = 0; i < std::min(layout_.cell, 32); ++i)
            if (bits << i >> 31) put(layout_.x + i, kH - 1 - (layout_.y + row), ctx_.fg);
    }
}

void VeniceRaster::cursor_list(u32 word) {
    constexpr u32 kOff = 0x215, kCrosshair = 0x21F, kFirst = 0x23E, kShape = 0x230;  // (a shape has eight parts)
    word &= 0xFFFF;
    if (word >= kFirst && word < kFirst + kNoGlyph * kShape) glyph_ = (word - kFirst) / kShape;
    else if (word == kOff || word == kCrosshair) glyph_ = kNoGlyph;
    else return;
    crosshair_ = word == kCrosshair;
    ++changes_;
}

void VeniceRaster::arrow_register(unsigned which, u8 value) {
    if (which == 0) arrow_at_ = (arrow_at_ & 0x100) | value;
    else if (which == 1) arrow_at_ = (value & 1u) << 8 | (arrow_at_ & 0xFF);
    else {
        if (which == 2) arrow_[arrow_at_] = value;
        else arrow_registers_[arrow_at_ & 15] = value;
        arrow_at_ = (arrow_at_ + 1) & 0x1FF;
        ++changes_;
    }
}

bool VeniceRaster::text_screen_command(u32 cmd, std::span<const u32> w) {
    ++changes_;
    const auto n = w.size();
    const auto s = [&](std::size_t i) { return static_cast<int>(w[i]); };
    if (n == 0) return false;
    switch (cmd) {
        case 0x306:
            text_screen_ = true;
            console_.reset();
            ctx_ = {};
            extra_clip_ = {};
            buffer_ = 0;
            clip_changed();
            for (auto* o : {&popup_gl.color[0], &underlay_gl.color[0], &overlay_gl.color[0], &overlay_gl.color[1]}) std::fill(o->begin(), o->end(), 0u);
            std::fill(overlay_gl.window.begin(), overlay_gl.window.end(), u8{kOverlayWindow});
            planes_gl.windows_changing(0, kH);
            std::fill(planes_gl.window.begin(), planes_gl.window.end(), std::decay_t<decltype(planes_gl.window[0])>{});
            planes_gl.shown[0] = 0;
            modes_[0] = {0, 8};
            planes_gl.indexed[0] = true;
            return true;
        case 0x307:
            if (!console_) {
                console_ = std::make_unique<firmware::Screen>();
                console_->open_window();
                planes_gl.host(0, 0, kH, true);
                std::fill(planes_gl.color[0].begin(), planes_gl.color[0].end(), 0u);  // the PROM's picture
                arrow_registers_[0] = 0;  // nobody moves the PROM's arrow any more
                ++starts_;
            }
            if (w[0] == '\n') console_->put('\r');
            console_->put(static_cast<u8>(w[0]));
            return true;
        case 0x01D:  // a colour of the map, in 8 bits
            if (n < 4) return false;
            map_[w[0] & 0xFF] = ((w[1] & 255) * 1023 / 255) << 20 | ((w[2] & 255) * 1023 / 255) << 10 | (w[3] & 255) * 1023 / 255;
            return true;
        case 0x170: ctx_.fg = w[0]; return true;
        case 0x05D: {  // a box with its last pixels, y from the bottom
            if (n < 4) return false;
            const Box b = Box{s(0), kH - 1 - s(3), s(2) + 1, kH - s(1)}.cut(Box{});
            for (int y = b.y1; y < b.y2; ++y) for (int x = b.x1; x < b.x2; ++x) put(x, y, ctx_.fg);
            return true;
        }
        case 0x017: case 0x197:  // where the text goes on; a point
            if (n < 2) return false;
            if (cmd == 0x197) put(s(0), kH - 1 - s(1), ctx_.fg);
            else pen_x_ = s(0), pen_y_ = s(1);
            return true;
        case 0x0CE: return true;  // a character begins; its parts follow
        case 0x1B7:
            if (n < 5) return false;
            layout_ = {pen_x_ + s(3), pen_y_ + s(4), s(1), s(2), 0, w[0] ? 1 : 2, 0, false};
            sink_ = Sink::Letter;
            return true;
        case 0x185:
            if (n < 2) return false;
            pen_x_ += s(0), pen_y_ += s(1);
            return true;
        default: return false;
    }
}

bool VeniceRaster::command(u32 cmd, std::span<const u32> w) {
    ++changes_;
    const auto n = w.size();
    const auto s = [&](std::size_t i) { return static_cast<int>(w[i]); };
    switch (cmd) {
        // Contexts, patterns, clipping
        case 0x12D: {
            if (n < 23) return false;
            Context c;
            c.plane_mask = w[1], c.fg = w[2], c.bg = w[3], c.function = w[4], c.line_width = w[5];
            c.x = s(7), c.y = s(8), c.pattern_x = c.x + s(9), c.pattern_y = c.y + s(10), c.fill = w[11], c.tile_fg = w[12], c.tile_bg = w[13];
            // Edges in the pipeline's coordinates, themselves outside the window; y upwards from the bottom.
            const auto f = [&](std::size_t i) { return static_cast<int>(std::bit_cast<float>(w[i])); };
            c.clip = {f(19) ? f(19) + 1 : 0, kH - f(21), f(20), f(22) ? kH - 1 - f(22) : kH};
            c.layer = w[17] & 0x20 ? 1 : w[17] & 0x40 ? 2 : 0;
            c.buffer = w[17] >> 28 & 1;
            contexts_[w[0] & 511] = c;
            return true;
        }
        case 0x111:
            ctx_ = contexts_[w[0] & 511];
            clip_changed();
            return true;
        case 0x15D:
            if (n < 4) return false;
            extra_clip_ = w[0] == 0xFFFFFF ? Box{} : Box{s(0), s(1), s(2), s(3)};
            clip_changed();
            return true;
        case 0x1B0:
            at_ = w[0] & 1023;  // (which one is drawn with stays as it is)
            sink_ = Sink::Stipple;
            return true;
        case 0x151: stipple_ = w[0] & 1023; return true;
        case 0x095:
            // Windows with two buffers: a move copies, a new clip clears, one after the other. (6.5 also sets bit 14 to copy, 5.3 does not.)
            if (n == 2 && w[0] == 7) buffer_ = w[1] >> 12 & 1;
            // Where points and lines count from: the window, or for lines the screen
            if (n == 2 && w[0] == 5) ctx_.x = high(w[1]), ctx_.y = low(w[1]);
            return true;

        // Boxes, spans, points, lines, arcs
        case 0x19D:
            if (n < 4) return false;
            fill({s(0), s(1), s(2), s(3)});
            return true;
        case 0x169:
            for (std::size_t i = 0; i + 4 <= n; i += 4) fill({s(i), s(i + 1), s(i + 2), s(i + 3)});
            return true;
        case 0x096: case 0x163:
            for (std::size_t i = 0; i + 2 <= n; i += 2) {
                const int x = ctx_.x + high(w[i]), y = ctx_.y + low(w[i]);
                fill({x, y, x + static_cast<int>(w[i + 1] >> 16), y + static_cast<int>(w[i + 1] & 0xFFFF)});
            }
            return true;
        case 0x0D5:
            if (n < 2) return false;
            fill({high(w[0]), low(w[0]), high(w[0]) + s(1), low(w[0]) + 1});
            return true;
        case 0x022:
            for (std::size_t i = 0; i < 4 && i + 4 < n; ++i)
                fill({high(w[i]), low(w[i]), high(w[i]) + s(i + 4), low(w[i]) + 1});
            return true;
        case 0x176: case 0x0A2:
            for (const u32 p : w) paint(ctx_.x + high(p), ctx_.y + low(p));
            return true;
        case 0x1D6:
            if (n < 2) return false;
            line(ctx_.x + high(w[0]), ctx_.y + low(w[0]), ctx_.x + high(w[1]), ctx_.y + low(w[1]));
            return true;
        case 0x0D6:
            if (n < 2) return false;
            arc_size_ = w[0], arc_filled_ = w[1];
            return true;
        case 0x117:
            if (n < 2) return false;
            arc(ctx_.x + s(0), ctx_.y + s(1), high(arc_size_), low(arc_size_), arc_filled_ & 1);
            return true;

        // Text and bitmaps; the data follows
        case 0x050: case 0x13A: case 0x1D0: case 0x0D0: return true;
        case 0x1A4: case 0x1E4:
            if (n < 9) return false;
            layout_ = {ctx_.x + s(0), ctx_.y + s(1), std::clamp(s(2), 1, 32), s(3), s(5), 32 / std::clamp(s(2), 1, 32), w[6], cmd == 0x1A4};
            sink_ = Sink::Text;
            return true;
        case 0x1E0:
            if (n < 6) return false;
            layout_ = {ctx_.x + s(0), ctx_.y + s(1), s(2), s(3), s(4), 1, w[5], false};
            sink_ = Sink::Glyph;
            return true;
        case 0x164:
            if (n < 7) return false;
            layout_ = {s(0), s(1), s(2), s(3), 0, s(5), w[6], ctx_.fill == 3, w[4]};
            sink_ = Sink::Bitmap;
            return true;
        case 0x1DD: {
            if (n < 4) return false;
            const u32 fg = std::exchange(ctx_.fg, ctx_.bg);
            fill({s(0), s(1), s(2), s(3)});
            ctx_.fg = fg;
            return true;
        }

        // Images and copies: y counts from the bottom
        case 0x114:
            if (n == 2) transfer_[w[0] & 255] = w[1];
            return true;
        case 0x090: return true;
        case 0x028: {
            if (n < 13) return false;
            const int depth = std::clamp(static_cast<int>(transfer_[5]), 1, 32);
            layout_ = {s(2), kH - s(3) - s(1), s(0), s(1), depth, 1, w[12], false, w[7] >> 16 & 31};
            sink_ = Sink::Image;
            waiting_.clear();
            return true;
        }
        case 0x122:
            if (n < 6) return false;
            copy(s(0), s(1), s(2), kH - s(3) - s(1), s(4), kH - s(5) - s(1));
            return true;
        case 0x180: case 0x190: case 0x1FF: return true;

        // Colour maps, window modes, cursor
        case 0x0D1: case 0x130:
            at_ = w[0];
            sink_ = Sink::ColorMap;
            return true;
        case 0x1D1:
            sink_ = Sink::None;
            return true;
        case 0x103: sink_ = Sink::Gamma; return true;
        case 0x0CF: sink_ = Sink::None; return true;
        case 0x05B:
            if (n < 3) return false;
            modes_[w[0] & 63] = {w[1], w[2]};
            if (!(w[0] & VeniceGl::kOverlay)) planes_gl.indexed[w[0] & 63] = w[2] != 0 && w[2] <= 12;
            return true;
        case 0x11F: {  // a box in the planes named by the first word
            if (n < 6) return false;
            const Box b = Box{s(2), s(3), s(4) + 1, s(5) + 1}.cut(Box{});
            const auto fill = [&](auto& planes, u32 value) {
                for (int y = b.y1; y < b.y2 && b.x1 < b.x2; ++y)
                    std::fill_n(&planes[static_cast<u32>(y * kW + b.x1)], b.x2 - b.x1, static_cast<std::decay_t<decltype(planes[0])>>(value));
            };
            if (w[0] == 1) planes_gl.windows_changing(b.y1, b.y2), fill(planes_gl.window, w[1] & 63);
            else if (w[0] == 0xF8) fill(popup_gl.color[0], w[1] & 63);
            else if (w[0] == 0xE4) fill(underlay_gl.color[0], w[1] & 255);
            else if (w[0] == 2) fill(overlay_gl.window, kOverlayWindow | (w[1] & 3));  // the pixels stay: a moved window's are already there
            else if (w[0] == 0xD2) fill(overlay_gl.color[0], w[1] & 3);
            else if (w[0] == 0xF2) fill(overlay_gl.color[1], w[1] & 3);
            return true;  // the others: clipping by window
        }
        case 0x136:
            at_ = w[0] * 8;  // in units of 8 rows
            sink_ = Sink::Cursor;
            return true;
        case 0x110: return true;  // the shape is ready; the display board's list shows it
        default: return false;
    }
}

void VeniceRaster::show(int first_pixel, int width, int height) {
    first_pixel_ = first_pixel;
    width_ = std::min(width, kW);  // (all the raster memory there is)
    height_ = std::min(height, kH);
    ++changes_;
}

void VeniceRaster::compose(std::vector<u32>& out) const {
    out.resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_));
    planes_gl.show();
    const auto shown = [this](u32 r, u32 g, u32 b) {  // ten bits each
        return (gamma_[r] >> 16 & 255) << 16 | (gamma_[g] >> 8 & 255) << 8 | (gamma_[b] & 255);
    };
    u32* to = out.data();
    for (int y = 0; y < height_; ++y)
        for (u32 i = static_cast<u32>(y * kW), end = i + static_cast<u32>(width_); i < end; ++i, ++to) {
            const auto pixel = [i](const VenicePlanes& p) { return p.color[p.shown[p.window[i]] & 1][i]; };
            const VenicePlanes* planes = &overlay_gl;
            u32 v = popup_gl.color[0][i] & 3, id = kMenuWindow;
            if (!v) v = pixel(overlay_gl) & 3, id = overlay_gl.window[i];
            if (!v) v = pixel(planes_gl), id = planes_gl.window[i], planes = &planes_gl;
            if (const u32 below = underlay_gl.color[0][i] & 255; below && !(v & (planes_gl.indexed[id] ? 0xFFF : 0xFFFFFF))) v = below, id = kUnderlayWindow, planes = &underlay_gl;
            const auto [base, depth] = modes_[id];
            if (depth == 0 || depth > 12 || !planes->indexed[id]) *to = shown((v & 255) * 1023 / 255, (v >> 8 & 255) * 1023 / 255, (v >> 16 & 255) * 1023 / 255);
            else {
                const u32 c = map_[(base + (v & ((1u << depth) - 1))) & 0xFFFF];
                *to = shown(c >> 20 & 1023, c >> 10 & 1023, c & 1023);
            }
        }
    if (arrow_shown())
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const int px = arrow_x() + x, py = arrow_y() + y;
                if (px < 0 || py < 0 || px >= width_ || py >= height_ || !(arrow_[static_cast<u32>(y * 8 + x / 8)] << (x & 7) & 0x80)) continue;
                out[static_cast<u32>(py * width_ + px)] = 0xFF0000;
            }
    for (int y = 0; y < glyph_rows_[glyph_]; ++y)
        for (int x = 0; x < 64; ++x) {
            const int px = cursor_x_ + x, py = cursor_y_ + y;
            if (px < 0 || py < 0 || px >= width_ || py >= height_) continue;
            const u32 w = cursor_bits_[glyph_ * kGlyphRows + static_cast<u32>(y)][x >> 4];
            const u32 a = w >> (31 - (x & 7) - (x & 8) * 2) & 1, b = w >> (23 - (x & 7) - (x & 8) * 2) & 1;
            if (a | b) out[static_cast<u32>(py * width_ + px)] = cursor_colors_[a + (a & b)];
        }
    if (crosshair_) {
        const int cx = cursor_x_ + kCrosshairAt, cy = cursor_y_ + kCrosshairAt;
        if (cy >= 0 && cy < height_) std::fill_n(&out[static_cast<u32>(cy * width_)], width_, cursor_colors_[2]);
        if (cx >= 0 && cx < width_)
            for (int y = 0; y < height_; ++y) out[static_cast<u32>(y * width_ + cx)] = cursor_colors_[2];
    }
}

bool VeniceRaster::cursor_position(int& x, int& y) const {
    if (console_) return false;
    if (arrow_shown()) x = arrow_x(), y = arrow_y();
    else if (crosshair_) x = cursor_x_ + kCrosshairAt, y = cursor_y_ + kCrosshairAt;
    else if (glyph_rows_[glyph_]) x = cursor_x_, y = cursor_y_;
    else return false;
    return true;
}

u32 VeniceRaster::cursor_shape() const {
    if (arrow_shown()) return 1;
    u32 hash = 2166136261u ^ crosshair_;
    for (const u32 c : cursor_colors_) hash = (hash ^ c) * 16777619u;
    for (u32 y = 0; y < glyph_rows_[glyph_]; ++y)
        for (const u32 w : cursor_bits_[glyph_ * kGlyphRows + y]) hash = (hash ^ w) * 16777619u;
    return hash;
}

}  // namespace vb::ip19
