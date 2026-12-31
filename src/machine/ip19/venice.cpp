// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

#include "core/log.h"

namespace vb::ip19 {

namespace {
// Registers of the FCG that do something here.
constexpr u32 kSequence = 0x8010, kDmaHigh = 0x8040, kSwitchControl = 0x8A00, kOdmaCount = 0x9000, kInterruptTarget = 0x9800, kVideoInterrupt = 0x98A0,
              kMailTaken = 0x9900, kScanControl = 0xA800, kScanData = 0xA808, kScanMode = 0xA810, kScanStatus = 0xA818;
constexpr u32 kRom = 0xC00000;    // in the large window: the board's ROM, a byte per doubleword; 0x8000 says so
constexpr u32 kVideo = 0x800000;  // in the large window: the video board's 16-bit registers, one per doubleword
constexpr u32 kContextMark = 0x56424354;  // what a saved context begins with
constexpr u32 kSwitchMark = 0x30A;  // the driver's first word when it takes a context off the board
constexpr u32 kLoaderWords = 14;  // of the geometry engines
constexpr u32 kDisplayChain = 4, kDisplayId = 0x01808057;
// The first chains are the raster boards'. Both bits set here make them RM5, with 16 MB of texture memory; none: RM4, 4 MB.
constexpr u32 kRasterBoards = 4, kBoardRevision = 4581;
// The board's ROM holds a table of programs for its engines and logic chips, which the IO4 PROM loads. Ours has only
// empty ones, as nothing here runs them: mark, size, checksum, protocol, table's address in the IO4 PROM's memory.
// One entry is a video format, of which we need just the size of the picture.
// The sum of all bytes after the header
void seal(std::vector<u8>& rom) {
    u32 sum = 0;
    for (std::size_t i = 0x10; i < rom.size(); ++i) sum += rom[i];
    for (u32 i = 0; i < 4; ++i) rom[8 + i] = static_cast<u8>(sum >> (24 - 8 * i));
}

// A ROM of our own with nothing in it but a video format: enough for the IO4 PROM of IRIX 6.5.
const std::vector<u8>& plain_rom() {
    static const std::vector<u8> rom = [] {
        constexpr u32 kSize = 0x2000, kPrograms = 24, kAt = 0x81700000, kVideoFormat = 20, kFormat = 0x100, kLength = 0xBC, kProgram = 0xC0;
        std::array<u32, kSize / 4> words{0x11EE, kSize, 0, 0xD};
        words[7] = kAt + 0x20;
        for (u32 i = 0; i < kPrograms; ++i) words[8 + i] = kAt + 0x80;  // a length of 0
        // The program for the geometry engines is just its loader, after the number of its words. It has the length of SGI's,
        // since that decides how long the commands are which bring the program.
        words[8 + 14] = kAt + kProgram;
        for (const u32 i : {16u, 17u}) words[8 + i] = kAt + kLength;  // the program's and its data's
        words[kProgram / 4] = kLoaderWords << 24;  // (programs are little-endian)
        words[kLength / 4] = 4 * (1 + kLoaderWords);
        words[8 + kVideoFormat] = kAt + kFormat;
        words[kFormat / 4 + 4] = VeniceRaster::kWidth;
        words[kFormat / 4 + 5] = VeniceRaster::kHeight;
        std::vector<u8> bytes;
        const auto put = [&](u32 w) { for (int shift = 24; shift >= 0; shift -= 8) bytes.push_back(static_cast<u8>(w >> shift)); };
        for (const u32 w : words) put(w);
        seal(bytes);
        return bytes;
    }();
    return rom;
}

}  // namespace

// SGI's file is shorter than the ROM it names and has no checksum yet.
void Venice::set_rom(std::vector<u8> rom) {
    if (rom.size() < 0x20 || rom[2] != 0x11 || rom[3] != 0xEE) throw std::runtime_error("this is not a ROM of the graphics board");
    const u32 size = static_cast<u32>(rom[4]) << 24 | static_cast<u32>(rom[5]) << 16 | static_cast<u32>(rom[6]) << 8 | rom[7];
    if (size > 0x80000) throw std::runtime_error("the ROM of the graphics board is too large");
    rom.resize(size);
    seal(rom);
    rom_ = std::move(rom);
}

bool VideoFormat::write(unsigned reg, u8 v) {
    const u32 at = (high_ & 1u) << 8 | low_, kind = high_ >> 1;
    switch (reg) {
        case 0: control_ = v; break;
        case 1: (control_ & 0x40 ? high_ : low_) = v; break;
        case 2: kind_[low_] = v & 127; break;
        case 5: lines_[low_] = v; break;
        case 6: signal_ = v; break;
        case 7:
            if (signal_ == kPictureBegins) begins_[kind][at] = v & 1;
            if (signal_ == kPictureEnds) ends_[kind][at] = v & 1;
            break;
        default: break;  // how long the lines are
    }
    if (reg != 0 || (v & 1)) return false;  // (1: it stands still, for loading)
    const auto place = [](const std::bitset<512>& set) { int i = 0; while (i < 512 && !set[static_cast<u32>(i)]) ++i; return i; };
    int from = 0, to = 0, lines = 0;
    for (u32 step = 0; step < 256; ++step) {
        if (!lines_[step] || begins_[kind_[step]].none()) continue;
        from = place(begins_[kind_[step]]);
        to = place(ends_[kind_[step]]);
        lines += lines_[step];
    }
    if (!lines || to <= from) return false;
    first_pixel = from * 5 + 30;  // (it goes through a pipeline)
    width = (to - from) * 5;
    height = lines;
    return true;
}

// The number of words of each command; 0 where it is not known, or stands in the first word (1C0).
static u32 words_wanted(u32 cmd) {
    if (cmd >= 0x00A && cmd <= 0x013) return 1;
    switch (cmd) {
        case 0x003: case 0x043: case 0x007: case 0x0F3: case 0x04A: case 0x0F0: case 0x1C3: case 0x092: case 0x1D3: case 0x10D: case 0x071:
        case 0x0B1: case 0x109: case 0x1F0: case 0x070: case 0x14C: case 0x18C: case 0x0F1: case 0x031: case 0x009: case 0x1D2: case 0x1B1:
        case 0x171: case 0x1C9: case 0x133: case 0x1F6: case 0x131: case 0x0B6: case 0x0B3: case 0x192: case 0x1F9: case 0x0CC: case 0x0B0:
        case 0x1B9: case 0x179: case 0x1CF: case 0x04F: case 0x0F6: case 0x08F: case 0x183: case 0x083:
        case 0x04B: case 0x053: case 0x076: case 0x07A: case 0x080: case 0x090: case 0x0C3: case 0x0CF: case 0x0D1: case 0x110: case 0x140: case 0x180:
        case 0x18D: case 0x190: case 0x1CD: case 0x1D1: case 0x352: case 0x300: case kSwitchMark: return 1;
        case 0x001: case 0x041: case 0x005: case 0x045: case 0x1B2: case 0x1F2: case 0x0B2: case 0x172: case 0x057: case 0x072:
        case 0x0D7: case 0x156: case 0x097: case 0x032: case 0x015: case 0x114: case 0x1D4: case 0x094: case 0x1FB: case 0x1BB:
        case 0x0FB: case 0x014: case 0x115: case 0x195: return 2;
        case 0x002: case 0x042: case 0x0FC: case 0x034: case 0x03E: case 0x0DB: case 0x07E: case 0x0BE: case 0x0F4: case 0x07C:
        case 0x0FE: case 0x03C: case 0x0BC: case 0x019: case 0x074: case 0x0B4: case 0x0DA: case 0x11B: case 0x13C: case 0x134: case 0x1B4: case 0x358: case 0x398: case 0x1DA:
        case 0x05B: case 0x136: case 0x1BE: case 0x1FE: case 0x359: return 3;
        case 0x048: case 0x088: case 0x0BD: case 0x0FD: case 0x0B5: case 0x03D: case 0x075: case 0x0F5: case 0x07D: case 0x05C:
        case 0x09C: case 0x1DC: case 0x0DD: case 0x135: case 0x13D: case 0x1F5: case 0x035: case 0x09D: case 0x17D: case 0x1BD: case 0x1C8: case 0x1FD: case 0x348: return 4;
        case 0x01E: case 0x05E: case 0x09E: case 0x0DE: case 0x137: case 0x19E: case 0x077: case 0x1F7: case 0x037: case 0x1DE: return 5;
        case 0x19F: case 0x1DF: case 0x01F: case 0x05F: case 0x086: return 6;
        case 0x0E1: case 0x122: case 0x1A1: return 8;
        case 0x165: return 10;
        case 0x126: return 12;
        case 0x168: case 0x1A8: case 0x028: return 16;
        case 0x16A: return 17;
        case 0x12B: return 18;
        case 0x12C: return 19;
        case 0x138: return 26;
        case 0x12E: return 30;
        case 0x12F: case 0x16F: case 0x1AF: return 32;
        // The driver's, and the X server's
        case 0x039: case 0x03A: case 0x0C0: case 0x040: case 0x050: case 0x0D0: case 0x100: case 0x103: case 0x111: case 0x130: case 0x14D:
        case 0x151: case 0x176: case 0x1B0: case 0x1CB: case 0x1D0: case 0x1FF: case 0x303: case 0x307: case 0x312: case 0x340: case 0x380:
        case 0x38A: case 0x38B: case 0x399: case 0x3CA: case 0x3CB: case 0x3D2: return 1;
        case 0x095: case 0x096: case 0x0D5: case 0x1D6: case 0x304: case 0x381: return 2;
        case 0x318: case 0x342: case 0x382: case 0x3C2: case 0x3D9: return 3;
        case 0x19D: return 4;
        case 0x11F: return 6;
        case 0x1E0: case 0x320: return 7;
        case 0x022: case 0x0A2: case 0x163: return 8;
        case 0x164: return 9;
        case 0x166: return 12;
        case 0x169: return 16;
        case 0x12D: return 27;
        case 0x06F: case 0x3AF: return 32;
        // Rarer ones, from the libraries
        case 0x049: case 0x10C: case 0x124: case 0x13A: case 0x14B: case 0x14F: case 0x17F: case 0x187: case 0x189: case 0x191: case 0x1CC:
        case 0x052: case 0x1F3: return 1;
        case 0x054: case 0x0D6: case 0x117: case 0x132: case 0x174: case 0x196: case 0x197: return 2;
        case 0x15B: case 0x17E: case 0x1DB: case 0x1F4: return 3;
        case 0x11D: case 0x15D: case 0x1DD: return 4;
        case 0x0DF: return 6;
        case 0x1A4: case 0x1E4: return 9;
        case 0x1A5: return 10;
        // The IO4 PROM's, for its own screen
        case 0x0CE: case 0x170: case 0x343: return 1;
        case 0x017: case 0x185: case 0x301: return 2;
        case 0x302: return 3;
        case 0x01D: case 0x05D: case 0x308: return 4;
        case 0x1B7: return 5;
        case 0x306: return 6;
        // A program for the geometry engines: its loader, and a part: the address, how many words are used, and room for 16.
        case 0x327: return 1 + kLoaderWords;
        case 0x32B: return 18;
        default: return VeniceGl::iris_words(cmd);
    }
}

const std::array<u8, 0x800> Venice::kWords = [] {
    std::array<u8, 0x800> words{};
    for (u32 cmd = 0; cmd < words.size(); ++cmd) words[cmd] = static_cast<u8>(words_wanted(cmd));
    return words;
}();

Venice::Venice(Scheduler& scheduler, double cpu_hz, Bus& bus, const std::vector<u8>& map_ram, std::function<void(u32)> interrupt, bool threaded)
    : bus_(bus), map_ram_(map_ram), interrupt_(std::move(interrupt)), frame_(static_cast<u64>(cpu_hz / 60)), retrace_timer_(scheduler, [this] { retrace(); }),
      queue_([this](const u32* w, unsigned n) {
          VeniceGl& gl = *contexts_[context_]->gl;
          for (const u32* const end = w + n; w != end; w += 1 + (*w & 0xFFFF)) gl.command(*w >> 16, {w + 1, *w & 0xFFFF});
      }, threaded) {
    add_context();
}

// What announces an answer: a mark, and how many words of the room for it are left. IRIS GL counts with it.
static u32 arrived(std::size_t words) { return 0x800000 | (0x7FE - static_cast<u32>(std::min<std::size_t>(words, 0x7FE))); }

void Venice::add_context() {
    contexts_.push_back(std::make_unique<Context>());
    Context* const context = contexts_.back().get();
    context->gl = std::make_unique<VeniceGl>(raster_.planes_gl, [this, context](std::span<const u32> values) {
        store(context->return_area + 4, {values.begin(), values.end()});
        store(context->return_area, {arrived(values.size())});
    });
    context->gl->to_program = [this](std::span<const u32> out) { feed(out); };
    context_ = static_cast<u32>(contexts_.size() - 1);
}

bool Venice::use_gpu(std::string& error) {
    raster_.planes_gl.gpu = VeniceGpu::create(raster_.planes_gl, error);
    if (raster_.planes_gl.gpu) VB_LOG(Info, "venice", "drawing on the graphics card: %s", raster_.planes_gl.gpu->device().c_str());
    return raster_.planes_gl.gpu != nullptr;
}

void Venice::feed(std::span<const u32> words) {
    if (words.size() > feed_words_) feed_full_ = true;
    words = words.first(std::min<std::size_t>(words.size(), feed_words_));
    if (words.empty()) return;
    store(feed_, {words.begin(), words.end()});
    feed_ += static_cast<u32>(words.size()) * 4;
    feed_words_ -= static_cast<u32>(words.size());
}

void Venice::retrace() {
    retrace_timer_.schedule_in(frame_);
    regs_[kSequence] = sequence_;
    const u32 config = static_cast<u32>(regs_[kVideoInterrupt]);
    if (config & 0x80) interrupt_((config & 0x7F) << 8 | static_cast<u32>(regs_[kInterruptTarget] & 0x7F));
}

// The map has one entry for 2 MiB, which points at a table of 4 KiB pages. The board's addresses begin at a multiple of 4 GiB.
bool Venice::translate(u32 dma, u64& paddr) {
    const auto high = regs_.find(kDmaHigh);
    const u64 at = ((high == regs_.end() ? 0 : high->second) << 32 | dma) >> 21 << 3;
    if (at + 8 > map_ram_.size()) return false;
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
    const Mail mail = mail_.front();
    mail_.pop_front();
    u64 at;
    if (!translate(mailbox_, at)) {
        if (on_trace) on_trace("venice: no mailbox");
        return;
    }
    for (const u32 word : mail.words) {
        bus_.write(at, word);
        at += 4;
    }
    mail_out_ = true;
    interrupt_(mail_vector_ << 8 | mail.target);
}

void Venice::save_context() {
    const Context& context = *contexts_[context_];
    store(context.save_area, {kContextMark, context_});
    // The FCG's part: the sizes of the parts in words, how many words were left
    // in the FIFO (and four more), and no command or transfer under way.
    std::vector<u32> fcg(16);
    fcg[0] = 16;
    fcg[1] = 0x4000;
    fcg[2] = 4;
    store(context.fcg_area, fcg);
}

void Venice::load_context(u32 number) {
    if (number < contexts_.size()) context_ = number;
    mail_.push_back({mail_target_, {10, 0}});
    notify();
}

// A command's first word goes to the address that names it. The words after it
// go to address 0, so the command is complete when the next one begins; every
// writer ends with 0FF, which empties the write gatherer. Commands of variable
// length start with the number of words to come. An interrupt empties the write
// gatherer too, within any command. The driver can interrupt a
// program within a command to switch contexts; the rest of it comes when the
// program goes on.
void Venice::fifo_word(u32 at, u32 v) {
    const u32 cmd = at >> 5 & 0x3FF;
    if (flushed_ && cmd == 0 && v == kSwitchMark) {
        Context& context = *contexts_[context_];
        context.cmd = std::exchange(cmd_, v);
        context.words = std::exchange(words_, {});
        context.left = std::exchange(left_, 0);
        return;
    }
    flushed_ = cmd == 0xFF;
    const u32 whole = cmd_ == 0x1C0 && !words_.empty() ? 1 + words_[0] : kWords[cmd_];  // (long images come in several bursts)
    if (flushed_ && (left_ || (cmd_ && words_.size() < whole))) return;
    if (left_) {
        words_.push_back(v);
        --left_;
        return;
    }
    if (cmd == 0 && !(at & 0x8000)) {
        // With no command open, or after its last word, the next one is a command's number: display lists consist of these.
        if (!cmd_ || (kWords[cmd_] && words_.size() >= kWords[cmd_] && !in_list_)) {
            if (cmd_) command(cmd_, words_);
            words_.clear();
            cmd_ = v & 0x7FF;  // (with 0x400, its first word is how many follow)
            in_list_ = true;
            if (!kWords[cmd_] && cmd_ != 0x1C0 && !(cmd_ & 0x400)) VB_LOG(Warn, "venice", "command %03X: its length is not known", cmd_);
            return;
        }
        words_.push_back(v);
        const bool counted = cmd_ == 0x1C0 || (cmd_ & 0x400);
        if (const u32 wanted = counted ? 1 + words_[0] : kWords[cmd_]; in_list_ && wanted && words_.size() >= wanted) {
            if (cmd_ & 0x400) words_.erase(words_.begin());
            command(cmd_, words_);
            words_.clear();
            cmd_ = 0;
        }
        return;
    }
    in_list_ = false;
    if (cmd_) command(cmd_, words_);
    words_.clear();
    cmd_ = 0;
    if (at & 0x8000) {
        cmd_ = cmd | 0x400;
        left_ = v;
    } else if (cmd != 0x0FF) {
        cmd_ = cmd;
        words_.push_back(v);
    } else if (std::exchange(resuming_, false)) {
        Context& context = *contexts_[context_];
        cmd_ = std::exchange(context.cmd, 0);
        words_ = std::exchange(context.words, {});
        left_ = std::exchange(context.left, 0);
    }
}

// The same as fifo_write() for each word. But a command for the drawing thread that is here as a whole goes there directly.
void Venice::fifo_take(std::span<const u32> writes) {
    const u32* p = writes.data();
    const u32* const end = p + writes.size();
    bool second = false;  // of a pair, still to come; it is at p[-1]
    while (p != end || second) {
        u32 at = 0, v;
        const auto next = [&] {
            if (std::exchange(second, false)) {
                at = 0, v = p[-1];
                return;
            }
            at = p[0] & 0xFFFF, v = p[1];
            second = (p[0] & kPair) != 0;
            p += second ? 3 : 2;
        };
        next();
        const bool names = (at & 0xFFE0) != 0;  // a command by its address; else it may be one by its number
        const u32 cmd = names ? at >> 5 : v & 0x7FF;
        if (names && at < 0x8000 && cmd != kFlush >> 5 && cmd_ && !left_) {  // it ends the one before
            command(cmd_, words_);
            words_.clear();
            cmd_ = 0;
        }
        const u32 count = cmd < kWords.size() ? kWords[cmd] : 0;
        if (cmd_ || left_ || !count || count >= CommandQueue::kMaxCommand || !to_thread(cmd)) {
            fifo_write(at, v);
            continue;
        }
        flushed_ = false;
        in_list_ = !names;
        u32* const to = queue_.claim();
        u32 n = 0;
        if (names) to[++n] = v;
        while (n < count && (second || (p != end && (*p & 0xFFE0) == 0))) next(), to[++n] = v;
        if (n < count) {  // the rest comes later, or never
            cmd_ = cmd;
            words_.assign(to + 1, to + 1 + n);
            continue;
        }
        *to = cmd << 16 | n;
        queue_.add(1 + n);
    }
}

void Venice::command(u32 cmd, const std::vector<u32>& words) {
    if (words.size() < CommandQueue::kMaxCommand && to_thread(cmd)) {
        u32* const to = queue_.claim();
        *to = cmd << 16 | static_cast<u32>(words.size());
        std::copy(words.begin(), words.end(), to + 1);
        queue_.add(1 + static_cast<unsigned>(words.size()));
        return;
    }
    queue_.drain();
    command_now(cmd, words);
}

void Venice::command_now(u32 cmd, const std::vector<u32>& words) {
    if (on_trace) {
        std::string s = "venice cmd ";
        char t[24];
        std::snprintf(t, sizeof t, "%03x %u:", cmd, static_cast<unsigned>(words.size()));
        s += t;
        for (std::size_t i = 0; i < words.size() && i < 40; ++i) {
            std::snprintf(t, sizeof t, " %x", words[i]);
            s += t;
        }
        on_trace(s);
    }
    if ((cmd == 0x306 || raster_.text_screen()) && raster_.text_screen_command(cmd, words)) return;
    switch (cmd) {
        case 0x040:
            if (!words.empty()) {
                if (const auto mark = fetch(params_[0x100], 2); mark[0] == kContextMark) {
                    load_context(mark[1]);
                    break;
                }
                const auto data = fetch(params_[0x100], words[0]);
                if (!contexts_[context_]->gl->data(data)) raster_.data(data);
                if (!on_trace) break;
                std::string s = "venice DMA";
                char t[16];
                for (u32 i = 0; i < data.size() && i < 64; ++i) {
                    std::snprintf(t, sizeof t, " %x", data[i]);
                    s += t;
                }
                on_trace(s);
            }
            break;
        case 0x320:
            if (words.size() < 5) break;
            raster_.end_text_screen();
            program_loaded_ = true;
            mailbox_ = words[1];
            mail_vector_ = words[4];
            mail_target_ = words[3];
            mail_.push_back({mail_target_, {0, 256, 8, 12}});  // the geometry engines are ready: pages of memory to give away, kinds of it, engines
            notify();
            break;
        case 0x342:
            if (words.size() < 3) break;
            if (words[1] == 2) {
                save_context();
                regs_[kSwitchControl] = 0;
            }
            mail_.push_back({words[0], {words[1], words[2]}});
            notify();
            break;
        case 0x100:  // the address for a transfer
        case 0x3CA:  // the number of the context that the following is for
            params_[cmd] = words[0];
            break;
        case 0x3C2:
            if (words.size() == 3) params_[cmd] = words[1];
            break;
        case 0x080: case 0x0C0: case 0x140: case 0x300: case 0x340: case kSwitchMark: break;  // the course of a transfer or a switch
        case 0x382:
            if (words.size() == 3) contexts_[context_]->return_area = words[1];
            break;
        case 0x318:  // a new context, and where to save it
            if (words.size() < 3) break;
            add_context();
            contexts_[context_]->number = params_[0x3CA];
            contexts_[context_]->save_area = words[1];
            contexts_[context_]->fcg_area = params_[0x3C2];
            break;
        case 0x380: resuming_ = true; break;  // the last command of a switch
        case 0x086: case 0x0E1: case 0x1C6: {
            if (words.size() < 4) break;
            const Context& c = *contexts_[context_];
            auto pixels = cmd == 0x1C6 ? c.gl->read_shorts(words[0] * words[1], words[0], static_cast<s32>(words[2]), static_cast<s32>(words[3])) : c.gl->has_window() ? c.gl->read_pixels(words[0], words[1], static_cast<s32>(words[2]), static_cast<s32>(words[3])) : raster_.read_back(words);
            if (feed_words_) {  // many go directly to the program's memory
                feed(pixels);
                break;
            }
            store(c.return_area + 4, pixels);
            store(c.return_area, {arrived(pixels.size())});
            break;
        }
        case 0x358:  // where answers go until 398: address and words
            if (words.size() < 3) break;
            feed_ = words[1];
            feed_words_ = words[2];
            feed_full_ = false;
            break;
        case 0x398:  // the driver wants to hear how many words were not needed, and that they were enough
            if (words.size() < 3) break;
            mail_.push_back({words[0], {words[1], words[2], std::exchange(feed_words_, 0) | (feed_full_ ? 0 : 0x800000u)}});
            notify();
            break;
        case 0x3AF:
            if (words.size() < 4) break;
            for (std::size_t i = contexts_.size(); i-- > 0;) {  // (comes before the context itself is loaded)
                if (contexts_[i]->number != params_[0x3CA]) continue;
                contexts_[i]->gl->set_window(raster_.planes_of(words[0] >> 16), static_cast<s16>(words[1] >> 16), static_cast<s16>(words[1]), static_cast<int>(words[2] >> 16),
                                             static_cast<int>(words[2] & 0xFFFF), words[0] >> 16);
                break;
            }
            break;
        case 0x348:  // the buffer that a window shows, and whether its pixels are indices
            if (words.size() < 2) break;
            raster_.window_mode(words[0], words[1]);
            raster_.planes_of(words[0]).shown[words[0] & 0xFF] = words[1] >> 3 & 1;
            ++raster_.planes_gl.changes;
            break;
        case 0x7F7: program_loaded_ = true; break;  // the command processor's
        case 0x308:  // the IO4 PROM tries this to see whether the board has to be set up
            if (program_loaded_) regs_[kOdmaCount] = words[0];
            break;
        case 0x3D2: sequence_ = words[0]; break;
        case 0x1C0:
            // (words for the FCG itself, about a transfer that follows, can stand after the data)
            if (words.size() > 1) {
                const auto data = std::span(words).subspan(1, std::min<std::size_t>(words[0], words.size() - 1));
                if (!contexts_[context_]->gl->data(data)) raster_.data(data);
            }
            break;
        default:
            if (!contexts_[context_]->gl->command(cmd, words) && !raster_.command(cmd, words) && on_trace) on_trace("venice: unknown command");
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
        v = 0xEE000000 | kRom / 8;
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
        const u32 chain = control & 0xF;
        u32 id = 0;
        if (chain == kDisplayChain && scanned_ < 32) id = kDisplayId >> scanned_;
        if (rm5_ && chain < kRasterBoards && scanned_ <= kBoardRevision && kBoardRevision < scanned_ + bits) id = 3u << (kBoardRevision - scanned_);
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
    const std::vector<u8>& rom = rom_.empty() ? plain_rom() : rom_;
    if (off >= kRom && off / 8 - kRom / 8 < rom.size()) v = rom[(off - kRom) / 8];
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
    if (off >= kVideo + 0x56000 && off < kVideo + 0x56020) raster_.arrow_register((off & 0x18) >> 3, static_cast<u8>(v));
    if (off == kVideo + 0x58500) raster_.cursor_list(static_cast<u32>(v));
    if (off >= kVideo + 0x1188 && off <= kVideo + 0x1198) raster_.cursor_color((off - kVideo - 0x1188) / 8, static_cast<u32>(v));
    if (off >= kVideo + 0x1138 && off <= kVideo + 0x1150) {  // the cursor: x low, x high, y low, y high, each byte twice
        const auto at = [&](u32 reg) { return static_cast<int>(static_cast<s16>((regs_[kVideo + reg + 8] & 0xFF) << 8 | (regs_[kVideo + reg] & 0xFF))); };
        raster_.move_cursor(at(0x1138) - video_.first_pixel, at(0x1148));
    }
    if (off >= kVideo + 0x58800 && off < kVideo + 0x58840 && video_.write((off & 0x38) >> 3, static_cast<u8>(v))) {
        VB_LOG(Info, "venice", "video format: %d x %d", video_.width, video_.height);
        raster_.show(video_.first_pixel, video_.width, video_.height);
    }
    return true;
}

}  // namespace vb::ip19
