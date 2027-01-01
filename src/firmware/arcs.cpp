// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/arcs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "core/log.h"
#include "firmware/program.h"

namespace vb::firmware {

namespace {

// ARCS error numbers
enum Error : u32 {
    kOk = 0, kNoAccess = 2, kBadFile = 4, kFault = 6, kInvalid = 7, kIoError = 8, kIsDirectory = 9, kTooManyFiles = 10,
    kNoDevice = 13, kNoEntry = 14, kNotExecutable = 15, kNoMemory = 16, kNotDirectory = 18, kNoFileSystem = 20, kReadOnly = 21,
    kTryAgain = 3,
};

// The gates: ARCS's calls in the order of its table, SGI's own, then ours.
enum Call : unsigned {
    kLoad, kInvoke, kExecute, kHalt, kPowerDown, kRestart, kReboot, kInteractive, kReserved1, kGetPeer, kGetChild, kGetParent,
    kGetConfigData, kAddChild, kDeleteComponent, kGetComponent, kSaveConfiguration, kGetSystemId, kGetMemoryDescriptor, kReserved2,
    kGetTime, kGetRelativeTime, kGetDirectoryEntry, kOpen, kClose, kRead, kGetReadStatus, kWrite, kSeek, kMount, kGetEnvironment,
    kSetEnvironment, kGetFileInformation, kSetFileInformation, kFlushAllCaches, kArcsCalls,
    kIoctl = kArcsCalls, kGetNvramTable, kLoadAbs, kInvokeAbs, kExecuteAbs, kRegisterFs, kUnregisterFs, kSignal, kGetTextport,
    kSgiVersion, kCpuId, kBusInfo, kCpuFrequency, kLastCall,
    kPowerOn = kLastCall, kReturned, kException,
    kOldCalls, kGates = kOldCalls + 64,
};
// Of the calls before ARCS, those IRIX makes.
enum OldCall : unsigned { kOldRestart = 2, kOldReinit, kOldReboot, kOldAutoboot, kOldSetEnvironment = 34, kOldEthernetAddress = 53, kOldNvramTable = 58 };

// The ROM's layout
constexpr u32 kEntries = 8, kGatesAt = 0x1000, kGateSize = 16, kWaitingLoop = 0x1800, kCopyAddress = 0x1900;
constexpr u32 kArcsTable = 0x2000, kSgiTable = 0x2200, kSystemId = 0x2300, kEthernetAddress = 0x2310, kTime = 0x2320;
constexpr u32 kComponents = 0x3000, kComponentSize = 64, kIdentifiers = 0x4000;  // (36 or 56 bytes of each are used)
constexpr u32 kMemoryList = 0x5000;
constexpr u32 kText = 0x10000, kTextEnd = 0x60000;
constexpr u32 kDoorbell = 0x7F000;

constexpr u32 kParameterBlock = 0x1000;
constexpr u32 kRestartBlock = 0x1100, kSaveArea = 512;  // in the same page; programs note the state of the boot in it
constexpr u32 kArcsCopy = 0x1800, kSgiCopy = 0x1C00;    // so are copies of the tables of calls
constexpr u32 kOldRestartBlock = 0x400;  // before ARCS
constexpr u32 kPage = 4096, kStack = 0x10000;
constexpr u32 kSector = 512;
constexpr const char* kServer = "10.0.2.2";
constexpr const char* kNoSource = "There is no CD with IRIX's installation tools in the drive, and no folder with them on the network.";

// Keys that are no characters
enum Key : u8 { kUp = 0x80, kDown };
constexpr Screen::Box kStopPanel{(Screen::kWidth - 410) / 2, (Screen::kHeight - 120) / 2, 410, 120};  // in the middle
constexpr std::size_t kMostSources = 7;  // in the menu, whose last item leads back
constexpr Screen::Box menu_button(std::size_t n, bool wide) { return {140, 280 + static_cast<int>(n) * 82, wide ? 1000 : 440, Screen::kIconButton}; }

// ARCS component classes and types
enum Class : u32 { kSystemClass, kProcessorClass, kCacheClass, kMemoryClass, kAdapterClass, kControllerClass, kPeripheralClass };
enum Type : u32 {
    kArc, kCpu, kFpu, kPrimaryICache, kPrimaryDCache, kSecondaryCache = 7, kMemory, kScsiAdapter = 11, kDiskController = 14,
    kCdromController = 16, kSerialController = 18, kNetworkController = 19, kDisplayController = 20, kPointerController = 22,
    kKeyboardController = 23, kAudioController = 24, kDiskPeripheral = 26, kMonitorPeripheral = 30, kPointerPeripheral = 32,
    kKeyboardPeripheral = 33, kLinePeripheral = 35, kNetworkPeripheral = 36,
};
enum Flag : u32 { kRemovable = 4, kConsoleIn = 8, kConsoleOut = 16, kInput = 32, kOutput = 64 };

u32 be32(const u8* p) { return u32{p[0]} << 24 | u32{p[1]} << 16 | u32{p[2]} << 8 | p[3]; }
void put_be32(u8* p, u32 v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<u8>(v >> (24 - 8 * i));
}
void put_be64(u8* p, u64 v) { put_be32(p, static_cast<u32>(v >> 32)), put_be32(p + 4, static_cast<u32>(v)); }
void put_be16(u8* p, u32 v) { p[0] = static_cast<u8>(v >> 8), p[1] = static_cast<u8>(v); }
u64 extended(u32 v) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(v))); }
u32 physical(u64 address) { return static_cast<u32>(physical_address(address).value_or(~0u)); }

template <typename... A>
std::string format(const char* f, A... a) {
    char s[512];
    std::snprintf(s, sizeof s, f, a...);
    return s;
}

const char* explain(u32 error) {
    switch (error) {
        case kNoDevice: return "no such device";
        case kNoEntry: return "no such file";
        case kNoFileSystem: return "no file system on the device";
        case kNotExecutable: return "not a program";
        case kNoMemory: return "not enough memory";
        case kIsDirectory: return "is a directory";
        case kNotDirectory: return "not a directory";
        case kIoError: return "I/O error";
        default: return "cannot do that";
    }
}

}  // namespace

Arcs::Arcs(mips::Processor& cpu, Bus& bus, std::span<u8> rom, Host host) : cpu_(cpu), bus_(bus), rom_(rom), host_(std::move(host)) {
    write_tables();
}

void Arcs::reset() {
    task_ = Task::None;
    read_done_ = 0;
    line_.clear();
    files_.assign(2, Open{});  // standard input and output
    files_[0]->type = files_[1]->type = kLinePeripheral;
    files_[1]->readable = false, files_[1]->writable = true;
    running_.clear();
    keys_.clear();
    packet_.clear();
    shift_ = control_ = caps_ = extended_ = button_ = clicked_ = window_ = false;
    load_environment();
    write_components();
}

bool Arcs::rom_written(u32 offset) {
    if (offset < kDoorbell || (offset - kDoorbell) / 4 >= kGates || task_ != Task::None) return false;
    number_ = (offset - kDoorbell) / 4;
    task_ = Task::Call;
    return true;
}

void Arcs::service() {
    switch (task_) {
        case Task::None: return;
        case Task::Call: {
            const u64 back = cpu_.general_register(31);
            task_ = Task::None;  // a call may start another task instead of returning
            const u64 pc = cpu_.program_counter();
            if (!call(number_)) {
                task_ = Task::Call;
                return;
            }
            if (task_ == Task::None && cpu_.program_counter() == pc) cpu_.set_pc(back);
            return;
        }
        case Task::Autoboot:
            while (const auto c = next_key()) {
                if (*c != 0x1B) continue;
                wait_for_user();
                return;
            }
            if (std::exchange(clicked_, false) && kStopPanel.holds(screen_.pointer_x(), screen_.pointer_y())) return wait_for_user();
            if (cpu_.cycles() >= autoboot_at_) autoboot();
            return;
        case Task::Monitor:
            while (task_ == Task::Monitor) {
                const auto c = next_character();
                if (!c) return;
                monitor_key(*c);
            }
            return;
        case Task::Menu: {
            const auto c = next_key();
            const std::size_t items = items_.size();
            if (std::exchange(clicked_, false)) {
                for (std::size_t n = 0; n < items; ++n)
                    if (menu_button(n, !sources_.empty()).holds(screen_.pointer_x(), screen_.pointer_y())) return choose(n);
            }
            if (!c) return;
            if (*c == 0x1B && !sources_.empty()) return enter_menu();
            if (*c >= '1' && *c < '1' + items) return choose(*c - std::size_t{'1'});
            if (*c == '\r') return choose(chosen_);
            if (*c == kUp || *c == kDown) {
                chosen_ = (chosen_ + (*c == kUp ? items - 1 : 1)) % items;
                draw_menu();
            }
            return;
        }
    }
}

// ---- Guest memory and the ROM ---------------------------------------------

u8* Arcs::memory(u64 address) const {
    const auto at = physical_address(address);
    return at ? bus_.host_read_ptr(*at) : nullptr;
}

bool Arcs::get(u64 address, u8* out, std::size_t size) const {
    while (size) {
        const std::size_t part = std::min<std::size_t>(size, kPage - address % kPage);
        const u8* const p = memory(address);
        if (!p) return false;
        std::memcpy(out, p, part);
        address += part, out += part, size -= part;
    }
    return true;
}

bool Arcs::put(u64 address, const u8* data, std::size_t size) {
    const auto at = physical_address(address);
    return at && bus_.write_block(*at, data, size);
}

bool Arcs::put32(u64 address, u32 value) {
    u8 b[4];
    put_be32(b, value);
    return put(address, b, sizeof b);
}

bool Arcs::put_long(u64 address, u64 value) {
    if (!host_.wide) return put32(address, static_cast<u32>(value));
    u8 b[8];
    put_be64(b, value);
    return put(address, b, sizeof b);
}

std::string Arcs::text(u64 address) const {
    std::string s;
    for (u8 c = 0; s.size() < 4096 && get(address, &c, 1) && c; ++address) s.push_back(static_cast<char>(c));
    return s;
}

void Arcs::rom32(u32 offset, u32 value) { put_be32(&rom_[offset], value); }

void Arcs::rom_long(u32 offset, u64 value) { host_.wide ? put_be64(&rom_[offset], value) : put_be32(&rom_[offset], static_cast<u32>(value)); }

u32 Arcs::rom_offset(u64 address) const {
    const auto at = physical_address(address);
    return at && *at >= host_.rom_base && *at < host_.rom_base + rom_.size() ? static_cast<u32>(*at) - host_.rom_base : ~0u;
}

void Arcs::gate(u32 offset, u32 number) {
    const u32 bell = static_cast<u32>(rom_address(kDoorbell + number * 4));
    rom32(offset, 0x3C030000u | ((bell + 0x8000) >> 16));      // lui   v1, ...
    rom32(offset + 4, 0xAC630000u | (bell & 0xFFFFu));         // sw    v1, ...(v1)
    rom32(offset + 8, 0x1000FFFFu);                            // b     .
    rom32(offset + 12, 0);                                     // nop
}

void Arcs::write_tables() {
    std::fill(rom_.begin(), rom_.end(), u8{0});
    // Where processors start, and after that SGI's further entry points: there is nothing to go on with, so the monitor
    // takes over. (Only the first processor's calls are heard: others stay at the gate, as they should.)
    for (u32 n = 0; n < kEntries; ++n) {
        const u32 at = n * 8, to = kGatesAt + (n ? kReturned : kPowerOn) * kGateSize;
        rom32(at, 0x10000000u | ((to - at - 4) / 4 & 0xFFFF));  // b     ...; nop
    }
    static constexpr u32 kWait[] = {
        0x8E08000C,  // lw    t0, 12(s0)
        0x1100FFFE,  // beqz  t0, .-4
        0,           // nop
        0xAE00000C,  // sw    zero, 12(s0)
        0xDE1D0038,  // ld    sp, 56(s0)
        0x0100F809,  // jalr  t0
        0x8E04002C,  // lw    a0, 44(s0)
        0x1000FFF8,  // b     the start
        0,           // nop
    };
    for (u32 n = 0; n < std::size(kWait); ++n) rom32(kWaitingLoop + n * 4, kWait[n]);
    if (host_.before_arcs) {
        // The kernel wants the Ethernet address in memory that only the processor can find: so that
        // call is done there. Calls 32 and 48 lie where exceptions go.
        std::vector<u32> copy{0x3C080000u | static_cast<u32>(rom_address(kEthernetAddress)) >> 16};  // lui t0, ...
        for (u32 i = 0; i < 6; ++i) copy.insert(copy.end(), {0x91090000u | (kEthernetAddress + i), 0, 0xA0890000u | i});  // lbu t1, ...(t0); nop; sb t1, i(a0)
        copy.insert(copy.end(), {0x03E00008u, 0});  // jr ra; nop
        for (u32 n = 0; n < copy.size(); ++n) rom32(kCopyAddress + n * 4, copy[n]);
        for (u32 n = 1; n < kGates - kOldCalls; ++n) {
            const u32 at = n * 8, number = n == 32 || n == 48 ? u32{kException} : kOldCalls + n;
            rom32(at, 0x10000000u | (((n == kOldEthernetAddress ? kCopyAddress : kGatesAt + number * kGateSize) - at - 4) / 4 & 0xFFFF));
        }
    } else {
        for (u32 vector : {0x200u, 0x280u, 0x300u, 0x380u}) gate(vector, kException);
    }
    const auto at = [this](unsigned n) { return rom_address(kGatesAt + n * kGateSize); };
    for (unsigned n = 0; n < kGates; ++n) gate(kGatesAt + n * kGateSize, n);
    for (unsigned n = 0; n < kArcsCalls; ++n) rom_long(kArcsTable + n * long_size(), n == kReserved1 || n == kReserved2 ? 0 : at(n));
    for (unsigned n = kArcsCalls; n < kLastCall; ++n) rom_long(kSgiTable + (n - kArcsCalls) * long_size(), at(n));
    std::memcpy(&rom_[kSystemId], "SGI", 3);
}

void Arcs::park(mips::R4000& other, u64 block) const {
    other.cp0_write(12, host_.status);
    other.cp0_write(16, (other.cp0_read(16) & ~u64{7}) | host_.cache_mode);
    other.gpr[16] = block;
    other.set_pc(rom_address(kWaitingLoop));
}

void Arcs::write_components() {
    std::fill(rom_.begin() + kComponents, rom_.begin() + kMemoryList, u8{0});
    components_.assign(1, {});  // 0: none
    u32 identifiers = kIdentifiers;
    const auto add = [&](u32 parent, Class c, Type t, u32 flags, u32 key, const std::string& name) {
        const u32 n = static_cast<u32>(components_.size());
        components_.push_back({parent, 0, 0, t, key, name});
        if (parent) {
            u32* link = &components_[parent].child;
            while (*link) link = &components_[*link].peer;
            *link = n;
        }
        const u32 p = kComponents + n * kComponentSize;
        rom32(p, c), rom32(p + 4, t), rom32(p + 8, flags);
        put_be16(&rom_[p + 12], 1), put_be16(&rom_[p + 14], 10);  // version, revision
        const u32 at = p + 16, size = long_size();                // key, affinity, configuration data, name
        rom_long(at, key), rom_long(at + size, 1);
        if (!name.empty()) {
            rom_long(at + 3 * size, name.size() + 1), rom_long(at + 4 * size, rom_address(identifiers));
            std::memcpy(&rom_[identifiers], name.c_str(), name.size() + 1);
            identifiers += (static_cast<u32>(name.size()) + 4) & ~3u;
        }
        return n;
    };
    // A cache's key: lines in a block (its ways), the line's size as a power of two, 4 KB pages.
    const auto cache = [](u32 ways, u32 line, u32 bytes) {
        u32 log = 0;
        while ((1u << log) < line) ++log;
        return ways << 24 | log << 16 | bytes / kPage;
    };
    const u32 config = static_cast<u32>(cpu_.cp0_read(16));
    const u32 implementation = static_cast<u32>(cpu_.cp0_read(15)) >> 8 & 0xFF;
    const auto* const newer = dynamic_cast<const mips::R4000*>(&cpu_);  // else an R3000
    const bool r4000 = newer && newer->core() == mips::Core::R4000, r10000 = newer && newer->core() == mips::Core::R10000;
    const std::string name = !newer ? "R3000A" : r10000 ? "R10000" : implementation == 0x20 ? "R4600" : implementation == 0x23 ? "R5000"
                             : (cpu_.cp0_read(15) & 0xF0) >= 0x40 ? "R4400" : "R4000";
    const u32 ways = r4000 ? 1 : 2;
    const u32 root = add(0, kSystemClass, kArc, 0, 0, host_.system);
    for (u32 n = 0; n < host_.processors; ++n) {
        const u32 cpu = add(root, kProcessorClass, kCpu, 0, n, "MIPS-" + name);
        add(cpu, kProcessorClass, kFpu, 0, n, "MIPS-" + name + "FPC");
        if (!newer) {
            for (Type t : {kPrimaryICache, kPrimaryDCache}) add(cpu, kCacheClass, t, 0, cache(1, 4, 32u << 10), "");
        } else if (r10000) {
            add(cpu, kCacheClass, kPrimaryICache, 0, cache(2, 64, 0x1000u << (config >> 29 & 7)), "");
            add(cpu, kCacheClass, kPrimaryDCache, 0, cache(2, 32, 0x1000u << (config >> 26 & 7)), "");
            add(cpu, kCacheClass, kSecondaryCache, 0, cache(2, config & 0x2000 ? 128 : 64, host_.scache_bytes), "");
        } else {
            add(cpu, kCacheClass, kPrimaryICache, 0, cache(ways, config & 0x20 ? 32 : 16, 0x1000u << (config >> 9 & 7)), "");
            add(cpu, kCacheClass, kPrimaryDCache, 0, cache(ways, config & 0x10 ? 32 : 16, 0x1000u << (config >> 6 & 7)), "");
            if (host_.scache_bytes) add(cpu, kCacheClass, kSecondaryCache, 0, cache(1, r4000 ? 16u << (config >> 22 & 3) : 32, host_.scache_bytes), "");
        }
        if (n == 0) add(cpu, kMemoryClass, kMemory, 0, host_.ram_bytes / kPage, "main");
    }
    if (!host_.graphics.empty()) {
        const u32 screen = kOutput | (graphical_ ? u32{kConsoleOut} : 0);
        const u32 display = add(root, kControllerClass, kDisplayController, screen, 0, host_.graphics);
        add(display, kPeripheralClass, kMonitorPeripheral, screen, 0, "");
    }
    const u32 network = add(root, kControllerClass, kNetworkController, kInput | kOutput, 0, host_.network);
    add(network, kPeripheralClass, kNetworkPeripheral, kInput | kOutput, 0, "");
    const u32 scsi = add(root, kAdapterClass, kScsiAdapter, 0, 0, host_.scsi);
    for (const Drive& d : host_.drives) {
        const u32 flags = kInput | (d.cdrom ? kRemovable : kOutput);
        const u32 drive = add(scsi, kControllerClass, d.cdrom ? kCdromController : kDiskController, flags, d.id,
                              d.cdrom ? "TOSHIBA CD-ROM XM-3401TA" : "SGI SEAGATE ST31200N");
        add(drive, kPeripheralClass, kDiskPeripheral, flags, 0, "");
    }
    for (u32 n = 1; n < host_.scsi_adapters; ++n) add(root, kAdapterClass, kScsiAdapter, 0, n, host_.scsi);
    for (u32 port = 0; port < 2; ++port) {
        const u32 flags = kInput | kOutput | (port || graphical_ ? 0 : kConsoleIn | kConsoleOut);
        const u32 serial = add(root, kControllerClass, kSerialController, flags, port, host_.serial);
        add(serial, kPeripheralClass, kLinePeripheral, flags, 0, "");
    }
    add(root, kControllerClass, kAudioController, kOutput, 0x4010, host_.audio);
    const u32 keys = kInput | (graphical_ ? u32{kConsoleIn} : 0);
    const u32 keyboard = add(root, kControllerClass, kKeyboardController, keys, 0, host_.keyboard);
    add(keyboard, kPeripheralClass, kKeyboardPeripheral, keys, 0, "");
    const u32 pointer = add(root, kControllerClass, kPointerController, kInput, 0, host_.mouse);
    add(pointer, kPeripheralClass, kPointerPeripheral, kInput, 0, "");
}

// The memory's pages: the exception vectors, the parameter block, and what programs take.
void Arcs::write_memory_list() {
    enum { kExceptionBlock, kParameterPage, kFreeContiguous, kFreeMemory, kBadMemory, kLoadedProgram, kFirmwareTemporary, kFirmwarePermanent };
    u32 at = kMemoryList;
    const auto add = [&](u32 type, u32 page, u32 count) {
        if (!count) return;
        const u32 size = long_size();
        rom32(at, type), rom_long(at + size, page), rom_long(at + 2 * size, count);
        at += 3 * size;
    };
    const u32 first = host_.ram_base / kPage, free = first + host_.own_pages, end = host_.ram_end / kPage;
    add(kExceptionBlock, first, 1);
    add(kParameterPage, first + 1, 1);
    add(kFirmwarePermanent, first + 2, host_.own_pages - 2);
    std::vector<std::pair<u32, u32>> taken;
    for (const Running& r : running_) {
        if (r.high <= r.low) continue;
        const u32 low = physical(r.low) / kPage, high = physical(r.high - 1) / kPage + 1;
        if (low >= free && high <= end) taken.emplace_back(low, high);
    }
    std::sort(taken.begin(), taken.end());
    u32 page = free;
    for (const auto& [low, high] : taken) {
        if (low > page) add(kFreeMemory, page, low - page);
        if (high > page) add(kLoadedProgram, std::max(low, page), high - std::max(low, page));
        page = std::max(page, high);
    }
    add(kFreeMemory, page, end - page);
    rom32(at, ~0u), rom_long(at + 2 * long_size(), 0);  // the end
}

// ---- Settings -------------------------------------------------------------

std::string Arcs::saved(const Setting& s) const {
    const auto byte = [&](unsigned i) { return host_.read_nvram(s.offset + i); };
    switch (s.form) {
        case Setting::Form::YesNo: return byte(0) == 'Y' || byte(0) == 'y' ? "Yes" : "No";
        case Setting::Form::NetAddress: return format("%u.%u.%u.%u", byte(0), byte(1), byte(2), byte(3));
        case Setting::Form::EthernetAddress: return format("%02x:%02x:%02x:%02x:%02x:%02x", byte(0), byte(1), byte(2), byte(3), byte(4), byte(5));
        case Setting::Form::Text: break;
    }
    std::string v;
    for (unsigned i = 0; i < s.length && byte(i) && byte(i) != 0xFF; ++i) v.push_back(static_cast<char>(byte(i)));
    return v;
}

u32 Arcs::save(const Setting& s, const std::string& value) {
    std::vector<u8> bytes(s.length);
    switch (s.form) {
        case Setting::Form::EthernetAddress: return kNoAccess;
        case Setting::Form::YesNo: bytes[0] = !value.empty() && (value[0] == 'Y' || value[0] == 'y') ? 'Y' : 'N'; break;
        case Setting::Form::NetAddress: {
            unsigned a[4] = {};
            char more = 0;
            if (!value.empty() && (std::sscanf(value.c_str(), "%u.%u.%u.%u%c", &a[0], &a[1], &a[2], &a[3], &more) != 4 ||
                                   std::any_of(a, a + 4, [](unsigned x) { return x > 255; })))
                return kInvalid;
            for (unsigned i = 0; i < 4; ++i) bytes[i] = static_cast<u8>(a[i]);
            break;
        }
        case Setting::Form::Text:
            if (value.size() > s.length) return kInvalid;
            std::copy(value.begin(), value.end(), bytes.begin());
            break;
    }
    for (unsigned i = 0; i < s.length; ++i) host_.write_nvram(s.offset + i, bytes[i]);
    host_.finish_nvram();
    return kOk;
}

const std::string* Arcs::environment(const std::string& name) const {
    for (const auto& [n, v] : environment_)
        if (n == name) return &v;
    return nullptr;
}

void Arcs::define(const std::string& name, const std::string& value) {
    const auto at = std::find_if(environment_.begin(), environment_.end(), [&](const auto& e) { return e.first == name; });
    if (value.empty()) {
        if (at != environment_.end()) environment_.erase(at);
    } else if (at != environment_.end()) {
        at->second = value;
    } else {
        environment_.emplace_back(name, value);
    }
}

// The saved settings, then those that follow from the machine.
void Arcs::load_environment() {
    environment_.clear();
    text_end_ = kText;
    for (const Setting& s : host_.settings) {
        const std::string name = s.name;
        if (host_.before_arcs && s.form == Setting::Form::EthernetAddress)
            for (u32 i = 0; i < 6; ++i) rom_[kEthernetAddress + i] = host_.read_nvram(s.offset + i);
        if (name == "passwd_key" || name == "netpasswd_key" || name == "rbaud") continue;
        define(name, saved(s));
    }
    for (const auto& [name, value] : host_.environment) define(name, value);
    const std::string* const console = environment("console");
    graphical_ = host_.board_version && (!console || (*console)[0] != 'd');
    define("console", graphical_ ? "g" : "d");
    define("cpufreq", format("%u", static_cast<unsigned>(host_.cpu_hz / 1e6 + 0.5)));
    define_needed();
    define("gfx", graphical_ ? "alive" : "");  // else IRIX writes to the serial port
    if (host_.before_arcs) return;
    define("ConsoleOut", graphical_ ? "video()" : "serial(0)");
    define("ConsoleIn", graphical_ ? "keyboard()" : "serial(0)");
    // Programs would draw their own dialogs with the original PROM's data; so they write text.
    if (graphical_) define("nogui", "y");
    if (const std::string* e = environment("eaddr"); e && e->size() == 17)
        for (unsigned i = 0; i < 8; ++i) rom_[kSystemId + 8 + i] = static_cast<u8>((*e)[6 + i + i / 2]);
}

// The settings without which nothing starts are always there.
void Arcs::define_needed() {
    unsigned id = 1;
    for (const Drive& d : host_.drives)
        if (!d.cdrom) {
            id = d.id;
            break;
        }
    const auto standard = [this](const char* name, const std::string& value) {
        if (!environment(name)) define(name, value);
    };
    if (host_.before_arcs) {
        define("path", format("dksc(0,%u,8)", id));
        standard("bootfile", format("dksc(0,%u,8)sash", id));
        return;
    }
    standard("SystemPartition", format("scsi(0)disk(%u)rdisk(0)partition(8)", id));
    standard("OSLoadPartition", format("scsi(0)disk(%u)rdisk(0)partition(0)", id));
    standard("OSLoader", "sash");
    standard("OSLoadFilename", "/unix");
}

bool Arcs::starts_by_itself() const {
    const std::string* const s = environment(host_.before_arcs ? "bootmode" : "AutoLoad");
    return s && (*s)[0] == (host_.before_arcs ? 'c' : 'Y');
}

u32 Arcs::set_environment(const std::string& name, const std::string& value) {
    if (name.empty() || name.find('=') != std::string::npos) return kInvalid;
    if (name == "cpufreq" || std::any_of(host_.environment.begin(), host_.environment.end(), [&](const auto& e) { return e.first == name; })) return kNoAccess;
    u32 error = kOk;
    for (const Setting& s : host_.settings)
        if (name == s.name) error = save(s, value);
    if (error) return error;
    define(name, value);
    define_needed();
    return kOk;
}

// Puts "NAME=value" into the ROM; returns the value's address. Older texts
// stay, as programs keep pointers to them, until the space is used up.
u64 Arcs::environment_text(const std::string& name, const std::string& value) {
    const std::string line = name + "=" + value;
    const u32 size = static_cast<u32>(line.size()) + 1;
    if (size > kTextEnd - kText) return 0;
    if (text_end_ + size > kTextEnd) text_end_ = kText;
    std::memcpy(&rom_[text_end_], line.c_str(), size);
    const u64 at = rom_address(text_end_ + static_cast<u32>(name.size()) + 1);
    text_end_ += size;
    return at;
}

// ---- Devices and files ----------------------------------------------------

ReadAt Arcs::reader(ScsiDisk& disk, u64 base, u64 size) {
    return [&disk, base, size](u64 offset, u8* out, std::size_t count) {
        return offset <= size && count <= size - offset && disk.host_read(base + offset, out, count);
    };
}

// "scsi(0)disk(1)rdisk(0)partition(8)sash", or SGI's "dksc(0,1,8)sash".
bool Arcs::parse(const std::string& path, std::vector<std::pair<std::string, unsigned>>& parts, std::string& rest) {
    std::size_t at = 0;
    for (;;) {
        std::size_t end = at;
        while (end < path.size() && std::isalnum(static_cast<unsigned char>(path[end]))) ++end;
        if (end == at || end >= path.size() || path[end] != '(') break;
        const std::string name = path.substr(at, end - at);
        std::vector<unsigned> numbers{0};
        for (++end; end < path.size() && path[end] != ')'; ++end) {
            const char c = path[end];
            if (c == ',') numbers.push_back(0);
            else if (std::isdigit(static_cast<unsigned char>(c)) && numbers.back() < 100000) numbers.back() = numbers.back() * 10 + static_cast<unsigned>(c - '0');
            else return false;
        }
        if (end >= path.size()) return false;
        at = end + 1;
        if (name == "dksc" || (name == "cdrom" && numbers.size() > 1)) {
            numbers.resize(3);
            parts.insert(parts.end(), {{"scsi", numbers[0]}, {name == "dksc" ? "disk" : "cdrom", numbers[1]}, {"partition", numbers[2]}});
        } else if (numbers.size() == 1) {
            parts.emplace_back(name, numbers[0]);
        } else {
            return false;
        }
    }
    rest = path.substr(at);
    return !parts.empty();
}

u32 Arcs::find_device(const std::string& path, Device& out) const {
    std::vector<std::pair<std::string, unsigned>> parts;
    if (!parse(path, parts, out.file)) return kNoDevice;
    if (graphical_ && (parts[0].first == "video" || parts[0].first == "keyboard")) {
        out.kind = Device::Kind::Console;
        return out.file.empty() ? kOk : kInvalid;
    }
    if (parts[0].first == "serial" || parts[0].first == "console" || parts[0].first == "tty") {
        if (parts[0].second != 0 && parts[0].first != "console") return kNoDevice;
        out.kind = Device::Kind::Console;
        return out.file.empty() ? kOk : kInvalid;
    }
    if (parts[0].first == "network" || parts[0].first == "bootp") {
        // "network(0)bootp()10.0.2.2:/folder/file"; without a name it is the server too.
        if (!host_.network_file || parts[0].second != 0) return kNoDevice;
        const std::size_t colon = out.file.find(':');
        if (colon != std::string::npos) {
            if (colon && out.file.substr(0, colon) != kServer) return kNoDevice;
            out.file.erase(0, colon + 1);
        }
        out.kind = Device::Kind::Network;
        return kOk;
    }
    if (parts[0] != std::pair<std::string, unsigned>{"scsi", 0}) return kNoDevice;
    for (const auto& [name, number] : parts) {
        if (name == "disk" || name == "cdrom") {
            // (dksc() names a CD-ROM drive too.)
            for (const Drive& d : host_.drives)
                if (d.id == number && (name == "disk" || d.cdrom)) out.drive = &d;
        } else if (name == "partition") {
            out.partition = number;
        }
    }
    if (!out.drive || !out.drive->disk || out.partition > 15) return kNoDevice;
    if (!out.drive->disk->loaded()) return kIoError;
    out.kind = Device::Kind::Disk;
    return kOk;
}

// "folder/file", or "folder/sa(member)" for a file in an archive.
u32 Arcs::open_network_file(const std::string& path, Open& out) const {
    std::string name = path, member;
    if (const std::size_t at = path.rfind('('); at != std::string::npos && path.back() == ')') {
        name = path.substr(0, at), member = path.substr(at + 1, path.size() - at - 2);
    }
    const std::string file = host_.network_file(name);
    const auto stream = std::make_shared<std::ifstream>(file, std::ios::binary | std::ios::ate);
    if (file.empty() || !*stream) return kNoEntry;
    const std::streamoff size = stream->tellg();
    if (size < 0) return kIoError;
    out.kind = Open::Kind::File;
    out.type = kNetworkPeripheral;
    out.file = File([stream](u64 offset, u8* to, std::size_t count) {
        stream->clear();
        stream->seekg(static_cast<std::streamoff>(offset));
        return bool(stream->read(reinterpret_cast<char*>(to), static_cast<std::streamsize>(count)));
    }, static_cast<u64>(size), {{0, 0, static_cast<u64>(size)}});
    out.name = member.empty() ? name.substr(name.rfind('/') + 1) : member;
    if (member.empty()) return kOk;
    const File archive = std::move(out.file);
    return find_in_archive(archive, member, out.file) ? kOk : kNoEntry;
}

// Finds a file, or a directory, or the whole partition where the path names no file.
u32 Arcs::open_file(const std::string& path, bool directory, Open& out) const {
    Device d;
    if (const u32 error = find_device(path, d)) return error;
    if (d.kind == Device::Kind::Console) return kOk;
    if (d.kind == Device::Kind::Network) return directory ? u32{kNotDirectory} : open_network_file(d.file, out);
    ScsiDisk& disk = *d.drive->disk;
    const u64 bytes = disk.host_size();
    out.disk = &disk;
    out.type = kDiskPeripheral;
    VolumeHeader header;
    const bool labelled = read_volume_header(reader(disk, 0, bytes), header);
    if (d.partition == VolumeHeader::kWholeDiskPartition && (!labelled || !header.partitions[d.partition].size)) {
        out.size = bytes;
    } else if (!labelled) {
        // A new disk: only its start, where the header will be.
        if (d.partition != VolumeHeader::kVolumeHeaderPartition) return kIoError;
        out.size = std::min<u64>(bytes, 4096 * kSector);
    } else {
        out.base = header.partitions[d.partition].offset, out.size = header.partitions[d.partition].size;
        if (!out.size || out.base >= bytes) return kIoError;
        out.size = std::min(out.size, bytes - out.base);
    }
    if (d.file.empty() && !directory) {
        out.kind = Open::Kind::Disk;
        return kOk;
    }
    if (d.partition == VolumeHeader::kVolumeHeaderPartition) {
        std::string name = d.file.substr(std::min(d.file.find_first_not_of('/'), d.file.size()));
        if (name.size() > 2 && name.front() == '(' && name.back() == ')') name = name.substr(1, name.size() - 2);
        if (directory) {
            if (!name.empty()) return kNotDirectory;
            out.kind = Open::Kind::Directory;
            for (const auto& p : header.programs) out.names.push_back(p.name);
            return kOk;
        }
        for (const auto& p : header.programs)
            if (p.name == name) {
                out.kind = Open::Kind::File, out.name = name;
                out.file = File(reader(disk, 0, bytes), p.size, {{0, p.offset, p.size}});
                return kOk;
            }
        return labelled ? kNoEntry : kNoFileSystem;
    }
    const auto fs = open_file_system(reader(disk, out.base, out.size));
    if (!fs) return kNoFileSystem;
    FileSystem::Node node;
    if (!fs->find(d.file, node)) return kNoEntry;
    if (directory) {
        std::vector<DirectoryEntry> entries;
        if (node.kind != FileSystem::Kind::Directory) return kNotDirectory;
        if (!fs->list(node, entries)) return kIoError;
        out.kind = Open::Kind::Directory;
        for (const auto& e : entries) out.names.push_back(e.name);
        return kOk;
    }
    if (node.kind == FileSystem::Kind::Directory) return kIsDirectory;
    if (node.kind != FileSystem::Kind::File) return kNoEntry;
    out.kind = Open::Kind::File;
    out.file = std::move(node.data);
    out.name = d.file.substr(d.file.rfind('/') == std::string::npos ? 0 : d.file.rfind('/') + 1);
    return kOk;
}

Arcs::Open* Arcs::opened(u32 fd) { return fd < files_.size() && files_[fd] ? &*files_[fd] : nullptr; }

u32 Arcs::open(const std::string& path, u32 mode, u64 result) {
    constexpr std::size_t kMostFiles = 20;
    enum { kReadOnlyMode, kWriteOnlyMode, kReadWriteMode, kOpenDirectory = 7 };
    put_long(result, ~u64{0});
    if (mode > kReadWriteMode && mode != kOpenDirectory) return kReadOnly;  // nothing is created here
    Open o;
    if (const u32 error = open_file(path, mode == kOpenDirectory, o)) return error;
    o.readable = mode != kWriteOnlyMode;
    o.writable = mode == kWriteOnlyMode || mode == kReadWriteMode;
    if (o.kind == Open::Kind::Console) o.type = kLinePeripheral;
    else if (o.writable && (o.kind != Open::Kind::Disk || !o.disk->host_writable())) return kReadOnly;
    std::size_t fd = 2;
    while (fd < files_.size() && files_[fd]) ++fd;
    if (fd >= kMostFiles) return kTooManyFiles;
    if (fd == files_.size()) files_.emplace_back();
    files_[fd] = std::move(o);
    return put_long(result, fd) ? kOk : kFault;
}

u32 Arcs::read(u32 fd, u64 buffer, u32 count, u64 result, bool& finished) {
    Open* const f = opened(fd);
    if (!f || !f->readable) return kBadFile;
    if (f->kind == Open::Kind::Directory) return kIsDirectory;
    if (f->kind == Open::Kind::Console) {
        while (read_done_ < count) {
            const auto c = next_character();
            if (!c) {
                finished = false;
                return kOk;
            }
            if (!put(buffer + read_done_++, &*c, 1)) break;
        }
        put_long(result, read_done_);
        read_done_ = 0;
        return kOk;
    }
    put_long(result, 0);
    const u64 size = f->kind == Open::Kind::Disk ? f->size : f->file.size();
    if (f->kind == Open::Kind::Disk && (f->position > size || count > size - f->position)) return kIoError;
    u32 done = 0;
    std::vector<u8> piece(1u << 20);
    while (done < count) {
        std::size_t got = std::min<std::size_t>(piece.size(), count - done);
        const bool ok = f->kind == Open::Kind::Disk ? f->disk->host_read(f->base + f->position, piece.data(), got)
                                                    : f->file.read(f->position, piece.data(), got, got);
        if (!ok) return kIoError;
        if (!got) break;
        if (!put(buffer + done, piece.data(), got)) return kFault;
        done += static_cast<u32>(got), f->position += got;
    }
    return put_long(result, done) ? kOk : kFault;
}

u32 Arcs::write(u32 fd, u64 buffer, u32 count, u64 result) {
    Open* const f = opened(fd);
    if (!f || !f->writable) return kBadFile;
    if (f->kind == Open::Kind::Console) {
        std::string s(std::min(count, 1u << 16), '\0');
        if (!get(buffer, reinterpret_cast<u8*>(s.data()), s.size())) return kFault;
        say(s);
        put_long(result, s.size());
        return kOk;
    }
    put_long(result, 0);
    if (f->position % kSector || f->position > f->size || count > f->size - f->position) return kIoError;
    std::vector<u8> data(count);
    if (!get(buffer, data.data(), count)) return kFault;
    if (!f->disk->host_write(f->base + f->position, data.data(), count)) return kIoError;
    f->position += count;
    return put_long(result, count) ? kOk : kFault;
}

u32 Arcs::seek(u32 fd, u64 offset, u32 how) {
    Open* const f = opened(fd);
    u8 b[16];  // the upper and the lower half, each a long
    if (!f) return kBadFile;
    if (how > 1) return kInvalid;
    const u32 size = long_size();
    if (!get(offset, b, 2 * size)) return kFault;
    const s64 by = static_cast<s64>(u64{be32(b + size - 4)} << 32 | be32(b + 2 * size - 4));
    const s64 to = how ? static_cast<s64>(f->position + static_cast<u64>(by)) : by;
    if (to >= 0) f->position = static_cast<u64>(to);
    return put_long(offset, f->position >> 32) && put_long(offset + size, f->position & 0xFFFFFFFFu) ? kOk : kFault;
}

u32 Arcs::directory_entries(u32 fd, u64 buffer, u32 count, u64 result) {
    constexpr u32 kLongest = 32;
    const u32 size = long_size(), entry = kLongest + 2 * size;
    Open* const f = opened(fd);
    if (!f) return kBadFile;
    if (f->kind != Open::Kind::Directory) return kNotDirectory;
    u32 done = 0;
    for (; done < count && f->position < f->names.size(); ++done, ++f->position) {
        const std::string& name = f->names[f->position];
        const u32 length = std::min<u32>(static_cast<u32>(name.size()), kLongest - 1);
        std::vector<u8> e(entry);
        put_be32(&e[size - 4], length);
        std::memcpy(&e[size + 1], name.data(), length);
        if (!put(buffer + u64{done} * entry, e.data(), e.size())) return kFault;
    }
    return put_long(result, done) ? kOk : kFault;
}

u32 Arcs::file_information(u32 fd, u64 buffer) {
    const Open* const f = opened(fd);
    if (!f) return kBadFile;
    // Three pairs of longs, the type, the name's length, a byte of attributes and the name.
    const u32 size = long_size(), rest = 6 * size;
    std::vector<u8> b(rest + 3 * size + 32);
    const auto large = [&](u32 n, u64 v) { put_be32(&b[2 * n * size + size - 4], static_cast<u32>(v >> 32)), put_be32(&b[2 * (n + 1) * size - 4], static_cast<u32>(v)); };
    const u64 start = f->kind == Open::Kind::Disk ? f->base : 0;
    large(0, start);
    large(1, start + (f->kind == Open::Kind::File ? f->file.size() : f->size));
    large(2, f->position);
    put_be32(&b[rest], f->type);
    const u32 length = std::min<u32>(static_cast<u32>(f->name.size()), 31);
    put_be32(&b[rest + 2 * size - 4], length);
    b[rest + 2 * size] = (f->writable ? 0 : 1) | (f->kind == Open::Kind::Directory ? 16 : 0);
    std::memcpy(&b[rest + 2 * size + 1], f->name.data(), length);
    return put(buffer, b.data(), b.size()) ? kOk : kFault;
}

u32 Arcs::control(u32 fd, u32 command, u64 argument) {
    constexpr u32 kDisk = 'd' << 8, kTerminal = 't' << 8;
    const Open* const f = opened(fd);
    if (!f) return kBadFile;
    switch (command) {
        case kDisk | 6: {  // the volume header
            u8 b[kSector];
            VolumeHeader header;
            if (f->kind != Open::Kind::Disk) return kInvalid;
            if (!f->disk->host_read(0, b, sizeof b) || !read_volume_header(reader(*f->disk, 0, f->disk->host_size()), header)) return kIoError;
            return put(argument, b, sizeof b) ? kOk : kFault;
        }
        case kDisk | 13:  // the number of blocks
            if (f->kind != Open::Kind::Disk) return kInvalid;
            return put32(argument, static_cast<u32>(f->disk->host_size() / kSector)) ? kOk : kFault;
        case kTerminal | 9: return put32(argument, f->kind == Open::Kind::Console && graphical_) ? kOk : kFault;  // is it a screen?
        case kTerminal | 10: return 0;        // the interrupt characters: there were none
        case kTerminal | 12: return f->kind == Open::Kind::Console ? kOk : kInvalid;
        default: return f->kind == Open::Kind::Console ? kOk : kInvalid;
    }
}

// ---- Programs -------------------------------------------------------------

u64 Arcs::room() const {
    u32 top = host_.ram_end - kStack;
    for (const Running& r : running_)
        if (r.high > r.low && physical(r.low) > host_.ram_base + (1u << 20)) top = std::min(top, physical(r.low));
    return ram_address(top);
}

u32 Arcs::load(const std::string& path, u64 top, u64& entry, u64& low, u64& high) {
    Open o;
    if (const u32 error = open_file(path, false, o)) return error;
    if (o.kind != Open::Kind::File) return kInvalid;
    std::vector<u8> file;
    if (o.file.size() > 64u << 20) return kNotExecutable;
    if (!o.file.read_all(file)) return kIoError;
    Program p;
    bool relocated = false;
    std::string why;
    if (!read_program(file, top ? ram_address(static_cast<u32>(physical_address(top).value_or(top))) : room(), p, relocated, why)) {
        VB_LOG(Warn, "arcs", "%s: %s", path.c_str(), why.c_str());
        return kNotExecutable;
    }
    for (const auto& s : p.segments) {
        const u32 from = physical(s.address), to = from + static_cast<u32>(s.data.size());
        if (from < host_.ram_base + host_.own_pages * kPage || to > host_.ram_end) return kNoMemory;
        for (const Running& r : running_)
            if (r.high > r.low && from <= physical(r.high - 1) && physical(r.low) < to) return kNoMemory;
    }
    for (const auto& s : p.segments)
        if (!put(s.address, s.data.data(), s.data.size())) return kNoMemory;
    entry = p.entry, low = p.low, high = p.high;
    if (!host_.wide && entry >> 62 == 2) entry = ram_address(physical(entry));  // a 64-bit kernel, started through 32-bit calls
    VB_LOG(Info, "arcs", "%s: %08llx to %08llx%s, starts at %08llx", path.c_str(), static_cast<unsigned long long>(low), static_cast<unsigned long long>(high),
           relocated ? " (moved there)" : "", static_cast<unsigned long long>(entry));
    return kOk;
}

void Arcs::start(u64 entry, u64 stack, u64 argc, u64 argv, u64 envp, u64 low, u64 high, bool called) {
    const auto native = [this](u64 v) { return host_.wide ? v : extended(static_cast<u32>(v)); };
    Running r;
    for (unsigned n = 0; n < 32; ++n) r.registers[n] = cpu_.general_register(n);
    r.low = low, r.high = high, r.called = called;
    running_.push_back(r);
    cpu_.set_general_register(4, native(argc)), cpu_.set_general_register(5, native(argv)), cpu_.set_general_register(6, native(envp)), cpu_.set_general_register(7, 0);
    cpu_.set_general_register(29, native(stack & ~u64{15}));
    cpu_.set_general_register(31, rom_address(kGatesAt + kReturned * kGateSize));
    task_ = Task::None;
    cpu_.set_pc(native(entry));
}

u32 Arcs::run(std::vector<std::string> arguments) {
    u64 entry = 0, low = 0, high = 0;
    if (const u32 error = load(arguments.at(0), 0, entry, low, high)) return error;
    // The standard settings are arguments too: by them sash knows that an installation is finished.
    if (!host_.before_arcs) define("kernname", arguments[0]);
    if (!host_.before_arcs) for (const char* name : {"ConsoleIn", "ConsoleOut", "SystemPartition", "OSLoader", "OSLoadPartition", "OSLoadFilename", "OSLoadOptions"}) {
        const std::string start = std::string(name) + "=";
        const std::string* const value = environment(name);
        if (value && std::none_of(arguments.begin(), arguments.end(), [&](const auto& a) { return a.starts_with(start); })) arguments.push_back(start + *value);
    }
    // The arguments and the settings lie at the top, below them the stack.
    const u64 top = ram_address(host_.stack_top ? host_.stack_top : host_.ram_end);
    std::vector<std::string> settings;
    for (const auto& [n, v] : environment_) settings.push_back(n + "=" + v);
    std::vector<u64> pointers;
    std::vector<u8> bytes;
    std::size_t length = 0;
    for (const auto* list : {&arguments, &settings})
        for (const auto& s : *list) length += s.size() + 1;
    if (length > kStack / 2) return kNoMemory;
    const u64 base = (top - length) & ~u64{15};
    for (const auto* list : {&arguments, &settings}) {
        for (const auto& s : *list) {
            pointers.push_back(base + bytes.size());
            bytes.insert(bytes.end(), s.begin(), s.end());
            bytes.push_back(0);
        }
        pointers.push_back(0);
    }
    const u32 size = long_size();
    const u64 table = (base - pointers.size() * size) & ~u64{15};
    if (!put(base, bytes.data(), bytes.size())) return kFault;
    for (std::size_t i = 0; i < pointers.size(); ++i) put_long(table + i * size, pointers[i]);
    cpu_.cp0_write(12, host_.status);
    screen_.show_pointer(false);  // the mouse is the program's now
    start(entry, table - 64, arguments.size(), table, table + (arguments.size() + 1) * size, low, high, false);
    return kOk;
}

void Arcs::program_returned() {
    if (running_.empty() || !running_.back().called) {
        enter_monitor();
        return;
    }
    for (unsigned n = 1; n < 32; ++n) cpu_.set_general_register(n, running_.back().registers[n]);
    running_.pop_back();
    cpu_.set_general_register(2, kOk);
    cpu_.set_pc(cpu_.general_register(31));
}

// ---- The calls ------------------------------------------------------------

// What programs find in memory: the calls, and room for the PROM to note how the last start went.
void Arcs::write_parameter_block() {
    if (host_.before_arcs) {
        // A signature, a list of devices, and from where to where the PROM uses
        // the memory. Of the list IRIX only wants to know whether there is sound.
        const u64 at = 0xFFFFFFFFA0000000u + kOldRestartBlock;
        const u32 own = 0xA0000000u | (host_.stack_top - (512u << 10));
        put32(at, 0xFEEDFACE), put32(at + 16, own), put32(at + 20, 0xA0000000u | host_.stack_top);
        put32(at + 8, host_.sound_revision ? own : 0);
        constexpr u32 kSoundClass = 10;
        for (u64 field = sext32(own); const u32 value : {0u, kSoundClass, 0u, 0u, host_.sound_revision}) put32(field, value), field += 4;
        return;
    }
    // The system parameter block
    const u64 block = 0xFFFFFFFFA0000000u + kParameterBlock;
    const u32 size = long_size();
    std::array<u8, 0x1000> empty{};
    put(block, empty.data(), empty.size());
    // Both blocks start with a signature, their length and the version (1.10).
    const auto begin = [&](u64 at, u32 signature, u32 length) {
        put_long(at, signature), put_long(at + size, length), put32(at + 2 * size, 1 << 16 | 10);
    };
    const auto longs = [&](u64 at, std::initializer_list<u64> values) {
        for (u64 v : values) put_long(at, v), at += size;
    };
    const u64 restart = 0xFFFFFFFFA0000000u + kRestartBlock;
    begin(block, 0x53435241, 16 * size);
    longs(block + 3 * size, {restart, 0, 0, 0, kArcsCalls * size, rom_address(kArcsTable), (kLastCall - kArcsCalls) * size, rom_address(kSgiTable)});
    // The Onyx's kernels tell by the first two entries here how long the PROM's addresses are.
    put(0xFFFFFFFFA0000000u + kArcsCopy, &rom_[kArcsTable], kArcsCalls * size);
    put(0xFFFFFFFFA0000000u + kSgiCopy, &rom_[kSgiTable], (kLastCall - kArcsCalls) * size);
    const u32 length = 10 * size + kSaveArea;
    begin(restart, 0x42545352, length);
    longs(restart + 8 * size, {0u - (0x42545352 + length + (1 << 16 | 10) + kSaveArea), kSaveArea});
}

u32 Arcs::nvram_table(u64 buffer, u32 size) {
    // Of each setting its name, value, offset and length.
    const u32 entry = host_.before_arcs ? 28 : 40 + long_size(), name = host_.before_arcs ? 16 : 32;
    std::vector<u8> table((host_.settings.size() + 1) * entry);
    for (std::size_t i = 0; i < host_.settings.size(); ++i) {
        u8* const e = &table[i * entry];
        std::strncpy(reinterpret_cast<char*>(e), host_.settings[i].name, name - 1);
        put_be32(e + entry - 8, host_.settings[i].offset), put_be32(e + entry - 4, host_.settings[i].length);
    }
    size = std::min(size, static_cast<u32>(table.size()));
    put(buffer, table.data(), size);
    return static_cast<u32>(table.size()) - size;
}

// The calls of machines older than ARCS.
u64 Arcs::old_call(unsigned number) {
    const u64 first = cpu_.general_register(4), second = cpu_.general_register(5);
    switch (number) {
        case kOldRestart: case kOldReinit: case kOldReboot: case kOldAutoboot:
            stay_ = false;
            host_.restart();
            return 0;
        case kOldSetEnvironment: return set_environment(text(first), second ? text(second) : "") ? ~u64{0} : 0;
        case kOldNvramTable: return nvram_table(first, static_cast<u32>(second));
        default: VB_LOG(Warn, "arcs", "the program wants call %u, which is not there", number); return ~u64{0};
    }
}

bool Arcs::call(unsigned number) {
    const auto a = [this](unsigned i) { return static_cast<u32>(cpu_.general_register(4 + i)); };  // a number
    const auto pointer = [this](unsigned i) { return cpu_.general_register(4 + i); };
    const auto component = [this](u64 address) {  // its index
        const u32 at = rom_offset(address) - kComponents;
        return address && at % kComponentSize == 0 && at / kComponentSize < components_.size() ? at / kComponentSize : 0;
    };
    const auto component_address = [this](u32 index) { return index ? rom_address(kComponents + index * kComponentSize) : 0; };
    u64 result = kOk;
    switch (number) {
        case kPowerOn: {
            if (host_.power_on) host_.power_on();
            if (!host_.before_arcs) cpu_.cp0_write(16, (cpu_.cp0_read(16) & ~u64{7}) | host_.cache_mode);
            write_parameter_block();
            if (!graphical_) say("\nVioletbox built-in PROM\n" + host_.machine + ": " + configuration() + "\n");
            if (std::exchange(stay_, false) || !starts_by_itself()) {
                wait_for_user();
            } else {
                if (graphical_) {
                    take_screen();
                    screen_.message(kStopPanel, "Starting up the system...", "Menu (Esc)");
                } else {
                    say("Starting up the system... (press Esc for the command monitor)\n");
                }
                autoboot_at_ = cpu_.cycles() + static_cast<u64>(2 * host_.cpu_hz);
                task_ = Task::Autoboot;
            }
            return true;
        }
        case kReturned: program_returned(); return true;
        case kException:
            say(format("\nException %u at %llx, address %llx\n", static_cast<unsigned>(cpu_.cp0_read(13) >> 2 & 31),
                       static_cast<unsigned long long>(cpu_.cp0_read(14)), static_cast<unsigned long long>(cpu_.cp0_read(8))));
            enter_monitor();
            return true;

        case kLoad: case kLoadAbs: {
            u64 entry = 0, low = 0, high = 0;
            result = load(text(pointer(0)), number == kLoad ? pointer(1) : 0, entry, low, high);
            if (result) break;
            if (!put_long(pointer(number == kLoad ? 2 : 1), entry) || (number == kLoad && !put_long(pointer(3), low))) result = kFault;
            break;
        }
        case kInvoke: case kInvokeAbs: {
            u64 envp = pointer(4);
            u8 b[4];  // the fifth argument is on the stack of 32-bit programs
            if (!host_.wide) {
                if (!get(cpu_.general_register(29) + 16, b, sizeof b)) return cpu_.set_general_register(2, kFault), true;
                envp = be32(b);
            }
            start(pointer(0), pointer(1) ? pointer(1) : cpu_.general_register(29) - 64, a(2), pointer(3), envp, 0, 0, true);
            return true;
        }
        case kExecute: case kExecuteAbs: {
            u64 entry = 0, low = 0, high = 0;
            const std::string path = text(pointer(0));
            result = load(path, 0, entry, low, high);
            if (result) break;
            define("kernname", path);
            start(entry, cpu_.general_register(29) - 64, a(1), pointer(2), pointer(3), low, high, true);
            return true;
        }
        case kHalt: case kRestart: case kInteractive:
            if (number == kInteractive) {
                enter_monitor();
            } else {
                // IRIX restarts to halt.
                notice_ = "The system is down: the machine can be switched off.";
                if (!graphical_) say("\n" + notice_ + "\n");
                stay_ = true;
                host_.restart();
            }
            return true;
        case kReboot:
            stay_ = false;
            host_.restart();
            return true;
        case kPowerDown: host_.power_off(); return true;

        case kGetPeer: result = component_address(components_[component(pointer(0))].peer); break;
        case kGetChild: result = pointer(0) ? component_address(components_[component(pointer(0))].child) : component_address(1); break;
        case kGetParent: result = component_address(components_[component(pointer(0))].parent); break;
        case kGetConfigData: case kDeleteComponent: case kSaveConfiguration: result = kInvalid; break;
        case kAddChild: result = 0; break;
        case kGetComponent: {
            // The one the path leads to, as far as it goes.
            static constexpr struct { const char* name; u32 type; } kNames[] = {
                {"scsi", kScsiAdapter}, {"disk", kDiskController}, {"cdrom", kCdromController}, {"rdisk", kDiskPeripheral}, {"serial", kSerialController},
                {"line", kLinePeripheral}, {"video", kDisplayController}, {"monitor", kMonitorPeripheral}, {"network", kNetworkController},
                {"key", kKeyboardController}, {"keyboard", kKeyboardPeripheral}, {"pointer", kPointerController}, {"audio", kAudioController},
            };
            std::vector<std::pair<std::string, unsigned>> parts;
            std::string rest;
            u32 at = 1;
            if (parse(text(pointer(0)), parts, rest))
                for (const auto& [name, key] : parts) {
                    const auto n = std::find_if(std::begin(kNames), std::end(kNames), [&, wanted = &name](const auto& k) { return *wanted == k.name; });
                    if (n == std::end(kNames)) break;
                    u32 c = components_[at].child;
                    const auto fits = [&, wanted = key](u32 i) { return components_[i].type == n->type && components_[i].key == wanted; };
                    while (c && !fits(c)) c = components_[c].peer;
                    if (!c) break;
                    at = c;
                }
            result = component_address(at);
            break;
        }
        case kGetSystemId: result = rom_address(kSystemId); break;
        case kGetMemoryDescriptor: {
            if (!pointer(0)) write_memory_list();
            const u32 size = long_size(), at = pointer(0) ? rom_offset(pointer(0)) + 3 * size : kMemoryList;
            const bool valid = at >= kMemoryList && at < kMemoryList + 0x1000 && be32(&rom_[at + 3 * size - 4]) != 0;
            result = valid ? rom_address(at) : 0;
            break;
        }
        case kGetTime: {
            const Time t = host_.time();
            const unsigned v[] = {t.year, t.month, t.day, t.hour, t.minute, t.second, t.hundredths * 10};
            for (unsigned i = 0; i < 7; ++i) put_be16(&rom_[kTime + i * 2], v[i]);
            result = rom_address(kTime);
            break;
        }
        case kGetRelativeTime: result = static_cast<u32>(static_cast<double>(cpu_.cycles()) / host_.cpu_hz); break;

        case kOpen: result = open(text(pointer(0)), a(1), pointer(2)); break;
        case kClose:
            if (!opened(a(0))) result = kBadFile;
            else if (a(0) > 1) files_[a(0)].reset();
            break;
        case kRead: {
            bool finished = true;
            result = read(a(0), pointer(1), a(2), pointer(3), finished);
            if (!finished) return false;
            break;
        }
        case kGetReadStatus: {
            const Open* const f = opened(a(0));
            if (!f || !f->readable) result = kBadFile;
            else if (f->kind == Open::Kind::Directory) result = kIsDirectory;
            else if (f->kind == Open::Kind::Console) result = character_waiting() ? kOk : kTryAgain;
            else result = f->position < (f->kind == Open::Kind::Disk ? f->size : f->file.size()) ? kOk : kTryAgain;
            break;
        }
        case kWrite: result = write(a(0), pointer(1), a(2), pointer(3)); break;
        case kSeek: result = seek(a(0), pointer(1), a(2)); break;
        case kMount: break;
        case kGetDirectoryEntry: result = directory_entries(a(0), pointer(1), a(2), pointer(3)); break;
        case kGetFileInformation: result = file_information(a(0), pointer(1)); break;
        case kSetFileInformation: result = kInvalid; break;
        case kGetEnvironment: {
            const std::string name = text(pointer(0));
            const std::string* const v = environment(name);
            result = v ? environment_text(name, *v) : 0;
            break;
        }
        case kSetEnvironment: result = set_environment(text(pointer(0)), pointer(1) ? text(pointer(1)) : ""); break;
        case kFlushAllCaches: break;  // nothing stays in them

        case kIoctl: result = control(a(0), a(1), pointer(2)); break;
        case kGetNvramTable: result = nvram_table(pointer(0), a(1)); break;
        // File systems are read here, so the drivers that programs bring along are not needed.
        case kRegisterFs: case kUnregisterFs: break;
        case kSignal: case kGetTextport: case kCpuId: case kBusInfo: result = 0; break;
        case kSgiVersion: result = 3; break;
        case kCpuFrequency: result = static_cast<u32>(host_.cpu_hz / 1e6 + 0.5); break;
        default: result = number >= kOldCalls ? old_call(number - kOldCalls) : u64{kInvalid}; break;
    }
    VB_LOG(Debug, "arcs", "call %u (%llx %llx %llx %llx) = %llx", number, static_cast<unsigned long long>(pointer(0)), static_cast<unsigned long long>(pointer(1)),
           static_cast<unsigned long long>(pointer(2)), static_cast<unsigned long long>(pointer(3)), static_cast<unsigned long long>(result));
    cpu_.set_general_register(2, host_.wide ? result : extended(static_cast<u32>(result)));
    return true;
}

// ---- The console ----------------------------------------------------------

void Arcs::say(const std::string& s) {
    if (graphical_ && !window_) open_window();
    const auto put = [this](u8 c) { graphical_ ? screen_.put(c) : host_.put(c); };
    for (char c : s) {
        if (c == '\n' && last_put_ != '\r') put('\r');
        put(static_cast<u8>(c));
        last_put_ = static_cast<u8>(c);
    }
}

// The keyboard's codes are the ones the controller translates to (set 1).
void Arcs::keyboard_byte(u8 code) {
    static constexpr char kPlain[] = "\0\x1B" "1234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static constexpr char kShifted[] = "\0\x1B" "!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
    static constexpr char kPad[] = "789-456+1230.";  // from 47
    if (code == 0xE0) {
        extended_ = true;
        return;
    }
    const bool extended = std::exchange(extended_, false), down = code < 0x80;
    code &= 0x7F;
    if (code == 0x2A || code == 0x36) {
        if (!extended) shift_ = down;
    } else if (code == 0x1D) {
        control_ = down;
    } else if (!down) {
        return;
    } else if (code == 0x3A) {
        caps_ = !caps_;
    } else if (extended) {
        if (code == 0x48 || code == 0x50) keys_.push_back(code == 0x48 ? kUp : kDown);
        if (code == 0x1C || code == 0x35) keys_.push_back(code == 0x1C ? '\r' : '/');
    } else if (code >= 0x47 && code < 0x47 + sizeof kPad - 1) {
        keys_.push_back(static_cast<u8>(kPad[code - 0x47]));
    } else if (code < sizeof kPlain - 1 && kPlain[code]) {
        const bool letter = kPlain[code] >= 'a' && kPlain[code] <= 'z';
        const char c = (letter ? shift_ != caps_ : shift_) ? kShifted[code] : kPlain[code];
        keys_.push_back(static_cast<u8>(control_ && c >= '@' ? c & 0x1F : c));
    }
}

void Arcs::mouse_byte(u8 value) {
    if (packet_.empty() && !(value & 8)) return;  // not the first of three
    packet_.push_back(value);
    if (packet_.size() < 3) return;
    const u8 first = packet_[0];
    screen_.move_pointer(packet_[1] - (first & 0x10 ? 256 : 0), packet_[2] - (first & 0x20 ? 256 : 0));
    const bool down = first & 1;
    if (down && !button_) clicked_ = true;
    button_ = down;
    packet_.clear();
}

void Arcs::read_keyboard() {
    while (const auto k = host_.key()) k->second ? mouse_byte(k->first) : keyboard_byte(k->first);
}

std::optional<u8> Arcs::next_key() {
    if (!graphical_) return host_.get();
    read_keyboard();
    if (keys_.empty()) return std::nullopt;
    const u8 k = keys_.front();
    keys_.pop_front();
    return k;
}

std::optional<u8> Arcs::next_character() {
    if (!graphical_) return host_.get();
    return character_waiting() ? next_key() : std::nullopt;
}

bool Arcs::character_waiting() {
    if (!graphical_) return host_.waiting();
    read_keyboard();
    while (!keys_.empty() && keys_.front() >= 0x80) keys_.pop_front();
    return !keys_.empty();
}

// ---- The screen -----------------------------------------------------------

Display* Arcs::picture() { return graphical_ && host_.board_version() == board_version_ ? &screen_ : nullptr; }

std::string Arcs::configuration() const {
    std::string all = (host_.processors > 1 ? format("%u x ", host_.processors) : "") + host_.cpu + (host_.cpu.empty() ? "" : ", ") + format("%u MHz", static_cast<unsigned>(host_.cpu_hz / 1e6 + 0.5));
    if (!host_.board.empty()) all += "  |  " + host_.board;
    return all + format("  |  %u MB RAM", host_.ram_bytes >> 20);
}

void Arcs::take_screen() {
    board_version_ = host_.board_version();
    window_ = false;
    screen_.clear();
    screen_.heading(host_.machine, configuration());
    screen_.show_pointer(true);
}

void Arcs::open_window() {
    take_screen();
    screen_.show_pointer(false);
    screen_.open_window();
    window_ = true;
}

void Arcs::wait_for_user() { graphical_ ? enter_menu() : enter_monitor(); }

void Arcs::enter_menu() {
    sources_.clear();
    using Icon = Screen::Icon;
    show_menu({{"Start System", Icon::Start}, {"Install System", Icon::Install}, {"Command Monitor", Icon::Monitor}, {"Restart", Icon::Restart}, {"Switch Off", Icon::Off}});
}

void Arcs::choose_source(std::vector<Source> sources) {
    if (sources.size() > kMostSources) {
        sources.resize(kMostSources);
        notice_ = "There are more: \"install\" in the command monitor lists them.";
    }
    std::vector<Item> items;
    for (const Source& s : sources) items.push_back({s.name, s.name[0] == '/' ? Screen::Icon::Folder : Screen::Icon::Cd});
    items.push_back({"Back", Screen::Icon::Back});
    sources_ = std::move(sources);
    show_menu(std::move(items));
}

void Arcs::show_menu(std::vector<Item> items) {
    task_ = Task::Menu;
    items_ = std::move(items);
    chosen_ = 0;
    clicked_ = false;
    take_screen();
    if (!sources_.empty()) screen_.text(140, 258, "Install IRIX from:", kLabelFace);
    screen_.text(140, 310 + static_cast<int>(items_.size()) * 82, std::exchange(notice_, {}), kSmallFace);
    draw_menu();
}

void Arcs::draw_menu() {
    for (std::size_t n = 0; n < items_.size(); ++n)
        screen_.choice(menu_button(n, !sources_.empty()), items_[n].icon, items_[n].name, n == chosen_);
}

void Arcs::choose(std::size_t item) {
    task_ = Task::None;
    const auto install_from = [this](const Source& source) {
        if (notice_ = install(source); !notice_.empty()) enter_menu();
    };
    if (!sources_.empty()) {
        if (item >= sources_.size()) return enter_menu();
        return install_from(Source(sources_[item]));
    }
    switch (item) {
        case 0: autoboot(); break;
        case 1:
            if (std::vector<Source> all = sources(); all.size() > 1) {
                choose_source(std::move(all));
            } else if (all.empty()) {
                notice_ = kNoSource;
                enter_menu();
            } else {
                install_from(all[0]);
            }
            break;
        case 2: enter_monitor(); break;
        case 3: stay_ = true, host_.restart(); break;
        default: host_.power_off(); break;
    }
}

void Arcs::autoboot() {
    const std::string path = start_program();
    std::vector<std::string> arguments{path};
    if (host_.before_arcs) arguments.push_back("-a");
    else if (!environment("OSLoadOptions")) arguments.push_back("OSLoadOptions=auto");
    if (const u32 error = run(arguments)) {
        const std::string problem = error == kNoFileSystem ? "There is no system on the disk yet." : "Cannot start " + path + ": " + explain(error);
        if (graphical_) return notice_ = problem, enter_menu();
        say(problem + "\n");
        enter_monitor();
    }
}

std::vector<Arcs::Source> Arcs::sources() const {
    std::vector<Source> all;
    const auto add = [&](const std::string& name, const std::string& tools, const std::string& loader) {
        Open o;
        if (open_file(loader, false, o) == kOk) all.push_back({name, tools, loader});
    };
    for (const Drive& d : host_.drives)
        if (const std::string cd = format(host_.before_arcs ? "dksc(0,%u,8)" : "scsi(0)cdrom(%u)rdisk(0)partition(8)", d.id); d.cdrom)
            add("CD-ROM", cd, cd + installer(false));
    if (host_.distributions)
        for (const std::string& path : host_.distributions()) {
            const std::string archive = std::string(host_.before_arcs ? "bootp()" : "network(0)bootp()") + kServer + ":" + path + "/sa";
            add(path.empty() ? "Network" : path, archive, archive + "(" + installer(true) + ")");
        }
    return all;
}

// IRIX's own loader does it: it copies the installer to the disk's swap partition and starts it.
std::string Arcs::install(const Source& source) {
    Device target;
    if (find_device(start_partition(), target) || target.kind != Device::Kind::Disk || !target.drive->disk->host_writable())
        return "There is no disk to install on.";
    ScsiDisk& disk = *target.drive->disk;
    VolumeHeader header;
    if (!read_volume_header(reader(disk, 0, disk.host_size()), header)) {
        const std::vector<u8> first = new_volume_header(disk.host_size());
        std::vector<u8> start(2u << 20);
        if (first.empty()) return "The disk is too small for IRIX.";
        if (!disk.host_read(0, start.data(), start.size())) return "The disk cannot be read.";
        if (std::any_of(start.begin(), start.end(), [](u8 b) { return b != 0; })) return "The disk is neither empty nor IRIX's. Label it with fx to use it.";
        if (!disk.host_write(0, first.data(), first.size())) return "The disk cannot be written to.";
    }
    define("tapedevice", source.tools);
    if (const u32 error = run({source.loader, host_.before_arcs ? "-m" : "OSLoadOptions=mini"})) return "The installation tools do not start: " + std::string(explain(error)) + ".";
    return {};
}

void Arcs::enter_monitor() {
    running_.clear();
    for (std::size_t i = 2; i < files_.size(); ++i) files_[i].reset();
    line_.clear();
    say("\nCommand monitor. \"help\" lists the commands.\n>> ");
    task_ = Task::Monitor;
}

void Arcs::monitor_key(u8 c) {
    if (c == '\r' || c == '\n') {
        say("\n");
        const std::string line = std::exchange(line_, {});
        command(line);
        if (task_ == Task::Monitor) say(">> ");
    } else if (c == 8 || c == 127) {
        if (!line_.empty()) line_.pop_back(), say("\b \b");
    } else if (c == 21) {  // Ctrl-U
        while (!line_.empty()) line_.pop_back(), say("\b \b");
    } else if (c >= 32 && c < 127 && line_.size() < 250) {
        line_.push_back(static_cast<char>(c));
        say(std::string(1, static_cast<char>(c)));
    }
}

void Arcs::show_hardware() {
    for (std::size_t i = 1; i < components_.size(); ++i) {
        const auto& [parent, child, peer, type, key, s] = components_[i];
        const u32 kilobytes = (key & 0xFFFF) * 4;
        switch (type) {
            case kCpu: say(format("  Processor        %s, %u MHz\n", s.c_str(), static_cast<unsigned>(host_.cpu_hz / 1e6 + 0.5))); break;
            case kPrimaryICache: say(format("  Primary I-cache  %u KB\n", kilobytes)); break;
            case kPrimaryDCache: say(format("  Primary D-cache  %u KB\n", kilobytes)); break;
            case kSecondaryCache: say(format("  Secondary cache  %u KB\n", kilobytes)); break;
            case kMemory: say(format("  Memory           %u MB\n", key / 256)); break;
            case kDisplayController: say("  Graphics         " + s + "\n"); break;
            case kDiskController: say(format("  Disk             scsi(0)disk(%u)\n", key)); break;
            case kCdromController: say(format("  CD-ROM           scsi(0)cdrom(%u)\n", key)); break;
            default: break;
        }
    }
}

void Arcs::command(const std::string& line) {
    std::vector<std::string> words;
    for (std::size_t at = 0; at < line.size();) {
        const std::size_t end = std::min(line.find(' ', at), line.size());
        if (end > at) words.push_back(line.substr(at, end - at));
        at = end + 1;
    }
    if (words.empty()) return;
    const std::string name = words[0];
    words.erase(words.begin());
    if (name == "help" || name == "?") {
        say("  auto                  start the system\n"
            "  boot [-f FILE] [ARGS] start a program, such as dksc(0,1,8)sash\n"
            "  exit                  back to the menu (on the screen)\n"
            "  hinv                  the hardware\n"
            "  init                  restart the PROM\n"
            "  install [NUMBER]      install IRIX, from CD or the network\n"
            "  ls PATH               a directory, such as dksc(0,1,0)/\n"
            "  off                   switch the machine off\n"
            "  printenv [NAME]       the settings\n"
            "  setenv NAME VALUE     change one\n"
            "  unsetenv NAME         remove one\n");
    } else if (name == "auto") {
        autoboot();
    } else if (name == "boot") {
        std::string file;
        if (!words.empty() && words[0] == "-f") words.erase(words.begin());
        if (!words.empty() && words[0].find('=') == std::string::npos && words[0][0] != '-') {
            file = words[0];
            words.erase(words.begin());
        }
        if (file.empty()) file = start_program();
        else if (file.find('(') == std::string::npos) file = (file[0] == '/' && !host_.before_arcs ? *environment("OSLoadPartition") : start_partition()) + file;
        words.insert(words.begin(), file);
        if (const u32 error = run(words)) say("Cannot start " + file + ": " + explain(error) + "\n");
    } else if (name == "exit" && graphical_) {
        enter_menu();
    } else if (name == "hinv") {
        show_hardware();
    } else if (name == "init") {
        stay_ = true;
        task_ = Task::None;
        host_.restart();
    } else if (name == "install") {
        const std::vector<Source> all = sources();
        const std::size_t n = words.empty() ? 1 : std::strtoul(words[0].c_str(), nullptr, 10);
        if (all.empty()) return say(std::string(kNoSource) + "\n");
        if ((words.empty() && all.size() > 1) || n < 1 || n > all.size()) {
            say("Install IRIX from what? Type \"install\" and the number.\n");
            for (std::size_t i = 0; i < all.size(); ++i) say(format("  %u  %s\n", static_cast<unsigned>(i + 1), all[i].name.c_str()));
        } else if (const std::string problem = install(all[n - 1]); !problem.empty()) {
            say(problem + "\n");
        }
    } else if (name == "ls" && words.size() == 1) {
        Open o;
        if (const u32 error = open_file(words[0], true, o)) return say(words[0] + ": " + explain(error) + "\n");
        std::string row;
        for (const std::string& n : o.names) {
            if (!row.empty() && row.size() + n.size() > 76) say(row + "\n"), row.clear();
            row += (row.empty() ? "" : "  ") + n;
        }
        say(row + "\n");
    } else if (name == "off") {
        task_ = Task::None;
        host_.power_off();
    } else if (name == "printenv") {
        for (const auto& [n, v] : environment_)
            if (words.empty() || words[0] == n) say(n + "=" + v + "\n");
    } else if ((name == "setenv" && words.size() >= 2) || (name == "unsetenv" && words.size() == 1)) {
        std::string value;
        for (std::size_t i = 1; i < words.size(); ++i) value += (i > 1 ? " " : "") + words[i];
        if (const u32 error = set_environment(words[0], value)) say(words[0] + (error == kNoAccess ? " cannot be changed\n" : ": not a valid value\n"));
    } else {
        say(name + ": unknown, or something is missing (try \"help\")\n");
    }
}

}  // namespace vb::firmware
