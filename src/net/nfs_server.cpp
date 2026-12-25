// SPDX-License-Identifier: GPL-2.0-or-later
#include "net/nfs_server.h"

#if defined(_WIN32)

namespace sg::net {
struct NfsServer::State {};
bool nfs_available() { return false; }
NfsServer::NfsServer(Deliver) {}
NfsServer::~NfsServer() = default;
bool NfsServer::share(const std::string& folder, bool, std::string& error) {
    if (folder.empty()) return true;
    error = "sharing a folder is not available on Windows";
    return false;
}
bool NfsServer::frame(const u8*, std::size_t) { return false; }
std::vector<u8> NfsServer::call(u16, const std::vector<u8>&) { return {}; }
}  // namespace sg::net

#else

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

#include "core/log.h"

namespace sg::net {

namespace {

constexpr u32 kServerIp = 0x0A000202;
constexpr u8 kServerMac[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};  // as libslirp has it
constexpr u16 kPortmapPort = 111, kMountPort = 635, kNfsPort = 2049;
constexpr u32 kPortmap = 100000, kNfs = 100003, kMount = 100005;
constexpr u32 kTransfer = 32768;       // most bytes in one read or write
constexpr std::size_t kPayload = 1480;  // of a fragment
constexpr const char* kExport = "/share";

// nfsstat3
enum : u32 {
    kOk = 0, kPerm = 1, kNoEnt = 2, kIo = 5, kAcces = 13, kExist = 17, kXDev = 18, kNotDir = 20, kIsDir = 21, kInval = 22,
    kFBig = 27, kNoSpc = 28, kRoFs = 30, kMLink = 31, kNameTooLong = 63, kNotEmpty = 66, kDQuot = 69, kStale = 70,
    kBadHandle = 10001, kNotSync = 10002, kNotSupp = 10004, kTooSmall = 10005, kServerFault = 10006,
};

u32 status_of(int e) {
    switch (e) {
        case EPERM: return kPerm;
        case ENOENT: return kNoEnt;
        case EACCES: return kAcces;
        case EEXIST: case ELOOP: return kExist;
        case EXDEV: return kXDev;
        case ENOTDIR: return kNotDir;
        case EISDIR: return kIsDir;
        case EINVAL: return kInval;
        case EFBIG: return kFBig;
        case ENOSPC: return kNoSpc;
        case EROFS: return kRoFs;
        case EMLINK: return kMLink;
        case ENAMETOOLONG: return kNameTooLong;
        case ENOTEMPTY: return kNotEmpty;
#if defined(EDQUOT)
        case EDQUOT: return kDQuot;
#endif
        case EMFILE: case ENFILE: case ENOMEM: return kServerFault;
        default: return kIo;
    }
}

u16 get16(const u8* p) { return static_cast<u16>(p[0] << 8 | p[1]); }
u32 get32(const u8* p) { return static_cast<u32>(get16(p)) << 16 | get16(p + 2); }
void put16(u8* p, u32 v) { p[0] = static_cast<u8>(v >> 8), p[1] = static_cast<u8>(v); }
void put32(u8* p, u32 v) { put16(p, v >> 16), put16(p + 2, v); }

u32 sum16(const u8* p, std::size_t n, u32 sum = 0) {
    for (; n > 1; p += 2, n -= 2) sum += get16(p);
    return n ? sum + (static_cast<u32>(p[0]) << 8) : sum;
}
u16 fold(u32 sum) {
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<u16>(~sum);
}

// XDR. Reading past the end gives zeros and clears `ok`.
struct In {
    const u8* p;
    std::size_t left;
    bool ok = true;

    const u8* take(std::size_t n) {
        const std::size_t padded = (n + 3) & ~std::size_t{3};
        if (!ok || n > left || padded > left) {
            ok = false;
            return nullptr;
        }
        const u8* at = p;
        p += padded, left -= padded;
        return at;
    }
    u32 word() {
        const u8* at = take(4);
        return at ? get32(at) : 0;
    }
    u64 dword() {
        const u64 high = word();
        return high << 32 | word();
    }
    std::string text(std::size_t most) {
        const u32 n = word();
        if (n > most) ok = false;
        const u8* at = take(n);
        return at ? std::string(reinterpret_cast<const char*>(at), n) : std::string();
    }
};

struct Out {
    std::vector<u8> b;
    void word(u32 v) {
        b.resize(b.size() + 4);
        put32(&b[b.size() - 4], v);
    }
    void dword(u64 v) { word(static_cast<u32>(v >> 32)), word(static_cast<u32>(v)); }
    void bytes(const void* p, std::size_t n) {
        const std::size_t at = b.size();
        b.resize(at + ((n + 3) & ~std::size_t{3}));
        if (n) std::memcpy(&b[at], p, n);
    }
    void text(const std::string& s) { word(static_cast<u32>(s.size())), bytes(s.data(), s.size()); }
};

struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int f) : fd(f) {}
    Fd(Fd&& o) noexcept : fd(std::exchange(o.fd, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        std::swap(fd, o.fd);
        return *this;
    }
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
    explicit operator bool() const { return fd >= 0; }
};

#if defined(__APPLE__)
timespec mtime_of(const struct stat& st) { return st.st_mtimespec; }
timespec atime_of(const struct stat& st) { return st.st_atimespec; }
timespec ctime_of(const struct stat& st) { return st.st_ctimespec; }
#else
timespec mtime_of(const struct stat& st) { return st.st_mtim; }
timespec atime_of(const struct stat& st) { return st.st_atim; }
timespec ctime_of(const struct stat& st) { return st.st_ctim; }
#endif

void put_time(Out& o, const timespec& t) { o.word(static_cast<u32>(t.tv_sec)), o.word(static_cast<u32>(t.tv_nsec)); }

// What this process may do with a file: read 4, write 2, execute 1.
u32 may(const struct stat& st) {
    const uid_t me = ::geteuid();
    const u32 mode = static_cast<u32>(st.st_mode) & 0777;
    if (me == 0) return 6 | (S_ISDIR(st.st_mode) || (mode & 0111) ? 1 : 0);
    if (st.st_uid == me) return mode >> 6;
    static const std::vector<gid_t> groups = [] {
        std::vector<gid_t> g(static_cast<std::size_t>(std::max(0, ::getgroups(0, nullptr))));
        const int n = ::getgroups(static_cast<int>(g.size()), g.data());
        g.resize(static_cast<std::size_t>(std::max(0, n)));
        g.push_back(::getegid());
        return g;
    }();
    return (std::find(groups.begin(), groups.end(), st.st_gid) != groups.end() ? mode >> 3 : mode) & 7;
}

bool shown(const struct stat& st) { return S_ISREG(st.st_mode) || S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode); }

}  // namespace

bool nfs_available() { return true; }

struct NfsServer::State {
    // A file the guest has a handle for, known by its place: one that a
    // program on the host replaces under the same name stays the same file.
    struct Node {
        u64 parent = 0;
        std::string name;
        mode_t type = 0;
    };
    // A directory as it was listed first, so that a guest that removes files
    // while it reads the listing misses none.
    struct Listing {
        u64 id, dir;
        std::vector<std::string> names;
    };
    struct Request {
        u8 mac[6];
        u32 ip;
        u16 from, port;
        std::vector<u8> data;
    };
    struct Partial {
        std::map<std::size_t, std::vector<u8>> pieces;
        std::size_t size = 0;  // 0: the last has not come yet
    };
    struct Answered {
        u16 from;
        std::vector<u8> request, reply;
    };

    static constexpr u64 kRoot = 1;

    Deliver deliver;

    std::mutex serve;  // held while a call is answered; guards all to the next blank line
    Fd root;
    bool read_only = false;
    u64 boot = 0;  // tells this run's handles from an earlier one's
    u64 next_node = kRoot + 1, next_listing = 1;
    std::unordered_map<u64, Node> nodes;
    std::map<std::pair<u64, std::string>, u64> by_name;
    std::list<Listing> listings;  // the newest first
    std::map<u64, u64> exclusive;  // files made by an exclusive create, and its verifier
    std::deque<Answered> answered;  // calls that must not be carried out twice

    std::mutex queue_mutex;
    std::condition_variable queued;
    std::deque<Request> queue;
    bool stop = false;

    std::map<std::pair<u32, u16>, Partial> partial;  // the guest's thread only
    u16 ip_id = 1;                                   // the server's thread only
    std::thread thread;

    // --- Files ------------------------------------------------------------

    // Where a file is: its directory, open, and its name there. The folder
    // itself is "." in itself.
    struct Place {
        Fd dir;
        std::string name;
        struct stat st {};
        u64 id = 0;
    };

    u32 open_dir(u64 id, Fd& out) {
        std::vector<const std::string*> names;
        if (const auto it = nodes.find(id); it != nodes.end() && it->second.type != S_IFDIR) return kNotDir;
        while (id != kRoot) {
            const auto it = nodes.find(id);
            if (it == nodes.end() || names.size() > 1000) return kStale;
            names.push_back(&it->second.name);
            id = it->second.parent;
        }
        if (!root) return kStale;
        Fd at(::fcntl(root.fd, F_DUPFD_CLOEXEC, 0));
        for (auto n = names.rbegin(); at && n != names.rend(); ++n)
            at = Fd(::openat(at.fd, (*n)->c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!at) return errno == ENOENT || errno == ENOTDIR || errno == ELOOP ? u32{kStale} : status_of(errno);
        out = std::move(at);
        return kOk;
    }

    u32 locate(u64 id, Place& p) {
        p.id = id;
        if (id == kRoot) {
            p.name = ".";
            if (const u32 e = open_dir(kRoot, p.dir)) return e;
            return ::fstat(p.dir.fd, &p.st) == 0 ? u32{kOk} : status_of(errno);
        }
        const auto it = nodes.find(id);
        if (it == nodes.end()) return kStale;
        const Node node = it->second;
        p.name = node.name;
        const u32 e = open_dir(node.parent, p.dir);
        if (e) return e;
        if (::fstatat(p.dir.fd, p.name.c_str(), &p.st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT ? u32{kStale} : status_of(errno);
        if ((p.st.st_mode & S_IFMT) != node.type) {
            forget(node.parent, node.name);
            return kStale;
        }
        return kOk;
    }

    void forget(u64 parent, const std::string& name) {
        const auto it = by_name.find({parent, name});
        if (it == by_name.end()) return;
        nodes.erase(it->second);
        exclusive.erase(it->second);
        by_name.erase(it);
    }

    // The number of a file found in a directory, new if need be.
    u64 node(u64 parent, const std::string& name, const struct stat& st) {
        const auto it = by_name.find({parent, name});
        if (it != by_name.end()) {
            if (nodes[it->second].type == (st.st_mode & S_IFMT)) return it->second;
            forget(parent, name);
        }
        const u64 id = next_node++;
        nodes[id] = {parent, name, static_cast<mode_t>(st.st_mode & S_IFMT)};
        by_name[{parent, name}] = id;
        return id;
    }

    static u32 check_name(const std::string& n) {
        if (n.empty() || n.find('/') != std::string::npos || n.find('\0') != std::string::npos) return kAcces;
        return n.size() > 255 ? kNameTooLong : kOk;
    }
    // For names to make or remove.
    static u32 check_new_name(const std::string& n) { return n == "." || n == ".." ? u32{kExist} : check_name(n); }

    // Opens a regular file; for writing even one whose mode forbids it, as
    // NFS lets a file's owner (who may have made it so while it was open).
    static Fd open_file(const Place& p, int flags) {
        flags |= O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
        Fd f(::openat(p.dir.fd, p.name.c_str(), flags));
        if (!f && errno == EACCES && p.st.st_uid == ::geteuid()) {
            const mode_t mode = p.st.st_mode & 0777;
            if (::fchmodat(p.dir.fd, p.name.c_str(), mode | 0600, 0) == 0) {
                f = Fd(::openat(p.dir.fd, p.name.c_str(), flags));
                const int e = errno;
                if (::fchmodat(p.dir.fd, p.name.c_str(), mode, 0) != 0) SG_LOG(Warn, "share", "%s: its mode could not be put back", p.name.c_str());
                errno = e;
            } else {
                errno = EACCES;
            }
        }
        return f;
    }

    // --- What the protocol says of files -------------------------------------

    // Inode numbers fit in 32 bits: IRIX programs of the o32 and n32 ABIs
    // cannot take longer ones.
    u32 file_id(const struct stat& st) const {
        const u64 ino = static_cast<u64>(st.st_ino);
        u32 v = static_cast<u32>(ino ^ ino >> 32);
        struct stat r {};
        if (::fstat(root.fd, &r) == 0 && r.st_dev != st.st_dev) v ^= static_cast<u32>(st.st_dev) * 0x9E3779B1u;
        return v ? v : 1;
    }

    void attributes(Out& o, const struct stat& st) const {
        u32 rights = may(st);
        if (read_only) rights &= ~2u;
        const u32 type = S_ISDIR(st.st_mode) ? 2 : S_ISLNK(st.st_mode) ? 5 : 1;
        o.word(type);
        o.word(type == 5 ? 0777 : rights * 0111);
        o.word(static_cast<u32>(st.st_nlink));
        o.word(0), o.word(0);  // root, sys
        o.dword(static_cast<u64>(st.st_size));
        o.dword(static_cast<u64>(st.st_blocks) * 512);
        o.dword(0);  // device
        o.dword(1);  // file system
        o.dword(file_id(st));
        put_time(o, atime_of(st)), put_time(o, mtime_of(st)), put_time(o, ctime_of(st));
    }
    void post(Out& o, const struct stat* st) const {
        o.word(st ? 1 : 0);
        if (st) attributes(o, *st);
    }
    // After a change: the file as it was before and as it is now.
    void change(Out& o, const struct stat* before, const struct stat* after) const {
        o.word(before ? 1 : 0);
        if (before) o.dword(static_cast<u64>(before->st_size)), put_time(o, mtime_of(*before)), put_time(o, ctime_of(*before));
        post(o, after);
    }
    // 32 bytes, half of them unused: IRIX 5.3 sends back that many whatever
    // the length it was given.
    void handle(Out& o, u64 id) const {
        o.word(32);
        o.dword(id == kRoot ? 0 : boot);
        o.dword(id);
        o.dword(0), o.dword(0);
    }
    std::optional<u64> take_handle(In& in) const {
        const u32 n = in.word();
        const u8* p = n <= 64 ? in.take(n) : nullptr;
        if (!p) {
            in.ok = false;
            return {};
        }
        if (n != 32) return 0;
        const u64 run = static_cast<u64>(get32(p)) << 32 | get32(p + 4), id = static_cast<u64>(get32(p + 8)) << 32 | get32(p + 12);
        return id == kRoot ? kRoot : run == boot ? id : 0;  // 0 is no file: stale
    }

    struct Wanted {
        std::optional<u32> mode;
        std::optional<u64> size;
        timespec times[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
        bool any_time = false;
    };
    static Wanted take_wanted(In& in) {
        Wanted w;
        if (in.word()) w.mode = in.word() & 0777;
        if (in.word()) in.word();  // everything belongs to root
        if (in.word()) in.word();
        if (in.word()) w.size = in.dword();
        for (timespec& t : w.times) {
            const u32 how = in.word();
            if (how == 1) t.tv_sec = 0, t.tv_nsec = UTIME_NOW, w.any_time = true;
            if (how == 2) {
                t.tv_sec = static_cast<time_t>(in.word());
                t.tv_nsec = static_cast<long>(std::min(in.word(), 999999999u));
                w.any_time = true;
            }
        }
        return w;
    }
    u32 apply(const Place& p, const Wanted& w) const {
        if (w.size) {
            if (!S_ISREG(p.st.st_mode)) return S_ISDIR(p.st.st_mode) ? kIsDir : kInval;
            if (*w.size > static_cast<u64>(INT64_MAX)) return kFBig;
            const Fd f = open_file(p, O_WRONLY);
            if (!f || ::ftruncate(f.fd, static_cast<off_t>(*w.size)) != 0) return status_of(errno);
        }
        if (w.mode && !S_ISLNK(p.st.st_mode) && ::fchmodat(p.dir.fd, p.name.c_str(), *w.mode, 0) != 0) return status_of(errno);
        if (w.any_time && ::utimensat(p.dir.fd, p.name.c_str(), w.times, AT_SYMLINK_NOFOLLOW) != 0) return status_of(errno);
        return kOk;
    }

    // --- The procedures of NFS -------------------------------------------------

    // `o` holds nothing yet; false if the arguments make no sense.
    bool nfs(u32 procedure, In& in, Out& o) {
        const auto stat_of = [](const Place& p, struct stat& st) {
            return (p.name == "." ? ::fstat(p.dir.fd, &st) : ::fstatat(p.dir.fd, p.name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) == 0;
        };
        switch (procedure) {
            case 0: return true;
            case 1: {  // GETATTR
                const auto id = take_handle(in);
                if (!in.ok) return false;
                Place p;
                const u32 e = locate(*id, p);
                o.word(e);
                if (!e) attributes(o, p.st);
                return true;
            }
            case 2: {  // SETATTR
                const auto id = take_handle(in);
                const Wanted w = take_wanted(in);
                const bool guard = in.word() != 0;
                const u32 sec = guard ? in.word() : 0, nsec = guard ? in.word() : 0;
                if (!in.ok) return false;
                Place p;
                u32 e = locate(*id, p);
                const bool found = !e;
                if (!e && read_only) e = kRoFs;
                if (!e && guard && (static_cast<u32>(ctime_of(p.st).tv_sec) != sec || static_cast<u32>(ctime_of(p.st).tv_nsec) != nsec)) e = kNotSync;
                if (!e) e = apply(p, w);
                struct stat now {};
                const bool there = found && stat_of(p, now);
                o.word(e);
                change(o, found ? &p.st : nullptr, there ? &now : nullptr);
                return true;
            }
            case 3: {  // LOOKUP
                const auto id = take_handle(in);
                const std::string name = in.text(1024);
                if (!in.ok) return false;
                Fd dir;
                struct stat ds {}, st {};
                u32 e = open_dir(*id, dir);
                const bool have_dir = !e && ::fstat(dir.fd, &ds) == 0;
                u64 found = 0;
                if (!e) e = check_name(name);
                if (!e && (name == "." || name == "..")) {
                    found = name == "." || *id == kRoot ? *id : nodes[*id].parent;
                    Place p;
                    e = locate(found, p);
                    st = p.st;
                } else if (!e) {
                    if (::fstatat(dir.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
                        e = status_of(errno);
                        if (errno == ENOENT) forget(*id, name);
                    } else if (!shown(st)) {
                        e = kAcces;
                    } else {
                        found = node(*id, name, st);
                    }
                }
                o.word(e);
                if (!e) handle(o, found), post(o, &st);
                post(o, have_dir ? &ds : nullptr);
                return true;
            }
            case 4: {  // ACCESS
                const auto id = take_handle(in);
                const u32 asked = in.word();
                if (!in.ok) return false;
                Place p;
                const u32 e = locate(*id, p);
                o.word(e);
                post(o, e ? nullptr : &p.st);
                if (e) return true;
                const u32 rights = may(p.st);
                const bool dir = S_ISDIR(p.st.st_mode);
                u32 a = 0;
                if (rights & 4) a |= 0x01;
                if ((rights & 2) && !read_only) a |= 0x04 | 0x08 | (dir ? 0x10 : 0);
                if (rights & 1) a |= dir ? 0x02 : 0x20;
                o.word(a & asked);
                return true;
            }
            case 5: {  // READLINK
                const auto id = take_handle(in);
                if (!in.ok) return false;
                Place p;
                u32 e = locate(*id, p);
                const bool found = !e;
                char target[4096];
                ssize_t n = 0;
                if (!e && !S_ISLNK(p.st.st_mode)) e = kInval;
                if (!e && (n = ::readlinkat(p.dir.fd, p.name.c_str(), target, sizeof target)) < 0) e = status_of(errno);
                o.word(e);
                post(o, found ? &p.st : nullptr);
                if (!e) o.text(std::string(target, static_cast<std::size_t>(n)));
                return true;
            }
            case 6: {  // READ
                const auto id = take_handle(in);
                const u64 at = in.dword();
                const u32 count = std::min(in.word(), kTransfer);
                if (!in.ok) return false;
                Place p;
                u32 e = locate(*id, p);
                const bool found = !e;
                std::vector<u8> data(count);
                std::size_t got = 0;
                if (!e && !S_ISREG(p.st.st_mode)) e = S_ISDIR(p.st.st_mode) ? kIsDir : kInval;
                if (!e && at <= static_cast<u64>(INT64_MAX) - count) {
                    const Fd f = open_file(p, O_RDONLY);
                    if (!f) e = status_of(errno);
                    while (!e && got < count) {
                        const ssize_t n = ::pread(f.fd, data.data() + got, count - got, static_cast<off_t>(at + got));
                        if (n < 0 && errno == EINTR) continue;
                        if (n < 0) e = status_of(errno);
                        if (n <= 0) break;
                        got += static_cast<std::size_t>(n);
                    }
                    if (!e) ::fstat(f.fd, &p.st);
                }
                o.word(e);
                post(o, found ? &p.st : nullptr);
                if (e) return true;
                o.word(static_cast<u32>(got));
                o.word(at + got >= static_cast<u64>(p.st.st_size) ? 1 : 0);
                o.word(static_cast<u32>(got));
                o.bytes(data.data(), got);
                return true;
            }
            case 7: {  // WRITE
                const auto id = take_handle(in);
                const u64 at = in.dword();
                const u32 count = in.word(), how = in.word(), size = in.word();
                const u8* data = in.take(size);
                if (!in.ok || count > size) return false;
                Place p;
                u32 e = locate(*id, p);
                const bool found = !e;
                if (!e && read_only) e = kRoFs;
                if (!e && !S_ISREG(p.st.st_mode)) e = S_ISDIR(p.st.st_mode) ? kIsDir : kInval;
                if (!e && at > static_cast<u64>(INT64_MAX) - count) e = kFBig;
                std::size_t done = 0;
                struct stat now {};
                bool there = false;
                if (!e) {
                    const Fd f = open_file(p, O_WRONLY);
                    if (!f) e = status_of(errno);
                    while (!e && done < count) {
                        const ssize_t n = ::pwrite(f.fd, data + done, count - done, static_cast<off_t>(at + done));
                        if (n < 0 && errno == EINTR) continue;
                        if (n <= 0) {
                            if (!done) e = n < 0 ? status_of(errno) : u32{kIo};
                            break;
                        }
                        done += static_cast<std::size_t>(n);
                    }
                    there = f && ::fstat(f.fd, &now) == 0;
                }
                o.word(e);
                change(o, found ? &p.st : nullptr, there ? &now : nullptr);
                if (e) return true;
                // What the host's system has, a crash of the emulator does
                // not lose: that is as stable as the guest's own disk image.
                o.word(static_cast<u32>(done)), o.word(std::min(how, 2u)), o.dword(boot);
                return true;
            }
            case 8: case 9: case 10: case 11: {  // CREATE, MKDIR, SYMLINK, MKNOD
                const auto id = take_handle(in);
                const std::string name = in.text(1024);
                Wanted w;
                u32 how = 0;
                u64 verifier = 0;
                std::string target;
                if (procedure == 8) {
                    how = in.word();
                    if (how == 2) verifier = in.dword();
                    else w = take_wanted(in);
                } else if (procedure == 11) {
                    in.word();
                } else {
                    w = take_wanted(in);
                    if (procedure == 10) target = in.text(4095);
                }
                if (!in.ok || how > 2) return false;
                Place p;
                struct stat before {}, after {};
                u32 e = open_dir(*id, p.dir);
                const bool have_dir = !e && ::fstat(p.dir.fd, &before) == 0;
                p.name = name;
                if (!e && procedure == 11) e = kNotSupp;
                if (!e && read_only) e = kRoFs;
                if (!e) e = check_new_name(name);
                u64 made = 0;
                if (!e) {
                    const mode_t mode = w.mode.value_or(procedure == 9 ? 0755 : 0644);
                    bool fresh = true;
                    if (procedure == 8) {
                        Fd f(::openat(p.dir.fd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode));
                        if (!f) {
                            e = status_of(errno);
                            const bool there = errno == EEXIST && ::fstatat(p.dir.fd, name.c_str(), &p.st, AT_SYMLINK_NOFOLLOW) == 0;
                            fresh = false;
                            if (there && how == 0) e = S_ISREG(p.st.st_mode) ? kOk : S_ISDIR(p.st.st_mode) ? kIsDir : kExist;
                            if (there && how == 2) {
                                const auto n = by_name.find({*id, name});
                                const auto x = n == by_name.end() ? exclusive.end() : exclusive.find(n->second);
                                if (x != exclusive.end() && x->second == verifier) e = kOk;
                            }
                        }
                    } else if (procedure == 9) {
                        if (::mkdirat(p.dir.fd, name.c_str(), mode) != 0) e = status_of(errno);
                    } else if (target.empty() || target.find('\0') != std::string::npos) {
                        e = kInval;
                    } else if (::symlinkat(target.c_str(), p.dir.fd, name.c_str()) != 0) {
                        e = status_of(errno);
                    }
                    if (!e) {
                        if (fresh) forget(*id, name);
                        if (!stat_of(p, p.st)) e = status_of(errno);
                    }
                    if (!e) {
                        if (fresh) {
                            if (w.size && !*w.size) w.size.reset();
                            w.mode.reset();
                        } else {  // of a file that was there, only the size
                            Wanted only;
                            only.size = w.size;
                            w = only;
                        }
                        e = apply(p, w);
                    }
                    if (!e && !stat_of(p, p.st)) e = status_of(errno);
                    if (!e) {
                        made = node(*id, name, p.st);
                        if (how == 2) exclusive[made] = verifier;
                    }
                }
                const bool dir_now = have_dir && ::fstat(p.dir.fd, &after) == 0;
                o.word(e);
                if (!e) o.word(1), handle(o, made), post(o, &p.st);
                change(o, have_dir ? &before : nullptr, dir_now ? &after : nullptr);
                return true;
            }
            case 12: case 13: {  // REMOVE, RMDIR
                const auto id = take_handle(in);
                const std::string name = in.text(1024);
                if (!in.ok) return false;
                Fd dir;
                struct stat before {}, after {};
                u32 e = open_dir(*id, dir);
                const bool have_dir = !e && ::fstat(dir.fd, &before) == 0;
                if (!e && read_only) e = kRoFs;
                if (!e && (name == "." || name == "..")) e = kInval;
                if (!e) e = check_name(name);
                if (!e) {
                    if (::unlinkat(dir.fd, name.c_str(), procedure == 13 ? AT_REMOVEDIR : 0) != 0) e = errno == EEXIST ? u32{kNotEmpty} : status_of(errno);
                    else forget(*id, name);
                }
                const bool dir_now = have_dir && ::fstat(dir.fd, &after) == 0;
                o.word(e);
                change(o, have_dir ? &before : nullptr, dir_now ? &after : nullptr);
                return true;
            }
            case 14: {  // RENAME
                const auto from = take_handle(in);
                const std::string old_name = in.text(1024);
                const auto to = take_handle(in);
                const std::string new_name = in.text(1024);
                if (!in.ok) return false;
                Fd a, b;
                struct stat a0 {}, a1 {}, b0 {}, b1 {};
                u32 e = open_dir(*from, a);
                const bool have_a = !e && ::fstat(a.fd, &a0) == 0;
                const u32 e2 = open_dir(*to, b);
                const bool have_b = !e2 && ::fstat(b.fd, &b0) == 0;
                if (!e) e = e2;
                if (!e && read_only) e = kRoFs;
                for (const std::string* n : {&old_name, &new_name}) {
                    if (!e && (*n == "." || *n == "..")) e = kInval;
                    if (!e) e = check_name(*n);
                }
                struct stat s0 {}, s1 {};
                // Two names of one file: nothing happens, as POSIX has it.
                const bool same = !e && ::fstatat(a.fd, old_name.c_str(), &s0, AT_SYMLINK_NOFOLLOW) == 0 &&
                                  ::fstatat(b.fd, new_name.c_str(), &s1, AT_SYMLINK_NOFOLLOW) == 0 && s0.st_ino == s1.st_ino && s0.st_dev == s1.st_dev;
                if (!e && ::renameat(a.fd, old_name.c_str(), b.fd, new_name.c_str()) != 0) {
                    e = errno == EEXIST ? u32{kNotEmpty} : status_of(errno);
                } else if (!e && !same) {
                    forget(*to, new_name);
                    const auto it = by_name.find({*from, old_name});
                    if (it != by_name.end()) {
                        const u64 id = it->second;
                        by_name.erase(it);
                        nodes[id].parent = *to, nodes[id].name = new_name;
                        by_name[{*to, new_name}] = id;
                    }
                }
                const bool a_now = have_a && ::fstat(a.fd, &a1) == 0, b_now = have_b && ::fstat(b.fd, &b1) == 0;
                o.word(e);
                change(o, have_a ? &a0 : nullptr, a_now ? &a1 : nullptr);
                change(o, have_b ? &b0 : nullptr, b_now ? &b1 : nullptr);
                return true;
            }
            case 15: {  // LINK
                const auto id = take_handle(in), to = take_handle(in);
                const std::string name = in.text(1024);
                if (!in.ok) return false;
                Place p;
                Fd dir;
                struct stat before {}, after {};
                u32 e = locate(*id, p);
                const bool found = !e;
                const u32 e2 = open_dir(*to, dir);
                const bool have_dir = !e2 && ::fstat(dir.fd, &before) == 0;
                if (!e) e = e2;
                if (!e && read_only) e = kRoFs;
                if (!e) e = check_new_name(name);
                if (!e && S_ISDIR(p.st.st_mode)) e = kIsDir;
                if (!e && ::linkat(p.dir.fd, p.name.c_str(), dir.fd, name.c_str(), 0) != 0) e = status_of(errno);
                struct stat now {};
                const bool there = found && stat_of(p, now), dir_now = have_dir && ::fstat(dir.fd, &after) == 0;
                o.word(e);
                post(o, there ? &now : nullptr);
                change(o, have_dir ? &before : nullptr, dir_now ? &after : nullptr);
                return true;
            }
            case 16: case 17: return read_dir(procedure == 17, in, o);
            case 18: case 19: case 20: {  // FSSTAT, FSINFO, PATHCONF
                const auto id = take_handle(in);
                if (!in.ok) return false;
                Place p;
                u32 e = locate(*id, p);
                const bool found = !e;
                struct statvfs fs {};
                if (!e && procedure == 18 && ::fstatvfs(p.dir.fd, &fs) != 0) e = status_of(errno);
                o.word(e);
                post(o, found ? &p.st : nullptr);
                if (e) return true;
                if (procedure == 18) {
                    const u64 unit = fs.f_frsize ? fs.f_frsize : fs.f_bsize;
                    o.dword(fs.f_blocks * unit), o.dword(fs.f_bfree * unit), o.dword(fs.f_bavail * unit);
                    o.dword(fs.f_files), o.dword(fs.f_ffree), o.dword(fs.f_favail);
                    o.word(0);
                } else if (procedure == 19) {
                    o.word(kTransfer), o.word(kTransfer), o.word(512);  // reads: most, preferred, multiple
                    o.word(kTransfer), o.word(kTransfer), o.word(512);  // writes
                    o.word(8192);                                       // listings
                    o.dword(static_cast<u64>(INT64_MAX));
                    o.word(0), o.word(1);  // times to the nanosecond
                    o.word(0x1B);          // links, symbolic links, the same everywhere, times can be set
                } else {
                    o.word(1000), o.word(255);  // links, length of a name
                    o.word(1), o.word(1), o.word(0), o.word(1);  // no truncation, chown restricted, case matters and is kept
                }
                return true;
            }
            case 21: {  // COMMIT (see WRITE)
                const auto id = take_handle(in);
                in.dword(), in.word();
                if (!in.ok) return false;
                Place p;
                const u32 e = locate(*id, p);
                o.word(e);
                change(o, e ? nullptr : &p.st, e ? nullptr : &p.st);
                if (!e) o.dword(boot);
                return true;
            }
            default: return false;
        }
    }

    // READDIR and READDIRPLUS. A cookie is a place in the listing.
    bool read_dir(bool plus, In& in, Out& o) {
        const auto id = take_handle(in);
        u64 cookie = in.dword();
        const u64 verifier = in.dword();
        const u32 names_most = plus ? in.word() : ~0u;
        const std::size_t most = std::min(in.word(), kTransfer);
        if (!in.ok) return false;
        Fd dir;
        struct stat ds {};
        u32 e = open_dir(*id, dir);
        const bool have_dir = !e && ::fstat(dir.fd, &ds) == 0;
        auto l = listings.end();
        if (!e && cookie) {
            l = std::find_if(listings.begin(), listings.end(), [&](const Listing& x) { return x.dir == *id && x.id == verifier; });
            if (l == listings.end()) l = std::find_if(listings.begin(), listings.end(), [&](const Listing& x) { return x.dir == *id; });
        }
        if (!e && l == listings.end()) {
            Listing n{next_listing++, *id, {".", ".."}};
            const int again = ::openat(dir.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            DIR* d = again >= 0 ? ::fdopendir(again) : nullptr;
            if (!d) {
                e = status_of(errno);
                if (again >= 0) ::close(again);
            } else {
                while (const dirent* entry = ::readdir(d))
                    if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0) n.names.emplace_back(entry->d_name);
                ::closedir(d);
                std::sort(n.names.begin() + 2, n.names.end());
                listings.push_front(std::move(n));
                if (listings.size() > 32) listings.pop_back();
                l = listings.begin();
            }
        }
        if (e) {
            o.word(e);
            post(o, have_dir ? &ds : nullptr);
            return true;
        }
        o.word(kOk);
        post(o, have_dir ? &ds : nullptr);
        o.dword(l->id);
        std::size_t names_size = 0;
        bool any = false, full = false;
        for (; cookie < l->names.size(); ++cookie) {
            const std::string& name = l->names[static_cast<std::size_t>(cookie)];
            struct stat st {};
            u64 number = 0;
            if (cookie == 1 && *id != kRoot) {
                Place p;
                number = nodes[*id].parent;
                if (locate(number, p) != kOk) continue;
                st = p.st;
            } else if (cookie < 2) {
                st = ds, number = *id;
            } else if (::fstatat(dir.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !shown(st)) {
                continue;  // gone since
            }
            const std::size_t before = o.b.size();
            o.word(1);
            o.dword(file_id(st));
            o.text(name);
            o.dword(cookie + 1);
            names_size += o.b.size() - before;
            if (plus) {
                post(o, &st);
                o.word(1);
                const std::size_t at = o.b.size();
                handle(o, 0);
                if (o.b.size() + 8 <= most && names_size <= names_most) {  // it stays: now it needs a number
                    if (!number) number = node(*id, name, st);
                    o.b.resize(at);
                    handle(o, number);
                }
            }
            if (o.b.size() + 8 > most || names_size > names_most) {
                o.b.resize(before);
                full = true;
                break;
            }
            any = true;
        }
        if (full && !any) {
            o.b.clear();
            o.word(kTooSmall);
            post(o, have_dir ? &ds : nullptr);
            return true;
        }
        o.word(0);
        o.word(full ? 0 : 1);  // the end
        return true;
    }

    // --- The mount service and the port mapper ---------------------------------

    bool mount(u32 version, u32 procedure, In& in, Out& o) {
        switch (procedure) {
            case 0: case 4: return true;  // NULL, UMNTALL
            case 1: {                     // MNT
                std::string path = in.text(1024);
                if (!in.ok) return false;
                SG_LOG(Info, "share", "mount of \"%s\", version %u", path.c_str(), version);
                if (version != 3) {  // a handle for version 2 of NFS, which is not spoken here
                    o.word(kAcces);
                    return true;
                }
                // The folder is /share, or / for short; or a folder in it.
                if (path.rfind(kExport, 0) == 0 && (path.size() == 6 || path[6] == '/')) path.erase(0, 6);
                u64 at = kRoot;
                u32 e = root ? kOk : kAcces;
                for (std::size_t i = 0; !e && i < path.size();) {
                    const std::size_t end = std::min(path.find('/', i), path.size());
                    const std::string name = path.substr(i, end - i);
                    i = end + 1;
                    if (name.empty() || name == ".") continue;
                    Fd dir;
                    struct stat st {};
                    e = name == ".." ? u32{kAcces} : check_name(name);
                    if (!e) e = open_dir(at, dir);
                    if (!e && ::fstatat(dir.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) e = status_of(errno);
                    if (!e && !S_ISDIR(st.st_mode)) e = kNotDir;
                    if (!e) at = node(at, name, st);
                }
                o.word(e);
                if (!e) handle(o, at), o.word(1), o.word(1);  // AUTH_UNIX
                return true;
            }
            case 2: o.word(0); return true;  // DUMP: who has what mounted is not kept
            case 3: return in.text(1024), in.ok;  // UMNT
            case 5: case 6:                       // EXPORT
                if (root) o.word(1), o.text(kExport), o.word(0);
                o.word(0);
                return true;
            default: return false;
        }
    }

    static bool portmap(u32 procedure, In& in, Out& o) {
        struct Service {
            u32 program, version, port;
        };
        static constexpr Service kServices[] = {
            {kPortmap, 2, kPortmapPort}, {kMount, 1, kMountPort}, {kMount, 3, kMountPort}, {kNfs, 3, kNfsPort}};
        constexpr u32 kUdp = 17;
        if (procedure == 0) return true;
        if (procedure == 3) {  // GETPORT
            const u32 program = in.word(), version = in.word(), protocol = in.word();
            u32 port = 0;
            // For a version not here, the port too: the service says which are.
            for (const Service& s : kServices)
                if (s.program == program && protocol == kUdp && (!port || s.version == version)) port = s.port;
            o.word(port);
            return in.ok;
        }
        if (procedure == 4) {  // DUMP
            for (const Service& s : kServices) o.word(1), o.word(s.program), o.word(s.version), o.word(kUdp), o.word(s.port);
            o.word(0);
            return true;
        }
        return false;
    }

    // --- Remote procedure calls ------------------------------------------------

    std::vector<u8> call(u16 port, const std::vector<u8>& request, u16 from) {
        In in{request.data(), request.size()};
        const u32 xid = in.word();
        if (in.word() != 0 || !in.ok) return {};
        const u32 rpc = in.word(), program = in.word(), version = in.word(), procedure = in.word();
        in.word(), in.text(400);  // who asks makes no difference here
        in.word(), in.text(400);
        if (!in.ok) return {};
        Out o;
        o.word(xid), o.word(1);
        if (rpc != 2) {
            o.word(1), o.word(0), o.word(2), o.word(2);
            return o.b;
        }
        o.word(0), o.word(0), o.word(0);
        const u32 here = port == kPortmapPort ? kPortmap : port == kMountPort ? kMount : kNfs;
        const u32 lowest = here == kPortmap ? 2 : here == kMount ? 1 : 3, highest = here == kPortmap ? 2 : 3;
        if (program != here) {
            o.word(1);
            return o.b;
        }
        if (version < lowest || version > highest) {
            o.word(2), o.word(lowest), o.word(highest);
            return o.b;
        }
        std::lock_guard<std::mutex> lock(serve);
        // Changes asked for again, because the answer took too long or was
        // lost, get the same answer.
        const bool once = here == kNfs && (procedure == 2 || (procedure >= 8 && procedure <= 15));
        if (once)
            for (const Answered& a : answered)
                if (a.from == from && a.request == request) return a.reply;
        Out result;
        const bool known = here == kNfs ? procedure <= 21 : here == kMount ? procedure <= 6 : procedure <= 5;
        const bool good = here == kNfs ? nfs(procedure, in, result) : here == kMount ? mount(version, procedure, in, result) : portmap(procedure, in, result);
        o.word(good ? 0 : known ? 4 : 3);  // success, arguments that make no sense, no such procedure
        if (good) o.b.insert(o.b.end(), result.b.begin(), result.b.end());
        if (here == kNfs && good && result.b.size() >= 4)
            SG_LOG(Debug, "share", "NFS procedure %u: %u", procedure, get32(result.b.data()));
        if (once) {
            answered.push_back({from, request, o.b});
            if (answered.size() > 64) answered.pop_front();
        }
        return o.b;
    }

    // --- Packets ----------------------------------------------------------------

    void send(const Request& r, const std::vector<u8>& payload) {
        std::vector<u8> udp(8 + payload.size());
        put16(&udp[0], r.port), put16(&udp[2], r.from), put16(&udp[4], static_cast<u32>(udp.size()));
        std::copy(payload.begin(), payload.end(), udp.begin() + 8);
        u8 addresses[8];
        put32(addresses, kServerIp), put32(addresses + 4, r.ip);
        const u16 sum = fold(sum16(udp.data(), udp.size(), sum16(addresses, 8, 17 + static_cast<u32>(udp.size()))));
        put16(&udp[6], sum ? sum : 0xFFFF);
        const u16 id = ip_id++;
        std::vector<u8> f;
        for (std::size_t at = 0; at < udp.size(); at += kPayload) {
            const std::size_t n = std::min(kPayload, udp.size() - at);
            f.assign(std::max<std::size_t>(60, 34 + n), 0);
            std::copy_n(r.mac, 6, f.begin());
            std::copy_n(kServerMac, 6, f.begin() + 6);
            put16(&f[12], 0x0800);
            u8* ip = &f[14];
            ip[0] = 0x45, ip[8] = 64, ip[9] = 17;
            put16(ip + 2, static_cast<u32>(20 + n)), put16(ip + 4, id);
            put16(ip + 6, static_cast<u32>(at / 8) | (at + n < udp.size() ? 0x2000u : 0));
            put32(ip + 12, kServerIp), put32(ip + 16, r.ip);
            put16(ip + 10, fold(sum16(ip, 20)));
            std::copy_n(udp.begin() + static_cast<std::ptrdiff_t>(at), n, f.begin() + 34);
            deliver(f.data(), f.size());
        }
    }

    // Nothing here speaks TCP: refused, so that the guest tries UDP.
    void refuse(const u8* f, const u8* ip, const u8* tcp, std::size_t n) {
        const u8 flags = tcp[13];
        if (flags & 4) return;
        std::vector<u8> r(60);
        std::copy_n(f + 6, 6, r.begin());
        std::copy_n(kServerMac, 6, r.begin() + 6);
        put16(&r[12], 0x0800);
        u8 *i = &r[14], *t = &r[34];
        i[0] = 0x45, i[8] = 64, i[9] = 6;
        put16(i + 2, 40);
        put32(i + 12, kServerIp);
        std::copy_n(ip + 12, 4, i + 16);
        put16(i + 10, fold(sum16(i, 20)));
        put16(t, get16(tcp + 2)), put16(t + 2, get16(tcp));
        const std::size_t header = (tcp[12] >> 4) * 4u;
        put32(t + 4, flags & 16 ? get32(tcp + 8) : 0);
        put32(t + 8, get32(tcp + 4) + static_cast<u32>(n > header ? n - header : 0) + ((flags & 3) ? 1 : 0));
        t[12] = 5 << 4, t[13] = 4 | 16;  // RST, ACK
        put16(t + 16, fold(sum16(t, 20, sum16(i + 12, 8, 6 + 20))));
        deliver(r.data(), r.size());
    }

    static bool own_port(u16 port) { return port == kPortmapPort || port == kMountPort || port == kNfsPort; }

    bool frame(const u8* f, std::size_t length) {
        if (length < 34 || get16(f + 12) != 0x0800 || (f[14] & 0xF0) != 0x40) return false;
        const u8* ip = f + 14;
        const std::size_t header = (ip[0] & 15) * 4u, total = get16(ip + 2);
        if (header < 20 || total < header || total > length - 14 || get32(ip + 16) != kServerIp) return false;
        const u8* p = ip + header;
        const std::size_t n = total - header;
        const u32 fragment = get16(ip + 6);
        const std::size_t offset = (fragment & 0x1FFF) * 8;
        const bool more = fragment & 0x2000;
        if (ip[9] == 6 && !offset && n >= 20 && own_port(get16(p + 2))) {
            refuse(f, ip, p, n);
            return true;
        }
        if (ip[9] != 17) return false;
        const std::pair<u32, u16> key{get32(ip + 12), get16(ip + 4)};
        std::vector<u8> datagram;
        if (!offset) {
            if (n < 8 || !own_port(get16(p + 2))) return false;
            if (!more) datagram.assign(p, p + n);
        }
        if (offset || more) {
            // The pieces come in order, the one with the port first.
            auto it = partial.find(key);
            if (offset && it == partial.end()) return false;
            if (it == partial.end()) {
                if (partial.size() >= 32) partial.erase(partial.begin());  // the guest gave these up
                it = partial.emplace(key, Partial{}).first;
            }
            Partial& whole = it->second;
            if (offset + n > 65535) {
                partial.erase(it);
                return true;
            }
            whole.pieces[offset].assign(p, p + n);
            if (!more) whole.size = offset + n;
            if (!whole.size) return true;
            for (const auto& [at, piece] : whole.pieces) {
                if (at != datagram.size()) return true;
                datagram.insert(datagram.end(), piece.begin(), piece.end());
            }
            if (datagram.size() != whole.size) return true;
            partial.erase(it);
        }
        const std::size_t size = get16(&datagram[4]);
        if (size < 8 || size > datagram.size()) return true;
        if (get16(&datagram[6]) && fold(sum16(datagram.data(), size, sum16(ip + 12, 8, 17 + static_cast<u32>(size))))) return true;
        Request r{};
        std::copy_n(f + 6, 6, r.mac);
        r.ip = get32(ip + 12), r.from = get16(&datagram[0]), r.port = get16(&datagram[2]);
        r.data.assign(datagram.begin() + 8, datagram.begin() + static_cast<std::ptrdiff_t>(size));
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            if (queue.size() >= 64) return true;  // it will ask again
            queue.push_back(std::move(r));
        }
        queued.notify_one();
        return true;
    }

    void loop() {
        std::unique_lock<std::mutex> lock(queue_mutex);
        while (true) {
            queued.wait(lock, [this] { return stop || !queue.empty(); });
            if (stop) return;
            const Request r = std::move(queue.front());
            queue.pop_front();
            lock.unlock();
            const std::vector<u8> reply = call(r.port, r.data, r.from);
            if (!reply.empty()) send(r, reply);
            lock.lock();
        }
    }
};

NfsServer::NfsServer(Deliver deliver) : s_(std::make_unique<State>()) {
    s_->deliver = std::move(deliver);
    s_->boot = static_cast<u64>(std::chrono::system_clock::now().time_since_epoch().count()) | 1;
    s_->thread = std::thread([this] { s_->loop(); });
}

NfsServer::~NfsServer() {
    {
        std::lock_guard<std::mutex> lock(s_->queue_mutex);
        s_->stop = true;
    }
    s_->queued.notify_one();
    s_->thread.join();
}

bool NfsServer::share(const std::string& folder, bool read_only, std::string& error) {
    Fd root;
    if (!folder.empty()) {
        root = Fd(::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (!root) {
            error = "cannot share the folder " + folder + ": " + std::strerror(errno);
            return false;
        }
        SG_LOG(Info, "share", "%s is 10.0.2.2:%s for the guest%s", folder.c_str(), kExport, read_only ? " (read-only)" : "");
    }
    std::lock_guard<std::mutex> lock(s_->serve);
    s_->root = std::move(root);
    s_->read_only = read_only;
    s_->nodes.clear(), s_->by_name.clear(), s_->listings.clear(), s_->exclusive.clear(), s_->answered.clear();
    return true;
}

bool NfsServer::frame(const u8* data, std::size_t length) { return s_->frame(data, length); }

std::vector<u8> NfsServer::call(u16 port, const std::vector<u8>& request) { return s_->call(port, request, 0); }

}  // namespace sg::net

#endif
