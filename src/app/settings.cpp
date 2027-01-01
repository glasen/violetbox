// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include "app/settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "core/log.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#endif

namespace vb::app {

const std::vector<CpuModel>& cpu_models() {
    // R4000 and R4400 share the pipeline; the R4000 has 8 KiB primary caches.
    // The clocks follow SGI's owner's guide for the Indigo2 (007-9096-050),
    // its Indigo2 IMPACT product guide and its Indy technical report, and for
    // the later Indy modules and the cache sizes the lists collectors keep.
    using mips::Core;
    using mips::R4000;
    static const std::vector<CpuModel> models = {
        // id, label, core, PRId, Config, secondary cache, Indy, Indigo2, Indigo2 IMPACT, Indigo2 IMPACT 10000, Onyx, Indigo
        {"r4400sc", "R4400SC (1 MiB secondary cache)", Core::R4000, 0x0450, R4000::kDefaultConfig, 1u << 20,
         {150, 100, 175, 200}, {150, 175, 200}, {175}, {}, {ip19::cpu_hz(ip19::Board::IP19) / 1e6}},
        {"r4400sc-2mb", "R4400SC (2 MiB secondary cache)", Core::R4000, 0x0450, R4000::kDefaultConfig, 2u << 20,
         {}, {250, 200}, {250, 200}, {}, {}},
        {"r4000sc", "R4000SC (1 MiB secondary cache)", Core::R4000, 0x0430, 0x10C08263u, 1u << 20,
         {100}, {100}, {}, {}, {}},
        {"r4000pc", "R4000PC (no secondary cache)", Core::R4000, 0x0430, 0x10C08263u, 0, {100}, {}, {}, {}, {}},
        {"r4600pc", "R4600PC (no secondary cache)", Core::R4600, 0x2020, R4000::kR4600Config, 0,
         {100, 133}, {}, {}, {}, {}},
        {"r4600sc", "R4600SC (512 KiB secondary cache)", Core::R4600, 0x2020, R4000::kR4600Config, 512u << 10,
         {133}, {133}, {}, {}, {}},
        {"r5000pc", "R5000PC (no secondary cache)", Core::R5000, 0x2321, R4000::kR5000Config, 0, {150}, {}, {}, {}, {}},
        {"r5000sc", "R5000SC (512 KiB secondary cache)", Core::R5000, 0x2321, R4000::kR5000Config, 512u << 10,
         {180, 150}, {}, {}, {}, {}},
        {"r10000", "R10000 (1 MiB secondary cache)", Core::R10000, 0x0926, R4000::kR10000Config, 1u << 20,
         {}, {}, {}, {175, 195}, {ip19::cpu_hz(ip19::Board::IP25) / 1e6}},
        {"r3000", "R3000A (no secondary cache)", std::nullopt, 0x0230, 0, 0, {}, {}, {}, {}, {}, {33}},
    };
    return models;
}

const std::vector<double>& CpuModel::mhz(const Platform& p) const { return this->*p.clocks; }

bool CpuModel::sold_at(const Platform& p, double clock) const {
    const std::vector<double>& c = mhz(p);
    return std::find(c.begin(), c.end(), clock) != c.end();
}

std::vector<double> CpuModel::clocks(const Platform& p) const {
    std::vector<double> sorted = mhz(p);
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

const CpuModel* find_cpu_model(const std::string& id) {
    for (const auto& m : cpu_models())
        if (id == m.id) return &m;
    return nullptr;
}

const std::vector<GraphicsModel>& graphics_models() {
    using G = ip22::IndyConfig::GraphicsBoard;
    static const std::vector<GraphicsModel> models = {
        {"lg1", "Entry / LG1 (8-bit, without 3D hardware)", std::nullopt},
        {"xl8", "Newport XL (8-bit)", G::Xl8},
        {"xl24", "Newport XL24 (24-bit)", G::Xl24},
        {"xz", "XZ", G::Xz},
        {"elan", "Elan (also sold as the later XZ with 4 geometry engines)", G::Elan},
        {"extreme", "Extreme", G::Extreme},
        {"solid-impact", "Solid IMPACT (no texture memory)", G::SolidImpact},
        {"high-impact-1mb", "High IMPACT, 1 MB texture memory", G::HighImpact1},
        {"high-impact", "High IMPACT, 4 MB texture memory", G::HighImpact4},
        {"high-impact-aa", "High IMPACT AA, 1 MB texture memory", G::HighImpactAa},
        {"max-impact-1mb", "Maximum IMPACT, 1 MB texture memory", G::MaxImpact1},
        {"max-impact", "Maximum IMPACT, 4 MB texture memory", G::MaxImpact4},
        {"re2", "RealityEngine2, 4 MB texture memory (RM4)", std::nullopt},
        {"re2-rm5", "RealityEngine2, 16 MB texture memory (RM5)", std::nullopt},
    };
    return models;
}

const GraphicsModel* find_graphics_model(const std::string& id) {
    for (const auto& m : graphics_models())
        if (id == m.id) return &m;
    return nullptr;
}

bool is_impact(const std::string& graphics_board) {
    const GraphicsModel* m = find_graphics_model(graphics_board);
    return m && m->board && *m->board >= ip22::IndyConfig::GraphicsBoard::SolidImpact;
}

bool Platform::takes(const std::string& graphics_board) const {
    return std::find(graphics.begin(), graphics.end(), graphics_board) != graphics.end();
}

const std::vector<Platform>& platforms() {
    using ip22::Board;
    static const std::vector<const char*> kIndy = {"xl8", "xl24", "xz"};
    static const std::vector<const char*> kTeal = {"xl24", "xz", "elan", "extreme"};
    static const std::vector<const char*> kImpact = {"solid-impact", "high-impact-1mb", "high-impact", "high-impact-aa",
                                                     "max-impact-1mb", "max-impact"};
    static const std::vector<Platform> list = {
        {"indy", "Indy (IP24)", "Indy", Family::IP22, Board::Indy, &CpuModel::indy, "r4400sc", kIndy, "xl24", true},
        {"indigo2", "Indigo2, teal (IP22)", "Indigo2", Family::IP22, Board::Indigo2, &CpuModel::indigo2, "r4400sc", kTeal,
         "xl24", true},
        {"indigo2-impact", "Indigo2 IMPACT, purple (IP22)", "Indigo2 IMPACT", Family::IP22, Board::Indigo2,
         &CpuModel::impact, "r4400sc-2mb", kImpact, "max-impact", false},
        {"indigo2-r10000", "Indigo2 IMPACT 10000, purple (IP28)", "Indigo2 IMPACT 10000", Family::IP22, Board::Indigo2R10000,
         &CpuModel::impact10000, "r10000", kImpact, "max-impact", false},
        {"onyx", "Onyx (IP19, IP25)", "Onyx", Family::IP19, {}, &CpuModel::onyx, "r4400sc", {"re2", "re2-rm5"}, "re2", true, {1, 2, 4}},
        {"indigo", "Indigo (IP12)", "Indigo", Family::IP12, {}, &CpuModel::indigo, "r3000", {"lg1", "elan"}, "elan", true},
    };
    return list;
}

const Platform* find_platform(const std::string& id) {
    for (const auto& p : platforms())
        if (id == p.id) return &p;
    return nullptr;
}

const Platform& platform_of(const Settings& s) {
    const Platform* p = find_platform(s.machine);
    return p ? *p : platforms().front();
}

std::vector<unsigned> Platform::ram_sizes() const {
    if (family == Family::IP19) return {ip19::kRamSizes.begin(), ip19::kRamSizes.end()};
    std::vector<unsigned> sizes;
    for (unsigned mb = 8; mb <= 1024; mb += 8)
        if (family == Family::IP12 ? ip12::ram_banks(mb)[0] != 0 : ip22::ram_size_fits(mb, board)) sizes.push_back(mb);
    return sizes;
}

static bool has(const std::vector<unsigned>& v, unsigned n) { return std::find(v.begin(), v.end(), n) != v.end(); }

void make_consistent(Settings& s, bool changed) {
    const Platform& platform = platform_of(s);
    const CpuModel* cpu = find_cpu_model(s.cpu);
    if (!cpu || !cpu->fits(platform)) {
        cpu = find_cpu_model(platform.cpu);
        s.cpu = cpu->id;
        changed = true;
    }
    const auto& speeds = cpu->mhz(platform);
    if (changed && std::find(speeds.begin(), speeds.end(), s.cpu_mhz) == speeds.end()) s.cpu_mhz = speeds.front();
    const std::vector<unsigned> sizes = platform.ram_sizes();
    if (std::find(sizes.begin(), sizes.end(), s.ram_mb) == sizes.end()) {
        unsigned best = sizes.front();
        for (unsigned mb : sizes)
            if (mb <= s.ram_mb) best = mb;
        s.ram_mb = best;
    }
    if (!platform.takes(s.graphics_board)) s.graphics_board = platform.usual_graphics;
    if (!has(platform.processors, s.processors)) s.processors = platform.processors.front();
    s.graphics = true;
}

// How its memory is made up, for a message; empty where there is nothing to explain.
static std::string memory_banks(const Platform& p) {
    if (p.family == Family::IP19) return "";
    std::string text = p.family == Family::IP12             ? "up to three banks of 8, 16 or 32 MiB"
                       : p.board == ip22::Board::Indy       ? "one or two banks of 16, 32, 64 or 128 MiB"
                       : p.board == ip22::Board::Indigo2    ? "up to three banks of 16, 32, 64 or 128 MiB"
                                                            : "up to three banks of 64, 128 or 256 MiB";
    return " (" + text + ", the largest first)";
}

bool check_hardware(const Settings& s, bool any_clock, std::string& error) {
    const Platform* platform = find_platform(s.machine);
    const CpuModel* cpu = find_cpu_model(s.cpu);
    if (!platform || !cpu) {
        error = "unknown platform or processor";
        return false;
    }
    const char* name = platform->name;
    auto list = [](const auto& items, const char* unit) {
        std::string text;
        for (const auto& i : items) {
            if (!text.empty()) text += ", ";
            char buf[32];
            std::snprintf(buf, sizeof buf, "%g%s", static_cast<double>(i), unit);
            text += buf;
        }
        return text;
    };
    if (!cpu->fits(*platform)) {
        std::string fits;
        for (const auto& m : cpu_models())
            if (m.fits(*platform)) fits += std::string(fits.empty() ? "" : ", ") + m.id;
        error = std::string("the ") + name + " does not take the " + cpu->id + " module; it takes " + fits;
        return false;
    }
    if (!has(platform->processors, s.processors)) {
        error = std::string("the ") + name + " cannot have " + std::to_string(s.processors) + (s.processors == 1 ? " processor" : " processors") +
                "; it takes " + list(platform->processors, "");
        return false;
    }
    const std::vector<double> speeds = cpu->clocks(*platform);
    if (!any_clock && std::find(speeds.begin(), speeds.end(), s.cpu_mhz) == speeds.end()) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%g MHz", s.cpu_mhz);
        error = std::string("no ") + name + " shipped with the " + cpu->id + " module at " + buf + "; it ran at " +
                list(speeds, " MHz") + " (add --debug any-clock to run it at " + buf + " anyway)";
        return false;
    }
    const std::vector<unsigned> sizes = platform->ram_sizes();
    if (std::find(sizes.begin(), sizes.end(), s.ram_mb) == sizes.end()) {
        error = std::string("the ") + name + " cannot hold " + std::to_string(s.ram_mb) + " MiB" + memory_banks(*platform) + "; it takes " + list(sizes, "");
        return false;
    }
    if (s.graphics && !platform->takes(s.graphics_board)) {
        error = std::string("no ") + name + " shipped with " + s.graphics_board + " graphics; it takes ";
        for (const char* g : platform->graphics) error += std::string(g == platform->graphics.front() ? "" : ", ") + g;
        if (is_impact(s.graphics_board)) error += " (IMPACT graphics are for indigo2-impact and indigo2-r10000)";
        return false;
    }
    if (!s.graphics && !platform->headless) {
        error = std::string("the ") + name + " always had an IMPACT graphics board; indigo, indy, indigo2 and onyx run without graphics";
        return false;
    }
    return true;
}

std::vector<std::string> configuration_notes(const Settings& s) {
    std::vector<std::string> notes;
    const Platform& platform = platform_of(s);
    const CpuModel* cpu = find_cpu_model(s.cpu);
    char text[160];
    if (platform.family == Family::IP12) {
        notes.push_back("IRIX 4.0.5 and 5.3 run.");
        return notes;
    }
    const bool indigo2 = platform.family == Family::IP22 && platform.board == ip22::Board::Indigo2;
    if (platform.family == Family::IP19) {
        notes.push_back("IRIX 6.5 runs, up to 6.5.22, and IRIX 5.3 with SGI's patches for the Onyx. Sound needs the driver of the Audio/Serial Option.");
    } else if (platform.board == ip22::Board::Indigo2R10000) {
        notes.push_back("IRIX 6.5 runs, up to 6.5.22, the last release for this machine.");
    } else if (indigo2 && !platform.headless) {
        notes.push_back("IRIX 6.5 runs. A disk installed on an Indy or a teal Indigo2 lacks the IMPACT driver.");
    } else if (indigo2) {
        notes.push_back("IRIX 5.3 and 6.5 run (disks installed on an Indy boot unchanged).");
    } else {
        notes.push_back("IRIX 5.3 and 6.5 run.");
    }
    if (s.graphics && s.graphics_board == "solid-impact")
        notes.push_back("Solid IMPACT has no texture memory: IRIX draws textured OpenGL on the processor, slowly.");
    if (indigo2 && platform.headless) notes.push_back("The EISA slots are empty.");
    if (cpu) {
        const auto& speeds = cpu->mhz(platform);
        if (std::find(speeds.begin(), speeds.end(), s.cpu_mhz) == speeds.end()) {
            std::snprintf(text, sizeof text, "No %s shipped with this module at %.0f MHz.", platform.name, s.cpu_mhz);
            notes.push_back(text);
        }
    }
    if (!s.graphics)
        notes.push_back(std::string("Without a graphics board (SGI sold it so as the ") +
                        (platform.family == Family::IP19 ? "Challenge" : platform.board == ip22::Board::Indy ? "Challenge S" : "Challenge M") +
                        ") the console is the first serial port.");
    return notes;
}

ip22::IndyConfig Settings::indy_config() const {
    ip22::IndyConfig c;
    c.board = platform_of(*this).board;
    c.machine_name = std::string("SGI ") + platform_of(*this).name;
    c.ram_mb = ram_mb;
    c.cpu_hz = cpu_mhz * 1.0e6;
    if (const CpuModel* m = find_cpu_model(cpu)) {
        c.cpu_core = m->core.value_or(c.cpu_core);
        c.prid = m->prid;
        c.cpu_config = m->config;
        c.scache_bytes = m->scache_bytes;
        c.cpu_name = m->label;
    }
    c.graphics = graphics;
    if (const GraphicsModel* g = find_graphics_model(graphics_board)) c.graphics_board = g->board.value_or(c.graphics_board), c.graphics_name = g->label;
    c.graphics_revision = graphics_rev;
    c.graphics_gpu = true;
    c.test_device = test_device;
    c.test_run_config = test_run_config;
    c.disk_image = disk;
    c.cdrom_images = cdroms;
    c.mac = mac;
    c.console = prom_console();
    return c;
}

char Settings::prom_console() const { return !graphics || console == "serial" ? 'd' : 'g'; }

ip19::Board Settings::onyx_board() const {
    const CpuModel* model = find_cpu_model(cpu);
    return model && model->core == mips::Core::R10000 ? ip19::Board::IP25 : ip19::Board::IP19;
}

ip19::Config Settings::onyx_config() const {
    ip19::Config c;
    c.board = onyx_board();
    c.machine_name = std::string("SGI ") + platform_of(*this).name;
    if (const CpuModel* m = find_cpu_model(cpu)) c.cpu_name = m->label;
    if (const GraphicsModel* g = find_graphics_model(graphics_board)) c.graphics_name = g->label;
    c.graphics = graphics;
    c.rm5 = graphics_board == "re2-rm5";
    c.graphics_gpu = true;
    c.processors = processors;
    c.ram_mb = ram_mb;
    if (!disk.empty()) c.drives.push_back({0, 1, ScsiDisk::Kind::Disk, disk});
    c.cdrom_drive = true;
    c.cdroms = cdroms;
    if (mac) c.mac = *mac;
    c.console = prom_console();
    return c;
}

ip12::Config Settings::indigo_config() const {
    ip12::Config c;
    c.ram_mb = ram_mb;
    c.cpu_hz = cpu_mhz * 1.0e6;
    c.mac = mac;
    c.console = prom_console();
    using Graphics = ip12::Config::Graphics;
    c.graphics = !graphics ? Graphics::None : graphics_board == "lg1" ? Graphics::Lg1 : Graphics::Elan;
    c.graphics_gpu = true;
    c.disk_image = disk;
    c.cdroms = cdroms;
    c.machine_name = std::string("SGI ") + platform_of(*this).name;
    if (const CpuModel* m = find_cpu_model(cpu)) c.cpu_name = m->label;
    if (const GraphicsModel* g = find_graphics_model(graphics_board)) c.graphics_name = g->label;
    return c;
}

Settings new_machine_settings() {
    Settings s;
    s.ram_mb = 256;
    s.cpu_mhz = 200;  // the fastest Indy R4400SC
    return s;
}

const char* graphics_name(const Settings& s) { return s.graphics ? s.graphics_board.c_str() : "none"; }

const char* timing_name(Pacer::Mode mode) {
    switch (mode) {
        case Pacer::Mode::Cycle: return "cycle";
        case Pacer::Mode::Max: return "max";
        case Pacer::Mode::Free: return "free";
        default: return "realtime";
    }
}

bool parse_timing(const std::string& text, Pacer::Mode& mode) {
    if (text == "realtime") mode = Pacer::Mode::Realtime;
    else if (text == "cycle") mode = Pacer::Mode::Cycle;
    else if (text == "max") mode = Pacer::Mode::Max;
    else if (text == "free") mode = Pacer::Mode::Free;
    else return false;
    return true;
}

std::string mac_text(const std::array<u8, 6>& mac) {
    char buf[18];
    std::snprintf(buf, sizeof buf, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return buf;
}

bool parse_mac(const std::string& text, std::array<u8, 6>& mac) {
    unsigned b[6];
    char extra;
    if (std::sscanf(text.c_str(), "%x:%x:%x:%x:%x:%x%c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &extra) != 6)
        return false;
    for (unsigned k = 0; k < 6; ++k) {
        if (b[k] > 0xFF) return false;
        mac[k] = static_cast<u8>(b[k]);
    }
    return true;
}

std::string forward_text(const net::PortForward& f) {
    return std::string(f.udp ? "udp" : "tcp") + ":" + std::to_string(f.host_port) + ":" + std::to_string(f.guest_port);
}

bool parse_forward(const std::string& text, net::PortForward& f) {
    char proto[4] = {};
    unsigned host = 0, guest = 0;
    if (std::sscanf(text.c_str(), "%3[a-z]:%u:%u", proto, &host, &guest) != 3) return false;
    const std::string p = proto;
    if ((p != "tcp" && p != "udp") || !host || host > 65535 || !guest || guest > 65535) return false;
    f = {p == "udp", static_cast<u16>(host), static_cast<u16>(guest)};
    return true;
}

void apply_log_level(const std::string& l) {
    using log::Level;
    log::set_level(l == "trace" ? Level::Trace : l == "debug" ? Level::Debug : l == "info" ? Level::Info
                   : l == "error" ? Level::Error : Level::Warn);
}

namespace {

bool parse_bool(const std::string& v, bool& out) {
    if (v == "1" || v == "yes" || v == "true" || v == "on") out = true;
    else if (v == "0" || v == "no" || v == "false" || v == "off") out = false;
    else return false;
    return true;
}

bool parse_number(const std::string& v, double& out) {
    char* end = nullptr;
    out = std::strtod(v.c_str(), &end);
    return !v.empty() && end && *end == '\0';
}

}  // namespace

bool set_option(Settings& s, const std::string& key, const std::string& v, std::string& error) {
    double n = 0;
    bool ok = true;
    if (key == "prom_dir") s.prom_dir = v;
    else if (key == "nvram") s.nvram = v;
    else if (key == "disk") s.disk = v;
    else if (key == "cdrom") s.cdroms.push_back(v);
    else if (key == "machine") ok = find_platform(v) && (s.machine = v, true);
    else if (key == "cpu") ok = find_cpu_model(v) && (s.cpu = v, true);
    else if (key == "cpu_mhz") ok = parse_number(v, n) && n >= 10 && n <= 1000 && (s.cpu_mhz = n, true);
    else if (key == "processors") ok = parse_number(v, n) && n >= 1 && n <= 4 && n == static_cast<unsigned>(n) && (s.processors = static_cast<unsigned>(n), true);
    else if (key == "ram_mb")  // a size some machine can have; checked against this one at power-on
        ok = parse_number(v, n) && n >= 1 && n <= 1024 && n == static_cast<unsigned>(n) &&
             std::any_of(platforms().begin(), platforms().end(), [n](const Platform& p) { return has(p.ram_sizes(), static_cast<unsigned>(n)); }) &&
             (s.ram_mb = static_cast<unsigned>(n), true);
    else if (key == "graphics") {
        if (v == "none") s.graphics = false;
        else if (find_graphics_model(v))
            s.graphics = true, s.graphics_board = v;
        else ok = false;
    }
    else if (key == "graphics_rev") {
        if (v.empty()) s.graphics_rev = -1;
        else ok = parse_number(v, n) && n >= 0 && n <= 7 && n == static_cast<int>(n) &&
                  (s.graphics_rev = static_cast<int>(n), true);
    }
    else if (key == "console") ok = (v.empty() || v == "graphics" || v == "serial") && (s.console = v, true);
    else if (key == "mac") {
        std::array<u8, 6> mac{};
        if (v.empty()) s.mac.reset();
        else ok = parse_mac(v, mac) && (s.mac = mac, true);
    } else if (key == "net") ok = (v == "user" || v == "none" || (v.rfind("tap:", 0) == 0 && v.size() > 4)) && (s.net = v, true);
    else if (key == "hostfwd") {
        net::PortForward f;
        ok = parse_forward(v, f) && (s.forwards.push_back(f), true);
    } else if (key == "net_install") s.net_install = v;
    else if (key == "share") s.share = v;
    else if (key == "share_read_only") ok = parse_bool(v, s.share_read_only);
    else if (key == "timing") ok = parse_timing(v, s.timing);
    else if (key == "idle_skip") ok = parse_bool(v, s.idle_skip);
    else if (key == "quick_scsi_scan") ok = parse_bool(v, s.quick_scsi_scan);
    else if (key == "block_cache") ok = parse_bool(v, s.block_cache);
    else if (key == "jit") ok = parse_bool(v, s.jit);
    else if (key == "audio") ok = parse_bool(v, s.audio);
    else if (key == "audio_in") ok = parse_bool(v, s.audio_in);
    else if (key == "wheel_keys") ok = (v == "off" || v == "arrows" || v == "pages") && (s.wheel_keys = v, true);
    else if (key == "log") ok = (v == "trace" || v == "debug" || v == "info" || v == "warn" || v == "error") && (s.log = v, true);
    else {
        error = "unknown setting \"" + key + "\"";
        return false;
    }
    if (!ok) error = "bad value for " + key + ": \"" + v + "\"";
    return ok;
}

namespace {

// A folder of the desktop's (XDG) base directories; `standard` is below the home folder.
std::string user_folder([[maybe_unused]] const char* variable, [[maybe_unused]] const char* standard) {
#if defined(_WIN32)
    PWSTR data = nullptr;
    std::string folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &data)))
        folder = (std::filesystem::path(data) / "violetbox").string();
    CoTaskMemFree(data);
    return folder;
#else
    if (const char* set = std::getenv(variable); set && *set == '/') return (std::filesystem::path(set) / "violetbox").string();
    const char* home = std::getenv("HOME");
    if (!home || !*home) return {};
    return (std::filesystem::path(home) / standard / "violetbox").string();
#endif
}

std::string file_in(const std::string& folder, const char* name) {
    if (folder.empty()) return name;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (ec) VB_LOG(Warn, "settings", "cannot make %s: %s", folder.c_str(), ec.message().c_str());
    return (std::filesystem::path(folder) / name).string();
}

}  // namespace

std::string user_data_folder() { return user_folder("XDG_DATA_HOME", ".local/share"); }

std::string user_machines_folder() {
    if (const std::string data = user_data_folder(); !data.empty())
        for (const char* sub : {"diskImages", "nvram"}) file_in((std::filesystem::path(data) / sub).string(), "");
    const std::string config = user_folder("XDG_CONFIG_HOME", ".config");
    return file_in(config.empty() ? "machines" : (std::filesystem::path(config) / "machines").string(), "");
}

std::string user_log_file() { return file_in(user_data_folder(), "violetbox.log"); }

bool load_settings(const std::string& path, Settings& s, std::string& error) {
    std::ifstream f(path);
    if (!f) {
        error = "cannot open " + path;
        return false;
    }
    Settings loaded;
    std::string line;
    unsigned number = 0;
    while (std::getline(f, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        std::string why;
        if (eq == std::string::npos || !set_option(loaded, line.substr(0, eq), line.substr(eq + 1), why)) {
            VB_LOG(Warn, "settings", "%s:%u: %s", path.c_str(), number, why.empty() ? "not key=value" : why.c_str());
        }
    }
    s = std::move(loaded);
    return true;
}

bool save_settings(const std::string& path, const Settings& s, std::string& error) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        f << "# Violetbox settings\n";
        f << "prom_dir=" << s.prom_dir << "\nnvram=" << s.nvram << "\ndisk=" << s.disk << "\n";
        for (const auto& c : s.cdroms) f << "cdrom=" << c << "\n";
        f << "machine=" << s.machine << "\ncpu=" << s.cpu << "\ncpu_mhz=" << s.cpu_mhz << "\nram_mb=" << s.ram_mb << "\ngraphics=" << graphics_name(s)
          << "\ngraphics_rev=" << (s.graphics_rev >= 0 ? std::to_string(s.graphics_rev) : "")
          << "\nconsole=" << s.console << "\nmac=" << (s.mac ? mac_text(*s.mac) : "") << "\nnet=" << s.net << "\n";
        if (s.processors != 1) f << "processors=" << s.processors << "\n";
        for (const auto& fw : s.forwards) f << "hostfwd=" << forward_text(fw) << "\n";
        if (!s.net_install.empty()) f << "net_install=" << s.net_install << "\n";
        if (!s.share.empty()) f << "share=" << s.share << "\n";
        if (s.share_read_only) f << "share_read_only=1\n";
        f << "timing=" << timing_name(s.timing) << "\nidle_skip=" << (s.idle_skip ? 1 : 0) << "\nquick_scsi_scan=" << (s.quick_scsi_scan ? 1 : 0)
          << "\nblock_cache=" << (s.block_cache ? 1 : 0) << "\njit=" << (s.jit ? 1 : 0) << "\naudio=" << (s.audio ? 1 : 0)
          << "\naudio_in=" << (s.audio_in ? 1 : 0) << "\nlog=" << s.log
          << "\nwheel_keys=" << s.wheel_keys << "\n";
        if (!f) {
            error = "cannot write " + tmp;
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        error = "cannot replace " + path + ": " + ec.message();
        return false;
    }
    return true;
}

}  // namespace vb::app
