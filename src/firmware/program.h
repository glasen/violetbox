// SPDX-License-Identifier: GPL-2.0-or-later
// The programs a PROM starts: kernels and stand-alone programs, as ELF or
// MIPS ECOFF files. The loaders on a disk (sash) are ECOFF with relocation
// entries: they run wherever there is room.
#pragma once

#include <string>
#include <vector>

#include "core/types.h"

namespace sg::firmware {

struct Program {
    struct Segment {
        u32 address = 0;       // a virtual address, in KSEG0 or KSEG1
        std::vector<u8> data;  // the part that starts at zero included
    };
    std::vector<Segment> segments;
    u32 entry = 0;
    u32 low = 0, high = 0;  // the addresses it takes
};

// Takes a program file apart. One that can run anywhere is put right below
// the address `top` (`relocated`); others stay where they were linked for.
bool read_program(const std::vector<u8>& file, u32 top, Program& out, bool& relocated, std::string& error);

}  // namespace sg::firmware
