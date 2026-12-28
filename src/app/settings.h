// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Everything that describes a machine and how to run it: filled from the
// command line, or kept in a settings file by the window's Settings dialog.
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "core/pacer.h"
#include "core/types.h"
#include "machine/ip19/ip19.h"
#include "machine/ip22/indy.h"
#include "net/slirp_backend.h"

namespace sg::app {

struct Platform;
struct Settings;

// The processor modules the emulator can present: the implementation, what
// the PROM and IRIX see in PRId and Config, the secondary cache, and the
// clocks each machine shipped the module at (none: not offered there).
struct CpuModel {
    const char* id;     // settings file / --cpu name
    const char* label;  // for menus
    mips::Core core;
    u32 prid;
    u32 config;
    u32 scache_bytes;
    std::vector<double> indy, indigo2, impact, impact10000, onyx;  // MHz; the first is the default
    const std::vector<double>& mhz(const Platform& p) const;
    std::vector<double> clocks(const Platform& p) const;  // the same, slowest first, for menus
    bool sold_at(const Platform& p, double clock) const;
    bool fits(const Platform& p) const { return !mhz(p).empty(); }
};
const std::vector<CpuModel>& cpu_models();
const CpuModel* find_cpu_model(const std::string& id);

// The graphics boards.
struct GraphicsModel {
    const char* id;     // settings file / --graphics name
    const char* label;  // for menus
    std::optional<ip22::IndyConfig::GraphicsBoard> board;  // empty: the Onyx's
};
const std::vector<GraphicsModel>& graphics_models();
const GraphicsModel* find_graphics_model(const std::string& id);
bool is_impact(const std::string& graphics_board);

// The machines (settings file / --machine name, menu label, name in
// messages), each with what SGI sold it with: its processors' clocks and the
// graphics boards, of those emulated. The IP22 Indigo2 came as two models:
// the teal one, and the later purple one with IMPACT graphics. The command
// line can leave out the board of the Indy and the teal Indigo2, which SGI
// sold so as the Challenge S and Challenge M servers; the windows do not
// offer that. The Onyx without graphics was the Challenge.
struct Platform {
    const char* id;
    const char* label;
    const char* name;
    std::optional<ip22::Board> board;  // empty: the Onyx
    std::vector<double> CpuModel::*clocks;
    const char* cpu;             // the usual module
    std::vector<const char*> graphics;  // GraphicsModel ids, for menus
    const char* usual_graphics;
    bool headless;               // also sold without graphics
    std::vector<unsigned> processors = {1};  // how many it can have, fewest first
    bool takes(const std::string& graphics_board) const;
    // The memory sizes (MiB) it can have, smallest first. (No processor module limits them.)
    std::vector<unsigned> ram_sizes() const;
};
const std::vector<Platform>& platforms();
const Platform* find_platform(const std::string& id);
const Platform& platform_of(const Settings& s);

struct Settings {
    std::string prom_dir;  // folder of PROM images; empty: see prom_folder()
    std::string nvram, disk;
    std::vector<std::string> cdroms;
    std::string machine = "indy";  // indy | indigo2 | indigo2-impact | indigo2-r10000 | onyx
    std::string cpu = "r4400sc";
    double cpu_mhz = 150.0;
    unsigned processors = 1;
    unsigned ram_mb = 64;
    bool graphics = true;  // a graphics board fitted
    std::string graphics_board = "xl24";  // a GraphicsModel id
    int graphics_rev = -1;  // its board revision, 0-7; -1 for the usual one
    // Drawing on the host's graphics card: IMPACT's GL, RealityEngine2. Empty: as the board has it, which is on for RealityEngine2.
    std::optional<bool> graphics_gpu;
    bool gpu_usual() const { return graphics_board == "re2"; }
    bool gpu_draws() const { return graphics_gpu.value_or(gpu_usual()); }
    // Where the PROM puts its console, written to NVRAM at power-on (see
    // IndyConfig::console): "graphics", "serial", or empty to leave it.
    std::string console;
    std::optional<std::array<u8, 6>> mac;
    std::string net = "user";  // user | tap:NAME | none
    std::vector<net::PortForward> forwards;
    std::string net_install;  // folder to install IRIX from over the network (net "user"); empty: none
    std::string share;        // folder shared with the guest by NFS (net "user"); empty: none
    bool share_read_only = false;
    Pacer::Mode timing = Pacer::Mode::Realtime;
    // Realtime timing, as multiples of the real CPU: its speed while the
    // guest times it (and its delay loops' from then on), and a cap on it
    // otherwise (0: none).
    bool idle_skip = true, block_cache = true, jit = true;
    // An absent SCSI target's selection times out within a millisecond
    // instead of its programmed period, shortening the PROM's bus scan: with
    // Realtime or Cycle timing, and with Max timing (or turbo).
    bool quick_scsi_scan = true;
    bool audio = true, audio_in = false;
    // The wheel, for a system whose mouse driver has none (IRIX), as keys:
    // "off" (none), "arrows" (Up and Down) or "pages" (Page Up and Down).
    std::string wheel_keys = "off";
    std::string look = "irix";  // how the Qt window is drawn: "irix" or "native"
    std::string log = "warn";
    // Command line only, never saved: a bare-metal program to run instead of
    // the PROM, and the test device it can talk to the host through.
    std::string load_elf;
    std::string prom_version;  // take this one of the machine's PROMs (or the first letters of its version), not the newest
    bool test_device = false;
    u32 test_run_config = 0;

    ip22::IndyConfig indy_config() const;
    ip19::Config onyx_config() const;  // but for its ROMs
};

// What the window offers on first start, with no settings file yet: the
// best-equipped Indy (256 MiB, the 24-bit board, a 200 MHz CPU).
Settings first_run_settings();

// Puts right what the machine was never sold with: a processor it takes, a
// clock that module shipped at, a memory size that fits and the machine's
// graphics board, each kept if it already was valid. `changed`: the machine
// or processor was just chosen; otherwise a clock that never shipped is kept
// too, so one chosen with --debug any-clock survives.
void make_consistent(Settings& s, bool changed);
// Whether the platform takes the processor, the processor its clock and the
// platform the memory size and graphics board; false with a message saying what would fit. A
// clock no such machine shipped with is refused unless `any_clock`.
bool check_hardware(const Settings& s, bool any_clock, std::string& error);
// What the chosen hardware means for the guest: needs and known limits.
std::vector<std::string> configuration_notes(const Settings& s);

// Text forms shared by the command line and the settings file.
const char* timing_name(Pacer::Mode mode);
const char* graphics_name(const Settings& s);  // the board, or none
bool parse_timing(const std::string& text, Pacer::Mode& mode);
std::string mac_text(const std::array<u8, 6>& mac);
bool parse_mac(const std::string& text, std::array<u8, 6>& mac);
std::string forward_text(const net::PortForward& f);
bool parse_forward(const std::string& text, net::PortForward& f);
void apply_log_level(const std::string& level);

// Sets one option from its settings-file key; false (with `error`) if the
// key is unknown or the value malformed.
bool set_option(Settings& s, const std::string& key, const std::string& value, std::string& error);

// The user's folder for SiliconGhostImproved: the settings, the log, and roms,
// diskImages and nvram folders for machine files: SiliconGhostImproved in the
// user's Documents folder. Empty if the home folder is unknown.
std::string user_data_folder();
// Makes the folder and its subfolders where they are missing.
void make_user_data_folders();
// A file in that folder, which is made if it is missing.
std::string user_file(const std::string& name);

// The settings file: one "key=value" per line, repeated keys for lists.
bool load_settings(const std::string& path, Settings& s, std::string& error);
bool save_settings(const std::string& path, const Settings& s, std::string& error);

}  // namespace sg::app
