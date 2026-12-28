// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice.h"

#include <algorithm>
#include <cstdio>

namespace sg::ip19 {

namespace {
// Registers of the FCG that do something here.
constexpr u32 kSequence = 0x8010, kOdmaCount = 0x9000, kInterruptTarget = 0x9800, kVideoInterrupt = 0x98A0,
              kMailTaken = 0x9900, kScanControl = 0xA800, kScanData = 0xA808, kScanMode = 0xA810, kScanStatus = 0xA818;
constexpr u32 kVideo = 0x800000;  // in the large window: the video board's 16-bit registers, one per doubleword
constexpr int kFirstPixel = 330;  // of a line, as the cursor counts (1280x1024 at 60 Hz)
constexpr u32 kDisplayChain = 4, kDisplayId = 0x01808057;
}  // namespace

Venice::Venice(Scheduler& scheduler, double cpu_hz, Bus& bus, const std::vector<u8>& map_ram, std::function<void(u32)> interrupt)
    : bus_(bus), map_ram_(map_ram), interrupt_(std::move(interrupt)), frame_(static_cast<u64>(cpu_hz / 60)), retrace_timer_(scheduler, [this] { retrace(); }) {}

void Venice::retrace() {
    retrace_timer_.schedule_in(frame_);
    regs_[kSequence] = sequence_;
    const u32 config = static_cast<u32>(regs_[kVideoInterrupt]);
    if (config & 0x80) interrupt_((config & 0x7F) << 8 | static_cast<u32>(regs_[kInterruptTarget] & 0x7F));
}

// The map has one entry for 2 MiB, which points at a table of 4 KiB pages.
bool Venice::translate(u32 dma, u64& paddr) {
    const u32 at = (dma >> 21) << 3;
    u32 entry = 0;
    for (unsigned i = 0; i < 4; ++i) entry = entry << 8 | map_ram_[at + 4 + i];
    if (entry < 0xC0000000) return false;
    u32 page = 0;
    if (!bus_.read((u64{entry & 0x3FFFFFFF} << 11) + ((dma >> 12 & 0x1FF) << 2), page)) return false;
    paddr = (u64{page} << 12) + (dma & 0xFFF);
    return true;
}

std::vector<u32> Venice::fetch(u32 dma, u32 count) {
    std::vector<u32> data(count);
    for (u32 i = 0; i < count; ++i) {
        u64 at;
        if (translate(dma + i * 4, at) && bus_.read(at, data[i])) continue;
        if (on_trace) on_trace("venice DMA stopped");
        break;
    }
    return data;
}

void Venice::store(u32 dma, const std::vector<u32>& data) {
    for (u32 i = 0; i < data.size(); ++i) {
        u64 at;
        if (translate(dma + i * 4, at) && bus_.write(at, data[i])) continue;
        if (on_trace) on_trace("venice DMA stopped");
        return;
    }
}

void Venice::notify() {
    if (mail_out_ || mail_.empty()) return;
    const auto [target, message, value] = mail_.front();
    mail_.pop_front();
    u64 at;
    if (!translate(mailbox_, at)) {
        if (on_trace) on_trace("venice: no mailbox");
        return;
    }
    bus_.write(at, message);
    bus_.write(at + 4, value);
    mail_out_ = true;
    interrupt_(mail_vector_ << 8 | target);
}

// A command's first word goes to the address that names it. The words after it
// go to address 0, so the command is complete when the next one begins; every
// writer ends with 0FF, which empties the write gatherer. Commands of variable
// length start with the number of words to come.
void Venice::fifo_write(u32 at, u32 v) {
    const u32 cmd = at >> 5 & 0x3FF;
    if (left_) {
        words_.push_back(v);
        --left_;
        return;
    }
    if (cmd == 0 && !(at & 0x8000)) {
        if (cmd_) words_.push_back(v);
        return;
    }
    if (cmd_) command(cmd_, words_);
    words_.clear();
    cmd_ = 0;
    if (at & 0x8000) {
        cmd_ = cmd | 0x400;
        left_ = v;
    } else if (cmd != 0x0FF) {
        cmd_ = cmd;
        words_.push_back(v);
    }
}

void Venice::command(u32 cmd, const std::vector<u32>& words) {
    if (on_trace) {
        std::string s = "venice cmd ";
        char t[24];
        std::snprintf(t, sizeof t, "%03x %u:", cmd, static_cast<unsigned>(words.size()));
        s += t;
        for (std::size_t i = 0; i < words.size() && i < 32; ++i) {
            std::snprintf(t, sizeof t, " %x", words[i]);
            s += t;
        }
        on_trace(s);
    }
    switch (cmd) {
        case 0x040:
            if (words.size() == 3) {
                const auto data = fetch(params_[0x340], words[0]);
                raster_.data(data);
                std::string s = "venice DMA";
                char t[16];
                for (u32 i = 0; i < data.size() && i < 64; ++i) {
                    std::snprintf(t, sizeof t, " %x", data[i]);
                    s += t;
                }
                if (on_trace) on_trace(s);
            }
            break;
        case 0x320:
            if (words.size() < 5) break;
            mailbox_ = words[1];
            mail_vector_ = words[4];
            break;
        case 0x340:
            if (words.size() == 3) params_[cmd] = words[2];
            break;
        case 0x342:
            if (words.size() < 3) break;
            mail_.push_back({words[0], words[1], words[2]});
            notify();
            break;
        case 0x080: case 0x0C0: case 0x140: break;  // the course of a transfer
        case 0x382:
            if (words.size() == 3) return_area_ = words[1];
            break;
        case 0x086:
            if (words.size() < 4) break;
            store(return_area_ + 4, raster_.read_back(words));
            store(return_area_, {1});
            break;
        case 0x308: regs_[kOdmaCount] = words[0]; break;
        case 0x3D2: sequence_ = words[0]; break;
        case 0x1C0:
            // (words for the FCG itself, about a transfer that follows, can stand after the data)
            if (words.size() > 1) raster_.data(std::span(words).subspan(1, std::min<std::size_t>(words[0], words.size() - 1)));
            break;
        default:
            if (!raster_.command(cmd, words) && on_trace) on_trace("venice: unknown command");
            break;
    }
}

void Venice::trace(const char* what, u32 off, unsigned size, u64 v) {
    if (!on_trace || (off >= 0xA800 && off < 0xA820)) return;  // (the test port is chatty)
    char s[96];
    std::snprintf(s, sizeof s, "venice %s%u %06x %llx", what, size * 8, off, static_cast<unsigned long long>(v));
    on_trace(s);
}

bool Venice::read(u32 off, unsigned size, u64& v) {
    v = 0;
    if (off < 0x80) {
        switch (off & ~7u) {
            case 0x00: v = 2; break;     // version
            case 0x08: v = 0x20; break;  // what hangs on it: an FCG
            default: if (const auto it = regs_.find(off & ~7u); it != regs_.end()) v = it->second; break;
        }
        if ((off & ~7u) >= 0x70) v = 0;  // no errors
    } else if (off == 0x8000) {
        v = 0xEE180000;
    } else if (off == kScanData) {
        v = scan_data_;
    } else if (off == kScanStatus) {
        v = 0x71;  // test port ready; twelve geometry engines
    } else if (const auto it = regs_.find(off); it != regs_.end()) {
        v = it->second;
    }
    trace("r", off, size, v);
    return true;
}

bool Venice::write(u32 off, unsigned size, u64 v) {
    trace("w", off, size, v);
    regs_[off < 0x80 ? off & ~7u : off] = v;
    if (off == kScanMode && v == 0x12) scanned_ = 0;  // a data scan begins: a chip shows its number
    if (off == kScanData) {
        const u32 control = static_cast<u32>(regs_[kScanControl]), bits = control & 0x10 ? 1 : 8;
        const u32 id = (control & 0xF) == kDisplayChain && scanned_ < 32 ? kDisplayId >> scanned_ : 0;
        scan_data_ = bits == 1 ? (id & 1) << 7 : id & 0xFF;
        scanned_ += bits;
    }
    if (off == kMailTaken) {
        mail_out_ = false;
        notify();
    }
    return true;
}

bool Venice::window_read(u32 off, unsigned size, u64& v) {
    if (off < 0x10000) return read(off, size, v);
    const auto it = regs_.find(off);
    v = it == regs_.end() ? 0 : it->second;
    if (off == kVideo + 0xA630 * 8) v = 0xF;  // the display board's four programmable chips are loaded
    if (off == kVideo + 0xA430 * 8) v = 0x8;  // and the fifth
    if (off == kVideo + 0xA130 * 8) v = 0x0;  // four raster memory boards (a bit is 0 for each)
    if (off == kVideo + 0xA230 * 8) v = 0xF;  // and the terminators are right
    trace("r", off, size, v);
    return true;
}

bool Venice::window_write(u32 off, unsigned size, u64 v) {
    if (off < 0x10000) return write(off, size, v);
    trace("w", off, size, v);
    regs_[off] = v;
    if (off >= kVideo + 0x1138 && off <= kVideo + 0x1150) {  // the cursor: x low, x high, y low, y high, each byte twice
        const auto at = [&](u32 reg) { return static_cast<int>(static_cast<s16>((regs_[kVideo + reg + 8] & 0xFF) << 8 | (regs_[kVideo + reg] & 0xFF))); };
        raster_.move_cursor(at(0x1138) - kFirstPixel, at(0x1148));
    }
    return true;
}

}  // namespace sg::ip19
