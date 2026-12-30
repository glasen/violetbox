// SPDX-License-Identifier: GPL-2.0-or-later
// The built-in PROM's picture. It is drawn here, not on the emulated graphics
// board, so it is the same with every board: the machine shows it in the
// board's place until a program changes something on the board.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/types.h"
#include "machine/machine.h"

namespace sg::firmware {

class Screen final : public Display {
public:
    static constexpr int kWidth = 1280, kHeight = 1024;
    static constexpr int kColumns = 80, kLines = 40;
    struct Box {
        int x = 0, y = 0, w = 0, h = 0;
        bool holds(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    };

    Screen();

    // The background; no window.
    void clear();
    // The program's icon and name, and below them the machine's and what is in it.
    void heading(const std::string& machine, const std::string& parts);
    enum class Icon { Start, Install, Monitor, Restart, Off, Cd, Folder, Back, Menu };
    void button(const Box& b, Icon icon, const std::string& label, bool chosen);
    // Text on the background in letters of `size` pixels, y at their feet.
    void text(int x, int y, const std::string& s, int size);

    // The text window: a terminal that knows the usual escape sequences.
    void open_window();
    void put(u8 c);
    char character(int column, int line) const { return cells_[static_cast<std::size_t>(line * kColumns + column)].c; }

    void move_pointer(int right, int up);
    void show_pointer(bool shown);
    int pointer_x() const { return pointer_x_; }
    int pointer_y() const { return pointer_y_; }

    // Display (versions far from those a board counts)
    u64 display_version() const override { return (u64{1} << 62) + version_; }
    bool render(std::vector<u32>& argb, unsigned& width, unsigned& height) override { return render_full(argb, width, height); }
    bool render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const override;
    bool cursor_position(int& x, int& y) const override;
    u32 cursor_shape() const override { return 1; }

private:
    struct Cell {
        char c = ' ';
        bool inverse = false;
    };
    void fill(const Box& b, u32 colour);
    void raise(const Box& b, u32 face, bool sunken = false);
    void draw_icon(Icon icon, int x, int y);
    void draw_cell(int column, int line, bool cursor);
    void draw_window();
    void escape(u8 final);
    void erase(int from, int to);

    std::vector<u32> pixels_;
    u64 version_ = 1;
    std::vector<Cell> cells_;
    int column_ = 0, line_ = 0;
    bool inverse_ = false, cursor_ = true;
    bool in_escape_ = false;
    std::string sequence_;  // after ESC
    bool pointer_ = false;
    int pointer_x_ = kWidth / 2, pointer_y_ = kHeight / 2;
};

}  // namespace sg::firmware
