// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/screen.h"

#include <algorithm>
#include <cstdlib>

#include "firmware/font.h"

namespace sg::firmware {

namespace {

constexpr u32 kText = 0xFFE8E4F0, kPaper = 0xFF1B1626, kEdge = 0xFF8E7CC3, kTitle = 0xFFF4EEFF, kShade = 0xFF2A2140;
constexpr u32 kButton = 0xFF3B2F5C, kChosen = 0xFF6A4FB0;
constexpr int kMargin = 12;
constexpr Screen::Box kWindow{(Screen::kWidth - Screen::kColumns * kFontWidth) / 2 - kMargin, (Screen::kHeight - Screen::kLines * kFontHeight) / 2 - kMargin,
                              Screen::kColumns * kFontWidth + 2 * kMargin, Screen::kLines * kFontHeight + 2 * kMargin};

// The arrow: # its line, . its inside.
constexpr const char* kPointer[] = {"#", "##", "#.#", "#..#", "#...#", "#....#", "#.....#", "#......#", "#.......#", "#........#", "#.....#####",
                                    "#..#..#", "#.# #..#", "##  #..#", "#    #..#", "     #..#", "      ##"};

// Twice the size, with slanting edges filled in where two sides of a pixel agree.
std::vector<u8> doubled(const std::vector<u8>& from, int w, int h) {
    std::vector<u8> to(from.size() * 4);
    const auto at = [&](int x, int y) { return x >= 0 && x < w && y >= 0 && y < h ? from[static_cast<std::size_t>(y * w + x)] : u8{0}; };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const u8 up = at(x, y - 1), down = at(x, y + 1), left = at(x - 1, y), right = at(x + 1, y), self = at(x, y);
            const bool edge = up != down && left != right;
            const auto put = [&](int dx, int dy, u8 v) { to[static_cast<std::size_t>((2 * y + dy) * 2 * w + 2 * x + dx)] = v; };
            put(0, 0, edge && left == up ? left : self);
            put(1, 0, edge && right == up ? right : self);
            put(0, 1, edge && left == down ? left : self);
            put(1, 1, edge && right == down ? right : self);
        }
    return to;
}

}  // namespace

Screen::Screen() : pixels_(static_cast<std::size_t>(kWidth) * kHeight), cells_(static_cast<std::size_t>(kColumns) * kLines) { clear("", ""); }

void Screen::fill(const Box& b, u32 colour) {
    for (int y = std::max(b.y, 0); y < std::min(b.y + b.h, kHeight); ++y)
        std::fill_n(pixels_.begin() + y * kWidth + b.x, b.w, colour);
    ++version_;
}

void Screen::text(int x, int y, const std::string& s, int scale, u32 colour) {
    for (char c : s) {
        int w = kFontWidth, h = kFontHeight;
        std::vector<u8> dots(static_cast<std::size_t>(w * h));
        if (c >= 32 && c < 127)
            for (int i = 0; i < w * h; ++i) dots[static_cast<std::size_t>(i)] = kFont[c - 32][i / w] >> (w - 1 - i % w) & 1;
        for (int n = 1; n < scale; n *= 2, w *= 2, h *= 2) dots = doubled(dots, w, h);
        for (int i = 0; i < w * h; ++i) {
            const int px = x + i % w, py = y + i / w;
            if (dots[static_cast<std::size_t>(i)] && px >= 0 && px < kWidth && py >= 0 && py < kHeight) pixels_[static_cast<std::size_t>(py * kWidth + px)] = colour;
        }
        x += w;
    }
    ++version_;
}

void Screen::clear(const std::string& title, const std::string& subtitle) {
    for (int y = 0; y < kHeight; ++y) {
        const auto between = [&](u32 top, u32 bottom) { return top + (bottom - top) * static_cast<u32>(y) / (kHeight - 1); };
        fill({0, y, kWidth, 1}, 0xFF000000u | between(0x2C, 0x54) << 16 | between(0x24, 0x3E) << 8 | between(0x4A, 0x92));
    }
    text(144, 96 + 4, title, 4, kShade);
    text(140, 96, title, 4, kTitle);
    text(144, 192, subtitle, 1, kText);
}

void Screen::button(const Box& b, const std::string& label, bool chosen) {
    fill(b, chosen ? kTitle : kEdge);
    fill({b.x + 2, b.y + 2, b.w - 4, b.h - 4}, chosen ? kChosen : kButton);
    text(b.x + 24, b.y + (b.h - 2 * kFontHeight) / 2, label, 2, kTitle);
}

// ---- The text window --------------------------------------------------------

void Screen::open_window() {
    std::fill(cells_.begin(), cells_.end(), Cell{});
    column_ = line_ = 0;
    inverse_ = in_escape_ = false;
    cursor_ = true;
    clear("", "");
    fill(kWindow, kEdge);
    draw_window();
}

void Screen::draw_window() {
    fill({kWindow.x + 2, kWindow.y + 2, kWindow.w - 4, kWindow.h - 4}, kPaper);
    for (int l = 0; l < kLines; ++l)
        for (int c = 0; c < kColumns; ++c)
            if (character(c, l) != ' ' || cells_[static_cast<std::size_t>(l * kColumns + c)].inverse) draw_cell(c, l, false);
    draw_cell(std::min(column_, kColumns - 1), line_, cursor_);
}

void Screen::draw_cell(int column, int line, bool cursor) {
    const Cell& cell = cells_[static_cast<std::size_t>(line * kColumns + column)];
    const int x = kWindow.x + kMargin + column * kFontWidth, y = kWindow.y + kMargin + line * kFontHeight;
    const bool inverse = cell.inverse != cursor;
    fill({x, y, kFontWidth, kFontHeight}, inverse ? kText : kPaper);
    if (cell.c != ' ') text(x, y, std::string(1, cell.c), 1, inverse ? kPaper : kText);
}

void Screen::erase(int from, int to) {
    std::fill(cells_.begin() + from, cells_.begin() + to, Cell{});
    draw_window();
}

void Screen::put(u8 c) {
    if (in_escape_) {
        sequence_.push_back(static_cast<char>(c));
        const bool more = sequence_.size() < 16 && (sequence_ == "[" || (sequence_[0] == '[' && (c < 0x40 || c > 0x7E)));
        if (!more) {
            in_escape_ = false;
            if (sequence_[0] == '[') escape(c);
        }
        return;
    }
    draw_cell(std::min(column_, kColumns - 1), line_, false);
    switch (c) {
        case 0x1B: in_escape_ = true, sequence_.clear(); break;
        case '\r': column_ = 0; break;
        case '\b': column_ = std::max(std::min(column_, kColumns) - 1, 0); break;
        case '\t': column_ = std::min((column_ / 8 + 1) * 8, kColumns - 1); break;
        case '\f': column_ = line_ = 0, erase(0, kColumns * kLines); break;
        case '\n': ++line_; break;
        default:
            if (c < 32 || c > 126) break;
            if (column_ >= kColumns) column_ = 0, ++line_;
            if (line_ >= kLines) break;  // (scrolls first, below)
            cells_[static_cast<std::size_t>(line_ * kColumns + column_)] = {static_cast<char>(c), inverse_};
            draw_cell(column_++, line_, false);
            break;
    }
    if (line_ >= kLines) {
        line_ = kLines - 1;
        std::copy(cells_.begin() + kColumns, cells_.end(), cells_.begin());
        std::fill(cells_.end() - kColumns, cells_.end(), Cell{});
        draw_window();
        if (c >= 32) put(c);
    }
    draw_cell(std::min(column_, kColumns - 1), line_, cursor_);
}

// ESC [ numbers and a letter
void Screen::escape(u8 final) {
    std::vector<int> n;
    for (std::size_t at = 1; at < sequence_.size();) {
        n.push_back(std::clamp(std::atoi(sequence_.c_str() + at), 0, 999));
        at = std::min(sequence_.find(';', at), sequence_.size() - 1) + 1;
    }
    n.resize(2);
    const int count = std::max(n[0], 1), here = line_ * kColumns + std::min(column_, kColumns - 1);
    draw_cell(std::min(column_, kColumns - 1), line_, false);
    switch (final) {
        case 'A': line_ -= count; break;
        case 'B': line_ += count; break;
        case 'C': column_ += count; break;
        case 'D': column_ -= count; break;
        case 'H': case 'f': line_ = count - 1, column_ = std::max(n[1], 1) - 1; break;
        case 'J':
            erase(n[0] == 0 ? here : 0, n[0] == 1 ? here + 1 : kColumns * kLines);
            break;
        case 'K':
            erase(n[0] == 0 ? here : line_ * kColumns, n[0] == 1 ? here + 1 : (line_ + 1) * kColumns);
            break;
        case 'm': inverse_ = n[0] == 7; break;
        case 'h': case 'l':
            if (n[0] == 25) cursor_ = final == 'h';
            break;
        default: break;
    }
    line_ = std::clamp(line_, 0, kLines - 1), column_ = std::clamp(column_, 0, kColumns - 1);
    draw_cell(column_, line_, cursor_);
}

// ---- The pointer and the picture ----------------------------------------------

void Screen::move_pointer(int right, int up) {
    pointer_x_ = std::clamp(pointer_x_ + right, 0, kWidth - 1), pointer_y_ = std::clamp(pointer_y_ - up, 0, kHeight - 1);
    ++version_;
}

void Screen::show_pointer(bool shown) {
    pointer_ = shown;
    ++version_;
}

bool Screen::cursor_position(int& x, int& y) const {
    x = pointer_x_, y = pointer_y_;
    return pointer_;
}

bool Screen::render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const {
    argb = pixels_;
    width = kWidth, height = kHeight;
    if (!pointer_) return true;
    int y = pointer_y_;
    for (const std::string_view row : kPointer) {
        for (int i = 0; i < static_cast<int>(row.size()); ++i)
            if (row[static_cast<std::size_t>(i)] != ' ' && pointer_x_ + i < kWidth && y < kHeight)
                argb[static_cast<std::size_t>(y * kWidth + pointer_x_ + i)] = row[static_cast<std::size_t>(i)] == '#' ? 0xFFFFFFFFu : 0xFFD02060u;
        ++y;
    }
    return true;
}

}  // namespace sg::firmware
