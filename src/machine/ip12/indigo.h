// SPDX-License-Identifier: GPL-2.0-or-later
// SGI Indigo with the R3000 (IP12): owns the bus, memory, processor and
// chips.
#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "cpu/r3000/r3000.h"
#include "devices/serial_keyboard.h"
#include "firmware/arcs.h"
#include "firmware/serial_input.h"
#include "machine/ip12/hpc1.h"
#include "machine/ip12/int2.h"
#include "machine/ip12/pic1.h"
#include "machine/ip22/gfx_board.h"
#include "machine/machine.h"
#include "mem/bus.h"

namespace vb::ip12 {

struct Config {
    unsigned ram_mb = 64;    // see ram_banks()
    double cpu_hz = 33.0e6;
    // Ethernet address, kept with the settings. Unset: the settings' own, or a
    // default where they have none.
    std::optional<std::array<u8, 6>> mac;
    std::string disk_image;             // SCSI disk (ID 1), raw 512-byte blocks
    std::vector<std::string> cdroms;    // discs for the SCSI CD-ROM drive (ID 4); the first is in it
    bool cdrom_drive = true;
    enum class Graphics { None, Elan, Lg1 } graphics = Graphics::Elan;
    bool graphics_gpu = false;  // draw on the host's graphics card (the Elan)
    std::string machine_name, cpu_name, graphics_name;  // as people know them: the built-in PROM shows them
    char console = 'd';      // the PROM's console setting: 'g' (graphics) or 'd' (the first serial port)
};

class Indigo final : public Machine {
public:
    explicit Indigo(const Config& config);

    // A raw big-endian PROM image, 256 KiB at most.
    void load_prom_image(const u8* data, std::size_t size);
    // Instead: the built-in one (see firmware/arcs.h). `install_folder`: what the network's server offers; may be empty.
    void use_builtin_prom(const std::string& install_folder = {});

    void reset() override;
    bool load_elf(const std::string& path, std::string& error) override;
    u64 run(u64 cycles) override;
    bool powered_off() const override { return powered_off_; }  // (IRIX cannot: only the built-in PROM's menu)
    bool timing_cpu() const override { return cpu_.cycles() < timing_cpu_until_; }
    mips::R3000& cpu() override { return cpu_; }
    double cycles_per_second() const override { return config_.cpu_hz; }
    // The board's picture, or the built-in PROM's before a system has started the board.
    Display* graphics() override {
        Display* const prom = firmware_ && gfx_ ? firmware_->picture() : nullptr;
        return prom ? prom : gfx_.get();
    }
    void mouse_motion(int right, int up, unsigned buttons, int) override { keyboard_.mouse_motion(right, up, buttons); }
    SerialKeyboard& keyboard() { return keyboard_; }
    void set_audio(ip22::Hpc3::AudioSink sink, ip22::Hpc3::AudioSource source) override {
        hpc1_.sound().set_audio(std::move(sink), std::move(source));
    }
    void set_network(net::NetBackend* network) override { hpc1_.ethernet().set_network(network); }
    void set_fast_io(bool fast) override {
        hpc1_.scsi().set_fast_transfers(fast);
        hpc1_.ethernet().set_fast_io(fast);
    }
    void set_quick_scsi_scan(bool quick) override { hpc1_.scsi().set_quick_selection_timeout(quick); }

    // The settings' EEPROM, as big-endian words.
    std::size_t nvram_size() const override { return 2 * hpc1_.eeprom().words().size(); }
    std::vector<u8> nvram_image() override;
    void load_nvram_image(const std::vector<u8>& image) override;
    u64 nvram_changes() const override { return hpc1_.eeprom().changes(); }
    Activity activity() const override;

    Bus& bus() { return bus_; }
    Int2& int2() { return int2_; }
    Hpc1& hpc1() { return hpc1_; }

private:
    u8 setting(unsigned at) const;
    void set_setting(unsigned at, u8 value);
    u8 settings_checksum() const;
    void prepare_settings();
    bool to_input_port(unsigned channel, u8 byte);

    // Takes every write and always reads the same.
    class Constant final : public Device {
    public:
        explicit Constant(const char* name, u32 word) : name_(name), word_(word) {}
        const char* name() const override { return name_; }
        bool read(u32 offset, unsigned size, u64& value) override {
            value = (u64{word_} >> ((4 - size - (offset & 3)) * 8)) & ((u64{1} << (size * 8)) - 1);
            return true;
        }
        bool write(u32, unsigned, u64) override { return true; }

    private:
        const char* name_;
        u32 word_;
    };

    Config config_;
    Scheduler scheduler_;
    Bus bus_;
    HostMemory ram_;
    std::unique_ptr<u8[]> prom_;
    mips::R3000 cpu_;
    Int2 int2_;
    Hpc1 hpc1_;
    Pic1 pic1_;
    Constant board_revision_;
    bool has_lg1() const { return config_.graphics == Config::Graphics::Lg1; }
    std::unique_ptr<ip22::GfxBoard> gfx_;
    SerialKeyboard keyboard_;
    std::unique_ptr<ScsiDisk> disk_;
    Timer serial_timer_;
    std::unique_ptr<firmware::Arcs> firmware_;  // the built-in PROM, if that is used
    firmware::SerialInput prom_input_{hpc1_.input_serial(), 0, 1};  // for it
    bool reset_pending_ = false, powered_off_ = false;
    u64 timing_cpu_until_ = 0;
};

}  // namespace vb::ip12
