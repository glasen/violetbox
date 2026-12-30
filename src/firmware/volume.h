// SPDX-License-Identifier: GPL-2.0-or-later
// Reading SGI disks from the host's side, for the built-in PROM: the volume
// header (partitions, and the programs kept in it) and files in EFS and XFS
// file systems. Nothing here changes a disk.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/types.h"

namespace vb::firmware {

// Reads `size` bytes at a byte offset; false past the end or on an error.
using ReadAt = std::function<bool(u64 offset, u8* out, std::size_t size)>;

struct VolumeHeader {
    static constexpr unsigned kVolumeHeaderPartition = 8, kWholeDiskPartition = 10;
    struct Partition {
        u64 offset = 0, size = 0;  // in bytes; size 0: not there
    };
    struct Program {
        std::string name;
        u64 offset = 0, size = 0;
    };
    std::vector<Partition> partitions;  // 16
    std::vector<Program> programs;
};
// False if the disk has no valid header (such as a new one).
bool read_volume_header(const ReadAt& disk, VolumeHeader& out);
// The first block of a new system disk of this size (in bytes): a small partition
// for the header, one to swap in, and the rest for the system. Empty: too small.
std::vector<u8> new_volume_header(u64 size);

// A file, or a stretch of the disk that is used as one.
class File {
public:
    struct Extent {
        u64 file_offset = 0, disk_offset = 0, size = 0;
    };
    File() = default;
    File(ReadAt disk, u64 size, std::vector<Extent> extents) : disk_(std::move(disk)), size_(size), extents_(std::move(extents)) {}
    explicit File(std::vector<u8> contents) : size_(contents.size()), contents_(std::move(contents)) {}
    u64 size() const { return size_; }
    // Reads up to `size` bytes, fewer at the end; false on a read error. Holes read as zeros.
    bool read(u64 offset, u8* out, std::size_t size, std::size_t& got) const;
    bool read_all(std::vector<u8>& out) const;

private:
    ReadAt disk_;
    u64 size_ = 0;
    std::vector<Extent> extents_;
    std::vector<u8> contents_;  // of a small file kept in its inode
};

struct DirectoryEntry {
    std::string name;
    u64 inode = 0;
};

class FileSystem {
public:
    enum class Kind { File, Directory, Link, Other };
    struct Node {
        Kind kind = Kind::Other;
        File data;
    };
    virtual ~FileSystem() = default;
    // Finds a path from the root directory, following symbolic links.
    bool find(const std::string& path, Node& out) const;
    virtual bool list(const Node& directory, std::vector<DirectoryEntry>& out) const = 0;

protected:
    virtual u64 root() const = 0;
    virtual bool node(u64 inode, Node& out) const = 0;
};
// A file in an archive of installation tools ("sa": a table of up to 20 files,
// then the files); false if it is none, or lacks the file.
bool find_in_archive(const File& archive, const std::string& name, File& out);
// The file system in a partition; null if it is neither EFS nor XFS.
std::unique_ptr<FileSystem> open_file_system(ReadAt partition);

}  // namespace vb::firmware
