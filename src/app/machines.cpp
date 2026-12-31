// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/machines.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>

#include "app/file_lock.h"
#include "app/nvram_file.h"
#include "app/session.h"

namespace vb::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kExtension = ".ini";

bool same_file(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    return fs::equivalent(a, b, ec) || fs::path(a).lexically_normal() == fs::path(b).lexically_normal();
}

// A path in that folder of the user's Violetbox folder where no file is yet.
std::string free_file(const char* folder, const std::string& name, const char* extension) {
    const fs::path dir = fs::path(user_data_folder()) / folder;
    std::error_code ec;
    fs::create_directories(dir, ec);  // if that fails, so does making the file
    fs::path path = dir / (name + extension);
    for (int n = 2; fs::exists(path, ec); ++n) path = dir / (name + " " + std::to_string(n) + extension);
    return path.string();
}

std::string free_disk(const std::string& name) { return free_file("diskImages", name, ".img"); }
std::string free_nvram(const std::string& name) { return free_file("nvram", name, ".nvram"); }

struct File {
    int fd;
    ~File() { if (fd >= 0) ::close(fd); }
};

// Copies the data and leaves the holes of a sparse file as holes. `to` must
// not exist, and is removed again if the copy does not succeed.
bool copy_image(const std::string& from, const std::string& to, const CopyProgress& progress, std::string& error) {
    const auto failed = [&](const std::string& path) {
        error = path + ": " + std::strerror(errno);
        return false;
    };
    const File in{::open(from.c_str(), O_RDONLY | O_CLOEXEC)};
    struct stat about {};
    if (in.fd < 0 || ::fstat(in.fd, &about) != 0) return failed(from);
    const File out{::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644)};
    if (out.fd < 0) return failed(to);
    const auto copy = [&] {
        const off_t size = about.st_size;
        if (::ftruncate(out.fd, size) != 0) return failed(to);
        std::vector<char> buffer(4u << 20);
        for (off_t at = 0; at < size;) {
            at = ::lseek(in.fd, at, SEEK_DATA);
            if (at < 0) return errno == ENXIO || failed(from);  // only a hole is left
            off_t end = ::lseek(in.fd, at, SEEK_HOLE);
            if (end < 0) return failed(from);
            while (at < end) {
                const ssize_t got = ::pread(in.fd, buffer.data(), std::min<std::size_t>(buffer.size(), static_cast<std::size_t>(end - at)), at);
                if (got < 0) return failed(from);
                if (got == 0) {
                    error = from + " became shorter while it was copied";
                    return false;
                }
                for (ssize_t done = 0; done < got;) {
                    const ssize_t put = ::pwrite(out.fd, buffer.data() + done, static_cast<std::size_t>(got - done), at + done);
                    if (put < 0) return failed(to);
                    done += put;
                }
                at += got;
                if (!progress(static_cast<double>(at) / static_cast<double>(size))) return false;
            }
        }
        return true;
    };
    if (copy()) return true;
    ::unlink(to.c_str());
    return false;
}

}  // namespace

std::string machine_file(const std::string& name) { return (fs::path(user_machines_folder()) / (name + kExtension)).string(); }

bool machine_exists(const std::string& name) {
    std::string error;
    std::error_code ec;
    return check_machine_name(name, error) && fs::exists(machine_file(name), ec);
}

std::vector<std::string> machine_names() {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(user_machines_folder(), ec))
        if (entry.path().extension() == kExtension) names.push_back(entry.path().stem().string());
    std::sort(names.begin(), names.end());
    return names;
}

bool check_machine_name(const std::string& name, std::string& error) {
    if (name.empty()) error = "The machine needs a name.";
    else if (name.size() > 100) error = "The machine's name is too long.";
    else if (name[0] == '.' || name.find('/') != std::string::npos ||
             std::any_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) < ' '; }))
        error = "The machine's name cannot start with a dot or contain a slash.";
    else return true;
    return false;
}

std::string free_machine_name(const std::string& wanted) {
    std::string name = wanted;
    for (int n = 2; machine_exists(name); ++n) name = wanted + " " + std::to_string(n);
    return name;
}

bool add_machine(const std::string& name, const Settings& s, std::string& error) {
    if (!check_machine_name(name, error)) return false;
    if (machine_exists(name)) {
        error = "There already is a machine named \"" + name + "\".";
        return false;
    }
    return save_settings(machine_file(name), s, error);
}

bool create_machine(const std::string& name, Settings s, u64 disk_bytes, std::string& error) {
    if (!check_machine_name(name, error)) return false;
    std::vector<std::string> made;
    const auto made_one = [&](bool ok, const std::string& path) {
        if (ok) made.push_back(path);
        return ok;
    };
    const bool new_nvram = s.nvram.empty();
    if (disk_bytes) s.disk = free_disk(name);
    if (new_nvram) s.nvram = free_nvram(name);
    if ((!disk_bytes || made_one(create_blank_image(s.disk, disk_bytes, error), s.disk)) &&
        (!new_nvram || made_one(create_nvram(s.nvram, platform_of(s), error), s.nvram)) && add_machine(name, s, error)) return true;
    std::error_code ec;
    for (const std::string& path : made) fs::remove(path, ec);
    return false;
}

bool check_not_in_use(const std::string& name, std::string& error) {
    Settings s;
    std::string ignored;
    FileLock disk, nvram;
    return !load_settings(machine_file(name), s, ignored) || (disk.take(s.disk, error) && nvram.take(s.nvram, error));
}

bool rename_machine(const std::string& from, const std::string& to, std::string& error) {
    if (from == to) return true;
    if (!check_machine_name(to, error)) return false;
    if (machine_exists(to)) {
        error = "There already is a machine named \"" + to + "\".";
        return false;
    }
    std::error_code ec;
    fs::rename(machine_file(from), machine_file(to), ec);
    if (ec) error = "The machine cannot be renamed: " + ec.message();
    return !ec;
}

bool copy_machine(const std::string& from, const std::string& to, bool with_disk, const CopyProgress& progress, std::string& error) {
    Settings s;
    if (!load_settings(machine_file(from), s, error)) return false;
    FileLock disk_lock, nvram_lock;
    if (!disk_lock.take(s.disk, error) || !nvram_lock.take(s.nvram, error)) return false;
    const std::string disk = with_disk ? s.disk : "", nvram = s.nvram;
    std::error_code ec;
    s.disk.clear(), s.nvram.clear();
    if (!nvram.empty() && fs::exists(nvram, ec)) {
        s.nvram = free_nvram(to);
        if (!copy_image(nvram, s.nvram, [](double) { return true; }, error)) return false;
    }
    const std::string copied_nvram = s.nvram;
    bool ok = true;
    if (!disk.empty()) {
        s.disk = free_disk(to);
        ok = copy_image(disk, s.disk, progress, error);
        if (!ok) s.disk.clear();
    }
    if (ok && create_machine(to, s, 0, error)) return true;
    for (const std::string& path : {s.disk, copied_nvram})
        if (!path.empty()) fs::remove(path, ec);
    return false;
}

bool check_files_unshared(const Settings& s, const std::string& own, std::string& error) {
    for (const std::string& name : machine_names()) {
        Settings other;
        std::string ignored;
        if (same_file(machine_file(name), own) || !load_settings(machine_file(name), other, ignored)) continue;
        for (const std::string& file : {s.disk, s.nvram})
            if (same_file(file, other.disk) || same_file(file, other.nvram)) {
                error = "The machine \"" + name + "\" already has " + file + ". Two machines cannot share a disk or an NVRAM: copy the machine instead.";
                return false;
            }
    }
    return true;
}

std::vector<std::string> own_files(const std::string& name) {
    Settings s;
    std::string ignored;
    std::vector<std::string> files;
    if (!load_settings(machine_file(name), s, ignored)) return files;
    std::error_code ec;
    for (const std::string& file : {s.disk, s.nvram}) {
        Settings one;
        one.disk = file;
        if (fs::is_regular_file(file, ec) && check_files_unshared(one, machine_file(name), ignored)) files.push_back(file);
    }
    return files;
}

u64 space_used(const std::string& path) {
    struct stat about {};
    return ::stat(path.c_str(), &about) == 0 ? static_cast<u64>(about.st_blocks) * 512 : 0;
}

}  // namespace vb::app
