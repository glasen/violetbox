// SPDX-License-Identifier: GPL-2.0-or-later
// Minimal Everest machine: one IP19 board with one R4400, one MC3 memory
// board and one IO4 board with its EPC (serial ports, clock, NVRAM, flash,
// Ethernet) and S1 (SCSI).
// Serial console, SCSI disks and network; optionally RealityEngine2 with keyboard and mouse.
#pragma once

#include <array>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "cpu/r4000/r4000.h"
#include "devices/scsi_disk.h"
#include "devices/z85230.h"
#include "machine/ip19/enet.h"
#include "machine/ip19/keyboard.h"
#include "machine/ip19/s1.h"
#include "machine/ip19/venice.h"
#include "mem/bus.h"

namespace sg::ip19 {

struct Config {
    std::vector<u8> cpu_prom;   // 128 KiB, at 0x1FC00000
    std::vector<u8> io4_flash;  // the IO4 board's flash, as the CPU PROM reads it
    std::vector<u8> nvram;      // 4 KiB; empty: blank
    u16 dip_switches = 0;       // the system controller's virtual DIP switches
    bool jit = true;
    struct Drive {
        unsigned channel, id;
        ScsiDisk::Kind kind;
        std::string path;
    };
    std::vector<Drive> drives;
    bool graphics = false;      // a RealityEngine2 on the IO4
    std::vector<u8> board_rom;  // its ROM; empty: a plain one
    net::NetBackend* network = nullptr;  // null: no cable
};

class Machine {
public:
    static constexpr double kCpuHz = 150e6;
    static constexpr u32 kBusHz = 47619048;  // Everest bus and real-time counter
    static constexpr u32 kRamBytes = 128u << 20;

    explicit Machine(const Config& config);

    void run(u64 cycles);
    mips::R4000& cpu() { return cpu_; }
    void serial_input(u8 byte) { serial_in_.push_back(byte); }
    const std::vector<u8>& nvram() const { return nvram_; }
    std::span<const u8> ram() const { return ram_; }
    u32 ram_word(u32 at) const { return u32{ram_[at]} << 24 | u32{ram_[at + 1]} << 16 | u32{ram_[at + 2]} << 8 | ram_[at + 3]; }

    Keyboard& keyboard() { return keyboard_; }
    const VeniceRaster& raster() const { return venice_.raster(); }

    unsigned prom_fixes = 0;  // functions changed in the PROM's copy, see fix_large_window_code()
    bool prom_cache_fills_skipped = false;  // see skip_cache_fills()

    // Characters the machine prints: on the IO4's console port (duart 2, channel
    // A), and on the CPU board's own port, which leads to the system controller.
    std::function<void(unsigned duart, unsigned channel, u8)> on_serial;
    std::function<void(u8)> on_cc_uart;
    std::function<void(const std::string&)> on_panel;  // the front panel's message line
    // Reports accesses that nothing implements, and what the devices do. Only set it when needed: it takes time.
    void set_trace(const std::function<void(const std::string&)>& cb);

private:
    std::function<void(const std::string&)> on_trace_;
    static constexpr unsigned kCpuSlot = 1, kMemSlot = 2, kIo4Slot = 3;
    static constexpr unsigned kEpcAdapter = 1, kS1Adapter = 4, kGraphicsAdapter = 5;
    static constexpr unsigned kConsoleDuart = 2, kConsoleChannel = 0;
    static constexpr unsigned kKeyboardDuart = 0, kKeyboardChannel = 0, kMouseChannel = 1;

    struct Region final : Device {
        using Read = bool (Machine::*)(u32, unsigned, u64&);
        using Write = bool (Machine::*)(u32, unsigned, u64);
        Region(Machine& m, const char* n, Read r, Write w) : machine(m), label(n), rd(r), wr(w) {}
        const char* name() const override { return label; }
        bool read(u32 o, unsigned s, u64& v) override { return (machine.*rd)(o, s, v); }
        bool write(u32 o, unsigned s, u64 v) override { return (machine.*wr)(o, s, v); }
        Machine& machine;
        const char* label;
        Read rd;
        Write wr;
    };

    bool local_read(u32 off, unsigned size, u64& v);
    bool local_write(u32 off, unsigned size, u64 v);
    bool small_read(u32 off, unsigned size, u64& v);
    bool small_write(u32 off, unsigned size, u64 v);
    bool large_read(u32 off, unsigned size, u64& v);
    bool large_write(u32 off, unsigned size, u64 v);

    u64 cc_read(u32 reg);
    void cc_write(u32 reg, u64 v);
    u64 config_read(unsigned slot, unsigned reg);
    void config_write(unsigned slot, unsigned reg, u64 v);
    bool epc_read(u32 off, u64& v);
    bool epc_write(u32 off, u64 v);
    u8 rtc_read(unsigned reg);
    void bad_adapter();
    bool to_input_port(unsigned channel, u8 b);
    void fix_large_window_code();
    void skip_cache_fills();

    u64 rtc() const;
    void send_interrupt(u32 vector);
    void update_interrupts();
    void schedule_compare();
    u32 compare() const;
    void set_epc_source(u32 bit, bool level);
    void epc_changed(u32 before);
    void uart_to_controller(u8 byte);
    void controller_command();
    void to_cc_uart(const std::string& s);
    void trace(const char* what, u64 where, unsigned size, u64 value, bool write);

    Config config_;
    std::vector<u8> ram_, nvram_;
    Bus bus_;
    mips::R4000 cpu_;
    Scheduler scheduler_;
    Region local_, small_, large_;

    // CPU board
    std::array<u64, 2> pending_{};  // interrupt levels 0-63, 64-127
    u32 cel_ = 0, group_mask_ = 0, enables_ = 0;
    bool compare_pending_ = false, uart_pending_ = false;
    std::map<u32, u64> cc_regs_;  // registers that only hold a value
    std::array<u8, 0x800> earom_{};
    std::vector<u64> bus_tags_;
    std::array<std::array<u64, 256>, 16> cfg_{};
    Timer compare_timer_, controller_timer_, serial_timer_;

    // System controller, at the other end of the CPU board's port
    std::deque<u8> cc_rx_;
    std::string command_;
    bool in_command_ = false, master_known_ = false;

    // IO4
    std::vector<u8> map_ram_;
    std::array<Z85230, 3> duarts_;
    S1 s1_;
    Enet enet_;
    Venice venice_;
    Keyboard keyboard_;
    std::vector<std::unique_ptr<ScsiDisk>> disks_;
    std::map<u32, u64> epc_regs_;
    u32 epc_status_ = 0, epc_mask_ = 0, epc_reset_ = 0;
    unsigned rtc_index_ = 0, xram_page_ = 0;
    std::array<u8, 128> rtc_regs_{};
    std::time_t started_ = std::time(nullptr);
    std::deque<u8> serial_in_;
};

}  // namespace sg::ip19
