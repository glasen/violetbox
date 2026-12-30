// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Newport XL24 graphics for the IP22 GFX slot: REX3 raster engine,
// RB2 frame buffer, the display control bus (DCB) with VC2 video timing and
// cursor, XMAP9 pixel-mode mapping, CMAP colour maps and the Bt445 RAMDAC.
//
// REX3 registers occupy 0x1F0F0000-0x1F0F1FFF; writing or reading a register
// through its +0x800 alias also executes the programmed primitive ("GO").
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "core/command_queue.h"
#include "core/scheduler.h"
#include "machine/ip22/gfx_board.h"
#include "mem/bus.h"

namespace vb::ip22 {

class Newport final : public GfxBoard {
public:
    struct Options {
        u8 monitor_id = 0xA;  // monitor sense: 0xA = 1280x1024 @ 60 Hz
        // Board revision, 0-7, read from CMAP0; -1 for the usual one (0).
        // Drivers choose timings and cursor offsets by it.
        int board_revision = -1;
        // The 8-bit XL: a third of the frame buffer memory, so 8 bitplanes
        // (4 + 4 double buffered) instead of 24. The overlay, popup and
        // window ID planes are the same.
        bool eight_bit = false;
        // Draw everything a pixel at a time: slow, for checking the rows.
        bool by_pixel = false;
    };

    // Frame buffer geometry: 1280 visible + 64 off-screen columns, 1024 rows.
    static constexpr int kPitch = 1344;
    static constexpr int kRows = 1024;

    // `threaded`: the REX3 draws beside the processor, on a thread of its own.
    Newport(Scheduler& scheduler, double cpu_hz, const Options& options, bool threaded = std::thread::hardware_concurrency() > 1);
    void reset() override;

    const char* name() const override { return "newport"; }
    bool read(u32 offset, unsigned size, u64& value) override;
    bool write(u32 offset, unsigned size, u64 value) override;

    // The slot as the board decodes it: REX3 at +0xF0000 (where read() and
    // write() take their offsets from), the rest answering without a fault.
    Device& slot_device() override { return slot_; }

    // Bumped by anything that can change the picture (frame buffer writes,
    // VC2, XMAP, CMAP, RAMDAC, TOPSCAN): a front end can skip render() while
    // it stays the same.
    u64 display_version() const override { return fifo_->drain(), display_version_ + drawn_version_; }
    // Scans out the visible screen as 0xAARRGGBB pixels. Returns false when
    // video timing is not running (no signal); width/height come from the
    // VC2 timing tables. `argb` should hold the previous call's picture: only
    // the lines that changed since then are converted again (all of them if
    // the size differs or the display set-up changed).
    bool render(std::vector<u32>& argb, unsigned& width, unsigned& height) override;
    // The same picture, converted from scratch the straightforward way
    // (screenshots; render() is checked against it).
    bool render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const override;
    u64 frames() const override { return frames_; }
    void set_real_speed(bool on) override;
    // Where the system has put the hardware cursor (the VC2 shows it there
    // from the next vertical retrace): the top left of its glyph in screen
    // coordinates. False while the cursor is off.
    bool cursor_position(int& x, int& y) const override;
    u32 cursor_shape() const override;
    // Pixels the REX3 has drawn (a measure of how busy the board is).
    u64 pixels_drawn() const override { return fifo_->drain(), pixels_drawn_; }
    // The two halves of the frame buffer: RGB/CI, and CID, PUP and overlay.
    const std::vector<u32>& pixel_planes() const { return fifo_->drain(), rgbci_; }
    const std::vector<u32>& aux_planes() const { return fifo_->drain(), cidaux_; }

private:
    class Slot final : public Device {
    public:
        explicit Slot(Newport& board) : board_(board) {}
        const char* name() const override { return "gfx-slot"; }
        bool read(u32 offset, unsigned size, u64& value) override;
        bool write(u32 offset, unsigned size, u64 value) override;
        bool read_is_pure(u32 offset, unsigned size) const override;
        const StorePort* store_port(u32 offset) const override;

    private:
        Newport& board_;
    };
    Slot slot_{*this};

    // ---- REX3 ----
    void write_now(u32 offset, unsigned size, u64 value);
    u32 rex3_read(u32 reg);
    void rex3_write(u32 reg, u32 value);
    void execute();
    void draw();
    void queue_work();
    u32 busy_status() const;
    double pixel_time() const;
    void do_setup();
    void draw_span_block(bool block);
    void line_setup(bool fractional);
    void advance_line_stipple();
    int stipple_length() const { return static_cast<int>((lsmode_ >> 24) & 0xF) + 17; }  // LSLENGTH
    void draw_line();
    void draw_aline();
    void scr2scr();
    void pixel_read();
    void write_x_start(u32 v) { xstart_ = v & 0x07FFFF80u, fetched_ = false; }
    void write_y_start(u32 v) { ystart_ = v & 0x07FFFF80u; }
    void write_x_end(u32 v) { xend_ = v & 0x07FFFF80u; }
    void write_y_end(u32 v) { yend_ = v & 0x07FFFF80u; }
    static int int_part(u32 v) { return static_cast<s16>(v >> 11); }
    void set_color_index(u32 v);
    u32 ci_index() const;  // the colour index COLORRED holds
    u32 ci_colour(int x, int y) const;  // that index rounded or dithered by its fraction

    u32 source_color(int x, int y);
    u32 host_color(u32* alpha = nullptr);
    u32 blend(u32 src, int px, int py) const;
    u32 default_color(u32 colour) const;
    u32 clear_color() const;
    u32 shaded_color(int x, int y) const;
    u32 reduce_rgb(u32 c, int x, int y) const;  // 8-8-8 to the stored depth
    u32 background_colour(int x, int y) const;  // COLORBACK for opaque patterns
    void iterate_shade();
    void reload_shade();
    void plot_source(int x, int y, u32 colour);
    void plot(int x, int y, u32 colour);
    bool clip(int x, int y, int& px, int& py) const;
    void store(int px, int py, u32 colour);
    // Spans, blocks, lines and copies whose pixels do not depend (but for the
    // logic op) on what they cover: what they share is worked out once.
    struct Paint;
    struct Runs {  // frame buffer columns [first, last], in order and apart
        int count = 0, py = 0;
        std::array<std::pair<int, int>, 4> run{};
    };
    struct Box {  // what clip() lets through, in window coordinates, and how those map to the frame buffer
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        int px = 0, py = 0, dy = 1;  // column = x + px, row = dy * y + py
        bool holds(int x, int y) const { return x >= x0 && x <= x1 && y >= y0 && y <= y1; }
    };
    bool clip_box(Box& box) const;  // false if it is not one rectangle
    Runs visible(int x, int dx, int n, int y, int& px) const;
    Paint paint() const;
    template <class Value> void paint_row(const Paint& p, int py, int first, int last, const u32* enable, Value value);
    bool pixels_stand_alone() const;
    void draw_row(const Paint& p, int x, int y, int dx, int n, u32 pattern, int length, bool opaque);
    template <unsigned Depth, bool Dither> void shade_row(const Paint& p, int x, int y, int dx, int px0, int first, int last, u32* value) const;
    void step_shade(int n);
    void draw_host_row(const Paint& p, int x, int y, int dx, int n, u32 pattern, int length, bool opaque);
    bool copy_row(const Paint& p, int x, int y, int dx, int n);
    void paint_pixel(const Paint& p, int px, int py, u32 laid_out);
    u32 fetch(int px, int py) const;  // raw pixel shifted for the current planes/depth/buffer
    unsigned src_shift() const;
    // The planes a write can change: WRMASK, of the planes fitted.
    u32 write_mask(bool rgb) const;

    // ---- DCB ----
    // DCBDATA accesses: the bytes of the CPU access, in address order and
    // limited to DCBMODE.DATAWIDTH, are transferred one by one.
    unsigned dcb_width(unsigned size) const;
    void dcb_write(unsigned size, u64 value);
    u64 dcb_read(u32 reg, unsigned size);
    void dcb_begin();
    bool dcb_stalled() const;
    void dcb_write_byte(unsigned addr, unsigned crs, u8 b);
    u8 dcb_read_byte(unsigned addr, unsigned crs);

    void vc2_write(unsigned crs, u8 b);
    u8 vc2_read(unsigned crs);
    void xmap_write(unsigned which, unsigned crs, u8 b);
    u8 xmap_read(unsigned which, unsigned crs);
    void cmap_write(unsigned which, unsigned crs, u8 b);
    u8 cmap_read(unsigned which, unsigned crs);
    void ramdac_reset();
    void ramdac_write(unsigned crs, u8 b);
    u8 ramdac_read(unsigned crs);

    // ---- Display ----
    // What the VC2's video timing table makes of the picture, worked out from
    // its channels (VC2 spec, video timing channels): the visible size, the
    // frame buffer column the first visible pixel shows, where cursor (0, 0)
    // falls relative to the screen, and the frame's lines for the line
    // counter. Recomputed when the VC2's registers or RAM change.
    struct VideoTiming {
        unsigned width = 0, height = 0;  // visible pixels and lines (0: no picture)
        int scan_column = 2;             // frame buffer column of screen column 0
        int cursor_x = 29, cursor_y = 31;  // the screen column/line of CURX/CURY 0, negated
        unsigned lines = 1065;           // lines in the frame
        unsigned counter_at_vint = 1054; // the line counter when the vertical interrupt comes
    };
    const VideoTiming& video_timing() const;
    bool screen_size(unsigned& width, unsigned& height) const {
        const VideoTiming& t = video_timing();
        width = t.width;
        height = t.height;
        return width > 0 && height > 0;
    }
    // Scan-out changes: a whole-picture change (timing, DID tables, cursor
    // glyph, maps, gamma) or just the lines the cursor covers.
    void picture_changed() {
        ++display_version_;
        full_redraw_ = true;
    }
    // Raw pixel value -> final colour for one XMAP mode, gamma included.
    struct ModeTable {
        u32 mode = ~0u;
        unsigned shift = 0;
        u32 mask = 0;
        bool direct = false;  // 24-bit RGB: a table for each channel, red first
        std::vector<u32> lut;
    };
    const ModeTable& mode_table(unsigned did);
    u32 special_colour(u32 mode, u32 pix, u32 aux, unsigned cursor) const;  // cursor, PUP, overlay, underlay or pixel
    bool aux_layer(u32 mode, bool pixel_nonzero, u32 aux, unsigned cursor, u32& addr) const;
    u32 aux_mask(u32 mode, bool& underlay) const;
    bool pixel_value_nonzero(u32 mode, u32 pix) const;
    u32 pixel_colour(u32 mode, u32 pix) const;
    unsigned cursor_pixel(int x, int y) const;
    void retrace();
    void set_vrint(bool level);

    Scheduler& scheduler_;
    double cpu_hz_;
    Options opts_;
    Timer retrace_timer_;
    u64 frames_ = 0;
    u64 pixels_drawn_ = 0;

    // REX3 state
    u32 drawmode0_ = 0, drawmode1_ = 0;
    u32 lsmode_ = 0, lspattern_ = 0, lspatsave_ = 0, zpattern_ = 0;
    u32 colorback_ = 0, colorvram_ = 0, alpharef_ = 0;
    u32 smask0x_ = 0, smask0y_ = 0;
    std::array<u32, 8> smask_{};  // SMASK1X..SMASK4Y
    u32 xstart_ = 0, ystart_ = 0, xend_ = 0, yend_ = 0;
    int xsave_ = 0, xmove_ = 0, ymove_ = 0;
    u32 bresd_ = 0, bress1_ = 0, bresoctinc1_ = 0, bresrndinc2_ = 0, brese1_ = 0, bress2_ = 0;
    u32 aweight0_ = 0, aweight1_ = 0;
    u32 colorred_ = 0, coloralpha_ = 0, colorgrn_ = 0, colorblue_ = 0;
    s32 curr_red_ = 0, curr_alpha_ = 0, curr_grn_ = 0, curr_blue_ = 0;
    u32 src_alpha_ = 0xFF;  // alpha of the pixel being drawn, for blending
    bool src_wide_ = false;  // and its colour is 8-8-8, to be blended then reduced
    u32 slopered_ = 0, slopealpha_ = 0, slopegrn_ = 0, slopeblue_ = 0;
    u32 wrmask_ = 0, colori_ = 0, colorx_ = 0;
    u64 hostrw_ = 0;
    bool fetched_ = false;  // HOSTRW has the pixels before the start position
    bool zfail_next_ = false, zfail_ = false;  // STEPZ: the next GO's first pixel fails the Z test
    bool fastclear_ = false;                   // the primitive running writes COLORVRAM (fast clear)
    u64 last_retrace_ = 0;                     // when the last vertical interrupt came
    int host_shift_ = 0;
    // At the real speed: when the chip will have done each of the last writes
    // (its queue holds 32), and all of them.
    bool real_speed_ = false;
    double work_ = 0;  // the time the write being carried out takes, ns
    std::array<u64, 32> done_at_{};
    unsigned written_ = 0;
    u64 busy_until_ = 0;
    u32 dcbmode_ = 0;
    unsigned dcb_crs_ = 0;  // the DCB's register select, stepped by ENCRSINC until DCBMODE is written
    u32 topscan_ = 0, xywin_ = 0, clipmode_ = 0, config_ = 0;
    bool vrint_ = false;
    u64 dcb_busy_until_ = 0;  // an access to an absent slave is waiting for its acknowledge

    // The cursor position and table pointers the VC2 scans out with: its
    // copies of the registers, taken during vertical retrace.
    struct Shown {
        u16 cursor_x = 0, cursor_y = 0, cursor_entry = 0, did_entry = 0;
    } shown_;
    void latch_shown();

    u64 display_version_ = 0;            // but for what was drawn:
    u64 drawn_version_ = 0;
    u64 vc2_version_ = 1;                // bumped by VC2 register and RAM writes
    mutable u64 timing_version_ = 0;     // vc2_version_ the cached video timing is for
    mutable VideoTiming timing_;
    bool full_redraw_ = true;
    u32 modes_changed_ = 0;  // DIDs whose display mode changed since the last render
    std::vector<u8> row_dirty_ = std::vector<u8>(kRows, 1);  // frame buffer rows written since the last render
    std::vector<std::pair<int, int>> cursor_rows_;          // screen lines [first, end) the cursor left or entered
    std::array<ModeTable, 32> mode_tables_{};                // per DID, rebuilt when its mode or the maps change
    std::vector<u32> rgbci_, cidaux_;

    // DCB slaves
    struct Vc2 {
        std::array<u16, 32> reg{};
        std::vector<u16> ram = std::vector<u16>(0x8000);
        unsigned index = 0;
        u8 data_hi = 0;
        bool ram_hi_pending = true;  // next RAM byte written is the high byte
        u8 ram_lo_latch = 0;
        u8 reg_lo_latch = 0;  // low byte of the register a CRS 1 read fetched
        bool ram_read_hi = true;
    } vc2_;
    struct Xmap {
        u8 config = 0, cursor_msb = 0, pup_msb = 0, mode_addr = 0;
        std::array<u32, 32> mode{};
        std::array<u8, 4> mode_bytes{};
        unsigned mode_count = 0;
    };
    std::array<Xmap, 2> xmap_;
    struct Cmap {
        std::vector<u32> palette = std::vector<u32>(8192);  // 0xRRGGBB
        u16 addr = 0;
        unsigned rgb = 0;  // byte position within an R,G,B triple
        u32 pending = 0;
        u8 command = 3, crs7 = 0;  // command: reset value 3
    };
    std::array<Cmap, 2> cmap_;
    // Bt445: the address register (CRS 0) selects within the group CRS
    // names; palette, overlay palette and cursor colour accesses (CRS 1, 3
    // and 7) go R, G, B and step the address, control registers do not.
    struct Ramdac {
        std::array<std::array<u8, 256>, 3> lut{};
        std::array<std::array<u8, 16>, 3> overlay{};
        std::array<std::array<u8, 4>, 3> cursor{};
        u8 addr = 0;
        unsigned rgb = 0;
        std::array<u8, 8> control{};    // CRS 2
        std::array<u8, 0x24> channel{};  // CRS 5
        std::array<u8, 16> config{};    // CRS 6
    } ramdac_;
    bool gamma_bypassed(u32 mode) const;

    // Accesses to the REX3 on their way to its thread: the offset and size,
    // then the value. The REX3 state, the frame buffer, row_dirty_,
    // drawn_version_ and pixels_drawn_ are that thread's until it is drained;
    // the display side (display_register()) never is.
    std::unique_ptr<CommandQueue> fifo_;
    std::array<StorePort, 2> ports_{};  // the pages of its registers
};

}  // namespace vb::ip22
