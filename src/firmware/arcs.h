// SPDX-License-Identifier: GPL-2.0-or-later
// The built-in PROM: an ARCS firmware that runs on the host, so that a machine
// starts without an SGI PROM. The guest sees a ROM with the entry points that
// sash and IRIX call. Each is a "gate": a store to the ROM's last page, which
// tells the emulator the number of the call, and a loop that waits. The call
// is then done here, on the registers and the memory, and the processor goes
// on at the caller's return address.
//
// Machines older than ARCS (the Indigo with the R3000) have other calls, each
// at 8 times its number from the ROM's start, and other settings;
// `before_arcs` tells. What is here of them is what IRIX 4.0.5 and 5.3 use.
//
// For a processor that runs IRIX's 64-bit kernels (the R10000) the interface has
// 64-bit numbers and addresses; `wide` tells.
//
// It talks over the serial console, or with a graphics board over the screen
// (see screen.h), the keyboard and the mouse. It needs no memory of its
// own but the system parameter block (physical page 1): tables, settings and
// what the calls return lie in the ROM.
#pragma once

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/types.h"
#include "cpu/processor.h"
#include "cpu/r4000/r4000.h"
#include "devices/scsi_disk.h"
#include "firmware/screen.h"
#include "firmware/volume.h"
#include "mem/bus.h"

namespace vb::firmware {

class Arcs {
public:
    // A setting and its place in the machine's NVRAM.
    struct Setting {
        enum class Form { Text, YesNo, NetAddress, EthernetAddress };
        const char* name;
        unsigned offset, length;
        Form form = Form::Text;
    };
    struct Drive {
        unsigned id = 0;
        bool cdrom = false;
        ScsiDisk* disk = nullptr;
    };
    struct Time {
        unsigned year, month, day, hour, minute, second, hundredths;
    };
    // What it needs from the machine around it.
    struct Host {
        bool wide = false, before_arcs = false;
        u32 status = 0x30400000;  // the status register programs start with: exceptions go to the ROM until a kernel has its own
        unsigned cache_mode = 3;  // of KSEG0
        u32 rom_base = 0x1FC00000;  // physical
        u32 ram_base = 0, ram_bytes = 0;
        u32 stack_top = 0;  // below it go the arguments and the stack of the programs it starts; 0: ram_end
        u32 sound_revision = 0;  // of the Indigo's sound processor (0: there is none)
        u32 ram_end = 0;  // of the memory from ram_base on without a gap, which programs get
        unsigned own_pages = 2;  // the first ones, which they do not: exception vectors, parameter block, a machine's own tables
        unsigned processors = 1;
        double cpu_hz = 0;
        u32 scache_bytes = 0;
        unsigned scsi_adapters = 1;  // the drives are on the first
        std::string system;    // "SGI-IP22"
        // What its devices are called
        std::string serial = "IP22 tty", scsi = "WD33C93A", network = "ec0", audio = "HAL2", keyboard = "pckbd", mouse = "pcms";
        std::string graphics;  // the board's name; empty: none
        std::string machine, cpu, board;  // the names people know, to show
        std::vector<Setting> settings;
        std::vector<std::pair<std::string, std::string>> environment;  // more of it, which cannot be changed
        std::vector<Drive> drives;
        // The server on the network, 10.0.2.2: a path's file on the host (empty: there is none), and
        // the folders with installation tools. Not set: no server.
        std::function<std::string(const std::string&)> network_file;
        std::function<std::vector<std::string>()> distributions;
        std::function<u8(unsigned)> read_nvram;
        std::function<void(unsigned, u8)> write_nvram;
        std::function<void()> finish_nvram;  // after changes (its checksum)
        std::function<Time()> time;
        std::function<u64()> board_version;      // the graphics board, if there is one: changes when it has a picture of its own
        std::function<std::optional<std::pair<u8, bool>>()> key;  // a byte from the keyboard, or (true) the mouse
        std::function<void(u8)> put;             // the serial console
        std::function<std::optional<u8>()> get;
        std::function<bool()> waiting;  // get() has something
        std::function<void()> power_on;  // sets the chips up as a PROM leaves them; may be left out
        std::function<void()> restart, power_off;
    };

    // `rom`: the machine's ROM, which the guest cannot write to.
    Arcs(mips::Processor& cpu, Bus& bus, std::span<u8> rom, Host host);

    // With the machine's reset.
    void reset();
    // Has another of the machine's processors wait in the ROM for work. It finds that in its block of memory, whose
    // layout is the Onyx's: at 12 the address to call (0: none yet), at 44 the argument, at 56 the stack.
    void park(mips::R4000& other, u64 block) const;
    // The first processor has stored to the ROM at `offset`; true if that is a call.
    bool rom_written(u32 offset);
    // A call waits to be done, or goes on (reading the console, say).
    bool pending() const { return task_ != Task::None; }
    // Does what can be done now. With pending() still true: ask again later.
    void service();
    // The PROM's picture, while it is the one to show; else null: the board's.
    Display* picture();
    const Screen& screen() const { return screen_; }

private:
    enum class Task { None, Call, Autoboot, Monitor, Menu };
    struct Open {
        enum class Kind { Console, Disk, File, Directory } kind = Kind::Console;
        ScsiDisk* disk = nullptr;
        u64 base = 0, size = 0, position = 0;
        File file;
        std::vector<std::string> names;  // a directory's
        bool readable = true, writable = false;
        u32 type = 0;  // the component's
        std::string name;
    };
    struct Device {
        enum class Kind { None, Console, Disk, Network } kind = Kind::None;
        const Drive* drive = nullptr;
        unsigned partition = 0;
        std::string file;
    };
    // What IRIX can be installed from.
    struct Source {
        std::string name, tools;  // the CD's volume header, or the archive on the network
        std::string loader;
    };
    struct Item {  // of the menu
        std::string name;
        Screen::Icon icon;
    };
    struct Running {
        std::array<u64, 32> registers{};  // of the program that started this one
        u64 low = 0, high = 0;
        bool called = false;  // started by a program, not by the PROM
    };
    struct Component {
        u32 parent = 0, child = 0, peer = 0;  // indices, 0 for none
        u32 type = 0, key = 0;
        std::string name;
    };

    // Guest memory, by addresses that are not mapped
    u8* memory(u64 address) const;
    bool get(u64 address, u8* out, std::size_t size) const;
    bool put(u64 address, const u8* data, std::size_t size);
    bool put32(u64 address, u32 value);
    bool put_long(u64 address, u64 value);  // of the interface's size
    u64 ram_address(u32 physical) const { return (host_.wide ? 0xA800000000000000u : 0xFFFFFFFF80000000u) + physical; }
    u32 long_size() const { return host_.wide ? 8 : 4; }
    std::string text(u64 address) const;
    // The ROM's contents
    void rom32(u32 offset, u32 value);
    void rom_long(u32 offset, u64 value);
    u64 rom_address(u32 offset) const { return 0xFFFFFFFFA0000000u | (host_.rom_base + offset); }
    u32 rom_offset(u64 address) const;  // ~0: it is not in the ROM
    void gate(u32 offset, u32 number);
    void write_tables();
    void write_components();
    void write_parameter_block();
    void write_memory_list();

    // Settings
    std::string saved(const Setting& s) const;
    u32 save(const Setting& s, const std::string& value);
    void load_environment();
    void define_needed();
    const std::string* environment(const std::string& name) const;
    void define(const std::string& name, const std::string& value);  // empty: removes it
    // What the settings name
    std::string start_partition() const { return *environment(host_.before_arcs ? "path" : "SystemPartition"); }
    std::string start_program() const { return host_.before_arcs ? *environment("bootfile") : start_partition() + *environment("OSLoader"); }
    bool starts_by_itself() const;
    u32 set_environment(const std::string& name, const std::string& value);
    u64 environment_text(const std::string& name, const std::string& value);

    // The calls; what they return goes to v0
    bool call(unsigned number);  // false: not finished
    u64 old_call(unsigned number);
    u32 nvram_table(u64 buffer, u32 size);  // returns how much did not fit
    u32 open(const std::string& path, u32 mode, u64 result);
    u32 read(u32 fd, u64 buffer, u32 count, u64 result, bool& finished);
    u32 write(u32 fd, u64 buffer, u32 count, u64 result);
    u32 seek(u32 fd, u64 offset, u32 how);
    u32 directory_entries(u32 fd, u64 buffer, u32 count, u64 result);
    u32 file_information(u32 fd, u64 buffer);
    u32 control(u32 fd, u32 command, u64 argument);
    Open* opened(u32 fd);

    static bool parse(const std::string& path, std::vector<std::pair<std::string, unsigned>>& parts, std::string& rest);
    u32 find_device(const std::string& path, Device& out) const;
    u32 open_file(const std::string& path, bool directory, Open& out) const;
    u32 open_network_file(const std::string& path, Open& out) const;
    static ReadAt reader(ScsiDisk& disk, u64 base, u64 size);

    // Programs
    u32 load(const std::string& path, u64 top, u64& entry, u64& low, u64& high);
    u64 room() const;  // what lies below this address is free
    void start(u64 entry, u64 stack, u64 argc, u64 argv, u64 envp, u64 low, u64 high, bool called);
    u32 run(std::vector<std::string> arguments);  // from the PROM itself
    void program_returned();

    // The console
    void say(const std::string& text);
    void read_keyboard();
    void keyboard_byte(u8 code);
    void mouse_byte(u8 value);
    std::optional<u8> next_key();    // characters, and the keys of the menu
    std::optional<u8> next_character();
    bool character_waiting();
    void take_screen();
    std::string configuration() const;  // the machine's, in a line
    void open_window();
    // After power-on, with the settings that ask for it: the menu, or the monitor on the serial console.
    void wait_for_user();
    void enter_menu();
    void choose_source(std::vector<Source> sources);
    void show_menu(std::vector<Item> items);
    void draw_menu();
    void choose(std::size_t item);
    void autoboot();
    std::vector<Source> sources() const;
    // IRIX's loader, on a CD or in the archive on the network
    const char* installer(bool archive) const { return host_.before_arcs ? (archive ? "sash.IP12" : "sashIP12") : host_.wide ? "sash64" : "sashARCS"; }
    std::string install(const Source& source);  // returns what is wrong, if it cannot start
    void enter_monitor();
    void monitor_key(u8 c);
    void command(const std::string& line);
    void show_hardware();

    mips::Processor& cpu_;
    Bus& bus_;
    std::span<u8> rom_;
    Host host_;
    Task task_ = Task::None;
    unsigned number_ = 0;
    bool stay_ = false;  // over a restart: do not start the system
    std::string notice_;  // for the menu, over a restart too
    Screen screen_;
    bool graphical_ = false;   // the console is the screen
    bool window_ = false;      // which shows the text window
    u64 board_version_ = 0;    // when the PROM took the screen
    std::deque<u8> keys_;
    bool shift_ = false, control_ = false, caps_ = false, extended_ = false;
    std::vector<u8> packet_;   // from the mouse
    bool button_ = false, clicked_ = false;
    std::vector<Item> items_;  // of the menu
    std::vector<Source> sources_;     // which it lets choose from, if there are any
    std::size_t chosen_ = 0;
    u64 autoboot_at_ = 0;
    u8 last_put_ = 0;
    u32 read_done_ = 0;  // of a console read that waits
    std::string line_;
    std::vector<std::optional<Open>> files_;
    std::vector<Running> running_;
    std::vector<std::pair<std::string, std::string>> environment_;
    u32 text_end_ = 0;
    std::vector<Component> components_;
};

}  // namespace vb::firmware
