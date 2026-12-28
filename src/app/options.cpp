// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/options.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "app/proms.h"
#include "core/log.h"
#include "cpu/r4000/r4000.h"

namespace sg::app {

namespace {

// Options whose value is a setting as it stands.
constexpr struct {
    const char* flag;
    const char* key;
} kSettings[] = {{"--roms", "prom_dir"},   {"--nvram", "nvram"},     {"--disk", "disk"},
                 {"--cdrom", "cdrom"},     {"--mac", "mac"},         {"--net", "net"},
                 {"--netinstall", "net_install"}, {"--ram", "ram_mb"}, {"--machine", "machine"},
                 {"--console", "console"}, {"--timing", "timing"},   {"--log", "log"}};

// The words of --debug that only change a setting.
constexpr struct {
    const char* word;
    const char* key;
} kDebugOff[] = {{"no-jit", "jit"},
                 {"no-block-cache", "block_cache"},
                 {"no-idle-skip", "idle_skip"},
                 {"no-quick-scsi", "quick_scsi_scan"}};

// What earlier versions called things.
constexpr struct {
    const char* old;
    const char* now;
} kRenamed[] = {{"--prom-dir", "--roms DIR"},
                {"--cpu-mhz", "--cpu MODEL@MHZ"},
                {"--no-graphics", "--graphics none"},
                {"--graphics-gpu", "--graphics BOARD,gpu"},
                {"--graphics-rev", "--debug graphics-rev=N"},
                {"--hostfwd", "--forward HOSTPORT:PORT"},
                {"--share-read-only", "--share DIR,ro"},
                {"--no-audio", "--audio off"},
                {"--audio-in", "--audio record"},
                {"--ui", "--look imgui"},
                {"--foreground", "--log warn"},
                {"--any-clock", "--debug any-clock"},
                {"--no-jit", "--debug no-jit"},
                {"--no-block-cache", "--debug no-block-cache"},
                {"--no-idle-skip", "--debug no-idle-skip"},
                {"--no-quick-scsi-scan", "--debug no-quick-scsi"},
                {"--trace", "--debug trace"},
                {"--dump-state", "--debug state"},
                {"--max", "--debug max=CYCLES"},
                {"--load-elf", "--debug elf=FILE"},
                {"--test-device", "--debug test-device"},
                {"--test-run-config", "--debug run-config=N"}};

// Takes `suffix` off the end of `text`, if it is there.
bool strip(std::string& text, const std::string& suffix) {
    if (!text.ends_with(suffix)) return false;
    text.resize(text.size() - suffix.size());
    return true;
}

bool parse_count(const std::string& text, unsigned long long& out) {
    char* end = nullptr;
    out = std::strtoull(text.c_str(), &end, 0);
    return !text.empty() && text[0] != '-' && *end == '\0';
}

std::string number(double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", v);
    return buf;
}

template <class T, class F>
std::string joined(const std::vector<T>& items, F text) {
    std::string out;
    for (const T& i : items) out += (out.empty() ? "" : ", ") + std::string(text(i));
    return out;
}

bool parse_debug(const std::string& list, Options& o, bool& any_clock, std::string& error) {
    for (std::size_t at = 0; at <= list.size();) {
        const std::size_t end = std::min(list.find(',', at), list.size());
        const std::string item = list.substr(at, end - at);
        at = end + 1;
        const std::size_t eq = item.find('=');
        const std::string word = item.substr(0, eq), value = eq == std::string::npos ? "" : item.substr(eq + 1);
        const bool has_value = !value.empty();
        unsigned long long n = 0;
        const auto off = std::find_if(std::begin(kDebugOff), std::end(kDebugOff), [&](const auto& d) { return item == d.word; });
        if (off != std::end(kDebugOff)) set_option(o.settings, off->key, "0", error);
        else if (item == "trace") o.trace = true;
        else if (item == "state") o.dump_state = true;
        else if (item == "any-clock") any_clock = true;
        else if (item == "test-device") o.settings.test_device = true;
        else if (word == "elf" && has_value) o.settings.load_elf = value;
        else if (word == "max" && parse_count(value, n)) o.max_cycles = n;
        else if (word == "run-config" && parse_count(value, n)) o.settings.test_run_config = static_cast<u32>(n);
        else if (word == "graphics-rev" && has_value) {
            if (!set_option(o.settings, "graphics_rev", value, error)) return false;
        } else {
            error = "--debug does not know \"" + item + "\"\n" + debug_help();
            return false;
        }
    }
    return true;
}

}  // namespace

std::string help_text() {
    return "SiliconGhost " SG_VERSION
           "\nusage: siliconghost [options]\n"
           "Without options the window opens with the machine off and the last settings.\n"
           "\n"
           "The machine\n"
           "  --machine NAME      " + joined(platforms(), [](const Platform& p) { return p.id; }) + "\n"
           "                      (default indy). \"--help NAME\" shows what each can have.\n"
           "  --cpu MODEL[@MHZ]   processor, e.g. r4400sc@200 (default: the machine's usual one)\n"
           "  --ram MB            memory (default 64)\n"
           "  --graphics BOARD    graphics board, or none; BOARD,gpu draws the IMPACT boards'\n"
           "                      OpenGL on this computer's graphics card\n"
           "  --roms DIR          folder with all ROM files, under any names; the one the machine\n"
           "                      needs is found by its contents\n"
           "                      (default: ./roms, else roms in the SiliconGhost folder)\n"
           "  --nvram FILE        the machine's settings memory, kept in this file\n"
           "  --console WHERE     graphics or serial: where the PROM talks (default: as in the NVRAM)\n"
           "\n"
           "Drives and network\n"
           "  --disk FILE         hard disk image\n"
           "  --cdrom FILE        CD image; repeat it for a set of discs (Ctrl+Alt+E: next disc)\n"
           "  --net MODE          user (NAT, the default), tap:NAME or none\n"
           "  --mac ADDR          Ethernet address\n"
           "  --forward [udp:]HOSTPORT:PORT\n"
           "                      lead a port of this computer to the machine; may be repeated\n"
           "  --share DIR[,ro]    share a folder by NFS as 10.0.2.2:/share; ro: read-only\n"
           "  --netinstall DIR    install IRIX over the network from this folder\n"
           "\n"
           "The program\n"
           "  --settings FILE     start from settings saved by the window; other options override them\n"
           "  --timing MODE       realtime (default), max (disk and network at full speed),\n"
           "                      cycle (reproducible) or free (no waiting)\n"
           "  --audio MODE        on (default), off or record (also record from this computer)\n"
           "  --look STYLE        irix (default), native, or imgui for the other window\n"
           "  --headless          no window: the serial ports use this terminal\n"
           "  --screenshot FILE   save the screen as a PPM picture at the end\n"
           "  --log LEVEL         error, warn, info, debug or trace, on this terminal\n"
           "  --debug LIST        for work on the emulator; \"--help debug\" lists it\n"
           "  --help [TOPIC]      this text, or a machine's or debug's\n"
           "  --version           the version\n";
}

std::string debug_help() {
    return std::string("--debug takes one or more of these, separated by commas:\n") +
           (mips::R4000::jit_available() ? "  no-jit            run decoded blocks without translating them to host code\n" : "") +
           "  no-block-cache    interpret every instruction individually\n"
           "  no-idle-skip      execute idle loops\n"
           "  no-quick-scsi     absent SCSI drives answer after the full timeout\n"
           "  any-clock         allow a clock no such machine shipped with\n"
           "  graphics-rev=N    board revision the graphics report, 0-7\n"
           "  max=CYCLES        stop after so many cycles (no window, timing free)\n"
           "  trace             print every instruction (no window, very slow)\n"
           "  state             print the CPU registers at the end\n"
           "  elf=FILE          run a bare-metal MIPS program, without ROMs (no window, timing free)\n"
           "  test-device       fit the test device for bare-metal programs\n"
           "  run-config=N      the value the test device reports\n";
}

std::string machine_help(const Platform& p, const Settings& given) {
    std::string out = std::string(p.label) + "\n  --machine " + p.id + "\n  --cpu       ";
    bool first = true;
    for (const CpuModel& m : cpu_models()) {
        if (!m.fits(p)) continue;
        char line[96];
        std::snprintf(line, sizeof line, "%s%-12s @ ", first ? "" : "              ", m.id);
        out += line + joined(m.clocks(p), number) + " MHz" + (std::string(p.cpu) == m.id ? "  (default)" : "") + "\n";
        first = false;
    }
    out += "  --ram       " + joined(ram_sizes(p.board, nullptr), [](unsigned mb) { return std::to_string(mb); }) + "\n";
    out += "  --graphics  " + joined(p.graphics, [&](const char* g) {
        return std::string(g) + (std::string(g) == p.usual_graphics ? " (default)" : "");
    }) + (p.headless ? ", none" : "") + "\n";
    Settings s = given;
    s.machine = p.id, s.cpu = p.cpu, s.graphics = true, s.graphics_board = p.usual_graphics;
    PromImage rom;
    std::string error;
    out += "  ROM         " + (select_prom(s, rom, error) ? rom.path + " (" + rom.version + ")" : error) + "\n";
    return out;
}

bool parse_options(const std::vector<std::string>& args, Options& o, std::string& error) {
    bool any_clock = false, cpu_given = false, mhz_given = false, graphics_given = false, timing_given = false;
    std::string topic;
    bool help = false;
    Settings& s = o.settings;
    // The settings file first: the options override it wherever they stand.
    for (std::size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "--settings") {
            o.settings_file = args[i + 1];
            if (!load_settings(o.settings_file, s, error)) return false;
        }
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a.starts_with("-psn_")) continue;  // Finder on older macOS passes a process serial number
        if (a == "--help" || a == "-h") {
            help = true;
            if (i + 1 < args.size() && !args[i + 1].starts_with("-")) topic = args[++i];
            continue;
        }
        if (a == "--version") {
            o.print = "SiliconGhost " SG_VERSION "\n";
            return true;
        }
        if (a == "--headless") {
            o.headless = o.machine_given = true;
            continue;
        }
        const auto same = [&](const auto& e) { return a == e.flag; };
        const auto setting = std::find_if(std::begin(kSettings), std::end(kSettings), same);
        static const std::vector<std::string> kOthers = {"--settings", "--cpu",   "--graphics", "--forward", "--share",
                                                         "--audio",    "--look",  "--screenshot", "--debug"};
        if (setting == std::end(kSettings) && std::find(kOthers.begin(), kOthers.end(), a) == kOthers.end()) {
            error = "unknown option " + a;
            for (const auto& r : kRenamed)
                if (a == r.old) error = a + " is now " + r.now;
            error += " (--help lists the options)";
            return false;
        }
        if (i + 1 >= args.size()) {
            error = a + " needs a value (--help explains it)";
            return false;
        }
        std::string v = args[++i];
        // How the window looks and what it prints say nothing about a machine.
        if (a != "--look" && a != "--log") o.machine_given = true;
        bool ok = true;
        if (setting != std::end(kSettings)) {
            ok = set_option(s, setting->key, v, error);
            timing_given |= a == "--timing";
            o.foreground |= a == "--log";
        } else if (a == "--cpu") {
            const std::size_t at = v.find('@');
            ok = set_option(s, "cpu", v.substr(0, at), error);
            cpu_given = true;
            if (ok && at != std::string::npos) {
                ok = set_option(s, "cpu_mhz", v.substr(at + 1), error);
                mhz_given = true;
            }
        } else if (a == "--graphics") {
            const bool gpu = strip(v, ",gpu");
            ok = set_option(s, "graphics", v, error);
            if (gpu) s.graphics_gpu = true;
            graphics_given = true;
        } else if (a == "--forward") {
            ok = set_option(s, "hostfwd", !v.empty() && v[0] >= '0' && v[0] <= '9' ? "tcp:" + v : v, error);
        } else if (a == "--share") {
            s.share_read_only = strip(v, ",ro");
            s.share = v;
        } else if (a == "--audio") {
            ok = v == "on" || v == "off" || v == "record";
            s.audio = v != "off";
            s.audio_in = v == "record";
        } else if (a == "--look") {
            if (v == "imgui") o.imgui = true;
            else ok = set_option(s, "look", v, error);
        } else if (a == "--screenshot") {
            o.screenshot = v;
        } else if (a == "--debug") {
            if (!parse_debug(v, o, any_clock, error)) return false;
        }
        if (!ok) {
            error = a + " cannot be \"" + args[i] + "\" (--help explains it)";
            return false;
        }
    }
    if (help) {
        if (topic.empty()) o.print = help_text();
        else if (topic == "debug") o.print = debug_help();
        else if (const Platform* p = find_platform(topic)) o.print = machine_help(*p, s);
        else {
            error = "no help on \"" + topic + "\"; there is on debug, " + joined(platforms(), [](const Platform& x) { return x.id; });
            return false;
        }
        return true;
    }

    // An Indigo2 given IMPACT graphics is the Indigo2 IMPACT, an R4400SC at a
    // clock only the module with 2 MiB of cache had is that one. A machine
    // chosen here without a processor or graphics board gets its own.
    if (graphics_given || mhz_given) update_names(s);
    const Platform& platform = platform_of(s);
    if (!cpu_given)
        if (const CpuModel* m = find_cpu_model(s.cpu);
            !m || !m->fits(platform) || (!any_clock && !m->sold_at(platform, s.cpu_mhz)))
            s.cpu = platform.cpu;
    if (!graphics_given) {
        if (!platform.takes(s.graphics_board)) s.graphics_board = platform.usual_graphics;
        if (!platform.headless) s.graphics = true;
    }
    // Without a clock given here, the module runs at one it shipped with.
    if (!mhz_given && !any_clock)
        if (const CpuModel* m = find_cpu_model(s.cpu))
            if (m->fits(platform) && !m->sold_at(platform, s.cpu_mhz)) s.cpu_mhz = m->mhz(platform).front();
    if (!check_hardware(s, any_clock, error)) return false;

    // A bare-metal program or a number of cycles: console only, as fast as possible.
    if (!s.load_elf.empty() || o.max_cycles != ~0ull) {
        o.headless = true;
        if (!timing_given) s.timing = Pacer::Mode::Free;
    }
    if (o.trace) {
        o.headless = true;
        s.idle_skip = false;
    }
    return true;
}

}  // namespace sg::app
