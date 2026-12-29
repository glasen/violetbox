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
#include "machine/ip22/indy.h"
#include "mips_asm.h"
#include "test.h"

using namespace sg;
using namespace sg::firmware;
namespace as = sg::test::as;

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

// A disk with the loader "prog" in its volume header, EFS on partition 0 and XFS on 1.
Bytes disk() {
    constexpr unsigned kEfsAt = 256, kXfsAt = 1024;
    const Bytes program = loader(), root = efs(kernel()), second = xfs(false);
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
    std::string path = (std::filesystem::temp_directory_path() / ("sg_firmware_test" + std::to_string(std::random_device{}()) + ".img")).string();
    std::unique_ptr<ip22::Indy> indy;
    std::string out;
    explicit TestIndy(unsigned ram_mb = 32) {
        const Bytes image = disk();
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        ip22::IndyConfig c;
        c.graphics = false, c.ram_mb = ram_mb, c.cpu_hz = 100e6, c.disk_image = path, c.console = 'd';
        indy = std::make_unique<ip22::Indy>(c);
        indy->use_builtin_prom();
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
    m.type("off\r");
    m.indy->run(10000000);
    CHECK(m.indy->powered_off());
}
