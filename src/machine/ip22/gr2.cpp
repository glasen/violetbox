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
// GR2 board: register decode and display (see gr2.h).
#include "machine/ip22/gr2.h"

#include <algorithm>

#include "core/worker_pool.h"

namespace vb::ip22 {

namespace {

constexpr int kW = Gr2Raster::kWidth, kH = Gr2Raster::kHeight;

// The board's address map.
constexpr u32 kShared = 0x00000, kSharedEnd = 0x20000, kFifo = 0x40000, kFifoEnd = 0x60000, kHqCode = 0x60000,
              kHqCodeEnd = 0x68000, kGeRam = 0x68000, kGeRamEnd = 0x6A000, kHqRegs = 0x6A000, kHqRegsEnd = 0x6A104,
              kFin3Port = 0x6B000, kBoardVersion = 0x6C000, kVc1 = 0x6C040, kVc1End = 0x6C060, kDac = 0x6C0A0,
              kXmap = 0x6C100, kXmapAll = 0x6C1A0, kAb1 = 0x6C1C0, kAb1End = 0x6C1E0, kRe3 = 0x6C200, kRe3End = 0x6C300,
              kRe3Data = 0x6C600;

// HQ2 registers.
constexpr u32 kHqVersion = 0x40, kHqFin1 = 0x48, kHqFin2 = 0x4C, kHqLoadGe = 0x64, kHqDma = 0x68, kHqOwnPc = 0x6C, kHqGePc = 0x70,
              kHqUnstall = 0x78, kHqSignature = 0x7C, kHqFin3 = 0x100;
constexpr u32 kHqRevision = 2, kHqRoom = 1u << 13;  // the FIFO is below its low water mark
constexpr u32 kGeLoadMask = 0x03DFFFFF;
constexpr unsigned kGeStage = 0xF8, kGeBank = 0xFD, kGeRevision = 1;

// VC1 ports, registers and SYSCTL bits.
enum : u32 { kVcRegs = 0, kVcCommand = 4, kVcSram = 8, kVcTest = 12, kVcLow = 16, kVcHigh = 20, kVcControl = 24 };
constexpr unsigned kVideoTable = 0x00, kCursorGlyph = 0x20, kCursorX = 0x22, kCursorY = 0x24, kCursorMode = 0x26, kDidTable = 0x40;
constexpr u8 kCursorOn = 0x30, kCrosshair = 3;  // (3: lines across the whole screen that meet at the cursor's position)

// XMAP5 ports.
enum : u32 { kXmMisc = 0, kXmMode = 4, kXmClut = 8, kXmLow = 16, kXmHigh = 20, kXmStatus = 28 };

}  // namespace

Gr2::Gr2(Scheduler& scheduler, double cpu_hz, Model model, bool threaded)
    : scheduler_(scheduler),
      cpu_hz_(cpu_hz),
      model_(model),
      fifo_(std::make_unique<CommandQueue>(
          [this](const u32* w, unsigned n) {
              for (const u32* const end = w + n; w != end; w += 2) {
                  const u32 index = (w[0] & ~kPair) / 4;
                  engine_.push(index, w[1]);
                  if (w[0] & kPair) engine_.push(index + 1, w[2]), ++w;
              }
          },
          threaded)),
      hq_microcode_(8192),
      ge_microcode_(0x10000),
      ge_ram_(256 * std::size_t{model.geometry_engines}),
      retrace_timer_(scheduler, [this] { retrace(); }),
      blank_end_timer_(scheduler, [this] {
          set_irq(kRetrace, false);
          set_irq(kVerticalStatus, false);
      }) {
    for (u32 page = 0; page < ports_.size(); ++page)
        ports_[page].tail = fifo_->tail(), ports_[page].header4 = page << 12, ports_[page].header8 = kPair | page << 12;
    retrace_timer_.schedule_in(static_cast<u64>(cpu_hz_ / 60));
}

bool Gr2::use_gpu(std::string& error) {
    fifo_->drain();
    return raster_.use_gpu(error);
}

void Gr2::reset() {
    fifo_->drain();
    raster_.reset();
    engine_.reset();
    host_ = {};
    hq_.fill(0);
    std::fill(hq_microcode_.begin(), hq_microcode_.end(), 0);
    std::fill(ge_microcode_.begin(), ge_microcode_.end(), std::array<u32, 5>{});
    std::fill(ge_ram_.begin(), ge_ram_.end(), 0);
    vc1_ = {};
    xmap_ = {};
    dac_ = {};
    ab1_ = 0;
    blank_end_timer_.cancel();
    set_irq(kRetrace, false);
    set_irq(kVerticalStatus, false);
    retrace_timer_.schedule_in(static_cast<u64>(cpu_hz_ / 60));
    ++display_version_;
    convert_all_ = true;
}

void Gr2::retrace() {
    ++frames_;
    set_irq(kRetrace, true);
    set_irq(kVerticalStatus, true);
    // 41 of the 1065 lines are blank.
    blank_end_timer_.schedule_in(static_cast<u64>(cpu_hz_ / 60 * 41 / 1065));
    retrace_timer_.schedule_in(static_cast<u64>(cpu_hz_ / 60));
}

// ---- register access --------------------------------------------------------------

// The chips take the value whatever the width and byte lanes.
bool Gr2::read(u32 offset, unsigned size, u64& value) {
    offset &= 0x3FFFFF;
    if (size == 8) {
        const u64 high = read_word(offset & ~7u);
        value = high << 32 | read_word((offset & ~7u) + 4);
        return true;
    }
    value = read_word(offset & ~3u);
    if (size < 4) value &= (1u << (8 * size)) - 1;
    return true;
}

bool Gr2::write(u32 offset, unsigned size, u64 value) {
    offset &= 0x3FFFFF;
    if (size == 8) {
        write_word(offset & ~7u, static_cast<u32>(value >> 32), false);
        write_word((offset & ~7u) + 4, static_cast<u32>(value), false);
        return true;
    }
    write_word(offset & ~3u, static_cast<u32>(value), size < 4);
    return true;
}

const StorePort* Gr2::store_port(u32 offset) const {
    static_assert(kFifoEnd - kFifo == std::tuple_size_v<decltype(ports_)> << 12);
    const u32 at = (offset & 0x3FFFFF) - kFifo;
    return at < kFifoEnd - kFifo ? &ports_[at >> 12] : nullptr;
}

u32 Gr2::read_word(u32 at) {
    if (at < kSharedEnd) {
        fifo_->drain();
        return host_.shared[at / 4];
    }
    if (at >= kHqCode && at < kHqCodeEnd) return hq_microcode_[(at - kHqCode) / 4];
    if (at >= kGeRam && at < kGeRamEnd) {
        const u32 word = (at - kGeRam) / 4;
        if (word >= ge_ram_.size()) return 0;  // no engine there
        return word == kGeBank ? kGeRevision << 5 | (ge_ram_[word] & 0x1F) : ge_ram_[word];
    }
    if (at >= kHqRegs && at < kHqRegsEnd) return hq_read(at - kHqRegs);
    if (at == kFin3Port) {
        fifo_->drain();
        return host_.fin[Gr2Engine::kFin3];
    }
    if (at < kBoardVersion) return 0;
    if (at < kBoardVersion + 16) {
        // A plain 60 Hz monitor (0) and the board revision, inverted; then
        // depth buffer and 24 planes fitted, video board revision 1. Boards
        // before revision 4 (the Indigo's) spread that over three registers.
        const u32 reg = (at - kBoardVersion) / 4;
        static constexpr u32 kOldBoard[4] = {0, 0xF2, 0xF8, 0xC0};
        if (model_.board_revision < 4 && reg) return kOldBoard[reg];
        return reg == 0 ? ~model_.board_revision & 0xF : reg == 1 ? 0x3E : 0xFF;
    }
    if (at >= kVc1 && at < kVc1End) return vc1_.read(at & 0x1C);
    if (at >= kDac && at < kXmap) return dac_[(at - kDac) / 0x20].read(at & 0x1C);
    if (at >= kXmap && at < kAb1) return xmap_[at < kXmapAll ? (at - kXmap) / 0x20 : 0].read(at & 0x1C);
    if (at >= kAb1 && at < kAb1End) return ab1_;
    if (at >= kRe3 && at < kRe3End) {
        fifo_->drain();
        const unsigned reg = (at - kRe3) / 4;
        return reg == Gr2Raster::kRwData ? raster_.read_data() : raster_.reg(reg);
    }
    if (at != kRe3Data) return 0;  // (no flat panel adapter answers at 0x6C1E0)
    fifo_->drain();
    return raster_.read_data();
}

void Gr2::write_word(u32 at, u32 value, bool narrow) {
    if (at >= kFifo && at < kFifoEnd) return command(at - kFifo, value);
    if (at < kSharedEnd) {
        fifo_->drain();
        host_.shared[at / 4] = value;
    } else if (at >= kHqCode && at < kHqCodeEnd) {
        hq_microcode_[(at - kHqCode) / 4] = value;
    } else if (at >= kGeRam && at < kGeRamEnd) {
        if (const u32 word = (at - kGeRam) / 4; word < ge_ram_.size()) ge_ram_[word] = value;
    } else if (at >= kHqRegs && at < kHqRegsEnd) {
        hq_write(at - kHqRegs, value);
    } else if (at == kFin3Port) {
        fifo_->drain();
        host_.fin[Gr2Engine::kFin3] = value & 1;
    } else if (at >= kVc1 && at < kAb1 && !(at >= kVc1End && at < kDac)) {
        if (at < kVc1End) vc1_.write(at & 0x1C, value);
        else if (at < kXmap) dac_[(at - kDac) / 0x20].write(at & 0x1C, static_cast<u8>(value));
        else if (at < kXmapAll) xmap_[(at - kXmap) / 0x20].write(at & 0x1C, value, narrow);
        else
            for (Xmap5& x : xmap_) x.write(at & 0x1C, value, narrow);
        ++display_version_;
        convert_all_ = true;
    } else if (at >= kAb1 && at < kAb1End) {
        ab1_ = value;
    } else if (at >= kRe3 && at < kRe3End) {
        fifo_->drain();
        raster_.reg((at - kRe3) / 4, value);
    } else if (at == kRe3Data) {
        fifo_->drain();
        raster_.reg(Gr2Raster::kRwData, value);
    }
}

u32 Gr2::hq_read(u32 reg) {
    const auto& fin = host_.fin;
    if (reg == kHqVersion || reg == kHqFin1 || reg == kHqFin2 || reg == kHqFin3 || reg == kHqDma) fifo_->drain();
    switch (reg) {
        case kHqVersion:
            return kHqRevision << 23 | kHqRoom | (fin[0] ? 4u : 0) | (fin[1] ? 2u : 0) | (fin[2] ? 1u : 0);
        case kHqFin1: return fin[0];
        case kHqFin2: return fin[1];
        case kHqFin3: return fin[2];
        case kHqLoadGe: return hq_[reg / 4] & kGeLoadMask;
        case kHqDma: return host_.dma_taken < host_.dma_out.size() ? host_.dma_out[host_.dma_taken++] : 0;
        case kHqOwnPc: return kHqRevision << 16 | (hq_[kHqGePc / 4] & 0xFFFF);
        case kHqSignature: return 0xDEADBEEF;
        default: return hq_[reg / 4];
    }
}

void Gr2::hq_write(u32 reg, u32 value) {
    if (reg == kHqFin1 || reg == kHqFin2 || reg == kHqFin3) fifo_->drain();
    switch (reg) {
        case kHqFin1: host_.fin[0] = value; return;
        case kHqFin2: host_.fin[1] = value; return;
        case kHqFin3: host_.fin[2] = value; return;
        case kHqDma: command(Gr2Engine::kDmaData * 4, value); return;
        case kHqUnstall: command(Gr2Engine::kUnstall * 4, 0); return;
        case kHqLoadGe: {  // a geometry engine microword: 128 bits staged in the first one's memory, 32 here
            auto& w = ge_microcode_[hq_[kHqGePc / 4] & 0xFFFF];
            std::copy_n(ge_ram_.begin() + kGeStage, 4, w.begin());
            w[4] = value;
            break;
        }
        case kHqGePc: {
            value &= 0xFFFF;
            const auto& w = ge_microcode_[value];
            std::copy_n(w.begin(), 4, ge_ram_.begin() + kGeStage);
            hq_[kHqLoadGe / 4] = w[4];
            break;
        }
        default: break;
    }
    hq_[reg / 4] = value;
}

// ---- display chips ------------------------------------------------------------------

void Gr2::Vc1::write(u32 reg, u32 value) {
    switch (reg) {
        case kVcRegs:
            regs[address & 0xFF] = static_cast<u8>(value >> 8), regs[(address + 1) & 0xFF] = static_cast<u8>(value);
            address = static_cast<u16>(address + 2);
            break;
        case kVcCommand: command = static_cast<u8>(value); break;
        case kVcSram:
            sram[address] = static_cast<u8>(value >> 8), sram[(address + 1u) % kSram] = static_cast<u8>(value);
            address = static_cast<u16>(address + 2);
            break;
        case kVcLow: address = static_cast<u16>((address & 0xFF00) | (value & 0xFF)); break;
        case kVcHigh: address = static_cast<u16>((value & 0xFF) << 8 | (address & 0xFF)); break;
        case kVcControl: control = static_cast<u8>(value); break;
        default: break;
    }
}

u32 Gr2::Vc1::read(u32 reg) {
    switch (reg) {
        case kVcRegs: case kVcSram: {
            const u32 v = reg == kVcRegs ? reg16(address) : sram16(address);
            address = static_cast<u16>(address + 2);
            return v;
        }
        case kVcCommand: return command;
        case kVcTest: return 1;  // the revision
        case kVcLow: return address & 0xFF;
        case kVcHigh: return address >> 8;
        case kVcControl: return control;
        default: return 0;
    }
}

void Gr2::Xmap5::write(u32 reg, u32 value, bool narrow) {
    const u8 byte = static_cast<u8>(value);
    switch (reg) {
        case kXmMisc: misc[address & 7] = byte, ++address; break;
        case kXmMode: mode[(address >> 2) & 31] = value, address += 4; break;
        case kXmClut:  // an entry at once, or a byte for each colour
            if (!narrow) clut[address] = value >> 8, phase = 0, ++address;
            else if (phase < 2) staged[phase++] = byte;
            else clut[address] = u32{staged[0]} << 16 | u32{staged[1]} << 8 | byte, phase = 0, ++address;
            break;
        case kXmLow: address = (address & 0x1F00) | byte, phase = 0; break;
        case kXmHigh: address = (value & 0x1F) << 8 | (address & 0xFF), phase = 0; break;
        default: break;
    }
    address &= 0x1FFF;
}

u32 Gr2::Xmap5::read(u32 reg) {
    u32 v = 0;
    switch (reg) {
        case kXmMisc: v = misc[address & 7], ++address; break;
        case kXmMode: v = mode[(address >> 2) & 31], address += 4; break;
        case kXmClut:
            v = (clut[address] >> (16 - 8 * phase)) & 0xFF;
            if (++phase == 3) phase = 0, ++address;
            break;
        case kXmLow: return address & 0xFF;
        case kXmHigh: return address >> 8;
        case kXmStatus: return 2;  // idle, with room
        default: break;
    }
    address &= 0x1FFF;
    return v;
}

// A frame buffer word through a display ID's mode: 0x00RRGGBB.
u32 Gr2::Xmap5::map(u32 p, u32 m) const {
    const u32 aux = (p >> 24) & 0xF;
    if (const u32 popup = aux >> 2; popup && ((m >> 5) & 3)) return clut[0x1C00 + (m & 0x1F) * 16 + popup];
    const u32* const table = &clut[0x1C00 + ((m >> 9) & 0x1F) * 16];
    if (const u32 over = aux & (m >> 20) & 0xF) return table[over];
    const u32 kind = (m >> 24) & 7;  // 0, 1: 4 bits; 2, 3: 8; 4, 5: 12 (odd: the second buffer); 6, 7: 24
    const u32 depth = kind < 2 ? 4 : kind < 4 ? 8 : 12;
    const u32 v = (kind < 6 && (kind & 1) ? p >> depth : p) & ((1u << depth) - 1);
    // Underlay: the upper two planes, where the picture is 0. (IRIX clears
    // their bits in the mask above and sets this one.)
    if ((m & 0x100) && !(kind < 6 ? v : p & 0xFFFFFF)) return table[aux];
    switch ((m >> 16) & 3) {
        case 1: {  // direct colour
            if (kind >= 6) return (p & 0xFF) << 16 | (p & 0xFF00) | ((p >> 16) & 0xFF);
            if (kind >= 4) return ((v & 0xF0) << 12 | (v & 0xF) << 8 | v >> 8) * 0x11;
            const auto c = kind < 2 ? Gr2Raster::rgb121(v) : Gr2Raster::rgb332(v);
            return c[0] << 16 | c[1] << 8 | c[2];
        }
        case 3: return u32{misc[0]} << 16 | u32{misc[1]} << 8 | misc[2];  // blanked
        default: return clut[kind < 4 ? ((m >> 27) & 0x1F) * 256 + v : v];
    }
}

// How map() turns a display ID's pixels without overlay into colours.
Gr2::Plain Gr2::Xmap5::plain(u32 did) const {
    const u32 m = mode[did], kind = (m >> 24) & 7, how = (m >> 16) & 3;
    if ((m & 0x100) || how == 3) return {};
    const u32 depth = kind < 2 ? 4 : kind < 4 ? 8 : 12;
    Plain p{Plain::kOther, kind < 6 && (kind & 1) ? depth : 0, (1u << depth) - 1, nullptr};
    if (how == 1) p.kind = kind >= 6 ? Plain::kDirect24 : kind >= 4 ? Plain::kDirect12 : Plain::kOther;
    else p.kind = Plain::kIndex, p.table = &clut[kind < 4 ? ((m >> 27) & 0x1F) * 256 : 0];
    return p;
}

void Gr2::Bt457::write(u32 reg, u8 value) {
    switch (reg) {
        case 0: address = value; break;
        case 4: palette[address++] = value; break;
        case 8: control[address & 7] = value; break;  // 4: the read mask
        case 12: overlay[address++ & 3] = value; break;
        default: break;
    }
}

u32 Gr2::Bt457::read(u32 reg) {
    switch (reg) {
        case 0: return address;
        case 4: return palette[address++];
        case 8: return (address & 7) >= 4 ? control[address & 7] : 0;
        case 12: return overlay[address++ & 3];
        default: return 0;
    }
}

// ---- the picture ------------------------------------------------------------------------

// Two planes of 32 x 32, two 16-bit words a row.
u32 Gr2::cursor_pixel(int x, int y) const {
    const u32 at = vc1_.reg16(kCursorGlyph) + static_cast<u32>(y * 4 + (x >> 4) * 2), bit = static_cast<u32>(15 - (x & 15));
    return ((vc1_.sram16(at) >> bit) & 1) | ((vc1_.sram16(at + 128) >> bit) & 1) << 1;
}

bool Gr2::cursor_position(int& x, int& y) const {
    if ((vc1_.control & kCursorOn) != kCursorOn) return false;
    // The registers count from the start of the line and frame, except
    // across in IRIX's own video tables, which are elsewhere than the PROM's.
    x = static_cast<int>(vc1_.reg16(kCursorX)) - (vc1_.reg16(kVideoTable) == 0x800 ? 250 : 0);
    y = static_cast<int>(vc1_.reg16(kCursorY)) - 35;
    return true;
}

u32 Gr2::cursor_shape() const {
    u32 hash = 2166136261u;
    const u32 at = vc1_.reg16(kCursorGlyph);
    hash ^= vc1_.regs[kCursorMode];
    for (u32 k = 0; k < 256; ++k) hash = (hash ^ vc1_.sram[(at + k) % Vc1::kSram]) * 16777619u;
    return hash ? hash : 1;
}

// Row 0 is the top.
void Gr2::compose_row(int row, u32* out) const {
    const u32* const pixels = raster_.pixels(kH - 1 - row, kH - 1 - row).data() + static_cast<std::size_t>(kH - 1 - row) * kW;
    int cx = 0, cy = 0;
    const bool cursor_on = cursor_position(cx, cy), crosshair = cursor_on && vc1_.regs[kCursorMode] == kCrosshair;
    const bool cursor = cursor_on && !crosshair && row >= cy && row < cy + 32;

    // The line's display IDs: a count, then where each starts and which.
    const u32 table = vc1_.reg16(kDidTable);
    const u32 line = vc1_.sram16(table + 2 * static_cast<u32>(row));
    const u32 runs = table ? std::clamp(vc1_.sram16(line), 1u, 64u) : 1;
    const u8 *const red = dac_[0].palette.data(), *const green = dac_[1].palette.data(), *const blue = dac_[2].palette.data();
    const u32 red_mask = dac_[0].control[4], green_mask = dac_[1].control[4], blue_mask = dac_[2].control[4];
    u32 shades[3][16];  // of 4 bits a channel, on the screen
    for (u32 i = 0; i < 16; ++i) {
        const u32 level = i * 0x11;
        shades[0][i] = 0xFF000000u | u32{red[level & red_mask]} << 16;
        shades[1][i] = u32{green[level & green_mask]} << 8;
        shades[2][i] = blue[level & blue_mask];
    }
    auto entry = [&](u32 k) { return table ? vc1_.sram16(line + 2 + 2 * k) : 0; };
    int x = 0;
    for (u32 k = 0; k < runs && x < kW; ++k) {
        const u32 did = entry(k) & 0x1F;
        const int end = k + 1 < runs ? std::min(static_cast<int>((entry(k + 1) >> 5) & 0x7FF), kW) : kW;
        // Without a cursor and overlay most pixels need one look-up or none,
        // depending on the display ID alone.
        std::array<Plain, 5> plain;
        for (unsigned k2 = 0; k2 < 5; ++k2) plain[k2] = xmap_[k2].plain(did);
        const bool alike = std::all_of(plain.begin() + 1, plain.end(), [&](const Plain& p) { return p.kind == plain[0].kind && p.shift == plain[0].shift; });
        // True colour, for as long as there is no overlay and no cursor.
        while (alike && plain[0].kind >= Plain::kDirect12 && x < end) {
            const int stop = std::min(x + 64, end);
            u32 over = cursor && x < cx + 32 && stop > cx ? 1u << 24 : 0;
            for (int i = x; i < stop; ++i) over |= pixels[i];
            if (over & 0x0F000000u) break;
            if (plain[0].kind == Plain::kDirect24) {
                for (; x < stop; ++x) {
                    const u32 p = pixels[x];
                    out[x] = 0xFF000000u | u32{red[p & red_mask]} << 16 | u32{green[(p >> 8) & green_mask]} << 8 | blue[(p >> 16) & blue_mask];
                }
            } else {
                for (const u32 shift = plain[0].shift; x < stop; ++x) {
                    const u32 p = pixels[x] >> shift;
                    out[x] = shades[0][(p >> 4) & 0xF] | shades[1][p & 0xF] | shades[2][(p >> 8) & 0xF];
                }
            }
        }
        unsigned chip = static_cast<unsigned>(x % 5);
        for (; x < end; ++x, chip = chip == 4 ? 0 : chip + 1) {
            const Xmap5& map = xmap_[chip];
            const Plain& how = plain[chip];
            const u32 p = pixels[x];
            u32 c = 0;
            const u32 shape = cursor && x >= cx && x < cx + 32 ? cursor_pixel(x - cx, row - cy) : 0;
            if (shape) {
                c = map.clut[0x1C00 + shape];
            } else if ((p & 0x0F000000u) || how.kind == Plain::kOther) {
                c = map.map(p, map.mode[did]);
            } else if (how.kind == Plain::kDirect24) {
                c = (p & 0xFF) << 16 | (p & 0xFF00) | ((p >> 16) & 0xFF);
            } else {
                const u32 v = (p >> how.shift) & how.mask;
                c = how.kind == Plain::kIndex ? how.table[v] : ((v & 0xF0) << 12 | (v & 0xF) << 8 | v >> 8) * 0x11;
            }
            out[x] = 0xFF000000u | u32{red[(c >> 16) & red_mask]} << 16 | u32{green[(c >> 8) & green_mask]} << 8 | blue[c & blue_mask];
        }
    }
    if (crosshair)
        for (x = row == cy ? 0 : std::max(cx, 0); x < (row == cy ? kW : std::min(cx + 1, kW)); ++x) {
            const u32 c = xmap_[static_cast<unsigned>(x % 5)].clut[0x1C01];
            out[x] = 0xFF000000u | u32{red[(c >> 16) & red_mask]} << 16 | u32{green[(c >> 8) & green_mask]} << 8 | blue[c & blue_mask];
        }
}

bool Gr2::render(std::vector<u32>& argb, unsigned& width, unsigned& height) {
    fifo_->drain();
    constexpr std::size_t size = static_cast<std::size_t>(kW) * kH;
    const bool all = convert_all_ || argb.size() != size;
    argb.resize(size);
    width = kW, height = kH;
    if (!all && !raster_.written()) return true;
    auto& rows = raster_.written_rows();
    const auto compose = [&](unsigned first, unsigned last) {
        for (unsigned row = first; row < last; ++row) {
            u8& drawn = rows[kH - 1 - row];
            if (all || drawn) compose_row(static_cast<int>(row), argb.data() + std::size_t{row} * kW);
            drawn = 0;
        }
    };
    raster_.pixels();  // (from the graphics card, before the threads ask for it)
    // (A cursor's or a line of text's rows are not worth waking threads for.)
    if (all || std::count(rows.begin(), rows.end(), u8{1}) >= 64) WorkerPool::shared().run(kH, compose);
    else compose(0, kH);
    raster_.written() = false;
    convert_all_ = false;
    return true;
}

bool Gr2::render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const {
    fifo_->drain();
    argb.resize(static_cast<std::size_t>(kW) * kH);
    width = kW, height = kH;
    for (int row = 0; row < kH; ++row) compose_row(row, argb.data() + static_cast<std::size_t>(row) * kW);
    return true;
}

}  // namespace vb::ip22
