// SPDX-License-Identifier: GPL-2.0-or-later
// Finds the IP19's ROMs in the folder with all ROM files, by their contents.
#pragma once

#include <string>
#include <vector>

#include "core/types.h"

namespace sg::ip19 {

// The processor boards: with R4400s, and with R10000s.
enum class Board { IP19, IP25 };
constexpr double cpu_hz(Board b) { return b == Board::IP25 ? 195e6 : 150e6; }

struct Roms {
    std::vector<u8> cpu_prom;
    std::vector<u8> io4_flash;
    std::vector<u8> board_rom;  // empty: this IO4 PROM does without
    unsigned io4_version = 0;   // 421: 4.21
    std::string cpu_prom_path, io4_path;
    std::string io4_version_text() const;
};

// The IO4 PROM is the newest one, or the one with the version asked for
// ("3.14"); one older than 4.00 needs the graphics board's own ROM. Throws a
// std::runtime_error that says which file is missing.
Roms find_roms(const std::string& folder, const std::string& io4_version, bool graphics, Board board = Board::IP19);

// Which board a processor PROM is for.
Board board_of(const std::vector<u8>& cpu_prom);

// SGI's file with the IO4 PROM (io4prom.bin) as it lies in the board's flash;
// a copy of the flash stays as it is. Empty: neither of them, or damaged.
std::vector<u8> io4_flash_image(std::vector<u8> file);

}  // namespace sg::ip19
