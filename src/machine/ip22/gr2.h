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
// SGI Express graphics (GR2): the XZ, Elan and Extreme boards of the Indigo2,
// the Indy's XZ and the Indigo's Elan. An HQ2 command engine hands work to two to eight GE7
// geometry engines and an RE3 raster engine; a VC1, five XMAP5s and three
// Bt457s make the picture of the frame buffer. Commands run to their end as
// they are written, so the board is never seen busy.
#pragma once

#include <array>
#include <memory>
#include <thread>
#include <vector>

#include "core/command_queue.h"
#include "core/scheduler.h"
#include "machine/ip22/gfx_board.h"
#include "machine/ip22/gr2_engine.h"
#include "machine/ip22/gr2_raster.h"

namespace vb::ip22 {

class Gr2 final : public GfxBoard {
public:
    struct Model {
        unsigned geometry_engines;
        u32 board_revision;
    };
    static constexpr Model kXz{2, 4}, kElan{4, 4}, kExtreme{8, 6};  // the Indy's XZ is an Elan
    static constexpr Model kIndigoElan{4, 3};

    // The board's interrupt lines, as set_irq() numbers them.
    enum Line : unsigned { kRetrace = 2, kVerticalStatus = 3 };  // the status: a level, high while blanked

    // `threaded`: the engines work beside the processor, on a thread of their own.
    Gr2(Scheduler& scheduler, double cpu_hz, Model model, bool threaded = std::thread::hardware_concurrency() > 1);

    const char* name() const override { return "gr2"; }
    bool read(u32 offset, unsigned size, u64& value) override;
    bool write(u32 offset, unsigned size, u64 value) override;

    // Draw GL's primitives on the host's graphics card from here on.
    bool use_gpu(std::string& error);
    void reset() override;
    u64 display_version() const override { return display_version_ + pixels_drawn(); }
    bool render(std::vector<u32>& argb, unsigned& width, unsigned& height) override;
    bool render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const override;
    u64 frames() const override { return frames_; }
    bool cursor_position(int& x, int& y) const override;
    u32 cursor_shape() const override;
    u64 pixels_drawn() const override {
        fifo_->drain();
        return raster_.pixels_drawn();
    }

    // For tests.
    const Gr2Raster& raster() const { return fifo_->drain(), raster_; }
    const Gr2Engine& engine() const { return fifo_->drain(), engine_; }

private:
    // Video controller: timing, cursor and display ID tables in its SRAM.
    struct Vc1 {
        static constexpr unsigned kSram = 0x10000;
        u16 address = 0;
        u8 control = 0, command = 0;
        std::array<u8, 256> regs{};
        std::vector<u8> sram = std::vector<u8>(kSram);

        void write(u32 reg, u32 value);
        u32 read(u32 reg);
        u32 reg16(unsigned a) const { return u32{regs[a & 0xFF]} << 8 | regs[(a + 1) & 0xFF]; }
        u32 sram16(u32 a) const { return u32{sram[a % kSram]} << 8 | sram[(a + 1) % kSram]; }
    };
    // What a display ID does to pixels without overlay.
    struct Plain {
        enum Kind { kOther, kIndex, kDirect12, kDirect24 } kind = kOther;
        u32 shift = 0, mask = 0;
        const u32* table = nullptr;
    };
    // Colour mapper: a mode for each display ID, and the colour map.
    struct Xmap5 {
        u32 address = 0, phase = 0;
        std::array<u8, 8> misc{};
        std::array<u32, 32> mode{};
        std::array<u8, 2> staged{};
        std::vector<u32> clut = std::vector<u32>(8192);  // 0x00RRGGBB

        void write(u32 reg, u32 value, bool narrow);
        u32 read(u32 reg);
        u32 map(u32 pixel, u32 mode_word) const;
        Plain plain(u32 did) const;
    };
    struct Bt457 {
        u8 address = 0;
        std::array<u8, 8> control{};
        std::array<u8, 256> palette{};
        std::array<u8, 4> overlay{};

        void write(u32 reg, u8 value);
        u32 read(u32 reg);
    };

    u32 read_word(u32 offset);
    void write_word(u32 offset, u32 value, bool narrow);
    u32 hq_read(u32 reg);
    const StorePort* store_port(u32 offset) const override;
    static constexpr u32 kPair = 0x80000000u;  // a doubleword: two commands
    void command(u32 at, u32 value) {  // at: bytes from the port's start
        u32* c = fifo_->claim();
        c[0] = at, c[1] = value;
        fifo_->add(2);
    }
    void hq_write(u32 reg, u32 value);
    void retrace();
    void compose_row(int row, u32* out) const;
    u32 cursor_pixel(int x, int y) const;

    Scheduler& scheduler_;
    double cpu_hz_;
    Model model_;
    Gr2Host host_;
    Gr2Raster raster_;
    Gr2Engine engine_{raster_, host_};
    // The engine's commands. The engine, the raster engine and what they
    // share with the host are its thread's until it is drained.
    std::unique_ptr<CommandQueue> fifo_;
    std::array<StorePort, 32> ports_{};  // the pages of the command port

    std::array<u32, 0x41> hq_{};      // HQ2 registers as written
    std::vector<u32> hq_microcode_;
    std::vector<std::array<u32, 5>> ge_microcode_;
    std::vector<u32> ge_ram_;         // the engines' windows of 256 words
    Vc1 vc1_;
    std::array<Xmap5, 5> xmap_;       // one for every fifth pixel
    std::array<Bt457, 3> dac_;        // red, green, blue
    u32 ab1_ = 0;

    Timer retrace_timer_, blank_end_timer_;
    u64 frames_ = 0;
    u64 display_version_ = 0;
    bool convert_all_ = true;  // for more than the rows drawn to
};

}  // namespace vb::ip22
