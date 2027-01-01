// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// What every emulated machine offers the front ends: running it, its screen,
// keyboard-side input, serial ports, CD-ROM drive and settings memory.
#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/host_memory.h"
#include "core/types.h"
#include "cpu/processor.h"
#include "devices/scsi_disk.h"
#include "machine/ip22/hpc3.h"

namespace vb {

class Z85230;
namespace net { class NetBackend; }

// The picture a graphics board puts out.
class Display {
public:
    virtual ~Display() = default;
    // Bumped by anything that can change the picture: a front end can skip
    // render() while it stays the same.
    virtual u64 display_version() const = 0;
    // Scans out the visible screen as 0xAARRGGBB pixels. Returns false while
    // the board puts out no signal. `argb` should hold the previous call's
    // picture: a board may convert only what changed since.
    virtual bool render(std::vector<u32>& argb, unsigned& width, unsigned& height) = 0;
    // The same picture converted from scratch (screenshots).
    virtual bool render_full(std::vector<u32>& argb, unsigned& width, unsigned& height) const = 0;
    // Where the system has put the hardware cursor: the top left of its
    // glyph in screen coordinates. False while the cursor is off.
    virtual bool cursor_position(int& x, int& y) const = 0;
    // Tells one cursor glyph from another (a hash of it); 0 where the board
    // does not say.
    virtual u32 cursor_shape() const { return 0; }
    // Pixels the board has drawn (a measure of how busy it is); 0 where the
    // board does not count them.
    virtual u64 pixels_drawn() const { return 0; }
};

class Machine {
public:
    // Serial output: channel 1 is the console (IRIX's ttyd1), 0 the second port.
    using SerialOutput = std::function<void(unsigned channel, u8 byte)>;

    // (In huge pages: the CPU's soft TLBs are megabytes, looked up at random.)
    static void* operator new(std::size_t size) { return large_page_alloc(size); }
    static void operator delete(void* p, std::size_t size) { large_page_free(p, size); }

    Machine() = default;
    virtual ~Machine() = default;
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    virtual void reset() = 0;
    // Loads a bare-metal program to run instead of the PROM; false where the
    // machine cannot.
    virtual bool load_elf(const std::string& path, std::string& error) = 0;
    // Runs the CPU for up to `cycles`, dispatching device events on time.
    virtual u64 run(u64 cycles) = 0;
    virtual bool powered_off() const = 0;
    // The code a program gave the test device's exit register, or -1.
    virtual int exit_code() const { return -1; }
    // True while software is timing the CPU: its speed should then be the
    // real one.
    virtual bool timing_cpu() const = 0;
    virtual mips::Processor& cpu() = 0;  // the first processor
    virtual unsigned processors() const { return 1; }
    virtual mips::Processor& processor(unsigned) { return cpu(); }
    // What the speed control goes by: guest time, and the instructions and
    // idle cycles of whichever processor had the most to do in each run().
    struct Progress {
        u64 cycles = 0, instructions = 0, idle_cycles = 0;
    };
    virtual Progress progress() { return {cpu().cycles(), cpu().instructions(), cpu().idle_skipped_cycles()}; }
    virtual double cycles_per_second() const = 0;

    virtual Display* graphics() = 0;  // null: no graphics board

    // The mouse: how far it moved, the buttons held (1 left, 2 right, 4
    // middle) and the wheel's steps (towards the user is positive).
    virtual void mouse_motion(int right, int up, unsigned buttons, int wheel = 0) = 0;
    virtual bool mouse_has_wheel() { return false; }  // the system's driver uses it

    // The front panel's buttons; false if the machine has no such button.
    enum class PanelButton { Power, VolumeUp, VolumeDown };
    virtual bool has_panel() const { return false; }
    virtual void press_panel(PanelButton, bool /*down*/) {}
    // What the front panel's display shows; null if the machine has none.
    struct PanelDisplay {
        static constexpr unsigned kFullBar = 16;
        std::string text;
        std::string processors;  // a character for each while it starts, such as B for the boot master
        std::vector<u8> bars;    // later, how busy each is, up to kFullBar
        bool operator==(const PanelDisplay&) const = default;
    };
    virtual const PanelDisplay* panel_display() const { return nullptr; }

    // Where the sound goes, and where what the machine records comes from
    // (see Hpc3; either may be null).
    virtual void set_audio(ip22::Hpc3::AudioSink sink, ip22::Hpc3::AudioSource source) = 0;

    // The host side of the Ethernet port (null: unplugged); it must outlive
    // the machine or be detached first.
    virtual void set_network(net::NetBackend* backend) = 0;
    // Disk and Ethernet as fast as the host allows, not at their real rates.
    virtual void set_fast_io(bool) {}
    // Absent SCSI targets answer within a millisecond.
    virtual void set_quick_scsi_scan(bool) {}

    // What the machine keeps when powered off, as one image. load_nvram_image()
    // takes a shorter image as the start of one.
    virtual std::size_t nvram_size() const = 0;
    virtual std::vector<u8> nvram_image() = 0;
    virtual void load_nvram_image(const std::vector<u8>& image) = 0;
    virtual u64 nvram_changes() const = 0;

    // Counters for activity lights and load meters.
    struct Activity {
        u64 disk = 0, cdrom = 0;          // medium reads and writes
        u64 net_tx = 0, net_rx = 0;       // Ethernet frames
        u64 cycles = 0, idle_cycles = 0;  // CPU cycles, and those idle-skipped (several processors: their mean)
        u64 instructions = 0;             // of all processors
        u64 pixels = 0;                   // pixels drawn by the graphics board
    };
    virtual Activity activity() const = 0;

    void set_serial_output(SerialOutput out) { serial_out_ = std::move(out); }
    // Thread-safe: queue a received byte for a serial channel.
    void serial_input(unsigned channel, u8 byte);

    // Thread-safe: put the next CD-ROM disc in the drive (after the last,
    // the first again), as if the operator had swapped it.
    void request_next_disc();

    // The CD-ROM drive as the operator sees it (call between run() calls).
    // The discs given at start-up form a set; insert_disc() adds to it.
    const std::vector<std::string>& discs() const { return discs_; }
    // Index of the disc in the drive, or -1 if it is empty (or there is no drive).
    int disc_in_drive() const { return cdrom_ && disc_loaded_ && cdrom_->loaded() ? static_cast<int>(disc_) : -1; }
    bool has_cdrom_drive() const { return cdrom_ != nullptr; }
    // The drive's eject button: false if the guest has locked the disc in.
    bool eject_disc();
    // Ejects even a locked disc (a real drive's emergency eject hole).
    void force_eject_disc();
    bool insert_disc(const std::string& path);
    bool select_disc(std::size_t index);

protected:
    // Makes the CD-ROM drive, with the first of the discs in it. Throws a
    // std::runtime_error if one cannot be opened.
    void fit_cdrom_drive(std::vector<std::string> discs);
    ScsiDisk* cdrom() const { return cdrom_.get(); }
    // For run(): swaps the disc if request_next_disc() asked for it.
    void change_disc_if_asked() {
        if (disc_change_.exchange(false, std::memory_order_acq_rel)) next_disc();
    }

    bool serial_waiting() const { return serial_pending_.load(std::memory_order_acquire); }
    // Feeds queued input to `scc`, at most one byte per channel, and only
    // into an enabled receiver with an empty FIFO, so typed-ahead and pasted
    // text is not lost: call it once per millisecond of guest time while it
    // returns true. `swap`: 1 where the console is the chip's channel A.
    bool feed_serial(Z85230& scc, unsigned swap);

    // Takes the next byte queued for a channel, past the chip (the built-in PROM).
    std::optional<u8> take_serial(unsigned channel);

    SerialOutput serial_out_;

private:
    void next_disc();

    std::mutex serial_mutex_;
    std::deque<std::pair<unsigned, u8>> serial_in_;
    std::atomic<bool> serial_pending_{false};

    std::unique_ptr<ScsiDisk> cdrom_;
    std::vector<std::string> discs_;
    std::size_t disc_ = 0;  // index into discs_
    bool disc_loaded_ = false;
    std::atomic<bool> disc_change_{false};  // host asked for the next disc
};

}  // namespace vb
