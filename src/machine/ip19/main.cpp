// SPDX-License-Identifier: GPL-2.0-or-later
// sg_ip19: boot test for the Everest IP19 board.
//   sg_ip19 --prom FILE --flash FILE [--nvram FILE] [--seconds N] [--dip HEX]
//           [--expect TEXT --send TEXT]... [--trace] [--no-jit]
//           [--disk FILE] [--cdrom FILE]   (repeatable; ids 1, 2, ... on channel 0)
//           [--net]     (Ethernet behind a NAT on the host: the machine is 10.0.2.15, the host 10.0.2.2)
//           [--forward HOSTPORT:PORT]   (a TCP port of the host leads to the machine; repeatable)
//           [--graphics [--picture FILE]]   (a RealityEngine2 on the IO4; its picture at the end, as PPM)
//           [--stdin]   (what arrives on stdin is typed at the console)
// The console goes to stdout; the CPU board's port (marked CC only in --trace)
// too, as the machine uses it until the IO4 works. Front panel messages and
// traces go to stderr.
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "machine/ip19/ip19.h"
#include "net/slirp_backend.h"

namespace {

std::vector<sg::u8> load(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read " + path);
    return {std::istreambuf_iterator<char>(f), {}};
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

}  // namespace

int main(int argc, char** argv) try {
    sg::ip19::Config config;
    std::string nvram_path, picture;
    double seconds = 60;
    bool net = false;
    std::vector<sg::net::PortForward> forwards;
    bool trace = false, watching = false, typing = false;
    sg::u64 watch = 0;  // a word of RAM: report changes, with the code's rough place
    std::vector<std::pair<std::string, std::string>> script;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> const char* {
            if (i + 1 >= argc) throw std::runtime_error(a + " needs a value");
            return argv[++i];
        };
        if (a == "--prom") config.cpu_prom = load(next());
        else if (a == "--flash") config.io4_flash = load(next());
        else if (a == "--nvram") {
            nvram_path = next();
            if (std::ifstream(nvram_path)) config.nvram = load(nvram_path);
        } else if (a == "--seconds") seconds = std::stod(next());
        else if (a == "--disk" || a == "--cdrom")
            config.drives.push_back({0, static_cast<unsigned>(config.drives.size()) + 1,
                                     a == "--disk" ? sg::ScsiDisk::Kind::Disk : sg::ScsiDisk::Kind::CdRom, next()});
        else if (a == "--dip") config.dip_switches = static_cast<sg::u16>(std::stoul(next(), nullptr, 16));
        else if (a == "--expect") script.emplace_back(next(), "");
        else if (a == "--send") {
            if (script.empty()) throw std::runtime_error("--send comes after --expect");
            script.back().second = unescape(next());
        } else if (a == "--trace") trace = true;
        else if (a == "--watch") watch = std::stoul(next(), nullptr, 16), watching = true;
        else if (a == "--stdin") typing = true;
        else if (a == "--net") net = true;
        else if (a == "--graphics") config.graphics = true;
        else if (a == "--picture") picture = next();
        else if (a == "--forward") {
            const std::string f = next();
            const std::size_t colon = f.find(':');
            if (colon == std::string::npos) throw std::runtime_error("--forward needs HOSTPORT:PORT");
            forwards.push_back({false, static_cast<sg::u16>(std::stoul(f)), static_cast<sg::u16>(std::stoul(f.substr(colon + 1)))});
            net = true;
        }
        else if (a == "--no-jit") config.jit = false;
        else throw std::runtime_error("unknown option " + a);
    }
    std::unique_ptr<sg::net::NetBackend> network;
    if (std::string error; net) {
        network = sg::net::make_slirp_backend(forwards, error);
        if (!network) throw std::runtime_error("no network: " + error);
        config.network = network.get();
    }
    sg::ip19::Machine machine(config);
    std::fprintf(stderr, "PROM: 64-bit ADD replaced by DADD in %u functions, cache fills %s (in memory)\n",
                 machine.prom_fixes, machine.prom_cache_fills_skipped ? "skipped" : "left in");
    std::string seen;
    std::size_t step = 0;
    const auto out = [&](sg::u8 b) {
        std::fputc(b, stdout);
        seen += static_cast<char>(b);
        if (step < script.size() && seen.ends_with(script[step].first)) {
            for (char c : script[step].second) machine.serial_input(static_cast<sg::u8>(c));
            ++step;
            seen.clear();
        }
    };
    machine.on_cc_uart = out;
    machine.on_serial = [&](unsigned duart, unsigned ch, sg::u8 b) {
        if (duart == 2 && ch == 0) out(b);
        else if (trace && !b) std::fprintf(stderr, "[%8.3f] duart %u channel %u: %02x\n", static_cast<double>(machine.cpu().cycles()) / machine.kCpuHz, duart, ch, b);
    };
    const auto stamp = [&] { return static_cast<double>(machine.cpu().cycles()) / machine.kCpuHz; };
    machine.on_panel = [&](const std::string& s) {
        std::fflush(stdout);
        std::fprintf(stderr, "[%8.3f panel] %s\n", stamp(), s.c_str());
    };
    std::map<std::string, unsigned> counts;
    if (trace) {
        machine.on_trace = [&](const std::string& s) {
            if (s.starts_with("venice") || ++counts[s] <= 2) std::fprintf(stderr, "[%8.3f] %s\n", stamp(), s.c_str());
        };
        machine.cpu().exception_hook = [&](unsigned code, sg::u64 pc, sg::u64 status) {
            char s[96];
            std::snprintf(s, sizeof s, "exception %u at %llx, status %llx", code, static_cast<unsigned long long>(pc),
                          static_cast<unsigned long long>(status));
            if (++counts[s] <= 2) std::fprintf(stderr, "[%8.3f] %s\n", stamp(), s);
        };
    }
    sg::u32 last = 0;
    if (typing) fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    while (stamp() < seconds && !machine.cpu().stop_requested()) {
        machine.run(watching ? 100 : static_cast<sg::u64>(machine.kCpuHz / 100));
        if (char typed[256]; typing) {
            for (ssize_t n = read(0, typed, sizeof typed), i = 0; i < n; ++i) machine.serial_input(static_cast<sg::u8>(typed[i]));
            std::fflush(stdout);
        }
        const sg::u32 now = watching ? machine.ram_word(static_cast<sg::u32>(watch)) : 0;
        if (now != last) {
            std::fprintf(stderr, "[%8.3f] word %llx: %08x -> %08x near pc %llx ra %llx\n", stamp(),
                         static_cast<unsigned long long>(watch), last, now,
                         static_cast<unsigned long long>(machine.cpu().pc),
                         static_cast<unsigned long long>(machine.cpu().gpr[31]));
            last = now;
        }
    }
    std::fflush(stdout);
    auto& cpu = machine.cpu();
    std::fprintf(stderr, "\n[%8.3f] stopped: pc %llx ra %llx sp %llx status %llx cause %llx epc %llx badvaddr %llx\n", stamp(),
                 static_cast<unsigned long long>(cpu.pc), static_cast<unsigned long long>(cpu.gpr[31]),
                 static_cast<unsigned long long>(cpu.gpr[29]), static_cast<unsigned long long>(cpu.cp0_read(12)),
                 static_cast<unsigned long long>(cpu.cp0_read(13)), static_cast<unsigned long long>(cpu.cp0_read(14)),
                 static_cast<unsigned long long>(cpu.cp0_read(8)));
    if (!nvram_path.empty()) {
        std::ofstream f(nvram_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(machine.nvram().data()), static_cast<std::streamsize>(machine.nvram().size()));
    }
    if (!picture.empty()) {
        std::vector<sg::u32> pixels;
        machine.raster().compose(pixels);
        std::ofstream f(picture, std::ios::binary);
        f << "P6\n" << sg::ip19::VeniceRaster::kWidth << ' ' << sg::ip19::VeniceRaster::kHeight << "\n255\n";
        for (const sg::u32 p : pixels) f.put(static_cast<char>(p >> 16)).put(static_cast<char>(p >> 8)).put(static_cast<char>(p));
    }
    return step == script.size() ? 0 : 1;
} catch (const std::exception& e) {
    std::fprintf(stderr, "sg_ip19: %s\n", e.what());
    return 2;
}
