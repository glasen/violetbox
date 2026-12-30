// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/volume.h"

#include <algorithm>
#include <cstring>

namespace vb::firmware {

namespace {

u16 be16(const u8* p) { return static_cast<u16>(p[0] << 8 | p[1]); }
u32 be24(const u8* p) { return u32{p[0]} << 16 | u32{p[1]} << 8 | p[2]; }
u32 be32(const u8* p) { return u32{be16(p)} << 16 | be16(p + 2); }
u64 be64(const u8* p) { return u64{be32(p)} << 32 | be32(p + 4); }

constexpr u32 kSector = 512;
constexpr u64 kMostDirectory = 16u << 20;  // more is a damaged one

FileSystem::Kind kind_of(u16 mode) {
    switch (mode & 0xF000) {
        case 0x8000: return FileSystem::Kind::File;
        case 0x4000: return FileSystem::Kind::Directory;
        case 0xA000: return FileSystem::Kind::Link;
        default: return FileSystem::Kind::Other;
    }
}

// ---- EFS ------------------------------------------------------------------

class Efs final : public FileSystem {
public:
    static std::unique_ptr<FileSystem> open(const ReadAt& disk) {
        u8 sb[kSector];
        if (!disk(kSector, sb, sizeof sb)) return nullptr;
        const u32 magic = be32(sb + 28);
        if (magic != 0x072959 && magic != 0x07295A) return nullptr;
        auto fs = std::make_unique<Efs>();
        fs->disk_ = disk;
        fs->first_group_ = be32(sb + 4);
        fs->group_size_ = be32(sb + 8);
        fs->inode_blocks_ = be16(sb + 12);
        if (!fs->inode_blocks_ || !fs->group_size_) return nullptr;
        return fs;
    }

    bool list(const Node& directory, std::vector<DirectoryEntry>& out) const override {
        std::vector<u8> data;
        if (directory.data.size() > kMostDirectory || !directory.data.read_all(data)) return false;
        for (std::size_t at = 0; at + kSector <= data.size(); at += kSector) {
            const u8* const block = &data[at];
            if (be16(block) != 0xBEEF) continue;
            const unsigned slots = block[3];
            for (unsigned i = 0; i < slots && 4 + i < kSector; ++i) {
                const unsigned entry = block[4 + i] * 2u;
                if (!entry || entry + 5 > kSector || entry + 5 + block[entry + 4] > kSector) continue;
                out.push_back({std::string(reinterpret_cast<const char*>(block + entry + 5), block[entry + 4]), be32(block + entry)});
            }
        }
        return true;
    }

protected:
    u64 root() const override { return 2; }

    bool node(u64 inode, Node& out) const override {
        constexpr unsigned kPerBlock = 4, kInodeSize = 128, kDirect = 12;
        const u64 per_group = u64{inode_blocks_} * kPerBlock;
        const u64 block = first_group_ + inode / per_group * group_size_ + inode % per_group / kPerBlock;
        u8 raw[kInodeSize];
        if (!disk_(block * kSector + inode % kPerBlock * kInodeSize, raw, sizeof raw)) return false;
        out.kind = kind_of(be16(raw));
        const u32 size = be32(raw + 8);
        const unsigned count = be16(raw + 28);
        const u8* const table = raw + 32;
        if (out.kind == Kind::Link && !count && size <= kDirect * 8) {
            out.data = File(std::vector<u8>(table, table + size));
            return true;
        }
        std::vector<File::Extent> extents;
        const auto add = [&](const u8* p) { extents.push_back({u64{be24(p + 5)} * kSector, u64{be24(p + 1)} * kSector, u64{p[4]} * kSector}); };
        if (count <= kDirect) {
            for (unsigned i = 0; i < count; ++i) add(table + i * 8);
        } else {
            // The inode's own extents hold the list; the first one's offset says how many there are.
            const unsigned indirect = std::min<unsigned>(be24(table + 5), kDirect);
            std::vector<u8> list;
            for (unsigned i = 0; i < indirect; ++i) {
                const std::size_t at = list.size(), bytes = std::size_t{table[i * 8 + 4]} * kSector;
                list.resize(at + bytes);
                if (!disk_(u64{be24(table + i * 8 + 1)} * kSector, list.data() + at, bytes)) return false;
            }
            if (list.size() < std::size_t{count} * 8) return false;
            for (unsigned i = 0; i < count; ++i) add(&list[std::size_t{i} * 8]);
        }
        out.data = File(disk_, size, std::move(extents));
        return true;
    }

private:
    ReadAt disk_;
    u32 first_group_ = 0, group_size_ = 0;
    u16 inode_blocks_ = 0;
};

// ---- XFS ------------------------------------------------------------------

// Both forms of directories: version 1 (IRIX 5.3 to 6.4, and 6.5 on older
// file systems) and version 2.
class Xfs final : public FileSystem {
public:
    static std::unique_ptr<FileSystem> open(const ReadAt& disk) {
        u8 sb[kSector];
        if (!disk(0, sb, sizeof sb) || std::memcmp(sb, "XFSB", 4) != 0) return nullptr;
        auto fs = std::make_unique<Xfs>();
        fs->disk_ = disk;
        fs->block_size_ = be32(sb + 4);
        fs->root_ = be64(sb + 56);
        fs->group_blocks_ = be32(sb + 84);
        const u16 version = be16(sb + 100);
        fs->inode_size_ = be16(sb + 104);
        fs->per_block_log_ = sb[123];
        fs->group_log_ = sb[124];
        fs->new_directories_ = (version & 0xF) >= 4 && (version & 0x2000);
        fs->directory_block_ = fs->block_size_ << (fs->new_directories_ ? sb[192] : 0);
        if (fs->block_size_ < 512 || fs->block_size_ > 65536 || fs->inode_size_ < 256 || fs->inode_size_ > 2048 ||
            fs->per_block_log_ > 8 || fs->group_log_ > 32 || fs->directory_block_ > 65536)
            return nullptr;
        return fs;
    }

    bool list(const Node& directory, std::vector<DirectoryEntry>& out) const override {
        std::vector<u8> data;
        const File& f = directory.data;
        if (f.size() > kMostDirectory || !f.read_all(data)) return false;
        if (data.size() < inode_size_ && data.size() % block_size_ != 0) return new_directories_ ? short_new(data, out) : short_old(data, out);
        for (std::size_t at = 0; at + directory_block_ <= data.size(); at += directory_block_)
            new_directories_ ? block_new(&data[at], out) : block_old(&data[at], out);
        return true;
    }

protected:
    u64 root() const override { return root_; }

    bool node(u64 inode, Node& out) const override {
        constexpr unsigned kFork = 100;  // where the data fork starts
        const u64 block = inode >> per_block_log_;
        std::vector<u8> raw(inode_size_);
        if (!disk_(address(block) + (inode & ((1u << per_block_log_) - 1)) * inode_size_, raw.data(), raw.size())) return false;
        if (raw[0] != 'I' || raw[1] != 'N') return false;
        out.kind = kind_of(be16(&raw[2]));
        const u64 size = be64(&raw[56]);
        const u32 count = be32(&raw[76]);
        const unsigned attributes = raw[82] * 8u;
        const std::size_t fork = attributes && kFork + attributes <= raw.size() ? attributes : raw.size() - kFork;
        std::vector<File::Extent> extents;
        switch (raw[5]) {
            case 1:  // the data themselves
                if (size > fork) return false;
                out.data = File(std::vector<u8>(raw.begin() + kFork, raw.begin() + kFork + static_cast<std::ptrdiff_t>(size)));
                return true;
            case 2:
                if (u64{count} * 16 > fork) return false;
                for (u32 i = 0; i < count; ++i) extents.push_back(extent(&raw[kFork + i * 16]));
                break;
            case 3: {  // a tree of them, its root here
                const unsigned most = static_cast<unsigned>((fork - 4) / 16), records = be16(&raw[kFork + 2]);
                if (records > most) return false;
                for (unsigned i = 0; i < records; ++i)
                    if (!tree(be64(&raw[kFork + 4 + most * 8 + i * 8]), be16(&raw[kFork]) - 1u, extents)) return false;
                break;
            }
            default: return out.kind == Kind::Other;
        }
        out.data = File(disk_, size, std::move(extents));
        return true;
    }

private:
    u64 address(u64 fs_block) const {
        return ((fs_block >> group_log_) * group_blocks_ + (fs_block & ((u64{1} << group_log_) - 1))) * block_size_;
    }
    File::Extent extent(const u8* p) const {
        const u64 a = be64(p), b = be64(p + 8);
        const u64 offset = (a & ~(u64{1} << 63)) >> 9, start = (a & 0x1FF) << 43 | b >> 21, count = b & 0x1FFFFF;
        return {offset * block_size_, address(start), count * block_size_};
    }
    bool tree(u64 fs_block, unsigned level, std::vector<File::Extent>& out) const {
        constexpr unsigned kHeader = 24;
        std::vector<u8> b(block_size_);
        if (level > 8 || !disk_(address(fs_block), b.data(), b.size()) || std::memcmp(b.data(), "BMAP", 4) != 0 || be16(&b[4]) != level)
            return false;
        const unsigned most = (block_size_ - kHeader) / 16, records = be16(&b[6]);
        if (records > most) return false;
        for (unsigned i = 0; i < records; ++i) {
            if (level == 0) out.push_back(extent(&b[kHeader + i * 16]));
            else if (!tree(be64(&b[kHeader + most * 8 + i * 8]), level - 1, out)) return false;
        }
        return true;
    }

    static std::string name(const u8* p, unsigned length) { return {reinterpret_cast<const char*>(p), length}; }

    static bool short_old(const std::vector<u8>& d, std::vector<DirectoryEntry>& out) {
        if (d.size() < 9) return false;
        std::size_t at = 9;
        for (unsigned i = 0; i < d[8]; ++i) {
            if (at + 9 > d.size() || at + 9 + d[at + 8] > d.size()) return false;
            out.push_back({name(&d[at] + 9, d[at + 8]), be64(&d[at])});
            at += 9u + d[at + 8];
        }
        return true;
    }
    static bool short_new(const std::vector<u8>& d, std::vector<DirectoryEntry>& out) {
        if (d.size() < 6) return false;
        const unsigned wide = d[1] ? 8 : 4;
        std::size_t at = 2 + wide;
        for (unsigned i = 0; i < d[0]; ++i) {
            if (at + 3 > d.size() || at + 3 + d[at] + wide > d.size()) return false;
            const u8* const number = &d[at] + 3 + d[at];
            out.push_back({name(&d[at] + 3, d[at]), wide == 8 ? be64(number) : be32(number)});
            at += 3u + d[at] + wide;
        }
        return true;
    }
    // (Blocks that only index the others are passed over.)
    void block_old(const u8* b, std::vector<DirectoryEntry>& out) const {
        if (be16(b + 8) != 0xFEEB) return;
        const unsigned count = be16(b + 12);
        for (unsigned i = 0; i < count && 32 + (i + 1) * 8 <= block_size_; ++i) {
            const u8* const e = b + 32 + i * 8;
            const unsigned at = be16(e + 4), length = e[6];
            if (at + 8 + length <= block_size_) out.push_back({name(b + at + 8, length), be64(b + at)});
        }
    }
    void block_new(const u8* b, std::vector<DirectoryEntry>& out) const {
        const bool alone = std::memcmp(b, "XD2B", 4) == 0;  // its index is at its end
        if (!alone && std::memcmp(b, "XD2D", 4) != 0) return;
        std::size_t end = directory_block_;
        if (alone) {
            const u64 index = 8 + u64{be32(b + directory_block_ - 8)} * 8;
            if (index > end) return;
            end -= static_cast<std::size_t>(index);
        }
        for (std::size_t at = 16; at + 12 <= end;) {
            if (be16(b + at) == 0xFFFF) {  // unused
                const unsigned length = be16(b + at + 2);
                if (!length) return;
                at += length;
                continue;
            }
            const unsigned length = b[at + 8];
            if (at + 9 + length > end) return;
            out.push_back({name(b + at + 9, length), be64(b + at)});
            at += (9u + length + 2u + 7u) & ~7u;
        }
    }

    ReadAt disk_;
    u64 root_ = 0;
    u32 block_size_ = 0, group_blocks_ = 0, directory_block_ = 0;
    u16 inode_size_ = 0;
    unsigned per_block_log_ = 0, group_log_ = 0;
    bool new_directories_ = false;
};

}  // namespace

bool read_volume_header(const ReadAt& disk, VolumeHeader& out) {
    constexpr unsigned kPrograms = 15, kPartitions = 16;
    u8 b[kSector];
    if (!disk(0, b, sizeof b) || be32(b) != 0x0BE5A941) return false;
    u32 sum = 0;
    for (unsigned i = 0; i < kSector; i += 4) sum += be32(b + i);
    if (sum) return false;
    out = {};
    for (unsigned i = 0; i < kPrograms; ++i) {
        const u8* const p = b + 72 + i * 16;
        const std::string name(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), 8));
        if (!name.empty()) out.programs.push_back({name, u64{be32(p + 8)} * kSector, be32(p + 12)});
    }
    for (unsigned i = 0; i < kPartitions; ++i) {
        const u8* const p = b + 312 + i * 12;
        out.partitions.push_back({u64{be32(p + 4)} * kSector, u64{be32(p)} * kSector});
    }
    return true;
}

bool File::read(u64 offset, u8* out, std::size_t size, std::size_t& got) const {
    got = offset >= size_ ? 0 : static_cast<std::size_t>(std::min<u64>(size, size_ - offset));
    if (!got) return true;
    if (!contents_.empty()) {
        std::memcpy(out, contents_.data() + offset, got);
        return true;
    }
    std::memset(out, 0, got);
    const u64 end = offset + got;
    for (const Extent& e : extents_) {
        const u64 from = std::max(offset, e.file_offset), to = std::min(end, e.file_offset + e.size);
        if (from < to && !disk_(e.disk_offset + (from - e.file_offset), out + (from - offset), static_cast<std::size_t>(to - from))) return false;
    }
    return true;
}

bool File::read_all(std::vector<u8>& out) const {
    out.resize(static_cast<std::size_t>(size_));
    std::size_t got = 0;
    return read(0, out.data(), out.size(), got);
}

bool FileSystem::find(const std::string& path, Node& out) const {
    std::vector<std::string> names, trail;  // still to go, and where we are
    const auto split = [](const std::string& p) {
        std::vector<std::string> parts;
        for (std::size_t at = 0; at < p.size();) {
            const std::size_t end = std::min(p.find('/', at), p.size());
            if (end > at) parts.push_back(p.substr(at, end - at));
            at = end + 1;
        }
        return parts;
    };
    names = split(path);
    std::vector<u64> inodes{root()};
    if (!node(inodes.back(), out)) return false;
    for (unsigned links = 0; !names.empty();) {
        const std::string name = names.front();
        names.erase(names.begin());
        if (name == ".") continue;
        if (name == "..") {
            if (inodes.size() > 1) inodes.pop_back();
            if (!node(inodes.back(), out)) return false;
            continue;
        }
        std::vector<DirectoryEntry> entries;
        if (out.kind != Kind::Directory || !list(out, entries)) return false;
        const auto e = std::find_if(entries.begin(), entries.end(), [&](const DirectoryEntry& d) { return d.name == name; });
        if (e == entries.end() || !node(e->inode, out)) return false;
        if (out.kind != Kind::Link) {
            inodes.push_back(e->inode);
            continue;
        }
        std::vector<u8> target;
        if (++links > 16 || out.data.size() > 1024 || !out.data.read_all(target)) return false;
        const std::string to(target.begin(), std::find(target.begin(), target.end(), u8{0}));
        const std::vector<std::string> more = split(to);
        names.insert(names.begin(), more.begin(), more.end());
        if (to.starts_with('/')) inodes.resize(1);
        if (!node(inodes.back(), out)) return false;
    }
    return true;
}

std::vector<u8> new_volume_header(u64 size) {
    constexpr u32 kHeads = 16, kTrack = 2000, kHeader = 4096, kMegabyte = 2048;  // in blocks
    enum : u32 { kHeaderType = 0, kRaw = 3, kWholeDisk = 6, kXfs = 10 };
    const u32 blocks = static_cast<u32>(std::min<u64>(size / kSector, 0xFFFFFFF8u)) & ~7u;
    if (blocks < 200 * kMegabyte) return {};
    const u32 swap = (blocks < 1000 * kMegabyte ? 64 : 128) * kMegabyte, cylinders = blocks / (kHeads * kTrack);
    std::vector<u8> b(kSector);
    const auto put16 = [&](std::size_t at, u32 v) { b[at] = static_cast<u8>(v >> 8), b[at + 1] = static_cast<u8>(v); };
    const auto put32 = [&](std::size_t at, u32 v) { put16(at, v >> 16), put16(at + 2, v & 0xFFFF); };
    put32(0, 0x0BE5A941);
    put16(4, 0), put16(6, 1);  // the partitions to start from and to swap in
    std::memcpy(&b[8], "/unix", 5);
    put16(28, cylinders & 0xFFFF), b[35] = static_cast<u8>(cylinders >> 16);
    put16(32, kHeads), put16(38, kTrack), put16(40, kSector);
    put32(68, blocks);
    // One (empty) file: IRIX 5.3's dvhtool damages a header that has none, as it sorts the list of files.
    std::memcpy(&b[72], "violet", 6);
    put32(80, 2), put32(84, kSector);
    const auto partition = [&](unsigned n, u32 first, u32 count, u32 type) { put32(312 + n * 12, count), put32(316 + n * 12, first), put32(320 + n * 12, type); };
    partition(0, kHeader + swap, blocks - kHeader - swap, kXfs);
    partition(1, kHeader, swap, kRaw);
    partition(VolumeHeader::kVolumeHeaderPartition, 0, kHeader, kHeaderType);
    partition(VolumeHeader::kWholeDiskPartition, 0, blocks, kWholeDisk);
    u32 sum = 0;
    for (std::size_t at = 0; at < kSector; at += 4) sum += be32(&b[at]);
    put32(504, 0u - sum);
    return b;
}

bool find_in_archive(const File& archive, const std::string& name, File& out) {
    constexpr std::size_t kTable = 32, kEntry = 24, kName = 16, kEntries = 20;
    u8 b[kSector];
    std::size_t got = 0;
    if (!archive.read(0, b, sizeof b, got) || got != sizeof b || be32(b) != 0xACED1234) return false;
    for (std::size_t i = 0; i < kEntries; ++i) {
        const u8* const e = b + kTable + i * kEntry;
        const std::string found(reinterpret_cast<const char*>(e), static_cast<std::size_t>(std::find(e, e + kName, u8{0}) - e));
        const u64 at = u64{be32(e + kName)} * kSector, size = be32(e + kName + 4);
        if (found.empty() || found != name || at > archive.size() || size > archive.size() - at) continue;
        out = File([archive](u64 offset, u8* to, std::size_t count) {
            std::size_t n = 0;
            return archive.read(offset, to, count, n) && n == count;
        }, size, {{0, at, size}});
        return true;
    }
    return false;
}

std::unique_ptr<FileSystem> open_file_system(ReadAt partition) {
    if (auto fs = Xfs::open(partition)) return fs;
    return Efs::open(partition);
}

}  // namespace vb::firmware
