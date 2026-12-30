// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/screen.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "firmware/shape.h"

namespace sg::firmware {

namespace {

constexpr u32 kInk = 0xFF101014, kText = 0xFFF4F1FA, kPaper = 0xFF5C5C6A;
constexpr u32 kPanel = 0xFFD2D2D2, kFace = 0xFFAEAEAE, kChosen = 0xFFDEDEDE, kLight = 0xFFF0F0F0, kShade = 0xFF707070, kEdge = 0xFF303030;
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

void Screen::text(int x, int y, const std::string& s, const Face& face) {
    // The background is light above and dark below.
    label(x, y, s, face, y < kHeight * 3 / 4 ? kInk : kText);
}

void Screen::background(const Box& b) {
    for (int y = b.y; y < b.y + b.h; ++y) {
        // From light blue to violet, as the SGI PROMs have it.
        const auto between = [&](int top, int bottom) { return static_cast<u32>(top + (bottom - top) * y / (kHeight - 1)); };
        fill({b.x, y, b.w, 1}, 0xFF000000u | between(175, 95) << 16 | between(209, 95) << 8 | between(254, 143));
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
    text(140, 184, machine, kLabelFace);
    text(140, 210, parts, kSmallFace);
}

// A box with light from the upper left on its edges, inside a thin dark line.
void Screen::raise(const Box& b, u32 face, bool sunken) {
    constexpr int kWide = 2;
    if (!sunken) fill({b.x - 1, b.y - 1, b.w + 2, b.h + 2}, kEdge);
    fill(b, sunken ? kLight : kShade);
    for (int i = 0; i < kWide; ++i) {
        fill({b.x, b.y + i, b.w - i, 1}, sunken ? kShade : kLight);
        fill({b.x + i, b.y, 1, b.h - i}, sunken ? kShade : kLight);
    }
    fill({b.x + kWide, b.y + kWide, b.w - 2 * kWide, b.h - 2 * kWide}, face);
}

void Screen::label(int x, int y, const std::string& s, const Face& face, u32 colour) {
    for (char c : s) {
        const Letter* const l = face.letter(c);
        if (!l) continue;
        for (int row = 0; row < l->lines; ++row)
            for (u32 bits = face.rows[l->start + row], i = 0; bits; bits <<= 1, ++i) {
                const int to_x = x + l->left + static_cast<int>(i), to_y = y - l->top + row;
                if (bits >> 31 && to_x >= 0 && to_x < kWidth && to_y >= 0 && to_y < kHeight) pixels_[static_cast<std::size_t>(to_y * kWidth + to_x)] = colour;
            }
        x += l->advance;
    }
    ++version_;
}

void Screen::choice(const Box& b, Icon icon, const std::string& name, bool chosen) {
    constexpr int kBefore = kIconButton + 14;
    background(b);
    raise({b.x, b.y, kIconButton, kIconButton}, chosen ? kChosen : kFace);
    draw_icon(icon, b.x + (kIconButton - kIconSize) / 2, b.y + (kIconButton - kIconSize) / 2);
    std::string shown = name;
    for (std::size_t n = name.size(); n > 0 && kLabelFace.width(shown) > b.w - kBefore;) shown = name.substr(0, --n) + "...";
    label(b.x + kBefore, b.y + b.h / 2 + 9, shown, kLabelFace, chosen ? 0xFFFFFFFF : kInk);
}

void Screen::message(const Box& b, const std::string& s, const std::string& button) {
    constexpr int kSpace = 14, kHigh = 34, kPadding = 16;
    raise(b, kPanel);
    label(b.x + 24, b.y + 42, s, kLabelFace, kInk);
    const int wide = kSmallFace.width(button) + 2 * kPadding;
    const Box at{b.x + b.w - kSpace - wide, b.y + b.h - kSpace - kHigh, wide, kHigh};
    raise(at, kFace);
    label(at.x + kPadding, at.y + 23, button, kSmallFace, kInk);
}

// Small objects, lit from the upper left, with thin dark edges.
void Screen::draw_icon(Icon icon, int left, int top) {
    using Points = std::vector<Shape::Point>;
    using Paint = Shape::Paint;
    constexpr u32 kLine = 0xFF202028;
    const Shape::Point at{static_cast<float>(left), static_cast<float>(top)};
    const auto draw = [&](const Shape& s, const Paint& paint) { s.draw(pixels_, kWidth, kHeight, paint, at); };
    const auto solid = [&](const Points& p, const Paint& paint) { draw(Shape().stroke(p, 1.8f, true), kLine), draw(Shape().polygon(p), paint); };
    // A line with an edge
    const auto rod = [&](const Points& p, float width, const Paint& paint) { draw(Shape().stroke(p, width + 1.8f), kLine), draw(Shape().stroke(p, width), paint); };
    const auto cd = [&](float x, float y, float across, float down) {
        draw(Shape().oval(x, y, across + 0.9f, down + 0.9f), kLine);
        draw(Shape().oval(x, y, across, down), Paint(0xFFF4F6FA, {x - across, y - down}, 0xFF9AA0B0, {x + across, y + down}));
        // The light on it: colours in two wedges
        constexpr u32 kColours[] = {0xFFE88AC8, 0xFFB79CF0, 0xFF8FC4F4, 0xFF9CE8B8, 0xFFF2EC98};
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < 5; ++i) {
                const auto on = [&](int step) {
                    const float angle = (35.0f + 180.0f * static_cast<float>(side) + 12.0f * static_cast<float>(step)) * 3.14159265f / 180;
                    return Shape::Point{x + across * 0.94f * std::sin(angle), y - down * 0.94f * std::cos(angle)};
                };
                draw(Shape().polygon({{x, y}, on(i), on(i + 1)}), kColours[i]);
            }
        draw(Shape().oval(x, y, across * 0.36f, down * 0.36f), 0xFFD8DCE6);
        draw(Shape().oval(x, y, across * 0.17f, down * 0.17f), kLine);
    };
    switch (icon) {
        case Icon::Start: {
            // A green flag
            rod({{9, 37}, {9, 4}}, 2.2f, Paint(0xFFF0F0F0, {8, 0}, 0xFF808088, {10.5f, 0}));
            Points flag;
            const auto wave = [](float x) { return 2.2f * std::sin((x - 10) * 0.25f); };
            for (int x = 11; x <= 36; ++x) flag.push_back({static_cast<float>(x), 6 + wave(static_cast<float>(x))});
            for (int x = 36; x >= 11; --x) flag.push_back({static_cast<float>(x), 24 + wave(static_cast<float>(x))});
            solid(flag, Paint(0xFF58D070, {11, 0}, 0xFF1E8A3C, {23, 0}));
            Points fold;
            for (int x = 23; x <= 36; ++x) fold.push_back({static_cast<float>(x), 6 + wave(static_cast<float>(x))});
            for (int x = 36; x >= 23; --x) fold.push_back({static_cast<float>(x), 24 + wave(static_cast<float>(x))});
            draw(Shape().polygon(fold), Paint(0xFF1E8A3C, {23, 0}, 0xFF62D87A, {35, 0}));
            break;
        }
        case Icon::Install:
            // A CD on its way into an open box
            solid({{20, 14}, {36, 21}, {20, 28}, {4, 21}}, 0xFF3A2560);
            cd(20, 14, 12, 12);
            solid({{4, 21}, {20, 28}, {20, 39}, {4, 32}}, Paint(0xFFA477E0, {4, 21}, 0xFF7E4CC4, {20, 39}));
            solid({{36, 21}, {20, 28}, {20, 39}, {36, 32}}, Paint(0xFF6A3AAC, {20, 28}, 0xFF4A2385, {36, 32}));
            break;
        case Icon::Monitor:
            solid({{13, 31}, {27, 31}, {31, 37}, {9, 37}}, Paint(0xFFE0E0E0, {0, 31}, 0xFF909090, {0, 37}));
            solid({{3, 4}, {37, 4}, {37, 31}, {3, 31}}, Paint(0xFFF2F2F0, {3, 4}, 0xFFA0A0A0, {37, 31}));
            draw(Shape().box(6, 7, 28, 21), 0xFF606068);
            draw(Shape().box(7, 8, 27, 20), Paint(0xFF30304A, {7, 8}, 0xFF50506E, {34, 28}));
            draw(Shape().box(9, 11, 12, 1.5f).box(9, 14.5f, 18, 1.5f).box(9, 18, 9, 1.5f).box(9, 22.5f, 4, 1.5f), 0xFFE8E8F0);
            draw(Shape().box(14.5f, 21, 3, 4), 0xFF40E060);
            break;
        case Icon::Restart: {
            // Two arrows that follow each other
            const auto arrow = [&](float turn, u32 light, u32 dark) {
                const auto on = [&](float radius, float degrees) {
                    const float angle = (degrees + turn) * 3.14159265f / 180;
                    return Shape::Point{20 + radius * std::sin(angle), 20 - radius * std::cos(angle)};
                };
                Points p;
                for (int i = 0; i <= 24; ++i) p.push_back(on(16, -80 + 5.0f * static_cast<float>(i)));
                p.push_back(on(20, 40)), p.push_back(on(12.5f, 78)), p.push_back(on(5, 40));
                for (int i = 24; i >= 0; --i) p.push_back(on(9, -80 + 5.0f * static_cast<float>(i)));
                solid(p, Paint(light, {8, 4}, dark, {32, 36}));
            };
            arrow(0, 0xFFA8C8F8, 0xFF3560B0), arrow(180, 0xFF90B4EC, 0xFF284C96);
            break;
        }
        case Icon::Off:
            // A plug, pulled out
            rod({{20, 28}, {20, 32}, {18, 35}, {13, 36.5f}, {5, 36.5f}}, 2.4f, Paint(0xFF80808A, {0, 33}, 0xFF404048, {0, 38}));
            for (float x : {13.0f, 23.5f}) solid({{x, 3}, {x + 3.5f, 3}, {x + 3.5f, 13}, {x, 13}}, Paint(0xFFFFF0B0, {x, 0}, 0xFFB08830, {x + 3.5f, 0}));
            solid({{9, 12}, {31, 12}, {31, 20}, {26, 27}, {14, 27}, {9, 20}}, Paint(0xFFE86060, {9, 12}, 0xFF8E1C24, {31, 26}));
            draw(Shape().box(10, 13, 20, 1.5f), 0xFFF8A8A0);
            break;
        case Icon::Cd: cd(20, 20, 17.5f, 17.5f); break;
        case Icon::Folder:
            solid({{4, 9}, {7, 6}, {15, 6}, {18, 9}, {34, 9}, {34, 34}, {4, 34}}, Paint(0xFFD8A848, {4, 6}, 0xFFB08028, {34, 34}));
            solid({{8, 11}, {31, 11}, {31, 30}, {8, 30}}, Paint(0xFFFFFFFF, {8, 11}, 0xFFD8D8E0, {31, 30}));
            solid({{9, 17}, {39, 17}, {34, 35}, {4, 35}}, Paint(0xFFFFE498, {9, 17}, 0xFFD8A43C, {34, 35}));
            break;
        case Icon::Back:
            solid({{3, 20}, {19, 5}, {19, 13}, {37, 13}, {37, 27}, {19, 27}, {19, 35}}, Paint(0xFFA8C8F8, {10, 8}, 0xFF3560B0, {26, 34}));
            draw(Shape().stroke({{5, 19.5f}, {17.8f, 7.5f}, {17.8f, 14.2f}, {36, 14.2f}}, 1), 0xFFDCE8FC);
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
    raise(frame, kPanel);
    raise(kWindow, kPaper, true);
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
