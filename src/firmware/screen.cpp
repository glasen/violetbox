// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/screen.h"

#include <algorithm>
#include <cstdlib>

#include "firmware/font.h"
#include "firmware/shape.h"

namespace sg::firmware {

namespace {

constexpr u32 kInk = 0xFF1C1633, kText = 0xFFF4F1FA, kPaper = 0xFF484556;
constexpr u32 kFace = 0xFFC9C7D0, kLight = 0xFFF3F2F7, kShade = 0xFF86838F, kChosen = 0xFFDCD0F7;
constexpr u32 kViolet = 0xFF6A4FB0, kSilver = 0xFFDFE3EC, kGreen = 0xFF2E9E57, kRed = 0xFFC03A3A, kYellow = 0xFFE3B64C;
constexpr int kIconSize = 40;
constexpr int kMargin = 12;
constexpr Screen::Box kWindow{(Screen::kWidth - Screen::kColumns * kFontWidth) / 2 - kMargin, (Screen::kHeight - Screen::kLines * kFontHeight) / 2 - kMargin,
                              Screen::kColumns * kFontWidth + 2 * kMargin, Screen::kLines * kFontHeight + 2 * kMargin};

// The arrow: # its line, . its inside.
constexpr const char* kPointer[] = {"#", "##", "#.#", "#..#", "#...#", "#....#", "#.....#", "#......#", "#.......#", "#........#", "#.....#####",
                                    "#..#..#", "#.# #..#", "##  #..#", "#    #..#", "     #..#", "      ##"};

// "violet" and "box" in even strokes and full circles, the left end of the line
// they stand on at (x, y). The letters stand close, as in a word: a stroke's width
// between a bar and a circle, less beside round and slanted ones.
void draw_name(Shape& violet, Shape& box, float x, float y) {
    constexpr float kStroke = 9, kRadius = 30, kLow = 2 * kRadius, kTall = 90;
    const auto bar = [&](Shape& s, float height) { s.box(x, y - height, kStroke, height); };
    const auto circle = [&](Shape& s) { s.ring(x + kRadius, y - kRadius, kRadius, kStroke), x += kLow; };
    violet.polygon({{x, y - kLow}, {x + 10, y - kLow}, {x + 27, y - 12}, {x + 44, y - kLow}, {x + 54, y - kLow}, {x + 32, y}, {x + 22, y}});
    x += 54 + 7;
    bar(violet, kLow), violet.disc(x + kStroke / 2, y - 79, 6.5f);
    x += kStroke + 10;
    circle(violet), x += 10;
    bar(violet, kTall), x += kStroke + 10;
    violet.arc(x + kRadius, y - kRadius, kRadius, kStroke, 130, 450).box(x + 4, y - kRadius - 4, kLow - 4.3f, 8);
    x += kLow + 4 + 9;
    violet.box(x, y - kTall, kStroke, kTall - 20).arc(x + 20, y - 20, 20, kStroke, 180, 270).box(x + 20, y - kStroke, 8, kStroke).box(x - 9, y - kLow, 37, 8);
    x += 28 + 9;
    bar(box, kTall), circle(box), x += 6;
    circle(box), x += 2;
    box.polygon({{x, y - kLow}, {x + 11.5f, y - kLow}, {x + 54, y}, {x + 42.5f, y}}).polygon({{x + 42.5f, y - kLow}, {x + 54, y - kLow}, {x + 11.5f, y}, {x, y}});
}

}  // namespace

Screen::Screen() : pixels_(static_cast<std::size_t>(kWidth) * kHeight), cells_(static_cast<std::size_t>(kColumns) * kLines) { clear(); }

void Screen::fill(const Box& b, u32 colour) {
    for (int y = std::max(b.y, 0); y < std::min(b.y + b.h, kHeight); ++y)
        std::fill_n(pixels_.begin() + y * kWidth + b.x, b.w, colour);
    ++version_;
}

void Screen::text(int x, int y, const std::string& s, int size) {
    // The background is light above and dark below.
    Shape().text(static_cast<float>(x), static_cast<float>(y), s, static_cast<float>(size)).draw(pixels_, kWidth, kHeight, y < kHeight * 3 / 4 ? kInk : kText);
    ++version_;
}

void Screen::clear() {
    for (int y = 0; y < kHeight; ++y) {
        // From light blue to violet, as the SGI PROMs have it.
        const auto between = [&](int top, int bottom) { return static_cast<u32>(top + (bottom - top) * y / (kHeight - 1)); };
        fill({0, y, kWidth, 1}, 0xFF000000u | between(175, 95) << 16 | between(209, 95) << 8 | between(254, 143));
    }
}

void Screen::heading(const std::string& machine, const std::string& parts) {
    // The icon is a cube (graphics/icon.svg), here a hexagon with two of the faces on it. It
    // stands on the letters' line, its sides as high as the low letters.
    const auto draw = [this](const Shape& s, u32 colour) { s.draw(pixels_, kWidth, kHeight, colour); };
    constexpr float kLeft = 140, kMiddle = 177, kRight = 214, kTop = 55.3f, kSides = 76, kFront = 96.7f, kFeet = 117.4f, kBottom = 138.1f;
    draw(Shape().polygon({{kMiddle, kTop}, {kRight, kSides}, {kRight, kFeet}, {kMiddle, kBottom}, {kLeft, kFeet}, {kLeft, kSides}}), 0xFF8A4FD3);
    draw(Shape().polygon({{kMiddle, kTop}, {kRight, kSides}, {kMiddle, kFront}, {kLeft, kSides}}), 0xFFC9A7F5);
    draw(Shape().polygon({{kRight, kSides}, {kRight, kFeet}, {kMiddle, kBottom}, {kMiddle, kFront}}), 0xFF5B2A9D);
    Shape violet, box;
    draw_name(violet, box, 234, 136);
    draw(violet, 0xFF2E1558), draw(box, 0xFF7A3FC8);
    text(139, 184, machine, 28);
    text(139, 214, parts, 20);
}

// A box with light from the upper left on its edges.
void Screen::raise(const Box& b, u32 face, bool sunken) {
    constexpr int kEdge = 3;
    fill(b, sunken ? kLight : kShade);
    for (int i = 0; i < kEdge; ++i) {
        fill({b.x, b.y + i, b.w - i, 1}, sunken ? kShade : kLight);
        fill({b.x + i, b.y, 1, b.h - i}, sunken ? kShade : kLight);
    }
    fill({b.x + kEdge, b.y + kEdge, b.w - 2 * kEdge, b.h - 2 * kEdge}, face);
}

void Screen::button(const Box& b, Icon icon, const std::string& label, bool chosen) {
    constexpr int kSize = 26, kBefore = 76, kAfter = 20;
    fill({b.x - 2, b.y - 2, b.w + 4, b.h + 4}, chosen ? kViolet : kInk);
    raise(b, chosen ? kChosen : kFace);
    draw_icon(icon, b.x + 18, b.y + (b.h - kIconSize) / 2);
    std::string shown = label;
    for (std::size_t n = label.size(); n > 0 && Shape::text_width(shown, kSize) > static_cast<float>(b.w - kBefore - kAfter);) shown = label.substr(0, --n) + "...";
    Shape().text(static_cast<float>(b.x + kBefore), static_cast<float>(b.y + b.h / 2 + 9), shown, kSize).draw(pixels_, kWidth, kHeight, kInk);
}

void Screen::draw_icon(Icon icon, int left, int top) {
    const float x = static_cast<float>(left), y = static_cast<float>(top);
    const auto draw = [this](const Shape& s, u32 colour) { s.draw(pixels_, kWidth, kHeight, colour); };
    const auto cd = [&] {
        draw(Shape().disc(x + 20, y + 20, 19).disc(x + 20, y + 20, 3, true), kInk);
        draw(Shape().ring(x + 20, y + 20, 17.5f, 10.5f), kSilver);
        draw(Shape().arc(x + 20, y + 20, 17.5f, 10.5f, 25, 60).arc(x + 20, y + 20, 17.5f, 10.5f, 205, 240), kViolet);
        draw(Shape().ring(x + 20, y + 20, 7, 3), kLight);
    };
    const auto display = [&](u32 inside) {
        draw(Shape().box(x + 1, y + 3, 38, 28).box(x + 15, y + 31, 10, 4).box(x + 9, y + 35, 22, 3), kInk);
        draw(Shape().box(x + 4, y + 6, 32, 22), inside);
    };
    switch (icon) {
        case Icon::Start:
            display(kSilver);
            draw(Shape().polygon({{x + 14, y + 8}, {x + 28, y + 17}, {x + 14, y + 26}}), kGreen);
            break;
        case Icon::Install:
            cd();
            draw(Shape().polygon({{x + 27, y + 14}, {x + 37, y + 14}, {x + 37, y + 26}, {x + 43, y + 26}, {x + 32, y + 41}, {x + 21, y + 26}, {x + 27, y + 26}}), kInk);
            draw(Shape().polygon({{x + 29, y + 16}, {x + 35, y + 16}, {x + 35, y + 28}, {x + 39, y + 28}, {x + 32, y + 38}, {x + 25, y + 28}, {x + 29, y + 28}}), kGreen);
            break;
        case Icon::Monitor:
            display(kPaper);
            draw(Shape().polygon({{x + 8, y + 10}, {x + 11, y + 10}, {x + 18, y + 17}, {x + 11, y + 24}, {x + 8, y + 24}, {x + 14, y + 17}}).box(x + 20, y + 22, 11, 2.5f), kText);
            break;
        case Icon::Restart:
            draw(Shape().arc(x + 20, y + 20, 17, 6, 90, 400), kViolet);
            draw(Shape().polygon({{x + 35, y + 2}, {x + 39, y + 18}, {x + 23, y + 16}}), kViolet);
            break;
        case Icon::Off:
            draw(Shape().arc(x + 20, y + 21, 17, 5, 35, 325).box(x + 17.5f, y + 1, 5, 19), kRed);
            break;
        case Icon::Cd: cd(); break;
        case Icon::Folder:
            draw(Shape().polygon({{x + 1, y + 6}, {x + 16, y + 6}, {x + 20, y + 11}, {x + 39, y + 11}, {x + 39, y + 35}, {x + 1, y + 35}}), kInk);
            draw(Shape().box(x + 3, y + 13, 34, 20).box(x + 3, y + 8, 12, 5), kYellow);
            draw(Shape().box(x + 3, y + 13, 34, 2), kLight);
            break;
        case Icon::Back:
            draw(Shape().polygon({{x + 2, y + 20}, {x + 19, y + 5}, {x + 19, y + 14}, {x + 38, y + 14}, {x + 38, y + 26}, {x + 19, y + 26}, {x + 19, y + 35}}), kViolet);
            break;
        case Icon::Menu:
            for (float line : {8.0f, 18.0f, 28.0f}) draw(Shape().box(x + 3, y + line, 5, 5).box(x + 12, y + line, 25, 5), kInk);
            break;
    }
}

// ---- The text window --------------------------------------------------------

void Screen::open_window() {
    std::fill(cells_.begin(), cells_.end(), Cell{});
    column_ = line_ = 0;
    inverse_ = in_escape_ = false;
    cursor_ = true;
    clear();
    constexpr int kFrame = 16;
    const Box frame{kWindow.x - kFrame, kWindow.y - kFrame, kWindow.w + 2 * kFrame, kWindow.h + 2 * kFrame};
    fill({frame.x - 2, frame.y - 2, frame.w + 4, frame.h + 4}, kInk);
    raise(frame, kFace);
    raise(kWindow, kPaper, true);
    draw_window();
}

void Screen::draw_window() {
    fill({kWindow.x + 3, kWindow.y + 3, kWindow.w - 6, kWindow.h - 6}, kPaper);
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
    if (cell.c == ' ') return;
    for (int row = 0; row < kFontHeight; ++row)
        for (int i = 0; i < kFontWidth; ++i)
            if (kFont[cell.c - 32][row] >> (kFontWidth - 1 - i) & 1) pixels_[static_cast<std::size_t>((y + row) * kWidth + x + i)] = inverse ? kPaper : kText;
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
