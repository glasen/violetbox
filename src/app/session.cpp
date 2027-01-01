// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include "app/session.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "app/nvram_file.h"
#include "app/proms.h"
#include "core/log.h"
#include "machine/ip12/indigo.h"
#include "machine/ip19/ip19.h"
#include "machine/ip19/roms.h"
#include "machine/ip22/indy.h"
#include "net/slirp_backend.h"
#include "net/tap_backend.h"

namespace vb::app {

bool create_blank_image(const std::string& path, u64 bytes, std::string& error) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        error = path + " already exists";
        return false;
    }
    {
        std::ofstream f(path, std::ios::binary);
        if (!f) {
            error = "cannot create " + path;
            return false;
        }
    }
    std::filesystem::resize_file(path, bytes, ec);  // a hole, where the file system has them
    if (ec) {
        error = "cannot size " + path + ": " + ec.message();
        std::filesystem::remove(path, ec);
        return false;
    }
    return true;
}

bool Session::power_on(std::string& error) {
    if (machine_) return true;
    const Settings& s = settings_;
    PromImage prom;
    if (s.load_elf.empty() && !select_prom(s, prom, error)) return false;
    apply_log_level(s.log);

    std::unique_ptr<net::NetBackend> network;
    std::error_code ec;
    if (!s.net_install.empty() && !std::filesystem::is_directory(s.net_install, ec)) error = "no folder " + s.net_install + " to install from";
    else if (s.net == "user") {
        if (net::slirp_available()) network = net::make_slirp_backend(s.forwards, s.net_install, error);
        else if (!s.forwards.empty()) error = "port forwarding needs user-mode networking, which this build lacks";
    } else if (s.net.rfind("tap:", 0) == 0) {
        network = net::make_tap_backend(s.net.substr(4), error);
    } else if (s.net != "none") {
        error = "network expects user, tap:NAME or none";
    }
    if (!error.empty()) return false;
    FileLock disk_lock, nvram_lock;
    if (!disk_lock.take(s.disk, error) || !nvram_lock.take(s.nvram, error)) return false;

    try {
        std::unique_ptr<Machine> machine;
        const Family family = platform_of(s).family;
        if (family == Family::IP12) {
            auto indigo = std::make_unique<ip12::Indigo>(s.indigo_config());
            if (!prom.path.empty()) {
                std::vector<u8> image;
                if (!read_prom(prom, image, error)) return false;
                indigo->load_prom_image(image.data(), image.size());
            }
            if (!s.disk.empty() || !s.cdroms.empty()) VB_LOG(Warn, "session", "the Indigo has no disk and CD-ROM drive yet");
            machine = std::move(indigo);
        } else if (family == Family::IP22) {
            auto indy = std::make_unique<ip22::Indy>(s.indy_config());
            if (!prom.path.empty()) {
                std::vector<u8> image;
                if (!read_prom(prom, image, error)) return false;
                indy->load_prom_image(image.data(), image.size());
            } else if (s.load_elf.empty() && s.builtin_prom()) {
                indy->use_builtin_prom(s.net == "user" ? s.net_install : "");
            }
            indy->rtc().power_on();  // the clock follows the host's (UTC)
            machine = std::move(indy);
        } else {
            ip19::Config config = s.onyx_config();
            if (s.builtin_prom()) {
                if (s.net == "user") config.install_folder = s.net_install;
            } else if (s.load_elf.empty()) {
                ip19::Roms roms = ip19::find_roms(s.prom_dir, s.prom_version, s.graphics, s.onyx_board());
                config.cpu_prom = std::move(roms.cpu_prom);
                config.io4_flash = std::move(roms.io4_flash);
                config.board_rom = std::move(roms.board_rom);
            }
            machine = std::make_unique<ip19::Machine>(config);
        }
        if (!prom.path.empty()) VB_LOG(Info, "session", "boot PROM: %s (%s)", prom.path.c_str(), prom.version.c_str());
        machine->set_network(network.get());
        if (!s.nvram.empty()) {
            std::vector<u8> image;
            if (!std::filesystem::exists(s.nvram, ec)) VB_LOG(Warn, "session", "%s not found, starting with empty NVRAM", s.nvram.c_str());
            else if (!read_nvram(s.nvram, platform_of(s), image, error)) return false;
            if (!image.empty()) machine->load_nvram_image(image);
        }
        machine->set_serial_output(serial_out_);
        machine->reset();
        if (!s.load_elf.empty() && !machine->load_elf(s.load_elf, error)) return false;
        for (unsigned i = 0; i < machine->processors(); ++i) {
            auto& cpu = machine->processor(i);
            cpu.set_idle_skip(s.idle_skip);
            cpu.set_block_cache(s.block_cache);
            cpu.set_jit(s.jit);
        }
        base_timing_ = s.timing;
        pacer_ = std::make_unique<Pacer>(turbo_ && (s.timing == Pacer::Mode::Realtime || s.timing == Pacer::Mode::Cycle)
                                             ? Pacer::Mode::Max
                                             : s.timing,
                                         machine->cycles_per_second());
        set_delay_charge(*machine);
        machine->set_fast_io(pacer_->mode() == Pacer::Mode::Max);
        machine->set_quick_scsi_scan(s.quick_scsi_scan);
        const auto at = machine->progress();
        pacer_->update(at.cycles, at.instructions, false, at.idle_cycles);
        disk_lock_ = std::move(disk_lock), nvram_lock_ = std::move(nvram_lock);
        nvram_file_ = s.nvram;
        nvram_machine_ = &platform_of(s);
        nvram_saved_ = machine->nvram_changes();
        network_ = std::move(network);
        machine_ = std::move(machine);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    share_error_.clear();
    if (!share(share_error_)) VB_LOG(Warn, "session", "%s", share_error_.c_str());
    if (on_hook_) on_hook_(*machine_);
    return true;
}

bool Session::share(std::string& error) {
    if (network_) return network_->share(settings_.share, settings_.share_read_only, error);
    if (machine_ && !settings_.share.empty()) error = "sharing a folder needs a network connection";
    return error.empty();
}

void Session::power_off() {
    if (!machine_) return;
    if (off_hook_) off_hook_(*machine_);
    save_nvram();
    // Discs inserted while running stay in the set for next time.
    settings_.cdroms = machine_->discs();
    machine_->set_network(nullptr);
    machine_.reset();
    disk_lock_.release(), nvram_lock_.release();
    network_.reset();
    pacer_.reset();
}

Pacer::Mode Session::timing() const {
    return turbo_ && turbo_available() ? Pacer::Mode::Max : base_timing();
}

void Session::set_delay_charge(Machine& m) const {
    for (unsigned i = 0; i < m.processors(); ++i)
        m.processor(i).set_delay_cycles_per_instruction(pacer_->delay_cycles_per_instruction());
}

void Session::set_turbo(bool on) {
    turbo_ = on;
    if (!machine_) return;
    pacer_->set_mode(timing());
    set_delay_charge(*machine_);
    machine_->set_fast_io(timing() == Pacer::Mode::Max);
}

void Session::set_serial_output(Machine::SerialOutput out) {
    serial_out_ = std::move(out);
    if (machine_) machine_->set_serial_output(serial_out_);
}

void Session::run(u64 cycles) {
    if (!machine_) return;
    machine_->run(cycles);
    const auto at = machine_->progress();
    double charge = pacer_->update(at.cycles, at.instructions, machine_->timing_cpu(), at.idle_cycles);
    // Several processors never run slower than the real ones: IRIX gives them
    // only microseconds to answer each other when it starts them. If the host
    // is too slow for that, the machine falls behind the wall clock instead.
    if (machine_->processors() > 1) charge = std::min(charge, 1.0);
    for (unsigned i = 0; i < machine_->processors(); ++i) machine_->processor(i).set_cycles_per_instruction(charge);
}

void Session::periodic() {
    if (machine_ && machine_->nvram_changes() != nvram_saved_) save_nvram();
}

// Each save goes to a temporary file that then replaces the old one, so a
// crash never leaves half an NVRAM behind.
void Session::save_nvram() {
    if (!machine_ || nvram_file_.empty()) return;
    nvram_saved_ = machine_->nvram_changes();
    const std::string& path = nvram_file_;
    const std::string tmp = path + ".tmp";
    if (!write_nvram(tmp, *nvram_machine_, machine_->nvram_image())) {
        VB_LOG(Warn, "session", "cannot write %s", tmp.c_str());
        return;
    }
    FileLock lock;
    std::string error;
    if (!lock.take(tmp, error)) VB_LOG(Warn, "session", "%s", error.c_str());
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) VB_LOG(Warn, "session", "cannot replace %s: %s", path.c_str(), ec.message().c_str());
    else nvram_lock_ = std::move(lock);
}

bool Session::save_screenshot(const std::string& path) {
    std::vector<u32> pixels;
    unsigned w = 0, h = 0;
    if (!machine_ || !machine_->graphics() || !machine_->graphics()->render(pixels, w, h)) return false;
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n";
    for (u32 p : pixels) {
        const char rgb[3] = {static_cast<char>(p >> 16), static_cast<char>(p >> 8), static_cast<char>(p)};
        f.write(rgb, 3);
    }
    return static_cast<bool>(f);
}

}  // namespace vb::app
