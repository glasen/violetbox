// SPDX-License-Identifier: GPL-2.0-or-later
// The built-in PROM: reading disks, loading programs, and its calls. The
// disks and programs are made here.
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "firmware/program.h"
#include "firmware/volume.h"
#include "firmware/screen.h"
#include "firmware/shape.h"
#include "machine/ip12/indigo.h"
#include "machine/ip19/ip19.h"
#include "machine/ip22/indy.h"
#include "mips_asm.h"
#include "test.h"

using namespace vb;
using namespace vb::firmware;
namespace as = vb::test::as;

namespace {

using Bytes = std::vector<u8>;
void be16(Bytes& b, std::size_t at, u32 v) { b.at(at) = static_cast<u8>(v >> 8), b.at(at + 1) = static_cast<u8>(v); }
void be32(Bytes& b, std::size_t at, u32 v) { be16(b, at, v >> 16), be16(b, at + 2, v & 0xFFFF); }
void be64(Bytes& b, std::size_t at, u64 v) { be32(b, at, static_cast<u32>(v >> 32)), be32(b, at + 4, static_cast<u32>(v)); }
u32 get32(const Bytes& b, std::size_t at) { return u32{b[at]} << 24 | u32{b[at + 1]} << 16 | u32{b[at + 2]} << 8 | b[at + 3]; }
void chars(Bytes& b, std::size_t at, const std::string& s) { std::memcpy(&b.at(at), s.data(), s.size()); }
void copy(Bytes& b, std::size_t at, const Bytes& from) { std::memcpy(&b.at(at), from.data(), from.size()); }

constexpr unsigned kBlock = 512;
constexpr u32 JALR(unsigned rs) { return as::R(0x09, rs, 0, 31); }
constexpr unsigned kExecuteCall = 2, kReadCall = 25, kWriteCall = 27, kGetEnvironmentCall = 30;

// `code` calls number `call` of the firmware's table.
void call(std::vector<u32>& code, unsigned number) {
    code.insert(code.end(), {as::LUI(as::t9, 0xA000), as::LW(as::t9, 0x1020, as::t9), as::LW(as::t9, static_cast<s32>(number * 4), as::t9),
                             JALR(as::t9), as::NOP});
}

// A "kernel" as an ELF file at 88002000: writes its first argument (20
// characters), a setting, then a character it reads, and returns.
Bytes kernel() {
    constexpr u32 kBase = 0x88002000, kData = 0x200;
    std::vector<u32> c{as::ADDIU(as::sp, as::sp, -48), as::SW(as::ra, 44, as::sp)};
    const auto write = [&](std::vector<u32> buffer, unsigned length) {
        c.push_back(as::ADDIU(as::a0, 0, 1));
        c.insert(c.end(), buffer.begin(), buffer.end());
        c.push_back(as::ADDIU(as::a2, 0, static_cast<s32>(length)));
        c.push_back(as::ADDIU(as::a3, as::sp, 24));
        call(c, kWriteCall);
    };
    write({as::LW(as::a1, 0, as::a1)}, 20);
    c.insert(c.end(), {as::LUI(as::a0, kBase >> 16), as::ORI(as::a0, as::a0, (kBase & 0xFFFF) + kData)});
    call(c, kGetEnvironmentCall);
    write({as::ADDU(as::a1, as::v0, 0)}, 9);
    c.insert(c.end(), {as::ADDIU(as::a0, 0, 0), as::ADDIU(as::a1, as::sp, 28), as::ADDIU(as::a2, 0, 1), as::ADDIU(as::a3, as::sp, 24)});
    call(c, kReadCall);
    write({as::ADDIU(as::a1, as::sp, 28)}, 1);
    c.insert(c.end(), {as::LW(as::ra, 44, as::sp), as::JR(as::ra), as::ADDIU(as::sp, as::sp, 48)});
    Bytes f(0x80 + 0x220);
    chars(f, 0, "\x7F" "ELF");
    f[4] = 1, f[5] = 2;
    be16(f, 16, 2), be16(f, 18, 8), be32(f, 24, kBase), be32(f, 28, 52), be16(f, 42, 32), be16(f, 44, 1);
    be32(f, 52, 1), be32(f, 56, 0x80), be32(f, 60, kBase), be32(f, 68, 0x220), be32(f, 72, 0x1000);
    for (std::size_t i = 0; i < c.size(); ++i) be32(f, 0x80 + i * 4, c[i]);
    chars(f, 0x80 + kData, "netaddr");
    return f;
}

// A loader as sash is one: ECOFF, linked for 10000000, with relocations.
constexpr u32 kLinked = 0x10000000, kFar = 0x9000, kSub = 0x100;
Bytes loader() {
    constexpr std::size_t kText = 20 + 56 + 2 * 40, kSize = 0xA000;
    std::vector<std::array<u32, 2>> relocations;  // address, what
    std::vector<u32> c{as::ADDIU(as::sp, as::sp, -48), as::SW(as::ra, 44, as::sp)};
    const auto address = [&](unsigned reg, u32 at) {  // in two halves; the lower one counts as negative
        relocations.push_back({kLinked + static_cast<u32>(c.size()) * 4, 1u << 8 | 4 << 1});
        c.push_back(as::LUI(reg, (kLinked + at + 0x8000) >> 16));
        relocations.push_back({kLinked + static_cast<u32>(c.size()) * 4, 1u << 8 | 5 << 1});
        c.push_back(as::ADDIU(reg, reg, static_cast<s16>(kLinked + at)));
    };
    const auto write = [&](u32 at, unsigned length) {
        c.push_back(as::ADDIU(as::a0, 0, 1));
        address(as::a1, at);
        c.push_back(as::ADDIU(as::a2, 0, static_cast<s32>(length)));
        c.push_back(as::ADDIU(as::a3, as::sp, 24));
        call(c, kWriteCall);
    };
    write(kFar, 6);
    address(as::a0, kFar + 0x40);
    c.push_back(as::ADDIU(as::a1, 0, 1));
    address(as::a2, kFar + 0x80);
    c.push_back(as::ADDIU(as::a3, 0, 0));
    call(c, kExecuteCall);
    relocations.push_back({kLinked + static_cast<u32>(c.size()) * 4, 0u << 8 | 3 << 1 | 1});  // by the symbol's name
    c.insert(c.end(), {0x0C000000u, as::NOP, as::LW(as::ra, 44, as::sp), as::JR(as::ra), as::ADDIU(as::sp, as::sp, 48)});
    c.resize(kSub / 4);
    c.insert(c.end(), {as::ADDIU(as::sp, as::sp, -48), as::SW(as::ra, 44, as::sp)});
    write(kFar + 0x10, 5);
    c.insert(c.end(), {as::LW(as::ra, 44, as::sp), as::JR(as::ra), as::ADDIU(as::sp, as::sp, 48)});
    relocations.push_back({kLinked + kFar + 0x80, 1u << 8 | 2 << 1});  // argv[0]

    const std::size_t table = kText + kSize, symbols = table + relocations.size() * 8;
    Bytes f(symbols + 96 + 16);
    be16(f, 0, 0x160), be16(f, 2, 2), be32(f, 8, static_cast<u32>(symbols)), be32(f, 12, 96), be16(f, 16, 56);
    be16(f, 20, 0x107), be32(f, 36, kLinked);
    chars(f, 76, ".text");
    be32(f, 84, kLinked), be32(f, 88, kLinked), be32(f, 92, kSize), be32(f, 96, kText), be32(f, 100, static_cast<u32>(table));
    be16(f, 108, static_cast<u32>(relocations.size())), be32(f, 112, 0x20);
    chars(f, 116, ".comment"), be32(f, 132, 0x24), be32(f, 136, kText), be32(f, 152, 0x02100000);  // not for the memory
    for (std::size_t i = 0; i < c.size(); ++i) be32(f, kText + i * 4, c[i]);
    chars(f, kText + kFar, "hello\n");
    chars(f, kText + kFar + 0x10, "back\n");
    chars(f, kText + kFar + 0x40, "dksc(0,1,0)/dir/link");
    be32(f, kText + kFar + 0x80, kLinked + kFar + 0x40);
    for (std::size_t i = 0; i < relocations.size(); ++i) be32(f, table + i * 8, relocations[i][0]), be32(f, table + i * 8 + 4, relocations[i][1]);
    be32(f, symbols + 88, 1), be32(f, symbols + 92, static_cast<u32>(symbols + 96));
    be32(f, symbols + 96 + 8, kLinked + kSub), be32(f, symbols + 96 + 12, 1u << 21);
    return f;
}

// A loader for 64-bit machines as sash64 is one: an ELF file that is not
// linked yet, with the relocations that has. It writes "hello", 15 characters
// of its first argument, the last digit of the first free page of memory in
// the PROM's list, and what it reads in the middle of a file.
Bytes loader64(const std::string& file) {
    constexpr std::size_t kText = 64, kTextSize = 0x400, kData = kText + kTextSize, kDataSize = 0x100, kSymbols = kData + kDataSize;
    struct Relocation { u32 at, symbol, type; u64 addend; };
    std::vector<Relocation> in_text;
    std::vector<u32> c{as::DADDIU(as::sp, as::sp, -96), as::SD(as::ra, 80, as::sp), as::SD(as::a1, 72, as::sp)};
    const auto address = [&](unsigned reg, u32 at) {  // of data, in four parts; as compilers do it, with at for the upper half
        const u32 here = static_cast<u32>(c.size()) * 4;
        in_text.insert(in_text.end(), {{here, 2, 29, at}, {here + 4, 2, 28, at}, {here + 12, 2, 5, at}, {here + 20, 2, 6, at}});
        c.insert(c.end(), {as::LUI(reg, 0), as::DADDIU(reg, reg, 0), as::DSLL32(reg, reg, 0), as::LUI(as::t0, 0), as::DADDU(reg, reg, as::t0), as::DADDIU(reg, reg, 0)});
    };
    const auto call64 = [&](unsigned number) {
        c.insert(c.end(), {as::LUI(as::t9, 0xA000), as::LD(as::t9, 0x1000 + 64, as::t9), as::LD(as::t9, static_cast<s32>(number * 8), as::t9), JALR(as::t9), as::NOP});
    };
    const auto number = [&](unsigned reg, s32 v) { c.push_back(as::ADDIU(reg, 0, v)); };
    const auto copy_register = [&](unsigned to, unsigned from) { c.push_back(as::DADDU(to, from, 0)); };
    const auto write_from = [&](unsigned reg, unsigned length) {
        copy_register(as::a1, reg), number(as::a0, 1), number(as::a2, static_cast<s32>(length)), copy_register(as::a3, as::sp);
        call64(kWriteCall);
    };
    const u32 jump = static_cast<u32>(c.size()) * 4;  // to the function at the end, by its own symbol
    in_text.push_back({jump, 3, 4, 0});
    c.insert(c.end(), {0x0C000000u, as::NOP});
    c.push_back(as::LD(as::t0, 72, as::sp)), c.push_back(as::LD(as::t0, 0, as::t0));  // argv[0]
    write_from(as::t0, 15);
    // The third descriptor: free memory from the third page on.
    number(as::a0, 0), call64(18);
    copy_register(as::a0, as::v0), call64(18);
    copy_register(as::a0, as::v0), call64(18);
    c.push_back(as::LD(as::t0, 8, as::v0));
    c.insert(c.end(), {as::ADDIU(as::t0, as::t0, '0'), as::SD(as::t0, 24, as::sp), as::DADDIU(as::t0, as::sp, 31)});
    write_from(as::t0, 1);
    // Open, Seek (by a pair of longs), Read
    address(as::a0, 0x20), number(as::a1, 0), c.push_back(as::DADDIU(as::a2, as::sp, 32)), call64(23);
    c.insert(c.end(), {as::SD(0, 40, as::sp), as::ADDIU(as::t0, 0, 0x80 + 0x200), as::SD(as::t0, 48, as::sp)});
    c.push_back(as::LD(as::a0, 32, as::sp)), c.push_back(as::DADDIU(as::a1, as::sp, 40)), number(as::a2, 0), call64(28);
    c.push_back(as::LD(as::a0, 32, as::sp)), c.push_back(as::DADDIU(as::a1, as::sp, 56)), number(as::a2, 7), copy_register(as::a3, as::sp), call64(kReadCall);
    c.push_back(as::DADDIU(as::t0, as::sp, 56));
    write_from(as::t0, 7);
    // Return to the PROM.
    c.insert(c.end(), {as::LD(as::ra, 80, as::sp), as::JR(as::ra), as::DADDIU(as::sp, as::sp, 96)});
    const u32 function = static_cast<u32>(c.size()) * 4;
    c.insert(c.end(), {as::DADDIU(as::sp, as::sp, -32), as::SD(as::ra, 16, as::sp)});
    address(as::t1, 0x80);  // where a pointer to the text is
    c.push_back(as::LD(as::t1, 0, as::t1));
    write_from(as::t1, 6);
    c.insert(c.end(), {as::LD(as::ra, 16, as::sp), as::JR(as::ra), as::DADDIU(as::sp, as::sp, 32)});
    CHECK(c.size() * 4 <= kTextSize);

    const std::size_t with = kSymbols + 4 * 24, without = with + in_text.size() * 24, headers = without + 16;
    Bytes f(headers + 6 * 64);
    chars(f, 0, "\x7F" "ELF");
    f[4] = 2, f[5] = 2;
    be16(f, 16, 1), be16(f, 18, 8), be64(f, 40, headers), be16(f, 60, 6);
    for (std::size_t i = 0; i < c.size(); ++i) be32(f, kText + i * 4, c[i]);
    chars(f, kData + 0x10, "hello\n"), chars(f, kData + 0x20, file);
    be64(f, kData + 0x80, 0x10);  // the addend is in place
    const auto symbol = [&](unsigned n, u32 section, u64 value) { be16(f, kSymbols + n * 24 + 6, section), be64(f, kSymbols + n * 24 + 8, value); };
    symbol(1, 1, 0), symbol(2, 2, 0), symbol(3, 1, function);
    for (std::size_t i = 0; i < in_text.size(); ++i) {
        const auto& r = in_text[i];
        be64(f, with + i * 24, r.at), be32(f, with + i * 24 + 8, r.symbol), be32(f, with + i * 24 + 12, r.type), be64(f, with + i * 24 + 16, r.addend);
    }
    be64(f, without, 0x80), be32(f, without + 8, 2), be32(f, without + 12, 18);
    const auto section = [&](unsigned n, u32 type, u64 flags, u64 offset, u64 size, u32 link, u32 info, u64 align) {
        const std::size_t at = headers + n * 64;
        be32(f, at + 4, type), be64(f, at + 8, flags), be64(f, at + 24, offset), be64(f, at + 32, size), be32(f, at + 40, link), be32(f, at + 44, info), be64(f, at + 48, align);
    };
    section(1, 1, 6, kText, kTextSize, 0, 0, 4), section(2, 1, 3, kData, kDataSize, 0, 0, 0x8000);  // (so far that the parts carry)
    section(3, 2, 0, kSymbols, 4 * 24, 0, 0, 8), section(4, 4, 0, with, in_text.size() * 24, 3, 1, 8), section(5, 9, 0, without, 16, 3, 2, 8);
    return f;
}

void efs_directory(Bytes& b, std::size_t at, const std::vector<std::pair<std::string, u32>>& entries) {
    be16(b, at, 0xBEEF), b[at + 3] = static_cast<u8>(entries.size());
    std::size_t end = kBlock;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        end = (end - 5 - entries[i].first.size()) & ~std::size_t{1};
        b[at + 4 + i] = static_cast<u8>(end / 2);
        be32(b, at + end, entries[i].second), b[at + end + 4] = static_cast<u8>(entries[i].first.size());
        chars(b, at + end + 5, entries[i].first);
    }
}

// An EFS file system: /unix, /dir and in it /dir/link, which points to ../unix;
// the file has thirteen extents, so that they are listed in a block of their own.
Bytes efs(const Bytes& unix_file) {
    Bytes b(400 * kBlock);
    be32(b, kBlock + 4, 4), be32(b, kBlock + 8, 300), be16(b, kBlock + 12, 8), be32(b, kBlock + 28, 0x072959);
    const auto inode = [&](unsigned n, u32 mode, u32 size, unsigned extents) {
        const std::size_t at = 4 * kBlock + n * 128;
        be16(b, at, mode), be32(b, at + 8, size), be16(b, at + 28, extents);
        return at + 32;
    };
    const auto extent = [&](std::size_t at, u32 block, u32 count, u32 offset) {
        be32(b, at, block), be32(b, at + 4, offset), b[at + 4] = static_cast<u8>(count);
    };
    extent(inode(2, 0x41ED, kBlock, 1), 20, 1, 0);
    efs_directory(b, 20 * kBlock, {{".", 2}, {"..", 2}, {"unix", 3}, {"dir", 4}});
    extent(inode(4, 0x41ED, kBlock, 1), 21, 1, 0);
    efs_directory(b, 21 * kBlock, {{".", 4}, {"..", 2}, {"link", 5}});
    chars(b, inode(5, 0xA1FF, 7, 0), "../unix");
    constexpr unsigned kExtents = 13;
    extent(inode(3, 0x81ED, static_cast<u32>(unix_file.size()), kExtents), 22, 1, 1);
    Bytes padded = unix_file;
    padded.resize(kExtents * kBlock);
    for (unsigned i = 0; i < kExtents; ++i) {
        extent(22 * kBlock + i * 8, 100 + i * 3, 1, i);
        copy(b, (100 + i * 3) * kBlock, Bytes(padded.begin() + i * kBlock, padded.begin() + (i + 1) * kBlock));
    }
    return b;
}

// An XFS file system with a root directory in its inode, a directory in a
// block, and a file with a hole and a tree of extents; both forms of directories.
constexpr unsigned kXfsBlock = 1024;
Bytes xfs(bool new_directories) {
    Bytes b(300 * kXfsBlock);
    chars(b, 0, "XFSB");
    be32(b, 4, kXfsBlock), be64(b, 56, 16), be32(b, 84, 150), be16(b, 100, new_directories ? 0x2004 : 0x0001), be16(b, 104, 256);
    b[123] = 2, b[124] = 8;  // 4 inodes in a block; group numbers are 8 bits up
    const auto inode = [&](u64 n, u32 mode, unsigned form, u64 size, unsigned extents) {
        const std::size_t at = static_cast<std::size_t>(((n >> 10) * 150 + (n >> 2 & 255)) * kXfsBlock + (n & 3) * 256);
        chars(b, at, "IN"), be16(b, at + 2, mode), b[at + 5] = static_cast<u8>(form), be64(b, at + 56, size), be32(b, at + 76, extents);
        return at + 100;
    };
    const auto extent = [&](std::size_t at, u64 offset, u64 start, u64 count) { be64(b, at, offset << 9 | start >> 43), be64(b, at + 8, start << 21 | count); };
    const u64 file = 1024 + 5;  // in the second group
    if (new_directories) {
        const std::size_t root = inode(16, 0x41ED, 1, 6 + 3 + 3 + 4, 0);
        b[root] = 1, be32(b, root + 2, 16);
        b[root + 6] = 3, chars(b, root + 9, "sub"), be32(b, root + 12, 17);
        extent(inode(17, 0x41ED, 2, kXfsBlock, 1), 0, 40, 1);
        const std::size_t d = 40 * kXfsBlock;
        chars(b, d, "XD2B");
        be64(b, d + 16, 17), b[d + 24] = 1, chars(b, d + 25, ".");
        be16(b, d + 32, 0xFFFF), be16(b, d + 34, 24);  // unused
        be64(b, d + 56, file), b[d + 64] = 4, chars(b, d + 65, "data");
        be16(b, d + 72, 0xFFFF), be16(b, d + 74, kXfsBlock - 72 - 24);
        be32(b, d + kXfsBlock - 8, 2);
    } else {
        const std::size_t root = inode(16, 0x41ED, 1, 9 + 9 + 3, 0);
        be64(b, root, 16), b[root + 8] = 1, be64(b, root + 9, 17), b[root + 17] = 3, chars(b, root + 18, "sub");
        extent(inode(17, 0x41ED, 2, kXfsBlock, 1), 0, 40, 1);
        const std::size_t d = 40 * kXfsBlock;
        be16(b, d + 8, 0xFEEB), be16(b, d + 12, 1), be16(b, d + 36, 900), b[d + 38] = 4;
        be64(b, d + 900, file), chars(b, d + 908, "data");
    }
    const std::size_t fork = inode(file, 0x81ED, 3, 3 * kXfsBlock + 10, 2);
    be16(b, fork, 1), be16(b, fork + 2, 1);
    be64(b, fork + 4 + (256 - 100 - 4) / 16 * 8, 256 + 20);  // the tree's leaf: second group, block 20
    const std::size_t leaf = (150 + 20) * kXfsBlock;
    chars(b, leaf, "BMAP"), be16(b, leaf + 6, 2);
    extent(leaf + 24, 0, 256 + 30, 1), extent(leaf + 40, 2, 50, 2);  // block 1 is a hole
    chars(b, (150 + 30) * kXfsBlock, "first"), chars(b, 50 * kXfsBlock, "third"), chars(b, 51 * kXfsBlock, "0123456789beyond");
    return b;
}

ReadAt over(const Bytes& b) {
    return [&b](u64 at, u8* out, std::size_t size) {
        if (at > b.size() || size > b.size() - at) return false;
        std::memcpy(out, b.data() + at, size);
        return true;
    };
}

// A program in ELF that lies at `base` and starts there.
Bytes elf(u32 base, const std::vector<u32>& code) {
    Bytes f(0x80 + code.size() * 4);
    chars(f, 0, "\x7F" "ELF");
    f[4] = 1, f[5] = 2;
    be16(f, 16, 2), be16(f, 18, 8), be32(f, 24, base), be32(f, 28, 52), be16(f, 42, 32), be16(f, 44, 1);
    be32(f, 52, 1), be32(f, 56, 0x80), be32(f, 60, base), be32(f, 68, static_cast<u32>(code.size() * 4)), be32(f, 72, 0x1000);
    for (std::size_t i = 0; i < code.size(); ++i) be32(f, 0x80 + i * 4, code[i]);
    return f;
}

// A disk with the loader "prog" in its volume header, EFS on partition 0 and XFS on 1.
Bytes disk(const Bytes& program = loader()) {
    constexpr unsigned kEfsAt = 256, kXfsAt = 1024;
    const Bytes root = efs(kernel()), second = xfs(false);
    Bytes b(4u << 20);
    be32(b, 0, 0x0BE5A941);
    chars(b, 72, "prog"), be32(b, 80, 10), be32(b, 84, static_cast<u32>(program.size()));
    const auto partition = [&](unsigned n, u32 blocks, u32 first, u32 type) { be32(b, 312 + n * 12, blocks), be32(b, 316 + n * 12, first), be32(b, 320 + n * 12, type); };
    partition(0, static_cast<u32>(root.size() / kBlock), kEfsAt, 5), partition(1, static_cast<u32>(second.size() / kBlock), kXfsAt, 10);
    partition(8, 256, 0, 0), partition(10, static_cast<u32>(b.size() / kBlock), 0, 6);
    u32 sum = 0;
    for (unsigned i = 0; i < kBlock; i += 4) sum += get32(b, i);
    be32(b, 504, 0u - sum);
    copy(b, 10 * kBlock, program), copy(b, kEfsAt * kBlock, root), copy(b, kXfsAt * kBlock, second);
    return b;
}

// An Indy with the built-in PROM, without graphics.
struct TestIndy {
    std::string path = (std::filesystem::temp_directory_path() / ("vb_firmware_test" + std::to_string(std::random_device{}()) + ".img")).string();
    std::unique_ptr<ip22::Indy> indy;
    std::string out;
    explicit TestIndy(unsigned ram_mb = 32, bool graphics = false, const Bytes& image = disk(), const Bytes& cd = {}, u64 size = 0, const std::string& folder = "",
                      ip22::Board board = ip22::Board::Indy) {
        if (!cd.empty()) std::ofstream(path + ".cd", std::ios::binary).write(reinterpret_cast<const char*>(cd.data()), static_cast<std::streamsize>(cd.size()));
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        if (size) std::filesystem::resize_file(path, size);
        ip22::IndyConfig c;
        c.graphics = graphics, c.ram_mb = ram_mb, c.cpu_hz = 100e6, c.disk_image = path, c.console = graphics ? 'g' : 'd';
        if (!cd.empty()) c.cdrom_images = {path + ".cd"};
        c.board = board, c.cpu_name = "R4400SC", c.graphics_name = "XL24";
        if (board != ip22::Board::Indy) c.machine_name = "SGI Indigo2";
        if (board == ip22::Board::Indigo2R10000) c.cpu_core = mips::Core::R10000, c.prid = 0x0926, c.cpu_config = mips::R4000::kR10000Config, c.cpu_name = "R10000";
        indy = std::make_unique<ip22::Indy>(c);
        indy->use_builtin_prom(folder);
        indy->rtc().power_on();
        indy->set_serial_output([this](unsigned channel, u8 b) {
            if (channel == 1) out.push_back(static_cast<char>(b));
        });
        indy->reset();
    }
    ~TestIndy() {
        indy.reset();
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path + ".cd", ec);
    }
    // Runs until the output since the last call has `text`, at most `seconds` of its time.
    bool until(const std::string& text, double seconds = 3) {
        for (const u64 end = indy->cpu().cycles() + static_cast<u64>(seconds * 100e6); indy->cpu().cycles() < end;) {
            indy->run(200000);
            if (const auto at = out.find(text); at != std::string::npos) {
                seen = out.substr(0, at + text.size());
                out.erase(0, at + text.size());
                return true;
            }
        }
        std::fprintf(stderr, "  \"%s\" did not come, but \"%s\"\n", text.c_str(), out.c_str());
        return false;
    }
    void type(const std::string& s) {
        for (char c : s) indy->serial_input(1, static_cast<u8>(c));
    }
    std::string seen;

    // The PROM's screen while it is shown, else null.
    const Screen* screen() { return dynamic_cast<const Screen*>(indy->graphics()); }
    // Runs until a line of the screen's text window holds `text`.
    bool shows(const std::string& text) {
        std::string all;
        for (int i = 0; i < 1500; ++i) {
            indy->run(200000);
            all.clear();
            if (const Screen* s = screen())
                for (int l = 0; l < Screen::kLines; ++l, all += '\n')
                    for (int c = 0; c < Screen::kColumns; ++c) all += s->character(c, l);
            if (all.find(text) != std::string::npos) return true;
        }
        std::fprintf(stderr, "  the screen does not show \"%s\", but:\n%s\n", text.c_str(), all.c_str());
        return false;
    }
    // Presses keys: characters, by the codes the keyboard sends (set 2).
    void press(const std::string& s) {
        static constexpr char kKeys[] = "\x1B" "1234567890abcdefghijklmnopqrstuvwxyz -,\r";
        static constexpr u8 kCodes[] = {0x76, 0x16, 0x1E, 0x26, 0x25, 0x2E, 0x36, 0x3D, 0x3E, 0x46, 0x45, 0x1C, 0x32, 0x21,
                                        0x23, 0x24, 0x2B, 0x34, 0x33, 0x43, 0x3B, 0x42, 0x4B, 0x3A, 0x31, 0x44, 0x4D, 0x15,
                                        0x2D, 0x1B, 0x2C, 0x3C, 0x2A, 0x1D, 0x22, 0x35, 0x1A, 0x29, 0x4E, 0x41, 0x5A};
        for (char c : s) {
            const bool shifted = c == '(' || c == ')' || (c >= 'A' && c <= 'Z');
            const char key = c == '(' ? '9' : c == ')' ? '0' : shifted ? static_cast<char>(c + 32) : c;
            const u8 code = kCodes[std::strchr(kKeys, key) - kKeys];
            if (shifted) send({0x12});
            send({code, 0xF0, code});
            if (shifted) send({0xF0, 0x12});
        }
    }
    void send(const std::vector<u8>& codes) {
        for (u8 c : codes) indy->ioc().kbc().key_input(c);
    }
    void click(int x, int y) {
        const Screen* s = screen();
        if (!s) return;
        indy->mouse_motion(x - s->pointer_x(), s->pointer_y() - y, 0);
        indy->mouse_motion(0, 0, 1);
        indy->mouse_motion(0, 0, 0);
        indy->run(1000000);
    }
};

}  // namespace

TEST(firmware_reads_efs) {
    const Bytes file = kernel(), b = efs(file);
    const auto fs = open_file_system(over(b));
    CHECK(fs != nullptr);
    if (!fs) return;
    for (const char* path : {"/unix", "unix", "/dir/link", "/dir/../dir/./link"}) {
        FileSystem::Node n;
        Bytes got;
        CHECK(fs->find(path, n) && n.kind == FileSystem::Kind::File && n.data.read_all(got) && got == file);
    }
    FileSystem::Node n;
    CHECK(!fs->find("/none", n) && !fs->find("/unix/x", n));
    std::vector<DirectoryEntry> entries;
    CHECK(fs->find("/dir", n) && fs->list(n, entries) && entries.size() == 3 && entries[2].name == "link");
}

TEST(firmware_reads_xfs) {
    for (const bool new_directories : {false, true}) {
        const Bytes b = xfs(new_directories);
        const auto fs = open_file_system(over(b));
        FileSystem::Node n;
        Bytes got;
        CHECK(fs && fs->find("/sub/data", n) && n.data.read_all(got) && got.size() == 3 * kXfsBlock + 10);
        if (got.size() != 3 * kXfsBlock + 10) continue;
        CHECK(std::memcmp(&got[0], "first", 5) == 0 && got[kXfsBlock] == 0 && std::memcmp(&got[2 * kXfsBlock], "third", 5) == 0);
        CHECK(std::memcmp(&got[3 * kXfsBlock], "0123456789", 10) == 0);
        CHECK(!fs->find("/sub/date", n));
    }
}

TEST(firmware_refuses_damaged_disks) {
    Bytes b = disk();
    VolumeHeader h;
    CHECK(read_volume_header(over(b), h) && h.programs.size() == 1 && h.partitions[8].size == 256 * kBlock);
    b[100] ^= 1;
    CHECK(!read_volume_header(over(b), h));
    // Any bytes at all in the tables: no crash and no endless loop.
    for (const Bytes& good : {efs(kernel()), xfs(false), xfs(true)})
        for (unsigned seed = 1; seed < 400; ++seed) {
            Bytes bad = good;
            u32 r = seed * 2654435761u;
            for (unsigned i = 0; i < 12; ++i) {
                r = r * 1664525u + 1013904223u;
                bad[(r >> 8) % (60 * kXfsBlock)] = static_cast<u8>(r >> 24);
            }
            if (const auto fs = open_file_system(over(bad)))
                for (const char* path : {"/dir/link", "/sub/data"}) {
                    FileSystem::Node n;
                    Bytes got;
                    if (fs->find(path, n) && n.data.size() < (1u << 20)) n.data.read_all(got);
                }
        }
}

TEST(firmware_moves_a_relocatable_program) {
    Program p;
    bool moved = false;
    std::string error;
    CHECK(read_program(loader(), 0x89000000, p, moved, error) && moved && p.segments.size() == 1);
    if (p.segments.size() != 1) return;
    const u32 base = p.segments[0].address;
    CHECK(base + p.segments[0].data.size() <= 0x89000000 && p.entry == base && p.low == base);
    CHECK(get32(p.segments[0].data, kFar + 0x80) == base + kFar + 0x40);
    const Bytes elf = kernel();
    CHECK(read_program(elf, 0x89000000, p, moved, error) && !moved && p.entry == 0x88002000 && p.high == 0x88003000);
    for (const Bytes& good : {loader(), elf})
        for (std::size_t size = 0; size < good.size(); size += 7) read_program(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)), 0x89000000, p, moved, error);
    CHECK(!read_program(Bytes(100), 0x89000000, p, moved, error));
}

TEST(firmware_links_a_64_bit_program) {
    Program p;
    bool moved = false;
    std::string error;
    const Bytes good = loader64("x");
    const u64 top = 0xA800000029000000;
    CHECK(read_program(good, top, p, moved, error) && moved && p.segments.size() == 1);
    if (p.segments.size() != 1) return;
    const auto& s = p.segments[0];
    const u64 text = u64{get32(s.data, 0x8080)} << 32 | get32(s.data, 0x8084);
    CHECK(s.address + s.data.size() <= top && p.entry == s.address && text == s.address + 0x8010);
    for (std::size_t size = 0; size < good.size(); size += 7) read_program(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)), top, p, moved, error);
    for (unsigned seed = 1; seed < 3000; ++seed) {  // damaged ones are refused, or not, but nothing is written elsewhere
        Bytes bad = good;
        u32 r = seed * 2654435761u;
        for (unsigned i = 0; i < 4; ++i) {
            r = r * 1664525u + 1013904223u;
            bad[0x500 + (r >> 8) % (bad.size() - 0x500)] = static_cast<u8>(r >> 24);
        }
        read_program(bad, top, p, moved, error);
    }
    CHECK(physical_address(0xA800000020001000) == 0x20001000u && physical_address(0xFFFFFFFF9FC00000) == 0x1FC00000u);
    CHECK(physical_address(0x88002000) == 0x08002000u && !physical_address(0xFFFFFFFFC0000000) && !physical_address(0x1000));
}

TEST(firmware_starts_programs) {
    for (unsigned ram_mb : {16u, 64u, 256u}) {
        TestIndy m(ram_mb);
        CHECK(m.until("press Esc"));
        const u8* const block = m.indy->bus().host_read_ptr(0x08001000);  // its signature and restart block, which sash writes to
        CHECK(block && std::memcmp(block, "SCRA", 4) == 0 && block[12] == 0xA0 && std::memcmp(block + 0x100, "BTSR", 4) == 0);
        m.type("\x1B");
        CHECK(m.until(">> "));
        m.type("boot -f dksc(0,1,8)prog\r");
        // The loader, then the "kernel" it executes, which waits for a key; then back again.
        CHECK(m.until("hello\r\ndksc(0,1,0)/dir/link10.0.2.15"));
        m.type("k");
        CHECK(m.until("kback\r\n"));
        CHECK(m.until(">> "));
    }
}

TEST(firmware_monitor) {
    TestIndy m;
    // No sash on this disk: says so and goes to the monitor.
    CHECK(m.until("no such file"));
    CHECK(m.until(">> "));
    m.type("ls dksc(0,1,0)/dir\r");
    CHECK(m.until("link\r\n>> "));
    m.type("ls scsi(0)disk(1)rdisk(0)partition(1)/sub\r");
    CHECK(m.until("data\r\n>> "));
    m.type("ls dksc(0,1,8)\r");
    CHECK(m.until("prog\r\n>> "));
    m.type("ls dksc(0,2,8)\r");
    CHECK(m.until("no such device\r\n>> "));
    m.type("hinv\r");
    CHECK(m.until(">> ") && m.seen.find("R4400, 100 MHz") != std::string::npos && m.seen.find("32 MB") != std::string::npos);
    // Settings last over a restart, those the PROM works out cannot be changed.
    m.type("setenv AutoLoad No\rsetenv netaddr 1.2.3.4\rsetenv netaddr 1.2.3.400\r");
    CHECK(m.until("not a valid value\r\n>> "));
    m.type("setenv eaddr 1\r");
    CHECK(m.until("cannot be changed\r\n>> "));
    m.type("init\r");
    CHECK(m.until("built-in PROM"));
    CHECK(m.until(">> "));
    m.type("printenv\r");
    CHECK(m.until(">> ") && m.seen.find("netaddr=1.2.3.4\r\n") != std::string::npos && m.seen.find("AutoLoad=No\r\n") != std::string::npos);
    CHECK(m.seen.find("SystemPartition=scsi(0)disk(1)rdisk(0)partition(8)\r\n") != std::string::npos);
    // Without these nothing would start, so they come back.
    m.type("unsetenv SystemPartition\runsetenv OSLoader\rauto\r");
    CHECK(m.until("partition(8)sash: no such file"));
    m.type("off\r");
    m.indy->run(10000000);
    CHECK(m.indy->powered_off());
}

TEST(firmware_shapes_have_smooth_edges) {
    constexpr int kSize = 40;
    // The area in pixels, by how light it makes a black picture.
    const auto area = [](const Shape& s) {
        std::vector<u32> picture(kSize * kSize, 0xFF000000u);
        s.draw(picture, kSize, kSize, 0xFFFFFFFFu);
        double sum = 0;
        for (u32 p : picture) sum += (p & 0xFF) / 255.0;
        return sum;
    };
    const auto near = [](double a, double b) { return std::abs(a - b) < 0.02 * b; };
    CHECK(near(area(Shape().box(3.25f, 4.5f, 10.5f, 7)), 73.5));
    CHECK(near(area(Shape().disc(20, 20, 15)), 706.0) && near(area(Shape().ring(20, 20, 15, 5)), 392.2));
    CHECK(near(area(Shape().arc(20, 20, 15, 5, 0, 90)), 98.2));
    CHECK(near(area(Shape().box(-10, -10, 20, 20).box(35, 35, 90, 90)), 125.0));  // beyond the edges
    // A stroke has round ends; a paint of two colours blends from one to the other.
    CHECK(near(area(Shape().stroke({{10, 20}, {30, 20}}, 4)), 92.6) && near(area(Shape().oval(20, 20, 15, 10)), 471.0));
    std::vector<u32> picture(kSize * kSize, 0xFF000000u);
    Shape().box(0, 0, 20, 20).draw(picture, kSize, kSize, Shape::Paint(0xFF000000u, {0, 0}, 0xFFFFFFFFu, {20, 0}), {10, 10});
    const auto grey = [&](int x, int y) { return static_cast<int>(picture[static_cast<std::size_t>(y * kSize + x)] & 0xFF); };
    CHECK(std::abs(grey(20, 15) - 134) < 3 && grey(11, 15) < 25 && grey(28, 15) > 230 && grey(20, 5) == 0);
}

TEST(firmware_letters_stand_on_their_line) {
    Screen s;
    const auto draw = [&s](const std::string& t) {
        std::vector<u32> before, after;
        unsigned w = 0, h = 0;
        s.clear(), s.render_full(before, w, h);
        s.text(100, 100, t, kLabelFace), s.render_full(after, w, h);
        int count = 0, lowest = 0;
        for (std::size_t i = 0; i < after.size(); ++i)
            if (after[i] != before[i]) ++count, lowest = static_cast<int>(i / w);
        return std::pair(count, lowest);
    };
    CHECK(draw("H").first > 60 && draw("H").second == 99 && draw("p").second > 100);
    CHECK(draw(" \n\xFF").first == 0);  // unknown characters count nothing
    CHECK(kLabelFace.width("ab\x01") == kLabelFace.width("a") + kLabelFace.width("b") && kSmallFace.width("M") > kSmallFace.width("i"));
}

TEST(firmware_screen_is_a_terminal) {
    Screen s;
    const auto put = [&s](const std::string& t) { for (char c : t) s.put(static_cast<u8>(c)); };
    const auto line = [&s](int l) {
        std::string t;
        for (int c = 0; c < Screen::kColumns; ++c) t += s.character(c, l);
        return t.substr(0, t.find_last_not_of(' ') + 1);
    };
    s.open_window();
    put("one\r\ntwo\x1B[5;10Hthree\x1B[A\x1B[2Dup\x1B[7m!\x1B[0m");
    CHECK(line(0) == "one" && line(1) == "two" && line(4) == "         three" && line(3) == "            up!");
    put("\x1B[5;12H\x1B[K\x1B[2;1H\x1B[33h\x1B[25l");
    CHECK(line(4) == "         th" && line(1) == "two");
    put("\x1B[2J\x1B[H" + std::string(Screen::kColumns, 'x') + "y\b \bz");
    CHECK(line(0) == std::string(Screen::kColumns, 'x') && line(1) == "z" && line(4).empty());
    for (int i = 0; i < Screen::kLines + 5; ++i) put("\r\n" + std::to_string(i));
    CHECK(line(Screen::kLines - 1) == std::to_string(Screen::kLines + 4) && line(0) == "5");
    put(std::string(Screen::kColumns + 1, 'w'));  // over the last corner
    CHECK(line(Screen::kLines - 1).find_first_not_of('w') == std::string::npos);
    // Any bytes at all; the picture changes with what is written.
    u32 r = 1;
    for (int i = 0; i < 20000; ++i) r = r * 1664525u + 1013904223u, s.put(i % 5 ? static_cast<u8>("\x1B[;0123456789ABCDHJKmhl"[(r >> 20) % 23]) : static_cast<u8>(r >> 24));
    std::vector<u32> before, after;
    unsigned w = 0, h = 0;
    put("\x1B[0m\x1B[2J");
    const u64 version = s.display_version();
    CHECK(s.render(before, w, h) && w == 1280 && h == 1024 && before.size() == 1280u * 1024u);
    put("A");
    CHECK(s.render(after, w, h) && before != after && s.display_version() != version);
}

TEST(firmware_menu_on_the_screen) {
    TestIndy m(32, true);
    m.indy->run(1000000);
    CHECK(m.screen() != nullptr);
    m.press("\x1B");
    m.indy->run(1000000);
    m.send({0xE0, 0x72, 0xE0, 0xF0, 0x72, 0xE0, 0x72, 0xE0, 0xF0, 0x72});  // down, twice
    m.press("\r");
    CHECK(m.shows(">> "));
    m.press("printenv\r");
    CHECK(m.shows("console=g") && m.shows("ConsoleOut=video()") && m.shows("gfx=alive"));
    CHECK(m.out.empty());  // nothing on the serial port
    // A program writes to the screen and reads the keyboard.
    m.press("boot dksc(0,1,8)prog\r");
    CHECK(m.shows("dksc(0,1,0)/dir/link10.0.2.15"));
    m.press("K");
    CHECK(m.shows("Kback"));
    // Back to the menu, and there with the mouse: restart, which leads to the menu again, then switch off.
    m.press("exit\r");
    m.indy->run(2000000);
    int x = 0, y = 0;
    CHECK(m.screen() && m.screen()->cursor_position(x, y));
    m.click(300, 280 + 3 * 82 + 31);
    m.indy->run(400000000);  // (longer than the wait before the system starts)
    CHECK(m.screen() && m.screen()->cursor_position(x, y) && !m.indy->powered_off());
    m.click(20, 20);
    CHECK(!m.indy->powered_off());
    m.click(300, 280 + 4 * 82 + 31);
    CHECK(m.indy->powered_off());
}

TEST(firmware_leaves_the_screen_to_the_system) {
    TestIndy m(32, true);
    m.indy->run(1000000);
    const u64 version = m.indy->graphics()->display_version();
    CHECK(m.screen() != nullptr);
    m.indy->run(2000000);
    CHECK(m.screen() != nullptr);
    // DCBMODE and DCBDATA: a register of the VC2.
    m.indy->bus().write<u32>(0x1F0F0000 + 0x238, 0x101);
    m.indy->bus().write<u32>(0x1F0F0000 + 0x240, 0x12345678);
    m.indy->run(100000);
    CHECK(m.screen() == nullptr && m.indy->graphics() != nullptr && m.indy->graphics()->display_version() != version);
    m.indy->reset();
    m.indy->run(1000000);
    CHECK(m.screen() != nullptr);
}

// The system starts by itself: until then the mouse works, and then the pointer is gone.
TEST(firmware_takes_the_pointer_away_at_the_start) {
    Bytes image = disk(elf(0x88300000, {as::BEQ(0, 0, -1), as::NOP}));
    be32(image, 504, get32(image, 504) + get32(image, 72));
    chars(image, 72, "sash");
    be32(image, 504, get32(image, 504) - get32(image, 72));
    TestIndy m(32, true, image);
    int x = 0, y = 0;
    m.indy->run(1000000);
    CHECK(m.screen() && m.screen()->cursor_position(x, y));
    m.indy->run(250000000);
    CHECK(m.screen() && !m.screen()->cursor_position(x, y));
}

TEST(firmware_labels_a_new_disk) {
    CHECK(new_volume_header(100u << 20).empty());
    for (const u64 size : {u64{300} << 20, u64{4} << 30, u64{3000} << 30}) {
        const Bytes b = new_volume_header(size);
        VolumeHeader h;
        CHECK(b.size() == kBlock && read_volume_header(over(b), h) && h.partitions.size() == 16 && h.programs.size() == 1);
        if (h.partitions.size() != 16) continue;
        const auto &root = h.partitions[0], &swap = h.partitions[1], &header = h.partitions[8], &whole = h.partitions[10];
        CHECK(header.offset == 0 && swap.offset == header.size && root.offset == swap.offset + swap.size);
        CHECK(root.offset + root.size == whole.size && whole.offset == 0 && whole.size <= size && root.size > swap.size);
        CHECK(swap.size >= 64u << 20);
    }
}

// The standard settings are among a program's arguments, besides the settings it gets.
TEST(firmware_passes_the_settings_as_arguments) {
    TestIndy m;
    CHECK(m.until("(press Esc"));
    m.type("\x1B");
    CHECK(m.until(">> "));
    m.type("setenv OSLoadOptions inst\r");
    CHECK(m.until(">> "));
    const auto count = [&](const std::string& what) {
        std::string top;
        for (u32 at = 0x0A000000 - 0x10000; at < 0x0A000000; at += 4096) top.append(reinterpret_cast<const char*>(m.indy->bus().host_read_ptr(at)), 4096);
        int n = 0;
        for (std::size_t at = 0; (at = top.find(what + std::string(1, '\0'), at)) != std::string::npos; ++at) ++n;
        return n;
    };
    m.type("boot dksc(0,1,8)prog\r");
    CHECK(m.until("hello") && count("OSLoadOptions=inst") == 2 && count("OSLoader=sash") == 2);
    m.type("K");
    CHECK(m.until(">> "));
    m.type("boot dksc(0,1,8)prog OSLoadOptions=mini\r");  // one that is given stays
    CHECK(m.until("hello") && count("OSLoadOptions=inst") == 1 && count("OSLoadOptions=mini") == 1);
}

TEST(firmware_installs_from_cd) {
    Bytes cd = disk();
    chars(cd, 72, "sashARCS");  // the program that writes "hello"
    be32(cd, 504, 0);
    u32 sum = 0;
    for (unsigned i = 0; i < kBlock; i += 4) sum += get32(cd, i);
    be32(cd, 504, 0u - sum);
    const auto start = [](TestIndy& m) {
        CHECK(m.until("(press Esc"));
        m.type("\x1B");
        CHECK(m.until(">> "));
        m.type("install\r");
    };
    const auto first_block = [](const TestIndy& m) {
        Bytes b(kBlock);
        std::ifstream(m.path, std::ios::binary).read(reinterpret_cast<char*>(b.data()), kBlock);
        return b;
    };
    {
        TestIndy m;
        start(m);
        CHECK(m.until("no CD") && m.until(">> "));
    }
    // A disk with something unknown on it stays as it is.
    Bytes foreign(1u << 20);
    foreign[0x10438] = 0x53;
    {
        TestIndy m(32, false, foreign, cd, 300u << 20);
        start(m);
        CHECK(m.until("neither empty nor") && m.until(">> ") && first_block(m) == Bytes(kBlock));
    }
    // An empty one gets its label, an IRIX disk keeps the one it has; then the CD's program runs.
    for (const bool empty : {true, false}) {
        const Bytes image = empty ? Bytes(kBlock) : disk();
        TestIndy m(32, false, image, cd, empty ? 300u << 20 : 0);
        start(m);
        CHECK(m.until("hello"));
        if (!empty) m.type("K");
        CHECK(m.until("back") && m.until(">> "));
        const Bytes b = first_block(m);
        CHECK(b == (empty ? new_volume_header(300u << 20) : Bytes(image.begin(), image.begin() + kBlock)));
        m.type("printenv tapedevice\r");
        CHECK(m.until("=scsi(0)cdrom(4)rdisk(0)partition(8)"));
        m.type("boot dksc(0,4,8)(sashARCS)\r");
        CHECK(m.until("hello"));
    }
}

TEST(firmware_installs_from_the_network) {
    namespace fs = std::filesystem;
    // Three folders: two with the tools ("sa" with the program that writes "hello"), one of them further down.
    const fs::path top = fs::temp_directory_path() / ("vb_firmware_net" + std::to_string(std::random_device{}()));
    const Bytes program = loader();
    Bytes archive(3 * kBlock + program.size());
    be32(archive, 0, 0xACED1234);
    chars(archive, 32, "sashARCS"), be32(archive, 48, 3), be32(archive, 52, static_cast<u32>(program.size()));
    chars(archive, 56, "mr"), be32(archive, 72, 1), be32(archive, 76, 700);
    chars(archive, 80, "damaged"), be32(archive, 96, 0x7FFFFFFF), be32(archive, 100, 0xFFFFFFFF);
    copy(archive, 3 * kBlock, program);
    chars(archive, kBlock, "miniroot");
    const auto store = [](const fs::path& path, const Bytes& b) {
        fs::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };
    store(top / "one" / "disc" / "dist" / "sa", archive);
    store(top / "two" / "sa", archive);
    store(top / "three" / "dist" / "eoe", archive);
    store(top / "one" / "prog", program);
    {
        const auto file = File([&](u64 at, u8* out, std::size_t n) { return over(archive)(at, out, n); }, archive.size(), {{0, 0, archive.size()}});
        File f;
        Bytes got;
        CHECK(find_in_archive(file, "mr", f) && f.size() == 700 && f.read_all(got) && std::memcmp(got.data(), "miniroot", 8) == 0);
        CHECK(!find_in_archive(file, "none", f) && !find_in_archive(file, "damaged", f) && !find_in_archive(File(Bytes(kBlock)), "mr", f));
    }
    {
        TestIndy m(32, false, Bytes(kBlock), {}, 300u << 20, top.string());
        CHECK(m.until("(press Esc"));
        m.type("\x1B");
        CHECK(m.until(">> "));
        m.type("install\r");
        CHECK(m.until("1  /two\r\n") && m.until("2  /one/disc/dist\r\n") && m.until(">> ") && m.seen.find("three") == std::string::npos);
        m.type("install 3\r");
        CHECK(m.until("from what?") && m.until(">> "));
        m.type("install 2\r");
        CHECK(m.until("hello") && m.until(">> "));
        m.type("printenv tapedevice\r");
        CHECK(m.until("=network(0)bootp()10.0.2.2:/one/disc/dist/sa\r\n") && m.until(">> "));
        m.type("boot bootp()10.0.2.2:/one/prog\r");
        CHECK(m.until("hello") && m.until(">> "));
        for (const char* path : {"bootp()10.0.2.3:/one/prog", "bootp()/one/none", "bootp()/one/disc/dist/sa(none)", "bootp()/../secret"}) {
            m.type(std::string("boot ") + path + "\r");
            CHECK(m.until("Cannot start") && m.until(">> "));
        }
    }
    {
        // On the screen: choose the second, by way of "Back".
        TestIndy m(32, true, disk(), {}, 0, top.string());
        m.indy->run(1000000);
        m.press("\x1B");
        m.indy->run(1000000);
        m.press("23");  // Install System, Back
        m.indy->run(1000000);
        m.press("2");
        m.indy->run(1000000);
        CHECK(m.screen() != nullptr);
        m.click(800, 280 + 82 + 31);  // (these are wider)
        CHECK(m.shows("hello"));
    }
    std::error_code ec;
    fs::remove_all(top, ec);
}

TEST(firmware_shows_the_configuration) {
    TestIndy m;
    CHECK(m.until("SGI Indy: R4400SC, 100 MHz  |  No graphics  |  32 MB RAM\r\n"));
}

// More memory than KSEG0 reaches, a second SCSI bus, and the settings in an EEPROM.
TEST(firmware_starts_an_indigo2) {
    TestIndy m(384, false, disk(), {}, 0, "", ip22::Board::Indigo2);
    CHECK(m.until("SGI Indigo2: R4400SC, 100 MHz  |  No graphics  |  384 MB RAM\r\n"));
    CHECK(m.until(">> "));
    const auto& bus = m.indy->bus();
    CHECK(bus.host_read_ptr(0x17FFF000) && !bus.host_read_ptr(0x18000000) && bus.host_read_ptr(0x20000000) && bus.host_read_ptr(0x27FFF000));
    m.type("setenv volume 33\r");
    CHECK(m.until(">> "));
    const std::vector<u8> settings = m.indy->nvram_image();
    CHECK(settings[232] == '3' && settings[233] == '3');
    m.type("init\r");
    CHECK(m.until(">> ", 6));
    m.type("printenv volume\r");
    CHECK(m.until("volume=33"));
}

// Its interface has 64-bit numbers and addresses.
TEST(firmware_starts_64_bit_programs) {
    for (unsigned ram_mb : {64u, 512u}) {
        TestIndy m(ram_mb, false, disk(loader64("dksc(0,1,0)/unix")), {}, 0, "", ip22::Board::Indigo2R10000);
        CHECK(m.until("SGI Indigo2: R10000, 100 MHz  |  No graphics  |  " + std::to_string(ram_mb) + " MB RAM\r\n"));
        const u8* const block = m.indy->bus().host_read_ptr(0x20001000);
        CHECK(block && block == m.indy->bus().host_read_ptr(0x1000) && std::memcmp(block + 4, "SCRA", 4) == 0);
        m.type("\x1B");
        CHECK(m.until(">> "));
        m.type("boot -f dksc(0,1,8)prog\r");
        CHECK(m.until("hello\r\ndksc(0,1,8)prog2netaddr"));
        CHECK(m.until(">> "));
        m.type("hinv\r");
        CHECK(m.until("R10000"));
        CHECK(m.until(">> "));
    }
}

// ---- The Onyx

namespace {

struct TestOnyx {
    std::string path = (std::filesystem::temp_directory_path() / ("vb_firmware_onyx" + std::to_string(std::random_device{}()) + ".img")).string();
    std::unique_ptr<ip19::Machine> onyx;
    std::string out;
    explicit TestOnyx(ip19::Board board, unsigned processors = 1, bool graphics = false, const Bytes& image = disk(), unsigned ram_mb = 256) {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        ip19::Config c;
        c.board = board, c.processors = processors, c.graphics = graphics, c.ram_mb = ram_mb, c.console = graphics ? 'g' : 'd';
        c.cpu_name = board == ip19::Board::IP25 ? "R10000" : "R4400SC", c.graphics_name = "RE2";
        c.drives.push_back({0, 1, ScsiDisk::Kind::Disk, path});
        onyx = std::make_unique<ip19::Machine>(c);
        onyx->set_serial_output([this](unsigned channel, u8 b) {
            if (channel == 1) out.push_back(static_cast<char>(b));
        });
        onyx->reset();
    }
    ~TestOnyx() {
        onyx.reset();
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    void run(double seconds) { onyx->run(static_cast<u64>(seconds * onyx->cycles_per_second())); }
    // Runs until the output since the last call has `text`, at most `seconds` of its time.
    bool until(const std::string& text, double seconds = 3) {
        for (int i = 0; i < seconds * 500; ++i) {
            run(0.002);
            if (const auto at = out.find(text); at != std::string::npos) return out.erase(0, at + text.size()), true;
        }
        std::fprintf(stderr, "  \"%s\" did not come, but \"%s\"\n", text.c_str(), out.c_str());
        return false;
    }
    void type(const std::string& s) {
        for (char c : s) onyx->serial_input(1, static_cast<u8>(c));
    }
    void press(std::initializer_list<u8> keys) {
        for (u8 k : keys) onyx->keyboard().key(k, true), onyx->keyboard().key(k, false);
    }
    const Screen* screen() { return dynamic_cast<const Screen*>(onyx->graphics()); }
    bool shows(const std::string& text) {
        for (int i = 0; i < 1500; ++i) {
            run(0.002);
            std::string all;
            if (const Screen* s = screen())
                for (int l = 0; l < Screen::kLines; ++l, all += '\n')
                    for (int c = 0; c < Screen::kColumns; ++c) all += s->character(c, l);
            if (all.find(text) != std::string::npos) return true;
        }
        std::fprintf(stderr, "  the screen does not show \"%s\"\n", text.c_str());
        return false;
    }
    u32 word(u32 at) const { return onyx->ram_word(at); }
    // As a program does that has the memory to itself.
    void store(u32 at, u32 v) {
        u8* const p = const_cast<u8*>(onyx->ram().data()) + at;
        for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<u8>(v >> (24 - 8 * i));
    }
};

// An ELF file with 64-bit addresses, as IRIX 6.5's kernel is, that leaves a mark in memory and returns.
Bytes kernel64() {
    constexpr u64 kBase = 0xA800000000010000;
    Bytes f(0x100);
    chars(f, 0, "\x7F" "ELF");
    f[4] = 2, f[5] = 2;
    be16(f, 16, 2), be16(f, 18, 8), be64(f, 24, kBase), be64(f, 32, 64), be16(f, 54, 56), be16(f, 56, 1);
    be32(f, 64, 1), be64(f, 72, 0x80), be64(f, 80, kBase), be64(f, 96, 0x40), be64(f, 104, 0x1000);
    const u32 code[] = {as::LUI(as::t0, 0xA001), as::ORI(as::t1, 0, 0x64), as::SW(as::t1, 0x800, as::t0), as::JR(as::ra), as::NOP};
    for (std::size_t i = 0; i < std::size(code); ++i) be32(f, 0x80 + i * 4, code[i]);
    return f;
}

}  // namespace

TEST(firmware_starts_an_onyx) {
    {
        TestOnyx m(ip19::Board::IP19, 2);
        CHECK(m.until("SGI Onyx: 2 x R4400SC, 150 MHz  |  No graphics  |  256 MB RAM\r\n"));
        m.type("\x1B");
        CHECK(m.until(">> "));
        m.type("hinv\r");
        CHECK(m.until("R4400, 150 MHz") && m.until("R4400, 150 MHz") && m.until(">> "));
        m.type("boot -f dksc(0,1,8)prog\r");
        CHECK(m.until("hello\r\ndksc(0,1,0)/dir/link10.0.2.15"));
        m.type("k");
        CHECK(m.until("kback\r\n") && m.until(">> "));
        m.type("off\r");
        m.run(0.01);
        CHECK(m.onyx->powered_off());
    }
    TestOnyx m(ip19::Board::IP25, 1, false, disk(loader64("dksc(0,1,0)/unix")));
    CHECK(m.until("SGI Onyx: R10000, 195 MHz  |  No graphics  |  256 MB RAM\r\n"));
    m.type("\x1B");
    CHECK(m.until(">> "));
    m.type("boot -f dksc(0,1,8)prog\r");
    CHECK(m.until("hello\r\ndksc(0,1,8)prog2netaddr") && m.until(">> "));
}

// IRIX 6.5's kernel for the R4400 board has 64 bits, the PROM 32: the kernel sees that by the tables of calls in memory.
TEST(firmware_starts_a_64_bit_kernel_through_32_bit_calls) {
    TestOnyx m(ip19::Board::IP19, 1, false, disk(kernel64()));
    CHECK(m.until("(press Esc"));
    m.type("\x1B");
    CHECK(m.until(">> "));
    CHECK_EQ(m.word(0x1000), 0x53435241u);
    CHECK_EQ(m.word(0x1800) >> 16, 0xBFC0u);
    CHECK_EQ(m.word(0x1804) >> 16, 0xBFC0u);
    m.type("boot -f dksc(0,1,8)prog\r");
    CHECK(m.until(">> "));
    CHECK_EQ(m.word(0x10800), 0x64u);
    TestOnyx r10000(ip19::Board::IP25);
    CHECK(r10000.until("(press Esc"));
    CHECK_EQ(r10000.word(0x1800), 0xFFFFFFFFu);
    CHECK_EQ(r10000.word(0x1804) >> 16, 0xBFC0u);
}

// What IRIX takes from memory instead of looking for it.
TEST(firmware_describes_the_onyx_boards) {
    for (const auto board : {ip19::Board::IP19, ip19::Board::IP25}) {
        const bool r10000 = board == ip19::Board::IP25;
        TestOnyx m(board, 2, true);
        CHECK_EQ(m.word(0x400), 0x58464552u);
        CHECK_EQ(m.word(0x410), 4u);
        const auto slot = [](unsigned n) { return 0x2000 + n * 108; };
        CHECK_EQ(m.word(slot(0) + 100), 0u);
        CHECK_EQ(m.word(slot(0) + 104) >> 16, 0xFF00u);
        CHECK_EQ(m.word(slot(1) + 100) >> 24, r10000 ? 0x13u : 0x11u);
        CHECK_EQ(m.word(slot(1) + 8), 0x00010100u);
        CHECK_EQ(m.word(slot(1) + 12), r10000 ? 0x00611406u : 0x004B140Du);
        CHECK_EQ(m.word(slot(1) + 28) >> 24, 1u);   // the second's number
        CHECK_EQ(m.word(slot(1) + 40), 0x000000FFu);  // there is no third
        CHECK_EQ(m.word(slot(1) + 44) >> 24, 0xFFu);
        CHECK_EQ(m.word(slot(2) + 100), 0x31100131u);
        CHECK_EQ(m.word(slot(2) + 4), 0x02010100u);
        CHECK_EQ(m.word(slot(2) + 8), 0x00010102u);
        CHECK_EQ(m.word(slot(2) + 12), 0x80000u);  // the second pair, from 128 MB on
        CHECK_EQ(m.word(slot(2) + 24 + 4), 0x02010700u);
        CHECK_EQ(m.word(slot(2) + 48 + 8), 0x01010102u);
        CHECK_EQ(m.word(slot(3) + 12 + 4), 0x010E000Eu);
        CHECK_EQ(m.word(slot(3) + 36 + 4), 0x010F000Fu);  // the VME bus beside the graphics
        CHECK_EQ(m.word(slot(3) + 36 + 8) >> 16, 0x0011u);
        CHECK_EQ(m.word(slot(3) + 72 + 4), 0x010F000Fu);
        CHECK_EQ(m.word(slot(3) + 72 + 8) >> 16, 0x0020u);
        CHECK_EQ(m.word(slot(3) + 96) >> 24, 1u);
        CHECK_EQ(m.word(0x26C0), 0xDEADBABEu);
        CHECK_EQ(m.word(0x26D0), 0x100000u);
        CHECK_EQ(m.word(0x26DC), 0x53303030u);
        CHECK_EQ(m.word(0x3040), 0xBADDEED2u);
        CHECK_EQ(m.word(0x3048), r10000 ? 0x05010003u : 0x05010001u);
        CHECK_EQ(m.word(0x3080), 0u);
    }
}

// Programs run although memory lies behind the PROM and the I/O.
TEST(firmware_starts_an_onyx_with_1_gb) {
    TestOnyx m(ip19::Board::IP19, 1, false, disk(), 1024);
    CHECK(m.until("1024 MB RAM\r\n"));
    m.type("\x1B");
    CHECK(m.until(">> "));
    m.type("boot -f dksc(0,1,8)prog\r");
    CHECK(m.until("hello\r\n"));
    const u32 memory = 0x2000 + 2 * 108;
    CHECK_EQ(m.word(memory + 4), 0x02010300u);  // two pairs of 256 MB
    CHECK_EQ(m.word(memory + 12), 0x200000u);
    CHECK_EQ(m.word(memory + 24 + 4), 0x02010700u);
    CHECK_EQ(m.word(0x26D0), 0x400000u);
}

// The others wait until they are given something to do, and then again.
TEST(firmware_keeps_the_other_processors_waiting) {
    for (const auto board : {ip19::Board::IP19, ip19::Board::IP25}) {
        TestOnyx m(board, 4);
        CHECK(m.until("(press Esc"));
        const u32 code[] = {as::SW(as::sp, 4, as::a0), as::LW(as::t0, 0, as::a0), as::ADDIU(as::t0, as::t0, 1), as::JR(as::ra), as::SW(as::t0, 0, as::a0)};
        for (u32 i = 0; i < std::size(code); ++i) m.store(0x10000 + i * 4, code[i]);
        for (unsigned round = 1; round <= 2; ++round) {
            for (unsigned n = 1; n < 4; ++n) {
                const u32 block = 0x3000 + n * 64;
                m.store(block + 44, 0xA0020000 + n * 16), m.store(block + 56, 0xFFFFFFFF), m.store(block + 60, 0xA0030000 + n);
                m.store(block + 12, 0xA0010000);
            }
            m.run(0.01);
            for (unsigned n = 1; n < 4; ++n) {
                CHECK_EQ(m.word(0x3000 + n * 64 + 12), 0u);
                CHECK_EQ(m.word(0x20000 + n * 16), round);
                CHECK_EQ(m.word(0x20004 + n * 16), 0xA0030000 + n);
            }
        }
        m.type("\x1B");  // which did not disturb the first
        CHECK(m.until(">> "));
    }
}

TEST(firmware_menu_on_the_onyx) {
    TestOnyx m(ip19::Board::IP19, 1, true);
    m.run(0.01);
    CHECK(m.screen() != nullptr);
    m.press({6});  // Esc
    m.run(0.2);
    m.press({14});  // 3: the monitor
    CHECK(m.shows("Command monitor"));
    // "ls dksc(0,1,8)", with the shift key
    auto& keys = m.onyx->keyboard();
    m.press({41, 11, 82, 17, 34, 11, 27});
    keys.key(5, true), m.press({38}), keys.key(5, false);
    m.press({45, 44, 7, 44, 37});
    keys.key(4, true), m.press({45}), keys.key(4, false);
    m.press({50});
    CHECK(m.shows("\nprog"));
    m.press({16, 20, 39, 24, 50});  // exit
    m.run(0.5);
    // Switch off, with the mouse.
    const Screen* const s = m.screen();
    CHECK(s != nullptr);
    if (!s) return;
    m.onyx->mouse_motion(300 - s->pointer_x(), s->pointer_y() - (280 + 4 * 82 + 31), 0);
    m.run(0.2);
    m.onyx->mouse_motion(0, 0, 1);
    m.run(0.1);
    CHECK(m.onyx->powered_off());
    CHECK(m.out.empty());
}

// A kernel finds the graphics board running, and the PROM's picture stays until its own graphics start.
TEST(firmware_hands_over_a_running_onyx_board) {
    TestOnyx m(ip19::Board::IP19, 2, true);
    m.run(0.01);
    // The second processor sends a command with words of 5 and reads the board's answer.
    auto command = [&m, at = 0x10000u](u32 cmd, unsigned words) mutable {
        at += 0x1000;  // (code changed from here would go unnoticed)
        std::vector<u32> code = {as::LUI(as::t0, 0xB830), as::ORI(as::t2, as::t0, cmd << 5), as::ORI(as::t1, 0, 5), as::SW(as::t1, 0, as::t2)};
        for (unsigned n = 1; n < words; ++n) code.push_back(as::SW(as::t1, 0, as::t0));
        code.insert(code.end(), {as::SW(as::t1, 0xFF << 5, as::t0), as::LUI(as::t0, 0xB00E), as::ORI(as::t0, as::t0, 0x9000), as::LW(as::t1, 0, as::t0),
                                 as::JR(as::ra), as::SW(as::t1, 0, as::a0)});
        for (u32 i = 0; i < code.size(); ++i) m.store(at + i * 4, code[i]);
        m.store(0x3040 + 44, 0xA0020000), m.store(0x3040 + 12, 0xA0000000 + at);
        m.run(0.001);
        CHECK_EQ(m.word(0x3040 + 12), 0u);
    };
    command(0x308, 4);
    CHECK_EQ(m.word(0x20000), 5u);
    command(0x306, 6);
    CHECK(m.screen() != nullptr);
    command(0x307, 1);  // the kernel's first message: from here on the board has the picture
    CHECK(m.onyx->graphics() != nullptr && m.screen() == nullptr);
    command(0x320, 7);
    CHECK(m.onyx->graphics() != nullptr && m.screen() == nullptr);
}

TEST(firmware_keeps_the_onyx_settings) {
    TestOnyx m(ip19::Board::IP19);
    CHECK(m.until("(press Esc"));
    m.type("\x1B");
    CHECK(m.until(">> "));
    m.type("setenv netaddr 10.0.2.77\r");
    CHECK(m.until(">> "));
    m.type("setenv eaddr 08:00:69:00:00:01\r");
    CHECK(m.until("cannot be changed") && m.until(">> "));
    const std::vector<u8> settings = m.onyx->nvram_image();
    CHECK(settings[221] == 10 && settings[222] == 0 && settings[223] == 2 && settings[224] == 77);
    // The checksums are right: the machine changes the console only in valid settings.
    ip19::Config c;
    c.nvram = settings, c.console = 'g';
    CHECK_EQ(ip19::Machine(c).nvram_image()[2], 'g');
    m.type("init\r");
    CHECK(m.until(">> ", 6));
    m.type("printenv netaddr\r");
    CHECK(m.until("netaddr=10.0.2.77"));
    m.type("printenv eaddr\r");
    CHECK(m.until("eaddr=08:00:69:06:19:01"));
}

// The calls of machines older than ARCS, as IRIX's loader and kernel make them.
TEST(firmware_starts_an_indigo_r3000) {
    constexpr u32 kBase = 0x80300000, kResults = 0x100000;
    std::vector<u32> c{as::ADDU(as::s0, as::ra, 0), as::LUI(as::s1, 0xA010), as::LW(as::t0, 0, as::a1), as::NOP, as::SW(as::a0, 0, as::s1), as::SW(as::t0, 4, as::s1)};
    const auto old_call = [&c](unsigned number, s32 result_at) {
        c.insert(c.end(), {as::LUI(as::t9, 0xBFC0), as::ORI(as::t9, as::t9, number * 8), JALR(as::t9), as::NOP, as::SW(as::v0, result_at, as::s1)});
    };
    c.push_back(as::ADDIU(as::a0, as::s1, 0x10));  // the Ethernet address
    old_call(53, 8);
    c.insert(c.end(), {as::ADDIU(as::a0, as::s1, 0x100), as::ADDIU(as::a1, 0, 14 * 28)});  // the table of settings
    old_call(58, 12);
    c.insert(c.end(), {as::JR(as::s0), as::NOP});
    const Bytes asks = elf(kBase, c), restarts = elf(kBase, {as::LUI(as::t9, 0xBFC0), as::ORI(as::t9, as::t9, 3 * 8), as::JR(as::t9), as::NOP});
    Bytes b(1u << 20);
    be32(b, 0, 0x0BE5A941);
    chars(b, 72, "sash"), be32(b, 80, 10), be32(b, 84, static_cast<u32>(asks.size()));
    chars(b, 88, "again"), be32(b, 96, 20), be32(b, 100, static_cast<u32>(restarts.size()));
    be32(b, 312 + 8 * 12, 256), be32(b, 312 + 10 * 12, static_cast<u32>(b.size() / kBlock)), be32(b, 320 + 10 * 12, 6);
    u32 sum = 0;
    for (unsigned i = 0; i < kBlock; i += 4) sum += get32(b, i);
    be32(b, 504, 0u - sum);
    copy(b, 10 * kBlock, asks), copy(b, 20 * kBlock, restarts);

    const std::string path = (std::filesystem::temp_directory_path() / ("vb_indigo_test" + std::to_string(std::random_device{}()) + ".img")).string();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    {
        ip12::Config config;
        config.ram_mb = 8, config.graphics = ip12::Config::Graphics::None, config.disk_image = path, config.cpu_name = "R3000A";
        ip12::Indigo m(config);
        std::string out;
        m.set_serial_output([&out](unsigned, u8 byte) { out.push_back(static_cast<char>(byte)); });
        m.use_builtin_prom();
        m.reset();
        const auto until = [&](const std::string& text) {
            for (unsigned i = 0; i < 500; ++i) {
                m.run(330000);
                if (const auto at = out.find(text); at != std::string::npos) return out.erase(0, at + text.size()), true;
            }
            std::fprintf(stderr, "  \"%s\" did not come, but \"%s\"\n", text.c_str(), out.c_str());
            return false;
        };
        const auto type = [&m](const std::string& s) {
            for (char ch : s) m.serial_input(1, static_cast<u8>(ch));
        };
        // It starts by itself, returns, and the monitor comes.
        CHECK(until("R3000A, 33 MHz") && until(">> "));
        const u8* const r = m.bus().host_read_ptr(kResults);
        const auto word = [&r](unsigned at) { return u32{r[at]} << 24 | u32{r[at + 1]} << 16 | u32{r[at + 2]} << 8 | r[at + 3]; };
        CHECK_EQ(word(0), 2u);
        CHECK(std::string(reinterpret_cast<const char*>(m.bus().host_read_ptr(word(4) & 0x1FFFFFFF))) == std::string("dksc(0,1,8)sash"));
        CHECK(std::memcmp(r + 0x10, "\x08\x00\x69\x0C\x5E\x01\x00", 7) == 0);
        CHECK(std::strcmp(reinterpret_cast<const char*>(r + 0x100), "netaddr") == 0 && word(0x114) == 2 && word(0x118) == 16);
        // The list of devices: the sound alone, of class 10.
        const u32 device = get32(Bytes(m.bus().host_read_ptr(0x408), m.bus().host_read_ptr(0x408) + 4), 0);
        const u8* const d = m.bus().host_read_ptr(device & 0x1FFFFFFF);
        CHECK(d[7] == 10 && d[19] == ip12::Sound::kRevision && get32(Bytes(d, d + 4), 0) == 0);
        // Settings last over a restart by a program; then it starts by itself again.
        type("setenv netaddr 10.0.2.77\rhinv\r");
        CHECK(until("R3000A") && until("32 KB") && until("8 MB") && until(">> "));
        type("boot again\r");
        CHECK(until("built-in PROM") && until("monitor."));
        type("printenv netaddr\r");
        CHECK(until("netaddr=10.0.2.77"));
        type("install\r");
        CHECK(until("There is no CD"));
        type("off\r");
        m.run(10000000);
        CHECK(m.powered_off());
    }
    std::filesystem::remove(path);
}
