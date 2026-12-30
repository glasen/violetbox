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
    u64 wide(std::size_t at) const { return u64{word(at)} << 32 | word(at + 4); }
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

bool read_elf64(const Reader& r, Program& out, std::string& error) {
    if (!r.has(0, 64) || r.d[5] != 2 || r.half(18) != 8) return error = "not a big-endian MIPS program", false;
    out.entry = r.wide(24);
    const u64 headers = r.wide(32);
    for (u32 i = 0; i < r.half(56); ++i) {
        const u64 at = headers + u64{i} * r.half(54);
        if (!r.has(at, 56)) return error = "damaged ELF file", false;
        const std::size_t h = static_cast<std::size_t>(at);
        if (r.word(h) != 1) continue;  // PT_LOAD
        const u64 offset = r.wide(h + 8), in_file = r.wide(h + 32), in_memory = r.wide(h + 40);
        if (!in_memory) continue;
        if (in_file > in_memory || in_memory > kMostMemory || !r.has(offset, in_file)) return error = "damaged ELF file", false;
        Program::Segment s;
        s.address = r.wide(h + 16);
        s.data.assign(r.d.begin() + static_cast<std::ptrdiff_t>(offset), r.d.begin() + static_cast<std::ptrdiff_t>(offset + in_file));
        s.data.resize(static_cast<std::size_t>(in_memory));
        out.segments.push_back(std::move(s));
    }
    return true;
}

// A 64-bit program that is not linked yet: its sections go one after the other to where there is room.
bool link_elf64(const Reader& r, u64 top, Program& out, std::string& error) {
    constexpr u32 kSymbols = 2, kWithAddend = 4, kNoData = 8, kWithoutAddend = 9;
    constexpr u64 kInMemory = 2, kCode = 4;
    const auto damaged = [&] { return error = "damaged ELF file", false; };
    struct Section {
        u32 type, link, info;
        u64 flags, offset, size, place;
    };
    std::vector<Section> all;
    const u64 headers = r.wide(40);
    u64 size = 0;
    for (u32 i = 0; i < r.half(60); ++i) {
        const u64 at = headers + u64{i} * 64;
        if (!r.has(at, 64)) return damaged();
        const std::size_t h = static_cast<std::size_t>(at);
        Section s{r.word(h + 4), r.word(h + 40), r.word(h + 44), r.wide(h + 8), r.wide(h + 24), r.wide(h + 32), 0};
        const u64 align = std::max<u64>(r.wide(h + 48), 1);
        if (s.type != kNoData && !r.has(s.offset, s.size)) return damaged();
        if (s.flags & kInMemory) {
            if (align > 0x10000 || (align & (align - 1)) || s.size > kMostMemory) return damaged();
            s.place = (size + align - 1) & ~(align - 1);
            size = s.place + s.size;
        }
        if (size > kMostMemory) return damaged();
        all.push_back(s);
    }
    if (!size) return error = "an empty program", false;
    if (!physical_address(top) || *physical_address(top) < size) return error = "no room for the program", false;
    const u64 base = (top - size) & ~u64{0xFFFF};
    Program::Segment image;
    image.address = base;
    image.data.resize(static_cast<std::size_t>(size));
    for (const Section& s : all)
        if ((s.flags & kInMemory) && s.type != kNoData)
            std::copy_n(r.d.begin() + static_cast<std::ptrdiff_t>(s.offset), s.size, image.data.begin() + static_cast<std::ptrdiff_t>(s.place));
    for (const Section& s : all) {
        if ((s.type != kWithAddend && s.type != kWithoutAddend) || s.info >= all.size() || !(all[s.info].flags & kInMemory)) continue;
        if (s.link >= all.size() || all[s.link].type != kSymbols) return damaged();
        const Section& symbols = all[s.link];
        const Section& target = all[s.info];
        const u64 entry_size = s.type == kWithAddend ? 24 : 16;
        for (u64 i = 0; i < s.size / entry_size; ++i) {
            const std::size_t e = static_cast<std::size_t>(s.offset + i * entry_size);
            const u64 in_section = r.wide(e), symbol = u64{r.word(e + 8)} * 24;
            const u32 type = r.word(e + 12);  // up to three in one; here only ever the first
            if (type == 0) continue;
            const u64 length = type == 18 ? 8 : 4;
            if (in_section > target.size || length > target.size - in_section || (in_section & 3) || symbol + 24 > symbols.size) return damaged();
            const std::size_t y = static_cast<std::size_t>(symbols.offset + symbol), at = static_cast<std::size_t>(target.place + in_section);
            const u32 section = r.half(y + 6);
            u64 value = r.wide(y + 8);
            if (section != 0xFFF1) {  // (which marks numbers)
                if (section == 0 || section >= all.size() || !(all[section].flags & kInMemory)) return error = "a relocation leads nowhere", false;
                value += base + all[section].place;
            }
            const Reader have{image.data};
            const u32 old = have.word(at);
            const auto put = [&](u64 v, u64 bytes) {
                for (u64 n = 0; n < bytes; ++n) image.data[at + n] = static_cast<u8>(v >> (8 * (bytes - 1 - n)));
            };
            const auto half = [&](u64 v) { put((old & 0xFFFF0000u) | (v & 0xFFFF), 4); };
            const bool own = s.type == kWithAddend;  // else what is there is the addend
            const u64 addend = own ? r.wide(e + 16) : 0;
            const u64 sum = value + (own ? addend : static_cast<u64>(static_cast<s64>(static_cast<s16>(old))));
            switch (type) {
                case 2: put(value + (own ? addend : old), 4); break;
                case 4: put((old & 0xFC000000u) | ((value + (own ? addend : u64{old & 0x03FFFFFFu} << 2)) >> 2 & 0x03FFFFFFu), 4); break;
                case 6: half(sum); break;
                case 18: put(value + (own ? addend : have.wide(at)), 8); break;
                // The upper parts make up for the sign of those below; that takes the whole addend.
                case 5: case 28: case 29:
                    if (!own) return error = "an unknown kind of relocation", false;
                    half(type == 5 ? (sum + 0x8000) >> 16 : type == 28 ? (sum + 0x80008000) >> 32 : (sum + 0x800080008000) >> 48);
                    break;
                default: return error = "an unknown kind of relocation", false;
            }
        }
    }
    // It starts in its first section of code.
    const auto code = std::find_if(all.begin(), all.end(), [](const Section& s) { return (s.flags & kInMemory) && (s.flags & kCode); });
    if (code == all.end()) return error = "a program without code", false;
    out.entry = base + code->place + r.wide(24);
    out.segments.push_back(std::move(image));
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

std::optional<u64> physical_address(u64 address) {
    if (address >> 62 == 2) return address & 0xFFFFFFFFFFu;
    const u64 upper = address >> 32, lower = address & 0xFFFFFFFFu;
    if ((upper && upper != 0xFFFFFFFFu) || lower < 0x80000000u || lower >= 0xC0000000u) return std::nullopt;
    return lower & 0x1FFFFFFFu;
}

bool read_program(const std::vector<u8>& file, u64 top, Program& out, bool& relocated, std::string& error) {
    out = {};
    relocated = false;
    const Reader r{file};
    const bool elf = r.has(0, 52) && std::memcmp(file.data(), "\x7F" "ELF", 4) == 0;
    const u32 magic = r.has(0, 2) ? r.half(0) : 0;
    if (!elf && magic != 0x160 && magic != 0x163 && magic != 0x140) return error = "not a program", false;
    if (elf && file[4] == 2) {
        relocated = r.has(0, 64) && r.half(16) == 1;
        if (!(relocated ? link_elf64(r, top, out, error) : read_elf64(r, out, error))) return false;
    } else if (!(elf ? read_elf(r, out, error) : read_ecoff(r, static_cast<u32>(top), out, relocated, error))) {
        return false;
    }
    if (out.segments.empty()) return error = "an empty program", false;
    out.low = ~u64{0};
    for (const Program::Segment& s : out.segments) {
        const u64 end = s.address + s.data.size();
        if (!physical_address(s.address) || !physical_address(end - 1)) return error = "it is not linked for unmapped memory", false;
        out.low = std::min(out.low, s.address), out.high = std::max(out.high, end);
    }
    return true;
}

}  // namespace sg::firmware
