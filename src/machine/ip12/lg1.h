// SPDX-License-Identifier: GPL-2.0-or-later
// LG1, the Indigo's "Entry" graphics: 8 bitplanes of 1024 x 768 without
// geometry engine or Z buffer. Three chips do the work: the REX draws (runs of
// pixels, blocks, lines, copies), the VC1 makes the picture's timing, the
// windows' display modes and the cursor, a Bt479 holds four palettes of 256
// colours.
#pragma once

#include <array>
#include <vector>

#include "core/scheduler.h"
#include "core/types.h"
#include "machine/ip22/gfx_board.h"

namespace vb::ip12 {

class Lg1 final : public ip22::GfxBoard {
public:
    // The space of four boards, of which the third is this one. SGI's PROM and IRIX
    // look for the others without expecting a bus error: there, all is 0.
    static constexpr u32 kBase = 0x1F3E0000, kSize = 0x20000, kBoard = 0x10000, kBoardSize = 0x8000;
    static constexpr unsigned kWidth = 1024, kHeight = 768, kLines = 1024;  // the memory has some lines more than the screen
    enum Irq : unsigned { kRetrace };

    Lg1(Scheduler& scheduler, double cpu_hz);

    const char* name() const override { return "lg1"; }
    bool read(u32 offset, unsigned size, u64& value) override;
    bool write(u32 offset, unsigned size, u64 value) override;

    void reset() override;
    // As the PROM leaves the board: a picture of one display mode, all black.
    void start_picture();

    u64 display_version() const override { return display_version_; }
    bool render(std::vector<u32>& argb, unsigned& width, unsigned& height) override;
    bool render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const override;
    bool cursor_position(int& x, int& y) const override;
    u32 cursor_shape() const override;
    u64 frames() const override { return frames_; }
    u64 pixels_drawn() const override { return pixels_drawn_; }

private:
    // --- REX ---
    // These registers the REX has twice: as written for the next command, and
    // as the current one works with them. A command takes over the next ones
    // but for what it is told to continue.
    struct Working {
        u32 x = 0, y = 0;  // 12 bits and 15 of fraction
        u32 xsave = 0;     // where a block's lines start
        std::array<u32, 3> color{};  // red (or the colour index), green, blue: 9 bits and 11 of fraction
        u32 zpattern = 0, lspattern = 0, lsmode = 0;
        u32 rwaux1 = 0;    // the host's pixels
    };
    // What a command does with its pixels, found out once per command.
    struct Draw;

    u32 read_rex(unsigned reg) const;
    void write_rex(unsigned reg, u32 value);
    void go();
    void take_over();
    Draw prepare() const;
    void draw_run(Draw& d);
    void draw_line(Draw& d);
    void draw_pixel(Draw& d, int sx, int sy, unsigned number);
    bool draw_plain_run(const Draw& d, int sx, int sy, int step, unsigned count);
    void load_pixels(const Draw& d);
    bool passes(const Draw& d, int sx, int sy) const;
    bool stipple(bool& background) const;
    void advance(bool line_pattern);
    u8 color(const Draw& d, int sx, int sy, unsigned number) const;
    u8 source(const Draw& d, int sx, int sy) const;
    u8 stored(const Draw& d, std::size_t at) const;

    // --- configuration registers, VC1 and Bt479 ---
    u32 read_config(unsigned reg) const;
    void write_config(unsigned reg, u32 value);
    void transfer_config(unsigned reg, bool write);
    u8 vc1_read();
    void vc1_write(u8 value);
    u8 dac_read();
    void dac_write(u8 value);

    unsigned sram16(unsigned at) const { return static_cast<unsigned>(sram_[at & 0x7FFF] << 8 | sram_[(at + 1) & 0x7FFF]); }
    unsigned vc1_reg16(unsigned at) const { return static_cast<unsigned>(vc1_regs_[at] << 8 | vc1_regs_[at + 1]); }
    void changed_all() { all_changed_ = true, ++display_version_; }
    void changed_line(int sy) { line_changed_[static_cast<unsigned>(sy)] = 1, ++display_version_; }
    void render_line(unsigned y, unsigned table, u32* out) const;
    std::vector<u16> line_tables() const;
    void retrace();

    Scheduler& scheduler_;
    Timer retrace_timer_;
    u64 frame_cycles_, frames_ = 0;

    std::vector<u8> pixels_, aux_;  // the colours; the overlay (bits 0-1) and the clip ID (2-3)

    Working next_, current_;
    u32 command_ = 0, aux1_ = 0, aux2_ = 0;
    u32 xend_ = 0, yend_ = 0;  // 12 bits and 11 of (ignored) fraction
    u32 minor_slope_ = 0, xymove_ = 0, colorback_ = 0, aweight_ = 0, rwmask_ = 0;
    std::array<u32, 3> slope_{};
    std::array<u32, 8> smask_{};  // four rectangles: right and left, bottom and top
    int x_step_ = 1, y_step_ = 1;  // directions, from the last start and end

    u32 config_mode_ = 0, xywin_ = 0;
    u8 config_select_ = 0, clock_latch_ = 0, dac_latch_ = 0, vc1_latch_ = 0;

    std::array<u8, 0x8000> sram_{};
    std::array<u8, 0x80> vc1_regs_{}, modes_{};
    u16 vc1_address_ = 0;
    u8 vc1_control_ = 0, vc1_first_byte_ = 0;

    std::array<u32, 1024> palette_{};
    std::array<u8, 0x100> dac_regs_{};
    std::array<u8, 3> dac_color_{};
    u8 dac_address_ = 0, dac_mask_ = 0xFF;
    unsigned dac_part_ = 0;

    u64 display_version_ = 1, pixels_drawn_ = 0;
    bool all_changed_ = true;
    std::vector<u8> line_changed_;
};

}  // namespace vb::ip12
