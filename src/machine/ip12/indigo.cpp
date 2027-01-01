// SPDX-License-Identifier: GPL-2.0-or-later
// References: NetBSD sys/arch/sgimips; MAME sgi/indigo.cpp; what SGI's PROM does.
#include "machine/ip12/indigo.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <stdexcept>
#include <string_view>

#include "core/log.h"

namespace vb::ip12 {

namespace {
constexpr u32 kProm = 0x1FC00000, kPromSize = 256u << 10;
constexpr u32 kGraphics = 0x1F000000;
constexpr u64 kGraphicsSize = 0x400000;
constexpr u32 kBoardRevision = 0x1FBD0000;
constexpr u32 kIndigoBoard = 0x8000;  // and not a 4D/30 or 4D/35
constexpr u32 kSoundMemory = 0x1FBE0000;
constexpr u64 kSoundMemorySize = 0x20000;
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
      sound_memory_("sound-memory", 0),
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
    bus_.map_device(kSoundMemory, kSoundMemorySize, &sound_memory_);
    if (config.graphics) {
        gfx_ = std::make_unique<ip22::Gr2>(scheduler_, config.cpu_hz, ip22::Gr2::kIndigoElan);
        if (std::string error; config.graphics_gpu && !gfx_->use_gpu(error)) VB_LOG(Warn, "gr2", "drawing on the processor: %s", error.c_str());
        bus_.map_device(kGraphics, kGraphicsSize, &gfx_->slot_device());
        gfx_->set_irq_callback([this](unsigned line, bool level) {
            if (line == ip22::Gr2::kVerticalStatus) int2_.set_mapped(Int2::kVerticalStatus, level);
            else if (level) int2_.latch_retrace();
        });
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
    int2_.set_local1(Int2::kLightGraphics, !gfx_);
    if (gfx_) gfx_->reset();
    hpc1_.reset();
    cpu_.reset();
    cpu_.clear_stop();
    serial_timer_.cancel();  // run() starts it again while input is queued
    reset_pending_ = false;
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
    while (cpu_.cycles() < end) {
        if (reset_pending_) {
            VB_LOG(Info, "indigo", "system reset");
            reset();
        }
        if (serial_waiting() && !serial_timer_.active()) serial_timer_.schedule_in(1);
        hpc1_.ethernet().poll_network();
        cpu_.run_until(end, scheduler_.next_event_ptr());
        scheduler_.run_due(cpu_.cycles());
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
