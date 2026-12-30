// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/roms.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string_view>

namespace vb::ip19 {

namespace {

u32 word(const std::vector<u8>& d, std::size_t at) { return u32{d[at]} << 24 | u32{d[at + 1]} << 16 | u32{d[at + 2]} << 8 | d[at + 3]; }

bool has(const std::vector<u8>& d, std::size_t at, std::string_view text) {
    return at + text.size() <= d.size() && !std::memcmp(d.data() + at, text.data(), text.size());
}

// The parts of the IO4 PROM: a header, a table of segments and their data.
// They follow each other in the file and have fixed places in the flash.
constexpr std::size_t kHeader = 0x18, kTable = 0x308, kFlashTable = 0x100, kFlashData = 0x1000, kSegment = 48;

std::string version_text(unsigned v) {
    char s[16];
    std::snprintf(s, sizeof s, "%u.%02u", v / 100, v % 100);
    return s;
}

}  // namespace

std::vector<u8> io4_flash_image(std::vector<u8> file) {
    std::vector<u8> flash;
    if (has(file, 0, "JFK4")) flash = std::move(file);
    else if (has(file, 0, "JKSW") && has(file, kHeader, "SEG2") && file.size() > kHeader + kTable) {
        flash.assign(kFlashData, 0xFF);
        std::copy_n(file.begin(), kHeader, flash.begin());
        std::copy_n("JFK4", 4, flash.begin());  // (the CPU PROM takes only this mark)
        std::copy_n(file.begin() + kHeader, kTable, flash.begin() + kFlashTable);
        flash.insert(flash.end(), file.begin() + kHeader + kTable, file.end());
    }
    if (flash.size() < kFlashData || !has(flash, kFlashTable, "SEG2")) return {};
    const u32 segments = word(flash, kFlashTable + 4);
    if (segments > kTable / kSegment) return {};
    for (u32 i = 0; i < segments; ++i) {
        const std::size_t entry = kFlashTable + 8 + kSegment * i;
        const u64 offset = word(flash, entry + 4), length = word(flash, entry + 24);
        if (offset + length > flash.size()) return {};
        u32 sum = 0;  // of 16-bit words
        for (u64 k = 0; k < length; ++k) sum += k & 1 ? flash[offset + k] : u32{flash[offset + k]} << 8;
        if (sum != word(flash, entry + 28)) return {};
    }
    return flash;
}

std::string Roms::io4_version_text() const { return version_text(io4_version); }

Board board_of(const std::vector<u8>& cpu_prom) {
    static constexpr std::string_view kName = "IP25 PROM";
    return std::search(cpu_prom.begin(), cpu_prom.end(), kName.begin(), kName.end()) != cpu_prom.end() ? Board::IP25 : Board::IP19;
}

Roms find_roms(const std::string& folder, const std::string& io4_version, bool graphics, Board board_type) {
    std::error_code ec;
    if (!std::filesystem::is_directory(folder, ec)) throw std::runtime_error("there is no ROM folder " + folder + " (--roms DIR names another)");
    Roms roms;
    std::map<unsigned, std::pair<std::vector<u8>, std::string>> io4;  // by version: contents and path
    std::vector<u8> board;
    std::string damaged;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec) || entry.file_size(ec) > (4u << 20)) continue;
        std::ifstream f(entry.path(), std::ios::binary);
        std::vector<u8> d{std::istreambuf_iterator<char>(f), {}};
        if (d.size() < 0x20) continue;
        const std::string_view name = board_type == Board::IP25 ? "IP25 PROM" : "IP19 PROM (";
        if (has(d, 0, "JFK4") || has(d, 0, "JKSW")) {
            const unsigned version = word(d, 0x14);
            if (d = io4_flash_image(std::move(d)); d.empty()) damaged += "\n  (" + entry.path().filename().string() + " is damaged)";
            else io4[version] = {std::move(d), entry.path().string()};
        } else if (word(d, 0) == 0x11EE) {
            if ((word(d, 0xC) & 0xFFFF) == 0xD) board = std::move(d);  // (0xE: for the 64-bit machines)
        } else if (d.size() == 0x20000 && std::search(d.begin(), d.end(), name.begin(), name.end()) != d.end()) {
            roms.cpu_prom = std::move(d);
            roms.cpu_prom_path = entry.path().string();
        }
    }
    const auto missing = [&](const std::string& what) { return std::runtime_error("the Onyx needs " + what + ", which is not in " + folder + damaged); };
    if (roms.cpu_prom.empty()) throw missing(std::string("the PROM of its ") + (board_type == Board::IP25 ? "IP25" : "IP19") + " processor board (128 KiB)");
    if (io4.empty()) throw missing("the PROM of its IO4 board (io4prom.bin of an IRIX release)");
    auto chosen = std::prev(io4.end());
    if (!io4_version.empty()) {
        std::string there;
        chosen = io4.end();
        for (auto i = io4.begin(); i != io4.end(); ++i) {
            const std::string v = version_text(i->first);
            there += (there.empty() ? "" : ", ") + v;
            if (v == io4_version) chosen = i;
        }
        if (chosen == io4.end()) throw std::runtime_error("no IO4 PROM " + io4_version + " in " + folder + "; there is " + there + damaged);
    }
    roms.io4_version = chosen->first;
    roms.io4_flash = std::move(chosen->second.first);
    roms.io4_path = std::move(chosen->second.second);
    if (graphics && roms.io4_version < 400) {
        if (board.empty()) throw missing("the ROM of its graphics board (GE10prom.u) for the IO4 PROM " + version_text(roms.io4_version));
        roms.board_rom = std::move(board);
    }
    return roms;
}

}  // namespace vb::ip19
