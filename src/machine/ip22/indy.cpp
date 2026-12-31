// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include "machine/ip22/indy.h"

#include "machine/ip22/gr2.h"
#include "machine/ip22/impact.h"
#include "machine/ip22/newport.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "core/log.h"
#include "machine/ip22/memmap.h"
#include "net/install_server.h"

namespace vb::ip22 {

namespace {

using Graphics = IndyConfig::GraphicsBoard;
constexpr bool newport(Graphics g) { return g == Graphics::Xl8 || g == Graphics::Xl24; }
constexpr bool express(Graphics g) { return g == Graphics::Xz || g == Graphics::Elan || g == Graphics::Extreme; }

mips::R4000::Options cpu_options(const IndyConfig& c) {
    mips::R4000::Options o;
    o.core = c.cpu_core;
    o.prid = c.prid;
    o.config = c.cpu_config;
    o.scache_bytes = c.scache_bytes;
    // The IP28 keeps the R10000's (possibly speculative) cached accesses out
    // of GIO and the I/O devices: they end in a bus error. The PROM is cacheable.
    if (c.board == Board::Indigo2R10000) {
        o.uncached_only_base = 0x1F000000;
        o.uncached_only_end = 0x1FC00000;
        // SysClkDiv: PClk is (field + 1) / 2 times a bus clock of 50 MHz at
        // most. The PROM sets the memory's refresh interval by it.
        const u32 half_clocks = static_cast<u32>(std::ceil(2 * c.cpu_hz / c.sysclk_hz));
        o.config = (o.config & ~0x1E00u) | std::clamp(half_clocks - 1, 1u, 15u) << 9;
    }
    return o;
}

}  // namespace

// An Indy has two memory banks, an Indigo2 three, each empty or holding
// 16, 32, 64 or 128 MiB (four SIMMs of 4, 8, 16 or 32 MiB), the larger
// first; the PROM sizes them. The R10000 Indigo2's banks hold 64, 128,
// 256 or 512 MiB (SIMMs of 16 to 128 MiB), 128 MiB SIMMs in two banks at
// most, and 1 GiB in all.
bool ram_size_fits(unsigned mb, Board board) {
    const bool large = board == Board::Indigo2R10000;
    const unsigned sizes[] = {0u, large ? 64u : 16u, large ? 128u : 32u, large ? 256u : 64u, large ? 512u : 128u};
    for (unsigned a : sizes)
        for (unsigned b : sizes)
            for (unsigned c : sizes)
                if (a && b <= a && c <= b && (full_house(board) || c == 0) && a + b + c == mb &&
                    (!large || (c < 512 && mb <= 1024)))
                    return true;
    return false;
}

namespace {

u64 checked_ram_bytes(const IndyConfig& c) {
    if (c.board == Board::Indigo2 && c.cpu_core == mips::Core::R5000)
        throw std::invalid_argument("the Indigo2 takes R4000, R4400 and R4600 processor modules");
    if ((c.board == Board::Indigo2R10000) != (c.cpu_core == mips::Core::R10000))
        throw std::invalid_argument("the R10000 fits the R10000 Indigo2 (IP28) only, and that takes nothing else");
    if (!ram_size_fits(c.ram_mb, c.board)) {
        if (c.board == Board::Indigo2R10000)
            throw std::invalid_argument("R10000 Indigo2 RAM must be one to three banks of 64, 128, 256 or 512 MiB (512 in two at most), 64-1024 MiB");
        if (full_house(c.board))
            throw std::invalid_argument("Indigo2 RAM must be one to three banks of 16, 32, 64 or 128 MiB (16-384 MiB)");
        throw std::invalid_argument("Indy RAM must be one or two banks of 16, 32, 64 or 128 MiB (16-256 MiB, not 112, 176, 208, 224 or 240)");
    }
    return u64{c.ram_mb} << 20;
}

constexpr u64 kTestDeviceSize = 0x10000;

// Serial characters take a fixed, short time to send; faster than a real
// 9600 baud line so console output is not a bottleneck.
constexpr u64 kSccCharCycles = 2000;

}  // namespace

// Control commands (bits 18:16): 0 fast (normal) mode, 1 slow mode, 2
// write the low bits to the chip, 3 clear interrupts, 5 / 6 enable /
// disable ECC error generation (OpenBSD imcreg.h).
bool Indy::EccBoard::write(u32 offset, unsigned, u64 value) {
    VB_LOG(Debug, "ecc", "control %03x <- %llx", offset, static_cast<unsigned long long>(value));
    if (offset != 0) return true;
    switch ((value >> 16) & 7) {
        case 0: indy_.cpu_.set_uncached_store_check(true); break;
        case 1: indy_.cpu_.set_uncached_store_check(false); break;
        default: break;
    }
    return true;
}

Indy::Indy(const IndyConfig& config)
    : config_(config),
      ram_(checked_ram_bytes(config)),
      prom_(std::make_unique<u8[]>(kPromMaxSize)),
      cpu_(bus_, cpu_options(config)),
      ioc_(scheduler_, config.cpu_hz, kSccCharCycles, full_house(config.board)),
      hpc3_(bus_, ioc_, scheduler_, config.cpu_hz, full_house(config.board)),
      mc_(bus_, scheduler_, ram_.get(), checked_ram_bytes(config), config.cpu_hz, config.sysclk_hz,
          full_house(config.board), config.board == Board::Indigo2R10000),
      stall_timer_(scheduler_, [] {}),
      serial_timer_(scheduler_, [this] {
          if (feed_serial(ioc_.scc(), 0)) serial_timer_.schedule_in(static_cast<u64>(config_.cpu_hz / 1000));
      }) {
    std::memset(prom_.get(), 0xFF, kPromMaxSize);
    scheduler_.set_clock([this] { return cpu_.cycles(); });

    // Main memory appears only once the PROM programs the MC bank registers.
    bus_.map_ram(kProm, kPromMaxSize, prom_.get(), /*writable=*/false);
    bus_.map_device(kMc, kMcSize, &mc_);
    bus_.map_device(kHpc3, kHpc3Size, &hpc3_);
    if (config_.graphics) {
        using G = IndyConfig::GraphicsBoard;
        const G b = config_.graphics_board;
        const bool indigo2 = full_house(config_.board);
        if (!indigo2 && b != G::Xl8 && b != G::Xl24 && b != G::Xz)
            throw std::invalid_argument("the Indy takes XL and XZ graphics only");
        if (newport(b)) {
            Newport::Options options{0xA, config.graphics_revision};
            options.eight_bit = b == G::Xl8;
            gfx_ = std::make_unique<Newport>(scheduler_, config.cpu_hz, options);
        } else if (express(b)) {
            const Gr2::Model model = b == G::Extreme ? Gr2::kExtreme : b == G::Elan || !indigo2 ? Gr2::kElan : Gr2::kXz;
            auto gr2 = std::make_unique<Gr2>(scheduler_, config.cpu_hz, model);
            if (std::string error; config.graphics_gpu && !gr2->use_gpu(error))
                VB_LOG(Warn, "gr2", "drawing on the processor: %s", error.c_str());
            gfx_ = std::move(gr2);
            mc_.set_gio32(true);
        } else {
            const Impact::Model model = b == G::SolidImpact   ? Impact::kSolid
                                        : b == G::HighImpact1 ? Impact::kHigh1
                                        : b == G::HighImpact4 ? Impact::kHigh4
                                        : b == G::HighImpactAa ? Impact::kHighAa
                                        : b == G::MaxImpact1  ? Impact::kMaximum1
                                                              : Impact::kMaximum4;
            auto impact = std::make_unique<Impact>(scheduler_, config.cpu_hz, model);
            impact->set_bus(&bus_);  // its DMA engine is a GIO bus master
            if (std::string error; config.graphics_gpu && !impact->use_gpu(error))
                throw std::runtime_error("the IMPACT boards need a graphics card with Vulkan 1.2 (" + error + ")");
            gfx_ = std::move(impact);
        }
        bus_.map_device(kGioGfx, kGioGfxSize, &gfx_->slot_device());
    }
    if (full_house(config_.board)) bus_.map_device(kEisaIo, kEisaIoSize, &eisa_io_);
    if (config_.board == Board::Indigo2R10000) {
        ioc_.set_sysid(kSysIdIp28);
        mc_.set_bank_device(kEccBoard, kEccBoardSize, &ecc_board_);
        cpu_.uncached_store_hook = [this](u64 paddr) { mc_.report_fast_uncached_write(paddr); };
    }
    // An R4600 or R5000 module with a secondary cache the processor does not
    // report: the PROM reads its size from the module's EEPROM.
    if (config_.cpu_core != mips::Core::R4000 && config_.scache_bytes) {
        mc_.cpu_eeprom()[Mc::kCpuEepromCacheSize] = static_cast<u16>(config_.scache_bytes >> 12);
        if (config_.cpu_core == mips::Core::R4600) bus_.map_device(kR4600ScControl, kR4600ScControlSize, &scache_control_);
    }
    if (config_.test_device) {
        TestDevice::Hooks hooks;
        hooks.putc = [this](u8 c) {
            if (serial_out_) serial_out_(1, c);
        };
        hooks.exit = [this](u32 code) {
            exit_code_ = static_cast<int>(code & 0xFF);
            powered_off_ = true;
            cpu_.request_stop();
        };
        hooks.instructions = [this] { return cpu_.instructions(); };
        test_device_ = std::make_unique<TestDevice>(std::move(hooks), config_.test_run_config);
        bus_.map_device(kGioExp0, kTestDeviceSize, test_device_.get());
    }
    // Uncached CPU reads of GIO devices (the graphics and expansion slots,
    // the HPC3 and its peripherals) wait for the GIO64 bus: the MC moves
    // PIO reads at 13 MB/s (MC specification), about 300 ns a word. Polling
    // loops sized for the real machine depend on it. (Writes are posted.)
    {
        const u16 stall = static_cast<u16>(4.0 / 13.0e6 * config_.cpu_hz + 0.5);
        bus_.set_read_stall(kGioGfx, 0xA00000, stall);
        bus_.set_read_stall(kHpc3, kHpc3Size, stall);
        if (test_device_) bus_.set_read_stall(kGioExp0, kTestDeviceSize, 0);  // not real hardware
    }
    bus_.set_error_handler([this](u64 paddr, unsigned size, bool is_write) {
        mc_.report_bus_error(paddr, size, is_write);
    });

    // Interrupt routing: INT3 LOCAL0/LOCAL1 and 8254 timers 0/1 drive
    // IP2..IP5; the MC bus error interrupt drives IP6.
    ioc_.set_cpu_line_callback([this](unsigned line, bool level) { cpu_.set_int_line(line, level); });
    mc_.set_irq_callback([this](bool level) {
        ioc_.set_mc_bus_error(level);
        cpu_.set_int_line(4, level);
    });
    mc_.set_dma_irq_callback([this](bool level) { ioc_.set_local0(Ioc2::kL0McDma, level); });
    if (gfx_)
        gfx_->set_stall_callback([this](u64 until) {
            stalled_until_ = until;
            stall_timer_.schedule_in(0);
        });
    // The graphics board's interrupt (the Newport's retrace): on the Indy
    // its own interrupt line; on the Indigo2 the graphics slot's GIO
    // interrupt 1 (the Newport driver reads the retrace from the REX3's
    // status there).
    if (gfx_ && express(config_.graphics_board))
        gfx_->set_irq_callback([this](unsigned line, bool level) {
            if (line == Gr2::kVerticalStatus) ioc_.set_gfx_status(level);
            else if (level) ioc_.latch_gfx_retrace();
        });
    else if (gfx_ && !newport(config_.graphics_board))  // IMPACT: its three GIO lines
        gfx_->set_irq_callback([this](unsigned line, bool level) { ioc_.set_gfx_slot_irq(line, level); });
    else if (gfx_ && full_house(config_.board))
        gfx_->set_irq_callback([this](unsigned, bool level) { ioc_.set_gfx_slot_irq(1, level); });
    else if (gfx_)
        gfx_->set_irq_callback([this](unsigned, bool level) { ioc_.set_gio_slot_irq(0, 2, level); });
    mc_.set_reset_callback([this] {
        reset_pending_ = true;
        cpu_.request_stop();
    });
    mc_.set_cpu_reset_callback([this](bool warm) {
        cpu_reset_pending_ = warm ? 2 : 1;
        cpu_.request_stop();
    });
    bus_.set_rom_write_handler([this](u64 paddr) {
        if (firmware_ && firmware_->rom_written(static_cast<u32>(paddr) - kProm)) return cpu_.request_stop();
        if (paddr >= kProm && paddr < kProm + kPromMaxSize) mc_.prom_written(static_cast<u32>(paddr));
    });
    ioc_.pit().set_latch_callback([this] {
        if (!timing_cpu()) cpu_.request_stop();
        timing_cpu_until_ = cpu_.cycles() + static_cast<u64>(config_.cpu_hz / 20);
    });
    ioc_.set_power_off_callback([this] {
        powered_off_ = true;
        cpu_.request_stop();
    });
    // SCSI devices on the built-in bus: disk at ID 1, CD-ROM at ID 4 (SGI's usual IDs).
    auto attach = [this](std::unique_ptr<ScsiDisk>& slot, ScsiDisk::Kind kind, const std::string& path, unsigned id) {
        if (path.empty()) return;
        slot = std::make_unique<ScsiDisk>(kind, path);
        if (!slot->ok()) throw std::runtime_error("cannot open " + path);
        hpc3_.scsi0().attach(id, slot.get());
        VB_LOG(Info, "indy", "SCSI ID %u: %s (%llu blocks)", id, path.c_str(),
               static_cast<unsigned long long>(slot->blocks()));
    };
    attach(disk_, ScsiDisk::Kind::Disk, config_.disk_image, 1);
    if (config_.cdrom_drive || !config_.cdrom_images.empty()) {
        fit_cdrom_drive(config_.cdrom_images);
        hpc3_.scsi0().attach(4, cdrom());
    }

    // The RTC starts at the host's wall-clock time and then follows guest time.
    {
        const double wall = static_cast<double>(std::time(nullptr));
        hpc3_.rtc().set_year_base(1940);  // IRIX counts RTC years from 1940 (and keeps UTC)
        hpc3_.rtc().set_time_source([this, wall] { return wall + static_cast<double>(cpu_.cycles()) / config_.cpu_hz; });
    }
    ioc_.scc().set_tx_sink([this](unsigned channel, u8 byte) {
        if (serial_out_) serial_out_(channel, byte);
    });

    reset();
}

Indy::~Indy() = default;

Indy::Activity Indy::activity() const {
    Activity a;
    a.disk = disk_ ? disk_->activity() : 0;
    a.cdrom = cdrom() ? cdrom()->activity() : 0;
    a.net_tx = hpc3_.enet_tx_frames();
    a.net_rx = hpc3_.enet_rx_frames();
    a.cycles = cpu_.cycles();
    a.idle_cycles = cpu_.idle_skipped_cycles();
    a.instructions = cpu_.instructions();
    a.pixels = gfx_ ? gfx_->pixels_drawn() : 0;
    return a;
}

bool Indy::load_prom(const std::string& path, std::string& error) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        error = "cannot open " + path;
        return false;
    }
    const std::streamsize size = f.tellg();
    if (size <= 0 || size > static_cast<std::streamsize>(kPromMaxSize)) {
        error = "PROM image must be 1..512 KiB";
        return false;
    }
    f.seekg(0);
    std::memset(prom_.get(), 0xFF, kPromMaxSize);
    if (!f.read(reinterpret_cast<char*>(prom_.get()), size)) {
        error = "read error on " + path;
        return false;
    }
    VB_LOG(Info, "indy", "loaded PROM %s (%lld bytes)", path.c_str(), static_cast<long long>(size));
    return true;
}

void Indy::load_prom_image(const u8* data, std::size_t size) {
    std::memset(prom_.get(), 0xFF, kPromMaxSize);
    std::memcpy(prom_.get(), data, size < kPromMaxSize ? size : kPromMaxSize);
}

void Indy::use_builtin_prom(const std::string& install_folder) {
    const bool indigo2 = full_house(config_.board), r10000 = config_.board == Board::Indigo2R10000;
    using Setting = firmware::Arcs::Setting;
    firmware::Arcs::Host h;
    h.rom_base = kProm;
    h.wide = r10000;
    if (r10000) h.status = 0x344000E0;  // with 64-bit addresses and all the floating-point registers
    h.ram_base = r10000 ? kRamBaseR10000 : kRamBase, h.ram_bytes = config_.ram_mb << 20;
    h.ram_end = h.ram_base + (r10000 ? h.ram_bytes : std::min(h.ram_bytes, 256u << 20));  // the rest is beyond KSEG0
    h.cpu_hz = config_.cpu_hz;
    h.scache_bytes = config_.scache_bytes;
    h.system = r10000 ? "SGI-IP28" : "SGI-IP22", h.machine = config_.machine_name;
    if (r10000) h.serial = "IP28 tty";
    h.cpu = config_.cpu_name, h.board = gfx_ ? config_.graphics_name : "No graphics";
    if (gfx_) {
        using G = IndyConfig::GraphicsBoard;
        switch (config_.graphics_board) {
            case G::Xl8: h.graphics = "SGI-Indy 8-bit"; break;
            case G::Xl24: h.graphics = indigo2 ? "SGI-XL" : "SGI-Indy 24-bit"; break;
            case G::Xz: h.graphics = indigo2 ? "SGI-GR3-XZ" : "SGI-GR3-Elan"; break;
            case G::Elan: h.graphics = "SGI-GR3-Elan"; break;
            case G::Extreme: h.graphics = "SGI-GU1-Extreme"; break;
            case G::SolidImpact: h.graphics = "SGI-Solid Impact"; break;
            case G::HighImpact1: case G::HighImpact4: h.graphics = "SGI-High Impact"; break;
            case G::HighImpactAa: h.graphics = "SGI-High-AA Impact"; break;
            case G::MaxImpact1: case G::MaxImpact4: h.graphics = "SGI-Maximum Impact"; break;
        }
    }
    // (The layout IRIX knows as revision 8; the R10000's revision 9 only adds a setting.)
    h.settings = {
        {"OSLoadOptions", 98, 12}, {"SystemPartition", 4, 48}, {"OSLoadPartition", 130, 48}, {"OSLoader", 52, 18}, {"OSLoadFilename", 70, 28},
        {"AutoLoad", 178, 1, Setting::Form::YesNo}, {"rbaud", 238, 1}, {"TimeZone", 122, 8}, {"console", 2, 2}, {"diagmode", 179, 2},
        {"diskless", 121, 1}, {"nokbd", 185, 1}, {"keybd", 186, 5}, {"scsiretries", 231, 1}, {"scsihostid", 235, 1}, {"dbaud", 116, 5},
        {"pagecolor", 110, 6}, {"volume", 232, 3}, {"sgilogo", 236, 1}, {"autopower", 239, 1}, {"monitor", 240, 1}, {"rebound", 241, 1},
        {"nogui", 237, 1}, {"netaddr", 181, 4, Setting::Form::NetAddress}, {"eaddr", kNvramEaddr, 6, Setting::Form::EthernetAddress},
        {"passwd_key", 197, 17}, {"netpasswd_key", 214, 17},
    };
    h.scsi_adapters = indigo2 ? 2 : 1;
    if (disk_) h.drives.push_back({1, false, disk_.get()});
    if (cdrom()) h.drives.push_back({4, true, cdrom()});
    h.read_nvram = [this](unsigned at) { return nvram_byte(at); };
    h.write_nvram = [this](unsigned at, u8 v) { set_nvram_byte(at, v); };
    h.finish_nvram = [this] { set_nvram_byte(kNvramChecksum, nvram_checksum()); };
    h.time = [this] {
        const auto digits = [this](unsigned at, u8 mask) {
            const u8 v = rtc().read(at) & mask;
            return static_cast<unsigned>((v >> 4) * 10 + (v & 15));
        };
        return firmware::Arcs::Time{1940 + digits(10, 0xFF), digits(9, 0x1F), digits(8, 0x3F), digits(4, 0x3F), digits(2, 0x7F), digits(1, 0x7F), digits(0, 0xFF)};
    };
    h.put = [this](u8 c) {
        if (serial_out_) serial_out_(1, c);
    };
    h.get = [this] { return take_serial(1); };
    h.waiting = [this] { return serial_waiting(); };
    if (gfx_) h.board_version = [this] { return gfx_->display_version(); };
    h.key = [this]() -> std::optional<std::pair<u8, bool>> {
        constexpr u8 kFull = 0x01, kFromMouse = 0x20;
        const u8 status = ioc_.kbc().read_status();
        if (!(status & kFull)) return std::nullopt;
        return std::pair{ioc_.kbc().read_data(), (status & kFromMouse) != 0};
    };
    h.power_on = [this, indigo2] {
        mc_.map_banks_as_post();
        Kbc8042& kbc = ioc_.kbc();
        // Out of reset: the parallel port, keyboard and mouse, and ISDN or EISA; the light is green.
        constexpr unsigned kIocReset = 0x1C;
        ioc_.write(kIocReset, indigo2 ? 0x17 : 0x1B);
        kbc.reset();
        kbc.write_command(0xD4), kbc.write_data(0xF4);  // the mouse reports
        while (kbc.read_status() & 1) kbc.read_data();
    };
    if (!install_folder.empty()) {
        const auto server = std::make_shared<net::InstallServer>(install_folder, nullptr);
        h.network_file = [server](const std::string& path) { return server->resolve(path); };
        h.distributions = [server] { return server->distributions(); };
    }
    h.restart = [this] { reset_pending_ = true; };
    h.power_off = [this] { powered_off_ = true; };
    firmware_ = std::make_unique<firmware::Arcs>(cpu_, bus_, std::span<u8>(prom_.get(), kPromMaxSize), std::move(h));
    firmware_->reset();
}

u8 Indy::nvram_byte(unsigned offset) {
    if (full_house(config_.board)) {
        const u16 w = hpc3_.eeprom().words()[offset / 2];
        return static_cast<u8>((offset & 1) ? w : w >> 8);
    }
    return rtc().memory()[kNvramBase + offset];
}

void Indy::set_nvram_byte(unsigned offset, u8 value) {
    if (full_house(config_.board)) {
        u16& w = hpc3_.eeprom().words()[offset / 2];
        w = (offset & 1) ? static_cast<u16>((w & 0xFF00) | value) : static_cast<u16>((w & 0x00FF) | value << 8);
    } else {
        rtc().memory()[kNvramBase + offset] = value;
    }
}

// The PROM's check on its environment: from 0xA5, each 16-bit word XORed in
// (both bytes, but for the checksum byte itself), then rotated left by one.
u8 Indy::nvram_checksum() {
    u8 sum = 0xA5;
    for (unsigned i = 0; i < kNvramBytes; i += 2) {
        sum ^= nvram_byte(i + 1);
        if (i != kNvramChecksum) sum ^= nvram_byte(i);
        sum = static_cast<u8>(sum << 1 | sum >> 7);
    }
    return sum;
}

// The factory programs each machine's Ethernet address into NVRAM bytes
// 250-255. The checksum covers them, and the console variable, so it is
// brought up to date when the PROM's environment was valid to begin with.
// A new NVRAM gets what the PROM would fill it with, with the wanted console
// and the machine's address in the built-in network, so that the first start
// is like every other.
void Indy::apply_nvram_settings() {
    const auto all = [this](u8 v) {
        for (unsigned i = 0; i < kNvramEaddr; ++i) if (nvram_byte(i) != v) return false;
        return true;
    };
    if (config_.console && (all(0) || all(0xFF))) {
        static constexpr struct { u8 at; std::string_view value; } kDefaults[] = {
            {0x74, "9600"}, {0x79, "0"}, {0x7A, "PST8PDT"},                               // dbaud, diskless, TimeZone
            {0xB2, "Y"}, {0xB5, {"\x0A\0\2\x0F", 4}}, {0xE8, "80"}, {0xEC, "y"}, {0xEF, "y"},  // AutoLoad, netaddr, volume, sgilogo, autopower
        };
        for (unsigned i = 0; i < kNvramEaddr; ++i) set_nvram_byte(i, 0);
        set_nvram_byte(kNvramVersion, config_.board == Board::Indigo2R10000 ? 9 : 8);
        for (const auto& d : kDefaults)
            for (unsigned i = 0; i < d.value.size(); ++i) set_nvram_byte(d.at + i, static_cast<u8>(d.value[i]));
        set_nvram_byte(kNvramChecksum, nvram_checksum());
    }
    static constexpr std::array<u8, 6> kDefaultMac = {0x08, 0x00, 0x69, 0x0C, 0x5E, 0x01};  // SGI OUI
    const bool valid = nvram_checksum() == nvram_byte(kNvramChecksum);
    std::array<u8, 6> nv{};
    for (unsigned i = 0; i < 6; ++i) nv[i] = nvram_byte(kNvramEaddr + i);
    const bool blank = std::all_of(nv.begin(), nv.end(), [](u8 b) { return b == 0x00; }) ||
                       std::all_of(nv.begin(), nv.end(), [](u8 b) { return b == 0xFF; });
    if (config_.mac) nv = *config_.mac;
    else if (blank) nv = kDefaultMac;
    for (unsigned i = 0; i < 6; ++i) set_nvram_byte(kNvramEaddr + i, nv[i]);
    if (valid && config_.console) {
        set_nvram_byte(kNvramConsole, static_cast<u8>(config_.console));
        set_nvram_byte(kNvramConsole + 1, 0);
    }
    if (valid) set_nvram_byte(kNvramChecksum, nvram_checksum());
}

std::size_t Indy::nvram_size() const {
    const std::size_t rtc_bytes = hpc3_.rtc().memory().size();
    return full_house(config_.board) ? 2 * hpc3_.eeprom().words().size() + rtc_bytes : rtc_bytes;
}

std::vector<u8> Indy::nvram_image() {
    std::vector<u8> image;
    if (full_house(config_.board))
        for (u16 w : hpc3_.eeprom().words()) image.push_back(static_cast<u8>(w >> 8)), image.push_back(static_cast<u8>(w));
    const auto& mem = rtc().memory();
    image.insert(image.end(), mem.begin(), mem.end());
    return image;
}

void Indy::load_nvram_image(const std::vector<u8>& image) {
    std::size_t at = 0;
    if (full_house(config_.board)) {
        for (u16& w : hpc3_.eeprom().words()) {
            if (at + 2 > image.size()) return;
            w = static_cast<u16>(image[at] << 8 | image[at + 1]);
            at += 2;
        }
    }
    auto& mem = rtc().memory();
    for (std::size_t i = 0; i < mem.size() && at < image.size(); ++i) mem[i] = image[at++];
}

void Indy::reset() {
    apply_nvram_settings();
    if (disk_) disk_->reset();
    if (cdrom()) cdrom()->reset();
    mc_.reset();
    ioc_.reset();
    hpc3_.reset();
    if (gfx_) gfx_->reset();
    cpu_.reset();
    cpu_.set_uncached_store_check(false);  // the ECC board starts in slow mode
    for (unsigned line = 0; line < 5; ++line) cpu_.set_int_line(line, false);
    stalled_until_ = 0;
    serial_timer_.cancel();  // run() starts it again while input is queued
    reset_pending_ = false;
    cpu_reset_pending_ = 0;
    powered_off_ = false;
    if (firmware_) firmware_->reset();
}

bool Indy::load_elf(const std::string& path, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    std::vector<u8> elf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!f && !f.eof()) {
        error = "cannot read " + path;
        return false;
    }
    auto be16 = [&](std::size_t at) { return static_cast<u32>(elf[at] << 8 | elf[at + 1]); };
    auto be32 = [&](std::size_t at) { return be16(at) << 16 | be16(at + 2); };
    if (elf.size() < 52 || std::memcmp(elf.data(), "\x7F" "ELF", 4) != 0 || elf[4] != 1 || elf[5] != 2 ||
        be16(16) != 2 || be16(18) != 8) {
        error = path + ": not a 32-bit big-endian MIPS executable";
        return false;
    }
    mc_.map_banks_as_post();
    const u32 phoff = be32(28), phentsize = be16(42), phnum = be16(44);
    for (u32 i = 0; i < phnum; ++i) {
        const std::size_t ph = phoff + std::size_t{i} * phentsize;
        if (ph + 32 > elf.size()) {
            error = path + ": truncated program headers";
            return false;
        }
        if (be32(ph) != 1) continue;  // PT_LOAD
        const u32 offset = be32(ph + 4), vaddr = be32(ph + 8), filesz = be32(ph + 16), memsz = be32(ph + 20);
        if (vaddr < 0x80000000u || vaddr >= 0xC0000000u || filesz > memsz || offset + u64{filesz} > elf.size()) {
            error = path + ": a segment is not in KSEG0/KSEG1 or lies outside the file";
            return false;
        }
        std::vector<u8> image(memsz, 0);
        std::memcpy(image.data(), elf.data() + offset, filesz);
        if (!bus_.write_block(vaddr & 0x1FFFFFFFu, image.data(), image.size())) {
            error = path + ": a segment does not fit in memory";
            return false;
        }
    }
    cpu_.set_pc(static_cast<u64>(static_cast<s64>(static_cast<s32>(be32(24)))));
    return true;
}

u64 Indy::run(u64 cycles) {
    const u64 start = cpu_.cycles();
    const u64 end = (cycles > ~u64{0} - start) ? ~u64{0} : start + cycles;
    cpu_.clear_stop();
    while (cpu_.cycles() < end && !powered_off_) {
        if (reset_pending_) {
            VB_LOG(Info, "indy", "system reset");
            reset();
        }
        if (cpu_reset_pending_) {  // the processor alone; the rest of the machine carries on
            if (cpu_reset_pending_ == 2) cpu_.soft_reset();
            else cpu_.reset();
            cpu_reset_pending_ = 0;
            cpu_.clear_stop();
        }
        change_disc_if_asked();
        // Host input (serial bytes, Ethernet frames) is taken in by timers
        // that run only while there is some.
        if (serial_waiting() && !serial_timer_.active()) serial_timer_.schedule_in(1);
        hpc3_.poll_network();
        if (stalled_until_ > cpu_.cycles()) cpu_.stall_until(std::min({end, scheduler_.next_event(), stalled_until_}));
        cpu_.run_until(end, scheduler_.next_event_ptr());
        scheduler_.run_due(cpu_.cycles());
        if (firmware_ && firmware_->pending()) {
            firmware_->service();
            if (!powered_off_) cpu_.clear_stop();
            continue;
        }
        if (cpu_.stop_requested() && !reset_pending_ && !cpu_reset_pending_) break;
    }
    return cpu_.cycles() - start;
}

}  // namespace vb::ip22
