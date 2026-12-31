// SPDX-License-Identifier: GPL-2.0-or-later
// RealityEngine2 on an Everest IO4 board: the F chip (the IO4's flat cable
// interface) and the graphics board's FCG, which holds the command FIFO.
#pragma once

#include <array>
#include <bitset>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "core/command_queue.h"
#include "core/scheduler.h"
#include "core/types.h"
#include "machine/ip19/venice_raster.h"
#include "mem/bus.h"

namespace vb::ip19 {

// The display board's sequencer, into which the driver loads a video format: kinds of line, with the places where signals
// begin and end (in units of five pixels), and how many lines of which kind make a picture.
class VideoFormat {
public:
    // Eight registers. True when the sequencer starts with a format: the numbers below are its.
    bool write(unsigned reg, u8 v);
    int first_pixel = 0, width = 0, height = 0;  // of a line, as the cursor counts; the size of the picture

private:
    static constexpr u8 kPictureBegins = 0x30, kPictureEnds = 0x31;
    std::array<std::bitset<512>, 128> begins_, ends_;  // by kind of line
    std::array<u8, 256> kind_{}, lines_{};
    u8 control_ = 0, low_ = 0, high_ = 0, signal_ = 0;  // (low_ is also the number of the step in the picture)
};

class Venice {
public:
    // `threaded`: drawing goes on beside the processor, on a thread of its own.
    void use_rm5() { rm5_ = true; }  // raster boards with more texture memory
    Venice(Scheduler& scheduler, double cpu_hz, Bus& bus, const std::vector<u8>& map_ram, std::function<void(u32)> interrupt,
           bool threaded = std::thread::hardware_concurrency() > 1);
    void power_on() { retrace_timer_.schedule_in(frame_); }

    // The board's own ROM: SGI's GE10prom.u. Without it there is a plain one, which the IO4 PROM of IRIX 5.3 cannot use.
    void set_rom(std::vector<u8> rom);

    // A word for the command FIFO. `at`: the offset in the FIFO's window, which names the command.
    void fifo_write(u32 at, u32 v) {
        // Most are the next word of a command that still lacks some.
        if ((at & 0xFFE0) == 0 && !left_ && !flushed_ && words_.size() + in_list_ < kWords[cmd_]) words_.push_back(v);
        else fifo_word(at, v);
    }

    // Many of them at once, as a processor's write gatherer has them: for each write the offset and its word, or the offset with
    // kPair and two words, of which the second goes to address 0 (what a doubleword does).
    static constexpr u32 kPair = 0x10000, kFlush = 0xFF << 5;
    void fifo_take(std::span<const u32> writes);

    // The small window (64 KiB): the F chip's doublewords, the FIFO, the FCG's registers.
    bool read(u32 off, unsigned size, u64& v);
    bool write(u32 off, unsigned size, u64 v);
    // The first 16 MiB of the large window: the same, with the video board's bus and the PROMs behind it.
    bool window_read(u32 off, unsigned size, u64& v);
    bool window_write(u32 off, unsigned size, u64 v);

    // The state in which a PROM leaves the board: its processors have their programs, and say so to a kernel that asks.
    void leave_running() { program_loaded_ = true; }

    // Lets the host's graphics card draw; false, with the reason, if there is none that can.
    bool use_gpu(std::string& error);

    VeniceRaster& raster() { return queue_.drain(), raster_; }
    const VeniceRaster& raster() const { return queue_.drain(), raster_; }

    std::function<void(const std::string&)> on_trace;

private:
    std::vector<u8> rom_;
    VideoFormat video_;
    void trace(const char* what, u32 off, unsigned size, u64 v);
    void retrace();
    void command(u32 cmd, const std::vector<u32>& words);
    bool to_thread(u32 cmd) const { return contexts_[context_]->gl->only_draws(cmd) && !raster_.text_screen() && !on_trace; }
    void command_now(u32 cmd, const std::vector<u32>& words);

    bool translate(u32 dma, u64& paddr);  // through the IO4's map
    std::vector<u32> fetch(u32 dma, u32 count);
    void store(u32 dma, const std::vector<u32>& data);
    void notify();

    Bus& bus_;
    const std::vector<u8>& map_ram_;
    std::function<void(u32)> interrupt_;
    u64 frame_;  // CPU cycles between two retraces
    Timer retrace_timer_;
    VeniceRaster raster_;
    // A program's drawing state. The driver has it saved to and loaded from
    // memory; what is kept there is only the state's number in contexts_.
    struct Context {
        u32 return_area = 0;  // answers go here: a word that says they are there, then the data
        u32 save_area = 0, fcg_area = 0;
        u32 cmd = 0, left = 0;  // a command the program was interrupted in, and cmd_ and left_ then
        std::vector<u32> words;
        std::unique_ptr<VeniceGl> gl;
        u32 number = 0;  // the driver's
    };
    void add_context();
    void save_context();
    static const std::array<u8, 0x800> kWords;  // how many words a command has; 0: not known
    void fifo_word(u32 at, u32 v);
    void load_context(u32 number);
    void feed(std::span<const u32> words);
    std::vector<std::unique_ptr<Context>> contexts_;
    u32 context_ = 0;
    bool program_loaded_ = false;
    bool resuming_ = false, flushed_ = false;
    bool in_list_ = false;  // the command came as a word, not as an address
    std::map<u32, u64> regs_;
    u32 cmd_ = 0, left_ = 0;  // the command being received, and the words it still lacks if it has a count
    std::vector<u32> words_;
    // The geometry engines' messages to the driver: one at a time in a buffer in memory, each with an interrupt.
    u32 mailbox_ = 0, mail_vector_ = 0, mail_target_ = 0;
    struct Mail { u32 target; std::vector<u32> words; };
    std::deque<Mail> mail_;
    bool mail_out_ = false;
    std::array<u32, 0x400> params_{};  // the last first word of each command
    bool rm5_ = false;
    u32 scanned_ = 0, scan_data_ = 0;  // the test port: bits shifted in this scan, the last ones out
    bool feed_full_ = false;
    u32 feed_ = 0, feed_words_ = 0;  // the program's memory for many pixels
    u32 sequence_ = 0;  // becomes visible at the next retrace

    // Commands that only draw or set how to (VeniceGl::only_draws()) on their way to the drawing thread: the command and how many words, then
    // the words. All others wait until it is done, so the contexts, the planes and what they consist of have one user at a time.
    mutable CommandQueue queue_;  // (the last: its thread ends first)
};

}  // namespace vb::ip19
