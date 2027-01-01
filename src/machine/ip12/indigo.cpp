// SPDX-License-Identifier: GPL-2.0-or-later
// References: NetBSD sys/arch/sgimips; MAME sgi/indigo.cpp; what SGI's PROM does.
#include "machine/ip12/indigo.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <stdexcept>
#include <string_view>

#include "core/log.h"
#include "machine/ip12/lg1.h"
#include "machine/ip22/gr2.h"
#include "net/install_server.h"

namespace vb::ip12 {

namespace {
constexpr u32 kProm = 0x1FC00000, kPromSize = 512u << 10;  // (SGI's fill half)
constexpr u32 kGraphics = 0x1F000000;
constexpr u64 kGraphicsSize = 0x400000;
constexpr u32 kBoardRevision = 0x1FBD0000;
constexpr u32 kIndigoBoard = 0x8000;  // and not a 4D/30 or 4D/35
constexpr unsigned kBusErrorLine = 5;
constexpr unsigned kKeyboardChannel = 0, kMouseChannel = 1;

// The settings as the PROM lays them out, as text but for the Ethernet address
enum Setting : unsigned { kState = 0x01, kConsole = 0x1C, kChecksum = 0x31, kEthernetAddress = 0x7A, kSettingsEnd = 0x80 };
constexpr u8 kStateValid = 0x56;
// What the PROM itself would fill new settings with, but for the network
// address: that is the machine's in the built-in network.
constexpr struct {
    unsigned at;
    std::string_view text;
} kDefaults[] = {
    {0x00, "c"}, {0x02, "10.0.2.15"}, {0x12, "9600"}, {0x17, "1200"}, {0x2F, "d"},  // bootmode, netaddr, dbaud, rbaud, keybd
    {0x32, "0"}, {0x34, "dksc(0,1,8)sash"}, {0x77, "128"},                          // diskless, bootfile, volume
};

std::size_t ram_bytes(const Config& c) {
    if (!ram_banks(c.ram_mb)[0]) throw std::invalid_argument("the Indigo cannot hold " + std::to_string(c.ram_mb) + " MiB");
    return std::size_t{c.ram_mb} << 20;
}
}  // namespace

Indigo::Indigo(const Config& config)
    : config_(config), ram_(ram_bytes(config)), prom_(std::make_unique<u8[]>(kPromSize)), cpu_(bus_), int2_(scheduler_, config.cpu_hz),
      hpc1_(bus_, int2_, scheduler_, config.cpu_hz), pic1_(bus_, ram_.get(), config.ram_mb), board_revision_("board-revision", kIndigoBoard),
      keyboard_(scheduler_, config.cpu_hz, [this](u8 b) { return to_input_port(kKeyboardChannel, b); },
                [this](u8 b) { return to_input_port(kMouseChannel, b); }),
      serial_timer_(scheduler_, [this] {
          if (feed_serial(hpc1_.serial_ports(), 0)) serial_timer_.schedule_in(static_cast<u64>(config_.cpu_hz / 1000));
      }) {
    std::memset(prom_.get(), 0xFF, kPromSize);
    scheduler_.set_clock([this] { return cpu_.cycles(); });

    // (The memory appears once the PROM has told the PIC1 where.)
    bus_.map_ram(kProm, kPromSize, prom_.get(), /*writable=*/false);
    bus_.map_device(Pic1::kBase, Pic1::kSize, &pic1_);
    bus_.map_device(Hpc1::kBase, Hpc1::kSize, &hpc1_);
    bus_.map_device(kBoardRevision, Bus::kPageSize, &board_revision_);
    bus_.map_device(Sound::kMemory, Sound::kMemorySize, &hpc1_.sound());
    if (config.graphics == Config::Graphics::Elan) {
        auto elan = std::make_unique<ip22::Gr2>(scheduler_, config.cpu_hz, ip22::Gr2::kIndigoElan);
        if (std::string error; config.graphics_gpu && !elan->use_gpu(error)) VB_LOG(Warn, "gr2", "drawing on the processor: %s", error.c_str());
        bus_.map_device(kGraphics, kGraphicsSize, &elan->slot_device());
        elan->set_irq_callback([this](unsigned line, bool level) {
            if (line == ip22::Gr2::kVerticalStatus) int2_.set_mapped(Int2::kVerticalStatus, level);
            else if (level) int2_.latch_retrace();
        });
        gfx_ = std::move(elan);
    } else if (config.graphics == Config::Graphics::Lg1) {
        auto lg1 = std::make_unique<Lg1>(scheduler_, config.cpu_hz);
        bus_.map_device(Lg1::kBase, Lg1::kSize, lg1.get());
        lg1->set_irq_callback([this](unsigned, bool level) {
            if (level) int2_.latch_retrace();
        });
        gfx_ = std::move(lg1);
    }
    // A word read over the GIO bus takes about 300 ns (the figure for the Indy's).
    bus_.set_read_stall(Hpc1::kBase, kProm - Hpc1::kBase, static_cast<u16>(4.0 / 13.0e6 * config_.cpu_hz + 0.5));

    int2_.set_line_callback([this](Int2::Line line, bool level) { cpu_.set_int_line(1 + line, level); });
    pic1_.set_irq_callback([this](bool level) { cpu_.set_int_line(kBusErrorLine, level); });
    pic1_.set_reset_callback([this] {
        reset_pending_ = true;
        cpu_.request_stop();
    });
    // Software that reads a count times the processor against it, as the PROM
    // and IRIX do for their delay loops: for the next 50 ms it then has to run
    // at its real speed. (See ip22::Indy::timing_cpu.)
    int2_.pit().set_latch_callback([this] {
        if (!timing_cpu()) cpu_.request_stop();
        timing_cpu_until_ = cpu_.cycles() + static_cast<u64>(config_.cpu_hz / 20);
    });
    hpc1_.input_serial().set_tx_sink([this](unsigned channel, u8 byte) {
        if (channel == kKeyboardChannel) keyboard_.control(byte);
    });
    hpc1_.serial_ports().set_tx_sink([this](unsigned channel, u8 byte) {
        if (serial_out_) serial_out_(channel, byte);
    });
    // The clock starts at the host's time and then follows the guest's.
    hpc1_.clock().set_time_source([this, wall = static_cast<double>(std::time(nullptr))] {
        return wall + static_cast<double>(cpu_.cycles()) / config_.cpu_hz;
    });
    if (!config_.disk_image.empty()) {
        disk_ = std::make_unique<ScsiDisk>(ScsiDisk::Kind::Disk, config_.disk_image);
        if (!disk_->ok()) throw std::runtime_error("cannot open " + config_.disk_image);
        hpc1_.scsi().attach(1, disk_.get());
        VB_LOG(Info, "indigo", "SCSI ID 1: %s (%llu blocks)", config_.disk_image.c_str(), static_cast<unsigned long long>(disk_->blocks()));
    }
    if (config_.cdrom_drive) {
        fit_cdrom_drive(config_.cdroms);
        cdrom()->set_power_on_block_size(512);
        hpc1_.scsi().attach(4, cdrom());
    }
    reset();
}

void Indigo::load_prom_image(const u8* data, std::size_t size) {
    std::memset(prom_.get(), 0xFF, kPromSize);
    std::memcpy(prom_.get(), data, std::min<std::size_t>(size, kPromSize));
}

void Indigo::use_builtin_prom(const std::string& install_folder) {
    using Setting = firmware::Arcs::Setting;
    firmware::Arcs::Host h;
    h.before_arcs = true;
    h.status = mips::R3000::kBEV;
    h.rom_base = kProm;
    h.ram_bytes = h.ram_end = config_.ram_mb << 20;
    h.sound_revision = Sound::kRevision;
    h.stack_top = 4u << 20;  // where SGI's has it: IRIX's loaders lie above and below
    h.cpu_hz = config_.cpu_hz;
    h.system = "SGI-IP12", h.machine = config_.machine_name;
    h.cpu = config_.cpu_name, h.board = gfx_ ? config_.graphics_name : "No graphics";
    if (gfx_) h.graphics = has_lg1() ? "LG1" : "GR2-Elan";
    h.settings = {
        {"netaddr", 2, 16}, {"dbaud", 18, 5}, {"rbaud", 23, 5}, {"bootfile", 52, 50}, {"bootmode", 0, 1}, {"console", kConsole, 1},
        {"diskless", 50, 1}, {"keybd", 47, 1}, {"screencolor", 29, 6}, {"pagecolor", 35, 6}, {"logocolor", 41, 6}, {"nogfxkbd", 51, 1},
        {"passwd_key", 102, 17}, {"volume", 119, 3}, {"eaddr", kEthernetAddress, 6, Setting::Form::EthernetAddress},
    };
    if (disk_) h.drives.push_back({1, false, disk_.get()});
    if (cdrom()) h.drives.push_back({4, true, cdrom()});
    h.read_nvram = [this](unsigned at) { return setting(at); };
    h.write_nvram = [this](unsigned at, u8 v) { set_setting(at, v); };
    h.finish_nvram = [this] { set_setting(kChecksum, settings_checksum()); };
    h.put = [this](u8 c) {
        if (serial_out_) serial_out_(1, c);
    };
    h.get = [this] { return take_serial(1); };
    h.waiting = [this] { return serial_waiting(); };
    if (gfx_) h.board_version = [this] { return gfx_->display_version(); };
    h.key = [this] { return prom_input_.next(); };
    h.power_on = [this] {
        // The memory banks lie one after the other.
        std::array<u32, 4> halves;
        halves.fill(0x3F);  // none
        const auto banks = ram_banks(config_.ram_mb);
        for (u32 i = 0, at = 0; i < kBanks && banks[i]; at += banks[i++] / 4) halves[i] = (banks[i] / 4 - 1) << 8 | at;
        pic1_.write(Pic1::kMemConfig0, 4, halves[0] << 16 | halves[1]);
        pic1_.write(Pic1::kMemConfig1, 4, halves[2] << 16 | halves[3]);
        pic1_.write(Pic1::kCpuControl, 4, 0x8D2F);
        if (has_lg1()) static_cast<Lg1&>(*gfx_).start_picture();
        prom_input_.clear();
        firmware::set_up_port(hpc1_.input_serial(), kKeyboardChannel, 600, true);
        firmware::set_up_port(hpc1_.input_serial(), kMouseChannel, 4800, true);
    };
    if (!install_folder.empty()) {
        const auto server = std::make_shared<net::InstallServer>(install_folder, nullptr);
        h.network_file = [server](const std::string& path) { return server->resolve(path); };
        h.distributions = [server] { return server->distributions(); };
    }
    h.restart = [this] { reset_pending_ = true; };
    h.power_off = [this] { powered_off_ = true; };
    firmware_ = std::make_unique<firmware::Arcs>(cpu_, bus_, std::span<u8>(prom_.get(), kPromSize), std::move(h));
    firmware_->reset();
    bus_.set_rom_write_handler([this](u64 paddr) {
        if (firmware_->rom_written(static_cast<u32>(paddr) - kProm)) cpu_.request_stop();
    });
}

u8 Indigo::setting(unsigned at) const {
    const u16 word = hpc1_.eeprom().words()[at / 2];
    return static_cast<u8>(at & 1 ? word : word >> 8);
}

void Indigo::set_setting(unsigned at, u8 value) {
    u16& word = hpc1_.eeprom().words()[at / 2];
    word = static_cast<u16>(at & 1 ? (word & 0xFF00) | value : (word & 0x00FF) | value << 8);
}

// From 0xA5 on: each word's two bytes XORed in (but for the checksum itself),
// then rotated left by one.
u8 Indigo::settings_checksum() const {
    u8 sum = 0xA5;
    for (unsigned at = 0; at < kSettingsEnd; at += 2) {
        sum ^= setting(at);
        if (at + 1 != kChecksum) sum ^= setting(at + 1);
        sum = static_cast<u8>(sum << 1 | sum >> 7);
    }
    return sum;
}

// The console and the Ethernet address go into the settings. New settings are
// filled, so that the first start is like every other; damaged ones are left
// for the PROM to put right.
void Indigo::prepare_settings() {
    const auto& words = hpc1_.eeprom().words();
    const auto all = [&words](u16 value) { return std::all_of(words.begin(), words.end(), [value](u16 w) { return w == value; }); };
    const bool empty = all(0) || all(0xFFFF);
    if (empty) {
        for (unsigned at = 0; at < kSettingsEnd; ++at) set_setting(at, 0);
        set_setting(kState, kStateValid);
        for (const auto& d : kDefaults)
            for (unsigned i = 0; i < d.text.size(); ++i) set_setting(d.at + i, static_cast<u8>(d.text[i]));
    }
    const bool valid = empty || settings_checksum() == setting(kChecksum);

    std::array<u8, 6> address{};
    for (unsigned i = 0; i < address.size(); ++i) address[i] = setting(kEthernetAddress + i);
    const auto blank = [&address](u8 value) { return std::all_of(address.begin(), address.end(), [value](u8 b) { return b == value; }); };
    if (config_.mac) address = *config_.mac;
    else if (blank(0) || blank(0xFF)) address = {0x08, 0x00, 0x69, 0x0C, 0x5E, 0x01};  // SGI's range
    for (unsigned i = 0; i < address.size(); ++i) set_setting(kEthernetAddress + i, address[i]);
    if (!valid) return;
    set_setting(kConsole, static_cast<u8>(config_.console));
    set_setting(kChecksum, settings_checksum());
}

std::vector<u8> Indigo::nvram_image() {
    std::vector<u8> image(nvram_size());
    for (unsigned at = 0; at < image.size(); ++at) image[at] = setting(at);
    return image;
}

void Indigo::load_nvram_image(const std::vector<u8>& image) {
    for (unsigned at = 0; at < std::min(image.size(), nvram_size()); ++at) set_setting(at, image[at]);
}

void Indigo::reset() {
    prepare_settings();
    if (disk_) disk_->reset();
    if (cdrom()) cdrom()->reset();
    pic1_.reset();
    int2_.reset();
    int2_.set_local1(Int2::kLightGraphics, config_.graphics != Config::Graphics::Elan);
    if (gfx_) gfx_->reset();
    hpc1_.reset();
    cpu_.reset();
    cpu_.clear_stop();
    serial_timer_.cancel();  // run() starts it again while input is queued
    reset_pending_ = false;
    if (firmware_) firmware_->reset();
}

bool Indigo::to_input_port(unsigned channel, u8 byte) {
    Z85230& chip = hpc1_.input_serial();
    if (!chip.rx_enabled(channel)) return false;
    chip.receive(channel, byte);
    return true;
}

bool Indigo::load_elf(const std::string&, std::string& error) {
    error = "the Indigo runs no bare-metal programs";
    return false;
}

u64 Indigo::run(u64 cycles) {
    const u64 start = cpu_.cycles();
    const u64 end = cycles > ~u64{0} - start ? ~u64{0} : start + cycles;
    cpu_.clear_stop();
    while (cpu_.cycles() < end && !powered_off_) {
        if (reset_pending_) {
            VB_LOG(Info, "indigo", "system reset");
            reset();
        }
        if (serial_waiting() && !serial_timer_.active()) serial_timer_.schedule_in(1);
        hpc1_.ethernet().poll_network();
        cpu_.run_until(end, scheduler_.next_event_ptr());
        scheduler_.run_due(cpu_.cycles());
        if (firmware_ && firmware_->pending()) {
            firmware_->service();
            if (!powered_off_) cpu_.clear_stop();
            continue;
        }
        if (cpu_.stop_requested() && !reset_pending_) break;
    }
    return cpu_.cycles() - start;
}

Indigo::Activity Indigo::activity() const {
    Activity a;
    a.cycles = cpu_.cycles();
    a.instructions = cpu_.instructions();
    a.disk = disk_ ? disk_->activity() : 0;
    a.cdrom = cdrom() ? cdrom()->activity() : 0;
    a.pixels = gfx_ ? gfx_->pixels_drawn() : 0;
    a.net_tx = hpc1_.ethernet().frames_sent();
    a.net_rx = hpc1_.ethernet().frames_received();
    return a;
}

}  // namespace vb::ip12
