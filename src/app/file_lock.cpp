// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/file_lock.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

namespace vb::app {

bool FileLock::take(const std::string& path, std::string& error) {
    release();
    while (!path.empty()) {
        fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd_ < 0) return true;
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
            release();
            error = path + " is in use: the machine it belongs to is running or being copied.";
            return false;
        }
        // An NVRAM is replaced when it is saved: the lock must be on the new file.
        struct stat locked {}, now {};
        if (::fstat(fd_, &locked) != 0 || ::stat(path.c_str(), &now) != 0 || (locked.st_dev == now.st_dev && locked.st_ino == now.st_ino)) return true;
        release();
    }
    return true;
}

void FileLock::release() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

}  // namespace vb::app
