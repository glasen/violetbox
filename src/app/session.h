// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// A machine built from Settings that can be powered on and off: owns it, its network connection, pacing and the NVRAM file. Used by the
// window and by the headless console alike.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "app/file_lock.h"
#include "app/settings.h"
#include "core/pacer.h"
#include "machine/machine.h"
#include "net/net_backend.h"

namespace vb::app {

// Writes a file of `bytes` zero bytes (sparse where the file system allows),
// for a blank disk image. Refuses to replace an existing file.
bool create_blank_image(const std::string& path, u64 bytes, std::string& error);

class Session {
public:
    explicit Session(Settings settings) : settings_(std::move(settings)) {}
    ~Session() { power_off(); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    const Settings& settings() const { return settings_; }
    // Takes effect at the next power-on (the CD-ROM set is also kept in step
    // by the drive's own controls while running).
    void set_settings(Settings s) { settings_ = std::move(s); }

    // Fails if another machine runs with this disk or NVRAM.
    bool power_on(std::string& error);
    // Shares the settings' folder with the running guest, or stops sharing.
    // Power-on does so too, but goes on without the folder: see share_error().
    bool share(std::string& error);
    const std::string& share_error() const { return share_error_; }
    // Immediately, as pulling the plug: the NVRAM is saved first.
    void power_off();
    bool on() const { return machine_ != nullptr; }
    Machine* machine() { return machine_.get(); }
    Pacer* pacer() { return pacer_.get(); }
    // Turbo: Max timing (CPU uncapped, fast disk and network) while on, the
    // configured timing when off. Kept across power cycles; not a setting.
    // Offered when the configured timing (as the machine was powered on
    // with) is Realtime or Cycle.
    Pacer::Mode base_timing() const { return machine_ ? base_timing_ : settings_.timing; }
    bool turbo_available() const { return base_timing() == Pacer::Mode::Realtime || base_timing() == Pacer::Mode::Cycle; }
    bool turbo() const { return turbo_; }
    void set_turbo(bool on);

    // Serial bytes from the machine (set before or after power-on).
    void set_serial_output(Machine::SerialOutput out);
    // Called just after each power-on and before each power-off, while the
    // machine exists (for audio and the like).
    void set_power_hooks(std::function<void(Machine&)> on, std::function<void(Machine&)> off) {
        on_hook_ = std::move(on);
        off_hook_ = std::move(off);
    }

    // Runs `cycles` of guest time, then lets the pacer relate it to the host
    // clock. The machine may have powered itself off afterwards.
    void run(u64 cycles);
    // About once a second: saves the NVRAM if the guest changed it.
    void periodic();
    // Saves the display as a binary PPM; false if there is no picture.
    bool save_screenshot(const std::string& path);

private:
    void save_nvram();
    void set_delay_charge(Machine& m) const;  // for all its processors
    // The timing in effect: the configured one, or Max with turbo on.
    Pacer::Mode timing() const;

    Settings settings_;
    std::unique_ptr<net::NetBackend> network_;
    std::unique_ptr<Machine> machine_;
    std::unique_ptr<Pacer> pacer_;
    std::string share_error_;
    FileLock disk_lock_, nvram_lock_;
    std::string nvram_file_;  // the one the machine was powered on with,
    const Platform* nvram_machine_ = nullptr;  // and which machine that is
    u64 nvram_saved_ = 0;
    bool turbo_ = false;
    Pacer::Mode base_timing_ = Pacer::Mode::Realtime;
    Machine::SerialOutput serial_out_;
    std::function<void(Machine&)> on_hook_, off_hook_;
};

}  // namespace vb::app
