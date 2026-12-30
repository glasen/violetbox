// SPDX-License-Identifier: GPL-2.0-or-later
// The programs a PROM starts: kernels and stand-alone programs, as ELF or
// MIPS ECOFF files. The loaders on a disk (sash) have relocation entries and
// run wherever there is room: ECOFF, or for 64-bit machines ELF.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/types.h"

namespace sg::firmware {

// The physical address of one in the unmapped segments: KSEG0 and KSEG1, sign-extended or not, and XKPHYS.
std::optional<u64> physical_address(u64 address);

struct Program {
    struct Segment {
        u64 address = 0;       // a virtual address, not mapped
        std::vector<u8> data;  // the part that starts at zero included
    };
    std::vector<Segment> segments;
    u64 entry = 0;
    u64 low = 0, high = 0;  // the addresses it takes
};

// Takes a program file apart. One that can run anywhere is put right below
// the address `top` (`relocated`); others stay where they were linked for.
bool read_program(const std::vector<u8>& file, u64 top, Program& out, bool& relocated, std::string& error);

}  // namespace sg::firmware
