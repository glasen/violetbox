// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/program.h"

#include <algorithm>
#include <cstring>

namespace sg::firmware {

namespace {

constexpr u32 kMostMemory = 256u << 20;

struct Reader {
    const std::vector<u8>& d;
    bool has(u64 at, u64 size) const { return at <= d.size() && size <= d.size() - at; }
    u32 half(std::size_t at) const { return static_cast<u32>(d[at] << 8 | d[at + 1]); }
    u32 word(std::size_t at) const { return half(at) << 16 | half(at + 2); }
};

bool read_elf(const Reader& r, Program& out, std::string& error) {
    if (!r.has(0, 52) || r.d[4] != 1 || r.d[5] != 2 || r.half(16) != 2 || r.half(18) != 8) {
        error = "not a 32-bit big-endian MIPS program";
        return false;
    }
    out.entry = r.word(24);
    const u32 headers = r.word(28), size = r.half(42), count = r.half(44);
    for (u32 i = 0; i < count; ++i) {
        const u64 at = headers + u64{i} * size;
        if (!r.has(at, 32)) return error = "damaged ELF file", false;
        const std::size_t h = static_cast<std::size_t>(at);
        if (r.word(h) != 1) continue;  // PT_LOAD
        const u32 offset = r.word(h + 4), in_file = r.word(h + 16), in_memory = r.word(h + 20);
        if (!in_memory) continue;
        if (in_file > in_memory || in_memory > kMostMemory || !r.has(offset, in_file)) return error = "damaged ELF file", false;
        Program::Segment s;
        s.address = r.word(h + 8);
        s.data.assign(r.d.begin() + offset, r.d.begin() + offset + in_file);
        s.data.resize(in_memory);
        out.segments.push_back(std::move(s));
    }
    return true;
}

bool read_ecoff(const Reader& r, u32 top, Program& out, bool& relocated, std::string& error) {
    constexpr unsigned kHeader = 20, kSection = 40;
    constexpr u32 kNoData = 0x80 | 0x400;  // .bss, .sbss
    if (!r.has(0, kHeader + 56)) return error = "damaged ECOFF file", false;
    const u32 sections = r.half(2), symbols = r.word(8), optional = r.half(16), flags = r.half(18);
    struct Section {
        u32 address, size, data, relocations, relocation_count, flags;
    };
    constexpr u32 kComment = 0x02100000;  // text about the program, at no address
    std::vector<Section> all;
    u32 low = ~0u, high = 0;
    for (u32 i = 0; i < sections; ++i) {
        const std::size_t at = kHeader + optional + std::size_t{i} * kSection;
        if (!r.has(at, kSection)) return error = "damaged ECOFF file", false;
        Section s{r.word(at + 12), r.word(at + 16), r.word(at + 20), r.word(at + 24), r.half(at + 32), r.word(at + 36)};
        if (!s.size || s.flags == kComment) continue;
        if (s.size > kMostMemory || s.address + s.size < s.address) return error = "damaged ECOFF file", false;
        if (!(s.flags & kNoData) && !r.has(s.data, s.size)) return error = "damaged ECOFF file", false;
        low = std::min(low, s.address), high = std::max(high, s.address + s.size);
        all.push_back(s);
    }
    if (all.empty() || high - low > kMostMemory) return error = "an empty program", false;

    // One piece of memory: the relocations go across the sections.
    Program::Segment image;
    image.address = low;
    image.data.resize(high - low);
    for (const Section& s : all)
        if (!(s.flags & kNoData)) std::copy_n(r.d.begin() + s.data, s.size, image.data.begin() + (s.address - low));
    out.entry = r.word(kHeader + 16);

    relocated = !(flags & 1) && low < 0x80000000u;  // it has its relocations, and could not run where it is
    if (relocated) {
        if (top < 0x80000000u + (high - low)) return error = "no room for the program", false;
        const u32 base = (top - (high - low)) & ~0xFFFFu, delta = base - low;
        // The external symbols, for references that go by name.
        u32 externals = 0, external_count = 0;
        if (symbols && r.has(symbols, 96)) external_count = r.word(symbols + 88), externals = r.word(symbols + 92);
        const auto target = [&](u32 index, bool external, u32& add) {
            if (!external) return add = delta, true;  // from its section's start: moved with everything
            const u64 at = externals + u64{index} * 16;
            if (index >= external_count || !r.has(at, 16)) return false;
            const u32 value = r.word(static_cast<std::size_t>(at) + 8), storage = r.word(static_cast<std::size_t>(at) + 12) >> 21 & 0x1F;
            if (storage == 0 || storage == 6) return false;                     // undefined
            add = storage == 5 ? value : value + delta;                          // absolute ones stay
            return true;
        };
        const auto word = [&](u32 at) { return Reader{image.data}.word(at); };
        const auto put = [&](u32 at, u32 v) {
            for (unsigned i = 0; i < 4; ++i) image.data[at + i] = static_cast<u8>(v >> (24 - 8 * i));
        };
        for (const Section& s : all) {
            std::vector<u32> highs;  // upper halves that wait for the lower one, whose sign counts
            bool paired = true;
            for (u32 i = 0; i < s.relocation_count; ++i) {
                const u64 entry = s.relocations + u64{i} * 8;
                if (!r.has(entry, 8)) return error = "damaged ECOFF file", false;
                const u32 at = r.word(static_cast<std::size_t>(entry)) - low, info = r.word(static_cast<std::size_t>(entry) + 4);
                const u32 type = info >> 1 & 0xF;
                if (type == 0) continue;
                u32 add = 0;
                if (at > image.data.size() - 4 || (at & 3) || !target(info >> 8, info & 1, add)) return error = "a relocation leads nowhere", false;
                const u32 old = word(at);
                switch (type) {
                    case 2: put(at, old + add); break;  // a word
                    case 3: {                           // a jump
                        const u32 region = info & 1 ? 0 : (low + at + 4) & 0xF0000000u;
                        const u32 to = (region | (old & 0x03FFFFFFu) << 2) + add;
                        put(at, (old & 0xFC000000u) | (to >> 2 & 0x03FFFFFFu));
                        break;
                    }
                    case 4:
                        if (paired) highs.clear();
                        paired = false;
                        highs.push_back(at);
                        break;
                    case 5: {
                        const u32 lower = static_cast<u32>(static_cast<s32>(static_cast<s16>(old)));
                        if (!paired)
                            for (u32 h : highs) {
                                const u32 full = (word(h) << 16) + lower + add;
                                put(h, (word(h) & 0xFFFF0000u) | ((full + 0x8000) >> 16));
                            }
                        paired = true;
                        put(at, (old & 0xFFFF0000u) | ((lower + add) & 0xFFFFu));
                        break;
                    }
                    case 6: case 7: break;  // relative to the global pointer, which moves along
                    default: return error = "an unknown kind of relocation", false;
                }
            }
        }
        image.address = base;
        out.entry += delta;
    }
    out.segments.push_back(std::move(image));
    return true;
}

}  // namespace

bool read_program(const std::vector<u8>& file, u32 top, Program& out, bool& relocated, std::string& error) {
    out = {};
    relocated = false;
    const Reader r{file};
    const bool elf = r.has(0, 52) && std::memcmp(file.data(), "\x7F" "ELF", 4) == 0;
    const u32 magic = r.has(0, 2) ? r.half(0) : 0;
    if (!elf && magic != 0x160 && magic != 0x163 && magic != 0x140) return error = "not a program", false;
    if (!(elf ? read_elf(r, out, error) : read_ecoff(r, top, out, relocated, error))) return false;
    if (out.segments.empty()) return error = "an empty program", false;
    out.low = ~0u;
    for (const Program::Segment& s : out.segments) {
        const u64 end = u64{s.address} + s.data.size();
        if (s.address < 0x80000000u || end > 0xC0000000u) return error = "it is not linked for unmapped memory", false;
        out.low = std::min(out.low, s.address), out.high = std::max(out.high, static_cast<u32>(end));
    }
    return true;
}

}  // namespace sg::firmware
