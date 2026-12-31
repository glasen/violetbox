// SPDX-License-Identifier: GPL-2.0-or-later
// vb_ip19: runs the Onyx (IP19) without a window, for tests: it types, clicks and takes pictures by a script. kUsage has the options.
// The console goes to stdout; the CPU board's port (marked CC only in --trace)
// too, as the machine uses it until the IO4 works. Front panel messages and
// traces go to stderr.
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "machine/ip19/ip19.h"
#include "machine/ip19/roms.h"
#include "net/slirp_backend.h"

namespace {

std::vector<vb::u8> load(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read " + path);
    return {std::istreambuf_iterator<char>(f), {}};
}

// An option that is one thing or "none".
bool choice(const std::string& option, const std::string& value, const std::string& wanted) {
    if (value != wanted && value != "none") throw std::runtime_error(option + " is " + wanted + " or none, not " + value);
    return value == wanted;
}

std::string unescape(const char* s) {
    std::string out;
    for (; *s; ++s) {
        if (s[0] == '\\' && s[1] == 'r') out += '\r', ++s;
        else if (s[0] == '\\' && s[1] == 'e') out += '\x1b', ++s;
        else out += *s;
    }
    return out;
}

// Types a character on the machine's US keyboard.
void type(vb::ip19::Keyboard& kb, char c) {
    // The keys' characters, without and with Shift, and their codes
    static constexpr char kPlain[] = "abcdefghijklmnopqrstuvwxyz1234567890-=[]\\;'`,./ \r\t\x1b\b";
    static constexpr char kShifted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()_+{}|:\"~<>?";
    static constexpr vb::u8 kCodes[] = {10, 35, 27, 17, 16, 18, 25, 26, 39, 33, 34, 41, 43, 36, 40, 47, 9,  23, 11, 24, 32, 28, 15, 20, 31, 19,
                                        7,  13, 14, 21, 22, 29, 30, 37, 38, 45, 46, 53, 48, 55, 56, 42, 49, 54, 44, 51, 52, 82, 50, 8,  6,  60};
    if (!c) return;
    const char* at = std::strchr(kPlain, c);
    const char* shifted = at ? nullptr : std::strchr(kShifted, c);
    if (!at && !shifted) return;
    const vb::u8 code = kCodes[at ? at - kPlain : shifted - kShifted];
    if (shifted) kb.key(vb::ip19::Keyboard::kLeftShift, true);
    kb.key(code, true);
    kb.key(code, false);
    if (shifted) kb.key(vb::ip19::Keyboard::kLeftShift, false);
}

void act(vb::ip19::Machine& machine, const std::string& action, const std::function<void(const std::string&)>& save_picture) {
    auto& kb = machine.keyboard();
    const std::size_t space = action.find(' ');
    const std::string what = action.substr(0, space), rest = space == std::string::npos ? "" : action.substr(space + 1);
    std::istringstream numbers(rest);
    if (what == "type") for (char c : rest) type(kb, c);
    else if (what == "picture") save_picture(rest);
    else if (what == "memory") {
        const auto ram = machine.ram();
        std::ofstream(rest, std::ios::binary).write(reinterpret_cast<const char*>(ram.data()), static_cast<std::streamsize>(ram.size()));
    }
    else if (int right = 0, down = 0; what == "move" && numbers >> right >> down) kb.move(right, -down);
    else if (unsigned n = 0; numbers >> n && n < 3 && (what == "press" || what == "release" || what == "click")) {
        if (what != "release") kb.button(n, true);
        if (what != "press") kb.button(n, false);
    } else throw std::runtime_error("cannot do: " + action);
}

constexpr char kUsage[] =
    "vb_ip19: runs the Onyx (R4400s at 150 MHz) by a script, without a window\n"
    "  --roms DIR          start with SGI's PROMs from this folder, not the built-in one. Needed, under any names: the IP19 PROM,\n"
    "                      an IO4 PROM (io4prom.bin) and, for the one of IRIX 5.3, the graphics' GE10prom.u\n"
    "  --io4-prom VERSION  which IO4 PROM, if there are several: 3.14 (IRIX 5.3), 4.21 (6.5.22); default: the newest\n"
    "  --nvram FILE        the machine's settings memory, kept in this file\n"
    "  --cpu r10000        the processor board with R10000s (IP25) instead of R4400s\n"
    "  --cpus N            1 (default), 2 or 4 processors\n"
    "  --ram MB            128 (default) or 256\n"
    "  --graphics BOARD    re2 (RealityEngine2), re2-rm5 (with more texture memory; re2,gpu: this computer's graphics card draws) or none (the\n"
    "                      default: serial console here)\n"
    "  --disk FILE         hard disk image; may be repeated\n"
    "  --cdrom FILE        CD image; may be repeated (drives get the SCSI ids 1, 2, ... in this order)\n"
    "  --net MODE          user (NAT: the machine is 10.0.2.15, this computer 10.0.2.2) or none (default)\n"
    "  --forward [udp:]HOSTPORT:PORT   lead a port of this computer to the machine; may be repeated\n"
    "  --screenshot FILE   save the screen as a PPM picture at the end\n"
    "  --sound FILE        save what the machine plays (WAV; with several formats the last one); it records a 440 Hz tone\n"
    "  --stdin             type what arrives on stdin at the serial console\n"
    "For tests:\n"
    "  --seconds N         stop after N seconds of the machine's time (default: 60)\n"
    "  --expect TEXT --send TEXT       wait for TEXT on the console, then type; may be repeated\n"
    "  --at SECONDS ACTION             \"type TEXT\", \"move RIGHT DOWN\", \"press N\", \"release N\", \"click N\" (0 left,\n"
    "                      1 middle, 2 right), \"picture FILE\", \"memory FILE\"; may be repeated, in order\n"
    "  --do FIFO           the same actions, a line each, at once as they arrive there, \"trace\" (on or off) and \"quit\"; each is answered on stderr\n"
    "  --debug LIST        trace, no-jit, charge=CYCLES (per instruction), threads=never|always (default: when busy), dip=HEX (switches), watch=HEX (report changes of a word of RAM),\n"
    "                      sample=FILE (each ms: machine time, this computer's time, processor 0's pc, status and ASID, idle cycles)\n"
    "                      Warning: IRIX does not start with threads=always and several processors; it is for programs without IRIX\n";

}  // namespace

int main(int argc, char** argv) try {
    vb::ip19::Config config;
    std::string nvram_path, picture, sound;
    std::string rom_folder, io4_version;
    vb::ip19::Board board = vb::ip19::Board::IP19;
    double seconds = 0, charge = 1;
    bool net = false;
    std::deque<std::pair<double, std::string>> actions;
    std::vector<vb::net::PortForward> forwards;
    bool trace = false, watching = false, typing = false, quit = false;
    int orders = -1;
    std::string order;
    std::ofstream samples;
    vb::u64 watch = 0;  // a word of RAM: report changes, with the code's rough place
    std::vector<std::pair<std::string, std::string>> script;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> const char* {
            if (i + 1 >= argc) throw std::runtime_error(a + " needs a value");
            return argv[++i];
        };
        if (a == "--help" || a == "-h") {
            std::fputs(kUsage, stdout);
            return 0;
        }
        if (a == "--roms") rom_folder = next();
        else if (a == "--io4-prom") io4_version = next();
        else if (a == "--sound") sound = next();
        else if (a == "--nvram") {
            nvram_path = next();
            if (std::ifstream(nvram_path)) config.nvram = load(nvram_path);
        } else if (a == "--seconds") seconds = std::stod(next());
        else if (a == "--disk" || a == "--cdrom")
            config.drives.push_back({0, static_cast<unsigned>(config.drives.size()) + 1,
                                     a == "--disk" ? vb::ScsiDisk::Kind::Disk : vb::ScsiDisk::Kind::CdRom, next()});
        else if (a == "--expect") script.emplace_back(next(), "");
        else if (a == "--send") {
            if (script.empty()) throw std::runtime_error("--send comes after --expect");
            script.back().second = unescape(next());
        } else if (a == "--debug") {
            std::istringstream list(next());
            for (std::string item; std::getline(list, item, ',');) {
                if (item == "trace") trace = true;
                else if (item == "no-jit") config.jit = false;
                else if (item.starts_with("charge=")) charge = std::stod(item.substr(7));
                else if (item == "threads=never") config.threads = vb::ip19::Config::Threads::Never;
                else if (item == "threads=always") config.threads = vb::ip19::Config::Threads::Always;
                else if (item.starts_with("dip=")) config.dip_switches = static_cast<vb::u16>(std::stoul(item.substr(4), nullptr, 16));
                else if (item.starts_with("watch=")) watch = std::stoul(item.substr(6), nullptr, 16), watching = true;
                else if (item.starts_with("sample=")) {
                    samples.open(item.substr(7));
                    if (!samples) throw std::runtime_error("cannot write " + item.substr(7));
                }
                else throw std::runtime_error("--debug does not know " + item);
            }
        }
        else if (a == "--stdin") typing = true;
        else if (a == "--do") {
            orders = open(next(), O_RDWR | O_NONBLOCK);  // (to write as well: it stays open between two orders)
            if (orders < 0) throw std::runtime_error("cannot open what --do names");
        }
        else if (a == "--net") net = choice(a, next(), "user");
        else if (a == "--cpu") board = choice(a, next(), "r10000") ? vb::ip19::Board::IP25 : vb::ip19::Board::IP19;
        else if (a == "--cpus") config.processors = static_cast<unsigned>(std::stoul(next()));
        else if (a == "--ram") config.ram_mb = static_cast<unsigned>(std::stoul(next()));
        else if (a == "--graphics") {
            std::string v = next();
            config.graphics_gpu = v.ends_with(",gpu");
            if (config.graphics_gpu) v.resize(v.size() - 4);
            config.rm5 = v == "re2-rm5";
            config.graphics = config.rm5 || choice(a, v, "re2");
        }
        else if (a == "--screenshot") picture = next();
        else if (a == "--at") {
            const double at = std::stod(next());
            actions.emplace_back(at, unescape(next()));
        }
        else if (a == "--forward") {
            std::string f = next();
            const bool udp = f.starts_with("udp:");
            if (udp || f.starts_with("tcp:")) f.erase(0, 4);
            const std::size_t colon = f.find(':');
            if (colon == std::string::npos) throw std::runtime_error("--forward needs [udp:]HOSTPORT:PORT");
            forwards.push_back({udp, static_cast<vb::u16>(std::stoul(f)), static_cast<vb::u16>(std::stoul(f.substr(colon + 1)))});
            net = true;
        }
        else throw std::runtime_error("unknown option " + a + " (--help lists the options)");
    }
    config.board = board;
    config.cpu_name = board == vb::ip19::Board::IP25 ? "R10000" : "R4400", config.graphics_name = "RealityEngine2";
    if (!rom_folder.empty()) {
        vb::ip19::Roms roms = vb::ip19::find_roms(rom_folder, io4_version, config.graphics, board);
        config.cpu_prom = std::move(roms.cpu_prom), config.io4_flash = std::move(roms.io4_flash), config.board_rom = std::move(roms.board_rom);
    }
    if (seconds <= 0) seconds = 60;
    std::unique_ptr<vb::net::NetBackend> network;
    if (std::string error; net) {
        network = vb::net::make_slirp_backend(forwards, "", error);
        if (!network) throw std::runtime_error("no network: " + error);
        config.network = network.get();
    }
    if (config.threads == vb::ip19::Config::Threads::Always && config.processors > 1)
        std::fprintf(stderr, "vb_ip19: warning: IRIX does not start with threads=always and several processors (\"Processor #1 did not start!\")\n");
    vb::ip19::Machine machine(config);
    for (unsigned i = 0; i < machine.processors(); ++i) machine.processor(i).set_cycles_per_instruction(charge);
    std::fprintf(stderr, "PROM: 64-bit ADD replaced by DADD in %u functions, cache fills %s (in memory)\n",
                 machine.prom_fixes, machine.prom_cache_fills_skipped ? "skipped" : "left in");
    std::string seen;
    std::size_t step = 0;
    const auto out = [&](vb::u8 b) {
        std::fputc(b, stdout);
        seen += static_cast<char>(b);
        if (step < script.size() && seen.ends_with(script[step].first)) {
            for (char c : script[step].second) machine.serial_input(1, static_cast<vb::u8>(c));
            ++step;
            seen.clear();
        }
    };
    machine.on_cc_uart = out;
    machine.on_serial = [&](unsigned duart, unsigned ch, vb::u8 b) {
        if (duart == 2 && ch == 0) out(b);
        else if (trace) std::fprintf(stderr, "[%8.3f] duart %u channel %u: %02x\n", static_cast<double>(machine.cpu().cycles()) / machine.cycles_per_second(), duart, ch, b);
    };
    const auto stamp = [&] { return static_cast<double>(machine.cpu().cycles()) / machine.cycles_per_second(); };
    machine.on_panel = [&](const std::string& s) {
        std::fflush(stdout);
        std::fprintf(stderr, "[%8.3f panel] %s\n", stamp(), s.c_str() + (s[0] == 'M'));
    };
    std::vector<vb::s16> played;
    unsigned voices_played = 0, rate_played = 0;
    double phase = 0;
    if (!sound.empty())
        machine.set_audio(
            [&](const vb::s16* s, std::size_t frames, unsigned voices, double rate) {
                if (const auto r = static_cast<unsigned>(std::lround(rate)); voices != voices_played || r != rate_played) {
                    std::fprintf(stderr, "[%8.3f] sound: %u voices at %u Hz\n", stamp(), voices, r);
                    played.clear(), voices_played = voices, rate_played = r;
                }
                played.insert(played.end(), s, s + frames * voices);
            },
            [&](vb::s16* s, std::size_t frames, unsigned voices, double rate) {
                for (std::size_t i = 0; i < frames; ++i) {
                    phase = std::fmod(phase + 440 / rate, 1.0);
                    std::fill_n(s + i * voices, voices, static_cast<vb::s16>(8000 * std::sin(phase * 2 * 3.14159265358979)));
                }
            });
    std::map<std::string, unsigned> counts;
    const std::function<void(const std::string&)> report = [&](const std::string& s) {
        if (s.starts_with("venice") || ++counts[s] <= 2) std::fprintf(stderr, "[%8.3f] %s\n", stamp(), s.c_str());
    };
    if (trace) {
        machine.set_trace(report);
        for (unsigned n = 0; n < machine.processors(); ++n)
            machine.processor(n).exception_hook = [&, n](unsigned code, vb::u64 pc, vb::u64 status) {
                char s[96];
                std::snprintf(s, sizeof s, "processor %u: exception %u at %llx, status %llx", n, code, static_cast<unsigned long long>(pc),
                              static_cast<unsigned long long>(status));
                if (++counts[s] <= 2) std::fprintf(stderr, "[%8.3f] %s\n", stamp(), s);
            };
    }
    const auto save_picture = [&](const std::string& file) {
        std::vector<vb::u32> pixels;
        unsigned width = 0, height = 0;
        const vb::Display* const screen = machine.graphics();
        if (!screen || !screen->render_full(pixels, width, height)) return;
        std::ofstream f(file, std::ios::binary);
        f << "P6\n" << width << ' ' << height << "\n255\n";
        for (const vb::u32 p : pixels) f.put(static_cast<char>(p >> 16)).put(static_cast<char>(p >> 8)).put(static_cast<char>(p));
    };
    vb::u32 last = 0;
    if (typing) fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    const double last_part = std::min(10.0, seconds);  // how long this computer takes for the end of the run
    auto part_start = std::chrono::steady_clock::now();
    bool in_last_part = false;
    while (!quit && stamp() < seconds && !machine.cpu().stop_requested()) {
        if (!in_last_part && stamp() >= seconds - last_part) in_last_part = true, part_start = std::chrono::steady_clock::now();
        machine.run(watching ? 100 : static_cast<vb::u64>(machine.cycles_per_second() / (samples.is_open() ? 1000 : 100)));
        if (samples.is_open()) {
            const auto& cpu = machine.cpu();
            char line[128];
            std::snprintf(line, sizeof line, "%.6f %.6f %llx %llx %llx %llu\n", stamp(),
                          std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                          static_cast<unsigned long long>(cpu.pc), static_cast<unsigned long long>(cpu.cp0_read(12)),
                          static_cast<unsigned long long>(cpu.cp0_read(10) & 0xFF), static_cast<unsigned long long>(machine.progress().idle_cycles));
            samples << line;
        }
        while (!actions.empty() && actions.front().first <= stamp()) {
            act(machine, actions.front().second, save_picture);
            actions.pop_front();
        }
        for (char c; orders >= 0 && !quit && read(orders, &c, 1) == 1;) {
            if (c != '\n') {
                order += c;
                continue;
            }
            if (order == "quit") quit = true;
            else if (order == "trace") machine.set_trace((trace = !trace) ? report : nullptr);
            else act(machine, order, save_picture);
            std::fprintf(stderr, "[%8.3f] did %s\n", stamp(), order.c_str());
            order.clear();
        }
        if (char typed[256]; typing) {
            for (ssize_t n = read(0, typed, sizeof typed), i = 0; i < n; ++i) machine.serial_input(1, static_cast<vb::u8>(typed[i]));
            std::fflush(stdout);
        }
        const vb::u32 now = watching ? machine.ram_word(static_cast<vb::u32>(watch)) : 0;
        if (now != last) {
            std::fprintf(stderr, "[%8.3f] word %llx: %08x -> %08x near pc %llx ra %llx\n", stamp(),
                         static_cast<unsigned long long>(watch), last, now,
                         static_cast<unsigned long long>(machine.cpu().pc),
                         static_cast<unsigned long long>(machine.cpu().gpr[31]));
            last = now;
        }
    }
    std::fflush(stdout);
    if (machine.powered_off()) std::fprintf(stderr, "\n[%8.3f] powered off", stamp());
    std::fprintf(stderr, "\nthe last %.0f s took %.2f s\n", last_part, std::chrono::duration<double>(std::chrono::steady_clock::now() - part_start).count());
    for (unsigned n = 0; n < machine.processors(); ++n) {
        const auto& cpu = machine.processor(n);
        const auto x = [](vb::u64 v) { return static_cast<unsigned long long>(v); };
        std::fprintf(stderr, "[%8.3f] processor %u stopped: pc %llx ra %llx sp %llx status %llx cause %llx epc %llx badvaddr %llx\n", stamp(), n,
                     x(cpu.pc), x(cpu.gpr[31]), x(cpu.gpr[29]), x(cpu.cp0_read(12)), x(cpu.cp0_read(13)), x(cpu.cp0_read(14)), x(cpu.cp0_read(8)));
    }
    if (const auto [on_threads, in_turns] = machine.windows(); on_threads + in_turns)
        std::fprintf(stderr, "windows on several threads %llu, on one %llu\n", static_cast<unsigned long long>(on_threads),
                     static_cast<unsigned long long>(in_turns));
    if (!nvram_path.empty()) {
        std::ofstream f(nvram_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(machine.nvram().data()), static_cast<std::streamsize>(machine.nvram().size()));
    }
    if (!picture.empty()) save_picture(picture);
    if (!sound.empty()) {
        std::ofstream f(sound, std::ios::binary);
        const auto number = [&f](vb::u32 v, unsigned bytes) { for (; bytes; --bytes, v >>= 8) f.put(static_cast<char>(v)); };
        const auto size = static_cast<vb::u32>(played.size() * 2);
        f << "RIFF", number(36 + size, 4), f << "WAVEfmt ", number(16, 4), number(1, 2), number(voices_played, 2), number(rate_played, 4);
        number(rate_played * voices_played * 2, 4), number(voices_played * 2, 2), number(16, 2), f << "data", number(size, 4);
        for (const vb::s16 v : played) number(static_cast<vb::u16>(v), 2);
    }
    return step == script.size() ? 0 : 1;
} catch (const std::exception& e) {
    std::fprintf(stderr, "vb_ip19: %s\n", e.what());
    return 2;
}
