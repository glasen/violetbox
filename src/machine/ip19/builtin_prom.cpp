// SPDX-License-Identifier: GPL-2.0-or-later
// The Onyx with the built-in PROM (see firmware/arcs.h): what that has to know
// about the machine, and the state in which the machine's own PROMs hand it to
// IRIX: chips set up, tables of the boards and processors in memory, and all
// processors but the first waiting for work.
#include <algorithm>
#include <cstring>

#include "machine/ip19/ip19.h"
#include "net/install_server.h"

namespace vb::ip19 {

namespace {

// Where IRIX looks for the tables
constexpr u32 kGlobal = 0x400, kBoards = 0x2000, kProcessors = 0x3000, kTablesEnd = 0x4000;
constexpr u32 kBoardSize = 108, kProcessorSize = 64;
constexpr const char* kSerialNumber = "S00001";  // the system controller says so too

// The keyboard's codes as those of a PC's (set 1), which the PROM reads; kFar: with E0 in front.
constexpr u16 kFar = 0x100;
constexpr std::array<u16, 110> kPcCodes = {
    0, 0, 0x1D, 0x3A, 0x36, 0x2A, 0x01, 0x02, 0x0F, 0x10,                             // 0: -, -, Ctrl, Caps Lock, both Shifts, Esc, 1, Tab, q
    0x1E, 0x1F, 0, 0x03, 0x04, 0x11, 0x12, 0x20, 0x21, 0x2C,                          // 10: a s - 2 3 w e d f z
    0x2D, 0x05, 0x06, 0x13, 0x14, 0x22, 0x23, 0x2E, 0x2F, 0x07,                       // 20: x 4 5 r t g h c v 6
    0x08, 0x15, 0x16, 0x24, 0x25, 0x30, 0x31, 0x09, 0x0A, 0x17,                       // 30: 7 y u j k b n 8 9 i
    0x18, 0x26, 0x27, 0x32, 0x33, 0x0B, 0x0C, 0x19, 0x1A, 0x28,                       // 40: o l ; m , 0 - p [ '
    0x1C, 0x34, 0x35, 0x0D, 0x29, 0x1B, 0x2B, 0x4F, 0x52, 0,                          // 50: Enter . / = ` ] \ pad 1, pad 0, -
    0x0E, 0, 0x4B, 0x50, 0x51, 0x53, 0x47, 0x48, 0x4C, 0x4D,                          // 60: Backspace, Delete, the pad's 4 2 3 . 7 8 5 6
    0, 0, 0, kFar | 0x50, 0x49, 0x4A, 0, 0, 0, 0,                                     // 70: down (73), pad 9, pad -
    kFar | 0x48, kFar | 0x1C, 0x39, 0, 0, 0x1D, 0, 0, 0, 0,                           // 80: up, pad Enter, space, both Alts, Ctrl
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,                                                     // 90
    0, 0, 0, 0, 0, 0, 0, kFar | 0x35, 0x37, 0x4E,                                     // 100: pad / * +
};

}  // namespace

void Machine::use_builtin_prom() {
    // The IO4 board's flash holds no PROM, only a version number, 4.21: IRIX 6.5.22 brings
    // that one, and its installation then finds the board up to date.
    config_.io4_flash.assign(0x18, 0xFF);
    std::ranges::copy(std::array<u8, 4>{0, 0, 421 >> 8, 421 & 0xFF}, config_.io4_flash.begin() + 0x14);
    const bool r10000 = board_ == Board::IP25;
    using Setting = firmware::Arcs::Setting;
    firmware::Arcs::Host h;
    h.rom_base = kProm;
    // The R4400's PROM has 32-bit calls too, though IRIX 6.5's kernel has 64 bits.
    h.wide = r10000;
    h.status = r10000 ? 0x24400080 : 0x24410080;  // 64-bit addresses, all floating-point registers; R4400: memory errors are none
    h.cache_mode = 5;                             // coherent
    h.ram_bytes = config_.ram_mb << 20;
    h.ram_end = std::min(h.ram_bytes, 256u << 20);  // (above it, uncached addresses are I/O)
    h.own_pages = kTablesEnd / 4096;
    h.processors = processors();
    h.cpu_hz = hz_;
    h.scache_bytes = 1u << 20;
    h.system = r10000 ? "SGI-IP25" : "SGI-IP19", h.machine = config_.machine_name;
    h.cpu = config_.cpu_name, h.board = config_.graphics ? config_.graphics_name : "No graphics";
    if (config_.graphics) h.graphics = "SGI-RealityEngine2";
    h.serial = "EPC tty", h.scsi = "WD33C95A", h.network = "et0", h.audio = "Audio/Serial Option", h.keyboard = "keyboard", h.mouse = "mouse";
    // (IRIX's layout 10)
    h.settings = {
        {"SystemPartition", 4, 48}, {"OSLoader", 52, 18}, {"OSLoadFilename", 70, 28}, {"OSLoadOptions", 98, 12}, {"OSLoadPartition", 150, 48},
        {"AutoLoad", 198, 1, Setting::Form::YesNo}, {"TimeZone", 142, 8}, {"root", 199, 20}, {"console", 2, 2}, {"pagecolor", 110, 6},
        {"dbaud", 116, 5}, {"rbaud", 790, 5}, {"dbgtty", 121, 20}, {"diskless", 141, 1}, {"diagmode", 219, 2},
        {"netaddr", 221, 4, Setting::Form::NetAddress}, {"nogfxkbd", 225, 1}, {"keybd", 226, 5}, {"lang", 231, 6}, {"scsiretries", 271, 1},
        {"scsihostid", 272, 1}, {"sgilogo", 273, 1}, {"nogui", 274, 1}, {"nonstop", 275, 1}, {"rebound", 871, 1}, {"piggyback_reads", 873, 1},
        {"passwd_key", 237, 17}, {"netpasswd_key", 254, 17},
    };
    char address[18];
    const auto& m = config_.mac;
    std::snprintf(address, sizeof address, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    h.environment = {{"eaddr", address}};
    h.scsi_adapters = S1::kChannels;
    for (std::size_t i = 0; i < disks_.size(); ++i)
        if (const auto& d = config_.drives[i]; d.channel == 0) h.drives.push_back({d.id, d.kind == ScsiDisk::Kind::CdRom, disks_[i].get()});
    if (cdrom()) h.drives.push_back({4, true, cdrom()});
    h.read_nvram = [this](unsigned at) { return nvram_[at]; };
    h.write_nvram = [this](unsigned at, u8 v) {
        nvram_changes_ += nvram_[at] != v;
        nvram_[at] = v;
    };
    h.finish_nvram = [this] { sum_nvram(); };
    h.time = [this] {
        const auto number = [this](unsigned reg) -> unsigned {
            const u8 v = rtc_read(reg);
            return rtc_regs_[0x0B] & 0x04 ? v : (v >> 4) * 10u + (v & 15u);
        };
        return firmware::Arcs::Time{1970 + number(9), number(8), number(7), number(4), number(2), number(0), 0};
    };
    h.put = [this](u8 c) {
        if (serial_out_) serial_out_(1, c);
        if (on_serial) on_serial(kConsoleDuart, kConsoleChannel, c);
    };
    h.get = [this] { return take_serial(1); };
    h.waiting = [this] { return serial_waiting(); };
    if (config_.graphics) h.board_version = [this] { return venice_->raster().starts(); };
    h.key = [this] { return prom_input(); };
    if (!config_.install_folder.empty()) {
        const auto server = std::make_shared<net::InstallServer>(config_.install_folder, nullptr);
        h.network_file = [server](const std::string& path) { return server->resolve(path); };
        h.distributions = [server] { return server->distributions(); };
    }
    h.restart = [this] { reset_pending_ = true; };
    h.power_off = [this] { powered_off_ = true; };
    firmware_ = std::make_unique<firmware::Arcs>(cpus_[0]->cpu, bus_, std::span<u8>(config_.cpu_prom), std::move(h));
    bus_.set_rom_write_handler([this](u64 paddr) {
        if (const u32 at = paddr & 0x1FFFFFFF; current_ == 0 && at >= kProm && firmware_->rom_written(at - kProm)) cpus_[0]->cpu.request_stop();
    });
}

// What the keyboard and the mouse have sent, as a PC's would.
std::optional<std::pair<u8, bool>> Machine::prom_input() {
    Z85230& d = duarts_[kKeyboardDuart];
    while (prom_input_.empty() && d.rx_ready(kKeyboardChannel)) {
        const u8 code = d.read_data(kKeyboardChannel), key = code & 0x7F;
        const u16 pc = key < kPcCodes.size() ? kPcCodes[key] : u16{0};
        if (!pc) continue;
        if (pc & kFar) prom_input_.emplace_back(u8{0xE0}, false);
        prom_input_.emplace_back(static_cast<u8>((pc & 0x7F) | (code & 0x80)), false);
    }
    while (prom_input_.empty() && d.rx_ready(kMouseChannel)) {
        const u8 b = d.read_data(kMouseChannel);
        if ((b & 0xF8) == 0x80) prom_mouse_.clear();  // the first of five
        else if (prom_mouse_.empty()) continue;
        prom_mouse_.push_back(b);
        if (prom_mouse_.size() < 5) continue;
        const auto moved = [this](unsigned first) { return static_cast<s8>(prom_mouse_[first]) + static_cast<s8>(prom_mouse_[first + 2]); };
        const int right = moved(1), up = moved(2);
        const bool left_button = !(prom_mouse_[0] & 4);
        prom_input_.emplace_back(static_cast<u8>(8 | (left_button ? 1 : 0) | (right < 0 ? 0x10 : 0) | (up < 0 ? 0x20 : 0)), true);
        prom_input_.emplace_back(static_cast<u8>(right), true);
        prom_input_.emplace_back(static_cast<u8>(up), true);
        prom_mouse_.clear();
    }
    if (prom_input_.empty()) return std::nullopt;
    const auto first = prom_input_.front();
    prom_input_.pop_front();
    return first;
}

void Machine::leave_as_prom() {
    nvram_changes_ += nvram_[kNvramRequest] != 0;
    nvram_[kNvramRequest] = 0;  // it has been heard
    prom_input_.clear();
    prom_mouse_.clear();
    // The IO4 board: its first windows, and its adapters.
    config_write(kIo4Slot, 0x00, 1);
    config_write(kIo4Slot, 0x01, 1);
    config_write(kIo4Slot, 0x02, 1u << kEpcAdapter | 1u << kAudioAdapter | 1u << kS1Adapter | (config_.graphics ? 1u << kGraphicsAdapter | 1u << kVmeAdapter : 0));
    epc_write(0xA410, 0x3FF);  // its devices are out of reset
    // The serial ports. The console's does not receive: the PROM takes what is typed itself, until the kernel sets the port up.
    const auto port = [this](unsigned duart, unsigned channel, unsigned baud, bool receives) {
        constexpr unsigned kClock = 3672000;
        const unsigned divisor = (kClock + 16 * baud) / (32 * baud) - 2;
        const std::pair<u8, u8> values[] = {
            {u8{4}, u8{0x44}}, {u8{3}, u8{0xC0}}, {u8{5}, u8{0x60}}, {u8{11}, u8{0x50}},  // 8 bits, a stop bit, clock / 16, by the generator
            {u8{12}, static_cast<u8>(divisor)}, {u8{13}, static_cast<u8>(divisor >> 8)}, {u8{14}, u8{1}},
            {u8{3}, static_cast<u8>(receives ? 0xC1 : 0xC0)}, {u8{5}, u8{0xEA}},
        };
        for (const auto& [reg, value] : values) duarts_[duart].write_control(channel, reg), duarts_[duart].write_control(channel, value);
    };
    port(kKeyboardDuart, kKeyboardChannel, 600, true);
    port(kKeyboardDuart, kMouseChannel, 4800, true);
    port(kConsoleDuart, kConsoleChannel, 9600, false);
    // The graphics board runs. (IRIX 5.3 would set it up itself, but only with the programs in SGI's ROM.)
    if (config_.graphics) venice_->leave_running();
    // The system controller has its boot master.
    master_known_ = true;
    panel_.text = "Built-in PROM";
    panel_.processors = "B" + std::string(processors() - 1, '+');

    write_tables();
    for (unsigned n = 1; n < processors(); ++n) firmware_->park(cpus_[n]->cpu, 0xFFFFFFFFA0000000u | (kProcessors + n * kProcessorSize));
}

// IRIX does not look for the boards itself, but takes them from here.
void Machine::write_tables() {
    std::fill(ram_.begin() + kGlobal, ram_.begin() + 0x1000, u8{0});
    std::fill(ram_.begin() + kBoards, ram_.begin() + kTablesEnd, u8{0});
    const auto put = [this](u32 at, std::initializer_list<u32> bytes) {
        for (const u32 b : bytes) ram_[at++] = static_cast<u8>(b);
    };
    const auto put32 = [this](u32 at, u32 v) {
        for (unsigned i = 0; i < 4; ++i) ram_[at + i] = static_cast<u8>(v >> (24 - 8 * i));
    };
    constexpr u32 kAbsent = 0xFF;
    constexpr u32 kCacheLog = 20;  // 1 MB
    const bool r10000 = board_ == Board::IP25;

    put32(kGlobal, 0x58464552);
    put32(kGlobal + 0x10, kCpuSlot << 2);  // the first processor
    put32(kGlobal + 0x28, config_.dip_switches);

    // Of each slot: the board's own part, then its type, revision, whether it is in use, what it was at the last start, what is wrong with it, the slot.
    const auto board = [&](unsigned slot, u32 type, u32 revision) {
        put(kBoards + slot * kBoardSize + 100, {type, revision, type ? 1u : 0u, type, type ? 0 : kAbsent, slot});
        return kBoards + slot * kBoardSize;
    };
    for (unsigned slot = 0; slot < 16; ++slot) board(slot, 0, 0);

    const u32 cpus = board(kCpuSlot, r10000 ? 0x13 : 0x11, 3);
    for (unsigned n = 0; n < kMaxProcessors; ++n) {
        const bool there = n < processors();
        const u32 at = cpus + n * 16 + 8;  // (before that, how to start it; not used)
        if (there) put(at, {0, 1, 1, 0, n, static_cast<u32>(hz_ / 2e6), kCacheLog, r10000 ? 6u : 13u});  // (the revision of the PROM)
        else put(at, {0, 0, 0, kAbsent, kAbsent});
    }
    put(cpus + 64, {0, processors(), 2});  // the last: of the cache controller

    // The memory board: banks of 64 or 256 MB, a pair of them, one in each half of the board, taking turns.
    const u32 memory = board(kMemSlot, 0x31, 0x10);
    const u32 size = bank_mb() == 64 ? 1 : 3;
    for (unsigned bank = 0; bank < 8; ++bank) {
        const bool there = bank % 4 < bank_pairs();
        const u32 at = memory + bank * 12;
        put32(at, there ? bank % 4 * (bank_mb() << 21 >> 8) : 0);
        if (there) put(at + 4, {kMemSlot, 1, size, 0, bank / 4, 1, size, 2});
        else put(at + 4, {kMemSlot, 1, 7, 0, 0, 0, 7, 0});
    }

    const u32 io4 = board(kIo4Slot, 0x21, 0x13);
    const auto adapter = [&](unsigned n, u32 type, u32 subtype) { put(io4 + n * 12 + 4, {1, type, 0, type, 0, subtype}); };
    adapter(kEpcAdapter, 0x0E, 0);
    adapter(kAudioAdapter, AudioBoard::kAdapterType, 0);
    adapter(kS1Adapter, 0x0D, 0);
    if (config_.graphics) adapter(kGraphicsAdapter, 0x0F, 0x20), adapter(kVmeAdapter, 0x0F, 0x11);
    put(io4 + 96, {1});  // its window

    const u32 machine = kBoards + 16 * kBoardSize;
    put32(machine, 0xDEADBABE);
    put32(machine + 12, kBusHz);
    put32(machine + 16, config_.ram_mb << 20 >> 8);
    put32(machine + 20, kEpcAdapter);
    put32(machine + 24, config_.dip_switches);
    std::memcpy(&ram_[machine + 28], kSerialNumber, std::strlen(kSerialNumber));

    for (unsigned n = 0; n < processors(); ++n) {
        const u32 at = kProcessors + n * kProcessorSize;
        put32(at, 0xBADDEED2);
        put(at + 8, {kCpuSlot << 2 | n, n, 0, r10000 ? 3u : 1u});
        put32(at + 32, kCacheLog);
        put32(at + 52, static_cast<u32>(cpus_[n]->cpu.cp0_read(15)));
    }
}

}  // namespace vb::ip19
