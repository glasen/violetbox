// SPDX-License-Identifier: GPL-2.0-or-later
// Keeps a disk or NVRAM image to one running machine, whichever Violetbox it
// runs in and by whatever path the file is named. The lock goes with the
// object, and with the program however that ends.
#pragma once

#include <string>
#include <utility>

namespace vb::app {

class FileLock {
public:
    FileLock() = default;
    ~FileLock() { release(); }
    FileLock(FileLock&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    FileLock& operator=(FileLock&& other) noexcept {
        std::swap(fd_, other.fd_);
        return *this;
    }

    // False, with a message, if the file is locked already. No path, a file
    // that cannot be read, or a file system without locks is no failure.
    bool take(const std::string& path, std::string& error);
    void release();

private:
    int fd_ = -1;
};

}  // namespace vb::app
