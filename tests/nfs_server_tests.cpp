// SPDX-License-Identifier: GPL-2.0-or-later
// The shared folder, seen from the guest: calls as an NFS client makes them.
#if !defined(_WIN32)

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "net/nfs_server.h"
#include "test.h"

using namespace sg;
namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<u8>;
constexpr u32 kNfs = 100003, kMount = 100005, kPortmap = 100000;
enum : u32 { kOk = 0, kNoEnt = 2, kAcces = 13, kExist = 17, kNotDir = 20, kIsDir = 21, kInval = 22, kRoFs = 30, kNotEmpty = 66, kStale = 70 };

struct Args {
    Bytes b;
    Args& w(u32 v) {
        for (int s = 24; s >= 0; s -= 8) b.push_back(static_cast<u8>(v >> s));
        return *this;
    }
    Args& d(u64 v) { return w(static_cast<u32>(v >> 32)).w(static_cast<u32>(v)); }
    Args& s(const std::string& t) {
        w(static_cast<u32>(t.size()));
        b.insert(b.end(), t.begin(), t.end());
        b.resize((b.size() + 3) & ~std::size_t{3});
        return *this;
    }
};

struct Reply {
    Bytes b;
    std::size_t at = 0;
    u32 w() {
        u32 v = 0;
        for (int i = 0; i < 4; ++i) v = v << 8 | b.at(at++);
        return v;
    }
    u64 d() {
        const u64 h = w();
        return h << 32 | w();
    }
    std::string s() {
        const u32 n = w();
        const std::string t(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += (n + 3) & ~3u;
        return t;
    }
    struct Attr {
        u32 type = 0, mode = 0, nlink = 0, uid = 0, gid = 0;
        u64 size = 0, id = 0;
        u32 mtime = 0;
    };
    Attr attr() {
        Attr a;
        a.type = w(), a.mode = w(), a.nlink = w(), a.uid = w(), a.gid = w();
        a.size = d(), d(), d(), d(), a.id = d();
        d(), a.mtime = w(), w(), d();
        return a;
    }
    Attr post() { return w() ? attr() : Attr{}; }
    void change() {
        if (w()) d(), d(), d();
        post();
    }
};

Bytes rpc(u32 xid, u32 program, u32 version, u32 procedure, const Args& a) {
    Args c;
    c.w(xid).w(0).w(2).w(program).w(version).w(procedure);
    Args auth;
    auth.w(1).s("IRIS").w(500).w(20).w(0);  // some user of the guest
    c.w(1).s(std::string(auth.b.begin(), auth.b.end())).w(0).w(0);
    c.b.insert(c.b.end(), a.b.begin(), a.b.end());
    return c.b;
}

struct Guest {
    fs::path top = fs::temp_directory_path() / ("sg_nfs_test" + std::to_string(::getpid()));
    fs::path dir = top / "in";
    std::vector<Bytes> got;
    std::mutex mutex;
    std::condition_variable arrived;
    net::NfsServer server;
    u32 xid = 1;
    std::string root;

    Guest() : server([this](const u8* p, std::size_t n) {
          std::lock_guard<std::mutex> lock(mutex);
          got.emplace_back(p, p + n);
          arrived.notify_all();
      }) {
        fs::remove_all(top);
        fs::create_directories(dir / "sub");
        write(top / "secret", "secret");
        write(dir / "hello", "hello, world");
        std::string error;
        CHECK(server.share(dir.string(), false, error));
        Reply r = call(kMount, 3, 1, Args().s("/share"));
        CHECK_EQ(r.w(), kOk);
        root = r.s();
    }
    ~Guest() {
        unlock(top);
        std::error_code ec;
        fs::remove_all(top, ec);
        CHECK(!ec);
    }
    // Whatever modes the guest gave its folders.
    static void unlock(const fs::path& d) {
        std::error_code ec;
        fs::permissions(d, fs::perms::owner_all, ec);
        for (const auto& e : fs::directory_iterator(d, ec))
            if (e.is_directory(ec) && !e.is_symlink(ec)) unlock(e.path());
    }

    static void write(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
    static std::string read_host(const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    }

    Reply call(u32 program, u32 version, u32 procedure, const Args& a, u32 accepted = 0) {
        const u16 port = program == kNfs ? 2049 : program == kMount ? 635 : 111;
        Reply r{server.call(port, rpc(xid, program, version, procedure, a))};
        CHECK_EQ(r.w(), xid++);
        CHECK_EQ(r.w(), 1u);  // a reply,
        CHECK_EQ(r.w(), 0u);  // accepted
        r.d();
        CHECK_EQ(r.w(), accepted);
        return r;
    }
    Reply nfs(u32 procedure, const Args& a) { return call(kNfs, 3, procedure, a); }

    u32 lookup(const std::string& in, const std::string& name, std::string* handle = nullptr, Reply::Attr* a = nullptr) {
        Reply r = nfs(3, Args().s(in).s(name));
        const u32 e = r.w();
        if (e) return e;
        const std::string h = r.s();
        const Reply::Attr got_attr = r.post();
        if (handle) *handle = h;
        if (a) *a = got_attr;
        return e;
    }
    std::string file(const std::string& name) {
        std::string h;
        CHECK_EQ(lookup(root, name, &h), kOk);
        return h;
    }
    u32 read(const std::string& h, u64 at, u32 n, std::string& out, bool* end = nullptr) {
        Reply r = nfs(6, Args().s(h).d(at).w(n));
        const u32 e = r.w();
        r.post();
        if (e) return e;
        const u32 count = r.w(), eof = r.w();
        out = r.s();
        CHECK_EQ(out.size(), std::size_t{count});
        if (end) *end = eof;
        return e;
    }
    u32 write(const std::string& h, u64 at, const std::string& s) {
        return nfs(7, Args().s(h).d(at).w(static_cast<u32>(s.size())).w(0).s(s)).w();
    }
    static Args& mode(Args& a, u32 m) { return a.w(1).w(m).w(0).w(0).w(0).w(0).w(0); }
    u32 create(const std::string& in, const std::string& name, u32 m, std::string* handle = nullptr, u32 how = 0) {
        Args a;
        a.s(in).s(name).w(how);
        Reply r = nfs(8, mode(a, m));
        const u32 e = r.w();
        if (!e && r.w() && handle) *handle = r.s();
        return e;
    }
    u32 simple(u32 procedure, const std::string& in, const std::string& name) { return nfs(procedure, Args().s(in).s(name)).w(); }

    // All names in a folder, in calls of `most` bytes; `between` runs after each.
    std::vector<std::string> list(const std::string& h, u32 most, bool plus, const std::function<void(const std::vector<std::string>&)>& between = {}) {
        std::vector<std::string> names;
        u64 cookie = 0, verifier = 0;
        for (int calls = 0; calls < 10000; ++calls) {
            Args a;
            a.s(h).d(cookie).d(verifier).w(most);
            if (plus) a.w(most);
            Reply r = nfs(plus ? 17 : 16, a);
            CHECK(r.b.size() <= most + 24);
            const u32 e = r.w();
            CHECK_EQ(e, kOk);
            if (e) break;
            r.post();
            verifier = r.d();
            std::vector<std::string> here;
            while (r.w()) {
                r.d();
                here.push_back(r.s());
                cookie = r.d();
                if (plus) {
                    CHECK(r.post().type != 0);
                    CHECK_EQ(r.w(), 1u);
                    const std::string handle = r.s();
                    CHECK_EQ(nfs(1, Args().s(handle)).w(), kOk);
                }
            }
            names.insert(names.end(), here.begin(), here.end());
            if (r.w()) break;
            CHECK(!here.empty());
            if (here.empty()) break;
            if (between) between(here);
        }
        return names;
    }

    // Frames as they come from the guest's interface, `mtu` bytes at most.
    bool send(const Bytes& data, u16 port, std::size_t mtu = 1500, u32 to = 0x0A000202) {
        const auto put = [](Bytes& f, std::size_t at, u32 v, unsigned n) {
            for (unsigned i = 0; i < n; ++i) f.at(at + i) = static_cast<u8>(v >> (8 * (n - 1 - i)));
        };
        Bytes u(8);
        put(u, 0, 1000, 2), put(u, 2, port, 2), put(u, 4, static_cast<u32>(8 + data.size()), 2);
        u.insert(u.end(), data.begin(), data.end());
        const std::size_t piece = (mtu - 20) & ~std::size_t{7};
        bool taken = true;
        const u32 id = xid++;
        for (std::size_t at = 0; at < u.size(); at += piece) {
            const std::size_t n = std::min(piece, u.size() - at);
            Bytes f(34);
            put(f, 6, 0x08006901, 4), put(f, 12, 0x0800, 2), f[14] = 0x45, f[23] = 17;
            put(f, 16, static_cast<u32>(20 + n), 2), put(f, 18, id & 0xFFFF, 2);
            put(f, 20, static_cast<u32>(at / 8) | (at + n < u.size() ? 0x2000u : 0), 2);
            put(f, 26, 0x0A00020F, 4), put(f, 30, to, 4);
            f.insert(f.end(), u.begin() + static_cast<std::ptrdiff_t>(at), u.begin() + static_cast<std::ptrdiff_t>(at + n));
            if (f.size() < 60) f.resize(60);
            taken &= server.frame(f.data(), f.size());
        }
        return taken;
    }
    // The payload of the next datagram to the guest.
    Bytes receive() {
        std::unique_lock<std::mutex> lock(mutex);
        Bytes u;
        while (true) {
            if (!arrived.wait_for(lock, std::chrono::seconds(5), [this] { return !got.empty(); })) return {};
            const Bytes f = got.front();
            got.erase(got.begin());
            const std::size_t n = static_cast<std::size_t>(f[16] << 8 | f[17]) - 20, offset = static_cast<std::size_t>((f[20] & 0x1F) << 8 | f[21]) * 8;
            CHECK_EQ(offset, u.size());
            CHECK(f.size() <= 1514);
            u.insert(u.end(), f.begin() + 34, f.begin() + 34 + static_cast<std::ptrdiff_t>(n));
            if (!(f[20] & 0x20)) break;
        }
        // Its checksum, with the addresses.
        u32 sum = 0x0A00 + 0x0202 + 0x0A00 + 0x020F + 17 + static_cast<u32>(u.size());
        for (std::size_t i = 0; i < u.size(); ++i) sum += static_cast<u32>(u[i]) << (i & 1 ? 0 : 8);
        while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
        CHECK_EQ(sum, 0xFFFFu);
        return Bytes(u.begin() + 8, u.end());
    }
};

}  // namespace

TEST(nfs_reads_and_writes_files) {
    Guest g;
    std::string h, s;
    Reply::Attr a;
    CHECK_EQ(g.lookup(g.root, "hello", &h, &a), kOk);
    CHECK_EQ(a.type, 1u);
    CHECK_EQ(a.size, u64{12});
    CHECK_EQ(a.uid, 0u);
    bool end = false;
    CHECK_EQ(g.read(h, 0, 5, s, &end), kOk);
    CHECK(s == "hello" && !end);
    CHECK_EQ(g.read(h, 7, 100, s, &end), kOk);
    CHECK(s == "world" && end);
    CHECK_EQ(g.read(h, 100, 100, s, &end), kOk);
    CHECK(s.empty() && end);

    std::string big;
    for (unsigned i = 0; i < 100000; ++i) big += static_cast<char>(i * 7 + i / 251);
    CHECK_EQ(g.create(g.root, "big", 0640, &h), kOk);
    for (std::size_t at = 0; at < big.size(); at += 8192) CHECK_EQ(g.write(h, at, big.substr(at, 8192)), kOk);
    CHECK(Guest::read_host(g.dir / "big") == big);
    // Cut short, with a date and a mode.
    CHECK_EQ(g.nfs(2, Args().s(h).w(1).w(0600).w(0).w(0).w(1).d(10).w(0).w(2).w(1000000000).w(0).w(0)).w(), kOk);
    Reply r = g.nfs(1, Args().s(h));
    CHECK_EQ(r.w(), kOk);
    a = r.attr();
    CHECK(a.size == 10 && a.mtime == 1000000000 && a.mode == 0666);
    CHECK_EQ(fs::file_size(g.dir / "big"), std::uintmax_t{10});
    // A file is no folder and a folder no file.
    CHECK_EQ(g.lookup(h, "x"), kNotDir);
    CHECK_EQ(g.read(g.root, 0, 10, s), kIsDir);
}

// IRIX 5.3 sends back 32 bytes whatever the length it was given, the rest
// being what its memory held.
TEST(nfs_handles_have_the_length_old_guests_expect) {
    Guest g;
    std::string h;
    CHECK_EQ(g.root.size(), std::size_t{32});
    CHECK_EQ(g.lookup(g.root, "hello", &h), kOk);
    CHECK_EQ(h.size(), std::size_t{32});
}

TEST(nfs_nothing_outside_the_folder_can_be_reached) {
    Guest g;
    fs::create_symlink(g.top, g.dir / "up");
    fs::create_symlink(g.top / "secret", g.dir / "key");
    std::string h, s;
    // ".." stops at the folder, a name is one name.
    Reply::Attr top, up;
    CHECK_EQ(g.lookup(g.root, ".", nullptr, &top), kOk);
    CHECK_EQ(g.lookup(g.root, "..", &h, &up), kOk);
    CHECK(top.id == up.id && h == g.root);
    for (const char* n : {"../secret", "sub/../../secret", "/etc/passwd", "", "sub/"}) CHECK(g.lookup(g.root, n) != kOk);
    CHECK(g.lookup(g.root, std::string("hello\0x", 7)) != kOk);
    for (const char* n : {"/share/..", "/share/../secret", "/share/up", "/share/key", "/../..", "/etc"}) CHECK(g.call(kMount, 3, 1, Args().s(n)).w() != kOk);
    // Symbolic links are links, never what they lead to.
    CHECK_EQ(g.lookup(g.root, "up", &h, &up), kOk);
    CHECK_EQ(up.type, 5u);
    CHECK(g.lookup(h, "secret") != kOk);
    CHECK(g.create(h, "new", 0644) != kOk);
    CHECK(g.nfs(16, Args().s(h).d(0).d(0).w(4096)).w() != kOk);
    CHECK(g.simple(12, h, "secret") != kOk);
    CHECK_EQ(g.lookup(g.root, "key", &h), kOk);
    CHECK_EQ(g.read(h, 0, 10, s), kInval);
    CHECK_EQ(g.write(h, 0, "x"), kInval);
    CHECK(g.nfs(2, Args().s(h).w(0).w(0).w(0).w(1).d(0).w(0).w(0).w(0)).w() != kOk);
    CHECK(g.create(g.root, "key", 0644) != kOk);
    // A folder that turns into a link once the guest has its handle.
    std::string sub, inner;
    Guest::write(g.dir / "sub" / "secret", "inner");
    CHECK_EQ(g.lookup(g.root, "sub", &sub), kOk);
    CHECK_EQ(g.lookup(sub, "secret", &inner), kOk);
    fs::remove_all(g.dir / "sub");
    fs::create_symlink(g.top, g.dir / "sub");
    CHECK_EQ(g.read(inner, 0, 10, s), kStale);
    CHECK_EQ(g.lookup(sub, "secret"), kStale);
    // New names and moves.
    for (const char* n : {"..", ".", "../x", "a/b", ""}) {
        CHECK(g.create(g.root, n, 0644) != kOk);
        CHECK(g.simple(12, g.root, n) != kOk);
        CHECK(g.simple(13, g.root, n) != kOk);
        CHECK(g.nfs(14, Args().s(g.root).s("hello").s(g.root).s(n)).w() != kOk);
        CHECK(g.nfs(14, Args().s(g.root).s(n).s(g.root).s("y")).w() != kOk);
        CHECK(g.nfs(15, Args().s(g.file("hello")).s(g.root).s(n)).w() != kOk);
    }
    // Made-up handles.
    std::string forged = inner;
    for (unsigned i = 0; i < 256; ++i) {
        forged[8 + i % 8] = static_cast<char>(i * 37);
        g.read(forged, 0, 10, s);
        CHECK(s != "secret");
    }
    CHECK_EQ(g.nfs(1, Args().s("short")).w(), kStale);
    CHECK(Guest::read_host(g.top / "secret") == "secret");
    std::set<std::string> outside;
    for (const auto& e : fs::directory_iterator(g.top)) outside.insert(e.path().filename().string());
    CHECK((outside == std::set<std::string>{"in", "secret"}));
}

TEST(nfs_makes_moves_and_removes) {
    Guest g;
    std::string dir, h, h2, s;
    Args a;
    Reply r = g.nfs(9, Guest::mode(a.s(g.root).s("new"), 0755));
    CHECK_EQ(r.w(), kOk);
    CHECK_EQ(r.w(), 1u);
    dir = r.s();
    CHECK_EQ(g.create(dir, "f", 0644, &h), kOk);
    CHECK_EQ(g.write(h, 0, "text"), kOk);
    CHECK_EQ(g.create(dir, "f", 0644, nullptr, 1), kExist);  // guarded
    CHECK_EQ(g.create(dir, "f", 0644, &h2), kOk);            // unguarded: the same file, as it was
    CHECK(h == h2);
    CHECK_EQ(g.simple(13, g.root, "new"), kNotEmpty);
    // The handle goes with the file, also when its folder moves.
    CHECK_EQ(g.nfs(14, Args().s(dir).s("f").s(g.root).s("moved")).w(), kOk);
    CHECK_EQ(g.read(h, 0, 10, s), kOk);
    CHECK(s == "text");
    CHECK_EQ(g.nfs(14, Args().s(g.root).s("moved").s(dir).s("back")).w(), kOk);
    CHECK_EQ(g.nfs(14, Args().s(g.root).s("new").s(g.root).s("other")).w(), kOk);
    CHECK_EQ(g.read(h, 0, 10, s), kOk);
    CHECK(Guest::read_host(g.dir / "other" / "back") == "text");
    CHECK(g.nfs(14, Args().s(g.root).s("other").s(dir).s("itself")).w() != kOk);
    // Over another file, whose handle is then no good.
    const std::string hello = g.file("hello");
    CHECK_EQ(g.nfs(14, Args().s(dir).s("back").s(g.root).s("hello")).w(), kOk);
    CHECK_EQ(g.read(hello, 0, 10, s), kStale);
    CHECK_EQ(g.read(h, 0, 10, s), kOk);
    // Links of both kinds.
    CHECK_EQ(g.nfs(15, Args().s(h).s(dir).s("hard")).w(), kOk);
    CHECK_EQ(fs::hard_link_count(g.dir / "hello"), std::uintmax_t{2});
    CHECK_EQ(g.nfs(14, Args().s(g.root).s("hello").s(dir).s("hard")).w(), kOk);  // one file: nothing happens
    CHECK_EQ(g.read(h, 0, 10, s), kOk);
    Args l;
    CHECK_EQ(g.nfs(10, Args(Guest::mode(l.s(g.root).s("soft"), 0777)).s("../anywhere")).w(), kOk);
    r = g.nfs(5, Args().s(g.file("soft")));
    CHECK_EQ(r.w(), kOk);
    r.post();
    CHECK(r.s() == "../anywhere");
    // Gone.
    CHECK_EQ(g.simple(12, g.root, "hello"), kOk);
    CHECK_EQ(g.simple(12, g.root, "hello"), kNoEnt);
    CHECK_EQ(g.read(h, 0, 10, s), kStale);
    CHECK(g.simple(12, g.root, "other") != kOk);  // a folder
    CHECK_EQ(g.simple(12, dir, "hard"), kOk);
    CHECK_EQ(g.simple(13, g.root, "other"), kOk);
    CHECK(!fs::exists(g.dir / "other"));
}

TEST(nfs_repeated_calls_change_things_once) {
    Guest g;
    // The answer to a removal is lost and the guest asks again.
    const Bytes call = rpc(77, kNfs, 3, 12, Args().s(g.root).s("hello"));
    const Bytes first = g.server.call(2049, call), second = g.server.call(2049, call);
    CHECK(first == second);
    CHECK_EQ(Reply{Bytes(first.begin() + 24, first.end())}.w(), kOk);
    // An exclusive create, asked for again later, and by another program.
    const auto exclusive = [&](u64 verifier) { return g.nfs(8, Args().s(g.root).s("lock").w(2).d(verifier)).w(); };
    CHECK_EQ(exclusive(5), kOk);
    CHECK_EQ(exclusive(5), kOk);
    CHECK_EQ(exclusive(6), kExist);
}

TEST(nfs_lists_folders_while_they_change) {
    Guest g;
    std::set<std::string> want{".", ".."};
    for (unsigned i = 0; i < 700; ++i) {
        const std::string n = "file with a name " + std::to_string(i);
        Guest::write(g.dir / "sub" / n, "");
        want.insert(n);
    }
    const std::string h = g.file("sub");
    for (const u32 most : {512u, 4096u, 32768u})
        for (const bool plus : {false, true}) {
            const auto names = g.list(h, most, plus);
            CHECK_EQ(names.size(), want.size());
            CHECK(std::set<std::string>(names.begin(), names.end()) == want);
        }
    CHECK_EQ(g.nfs(16, Args().s(h).d(0).d(0).w(110)).w(), 10005u);  // too small for anything
    // rm -r: removes what it has read before it reads on.
    g.list(h, 1024, false, [&](const std::vector<std::string>& names) {
        for (const auto& n : names)
            if (n[0] != '.') CHECK_EQ(g.simple(12, h, n), kOk);
    });
    unsigned left = 0;
    for (const auto& e : fs::directory_iterator(g.dir / "sub")) left += !e.path().empty();
    CHECK(left < 40);  // but for the last answer's
}

TEST(nfs_modes_are_what_the_emulators_user_may_do) {
    if (::geteuid() == 0) return;
    Guest g;
    const auto mode_of = [&](const char* name) {
        Reply::Attr a;
        CHECK_EQ(g.lookup(g.root, name, nullptr, &a), kOk);
        return a.mode;
    };
    const auto access = [&](const std::string& h) {
        Reply r = g.nfs(4, Args().s(h).w(0x3F));
        CHECK_EQ(r.w(), kOk);
        r.post();
        return r.w();
    };
    ::chmod((g.dir / "hello").c_str(), 0700);
    CHECK_EQ(mode_of("hello"), 0777u);
    CHECK_EQ(access(g.file("hello")), 0x2Du);
    ::chmod((g.dir / "hello").c_str(), 0444);
    CHECK_EQ(mode_of("hello"), 0444u);
    CHECK_EQ(access(g.file("hello")), 0x01u);
    CHECK_EQ(access(g.root), 0x1Fu);
    // tar makes a file read-only and then fills it.
    std::string h;
    CHECK_EQ(g.create(g.root, "ro", 0444, &h), kOk);
    CHECK_EQ(g.write(h, 0, "filled"), kOk);
    CHECK(Guest::read_host(g.dir / "ro") == "filled");
    CHECK_EQ(mode_of("ro"), 0444u);
    // No program of the host gets rights from the guest.
    CHECK_EQ(g.create(g.root, "suid", 06755, &h), kOk);
    CHECK_EQ(g.nfs(2, Args().s(h).w(1).w(06755).w(1).w(0).w(1).w(0).w(0).w(0).w(0).w(0)).w(), kOk);
    struct stat st {};
    CHECK_EQ(::stat((g.dir / "suid").c_str(), &st), 0);
    CHECK_EQ(static_cast<u32>(st.st_mode) & 07000, 0u);
    // What is neither file, folder nor link does not show, and nothing waits for it.
    CHECK_EQ(::mkfifo((g.dir / "fifo").c_str(), 0666), 0);
    CHECK_EQ(g.lookup(g.root, "fifo"), kAcces);
    const auto names = g.list(g.root, 8192, true);
    CHECK(std::find(names.begin(), names.end(), "fifo") == names.end());
}

TEST(nfs_read_only_folder_stays_as_it_is) {
    Guest g;
    std::string error, s;
    CHECK(g.server.share(g.dir.string(), true, error));
    const std::string h = g.file("hello");
    CHECK_EQ(g.read(h, 0, 5, s), kOk);
    CHECK_EQ(g.write(h, 0, "x"), kRoFs);
    CHECK_EQ(g.create(g.root, "new", 0644), kRoFs);
    CHECK_EQ(g.create(g.root, "hello", 0644), kRoFs);
    Args m, l;
    CHECK_EQ(g.nfs(9, Guest::mode(m.s(g.root).s("d"), 0755)).w(), kRoFs);
    CHECK_EQ(g.nfs(10, Args(Guest::mode(l.s(g.root).s("l"), 0755)).s("x")).w(), kRoFs);
    CHECK_EQ(g.nfs(2, Args().s(h).w(1).w(0600).w(0).w(0).w(1).d(0).w(0).w(0).w(0)).w(), kRoFs);
    CHECK_EQ(g.simple(12, g.root, "hello"), kRoFs);
    CHECK_EQ(g.simple(13, g.root, "sub"), kRoFs);
    CHECK_EQ(g.nfs(14, Args().s(g.root).s("hello").s(g.root).s("x")).w(), kRoFs);
    CHECK_EQ(g.nfs(15, Args().s(h).s(g.root).s("x")).w(), kRoFs);
    CHECK(Guest::read_host(g.dir / "hello") == "hello, world");
}

TEST(nfs_folder_changes_under_a_mount) {
    Guest g;
    std::string error, s;
    const std::string h = g.file("hello");
    // A program on the host that saves by replacing the file.
    Guest::write(g.dir / "tmp", "saved");
    fs::rename(g.dir / "tmp", g.dir / "hello");
    CHECK_EQ(g.read(h, 0, 10, s), kOk);
    CHECK(s == "saved");
    // Another folder: the mount shows it, handles of the old one are gone.
    fs::create_directories(g.top / "two");
    Guest::write(g.top / "two" / "hello", "second");
    CHECK(g.server.share((g.top / "two").string(), false, error));
    CHECK_EQ(g.read(h, 0, 10, s), kStale);
    CHECK_EQ(g.read(g.file("hello"), 0, 10, s), kOk);
    CHECK(s == "second");
    // None.
    CHECK(g.server.share("", false, error));
    CHECK_EQ(g.lookup(g.root, "hello"), kStale);
    CHECK_EQ(g.call(kMount, 3, 1, Args().s("/share")).w(), kAcces);
    CHECK(!g.server.share((g.top / "none").string(), false, error) && !error.empty());
}

TEST(nfs_services_are_found_and_garbage_is_not_fatal) {
    Guest g;
    const auto port = [&](u32 program, u32 version, u32 protocol) { return g.call(kPortmap, 2, 3, Args().w(program).w(version).w(protocol).w(0)).w(); };
    CHECK_EQ(port(kNfs, 3, 17), 2049u);
    CHECK_EQ(port(kMount, 3, 17), 635u);
    CHECK_EQ(port(kNfs, 3, 6), 0u);
    CHECK_EQ(port(100021, 4, 17), 0u);
    Reply r = g.call(kMount, 1, 5, Args());
    CHECK_EQ(r.w(), 1u);
    CHECK(r.s() == "/share");
    r = g.call(kNfs, 2, 1, Args(), 2);  // version 2: only 3
    CHECK(r.w() == 3 && r.w() == 3);
    g.call(kNfs, 3, 99, Args(), 3);
    g.call(kNfs, 3, 3, Args().w(16), 4);
    // Every call cut short at any place, and with bytes changed.
    u32 x = 1;
    for (u32 procedure = 0; procedure <= 21; ++procedure) {
        Args a;
        a.s(g.root).s("sub").s(g.root).s("thing").d(0).d(0).d(0).d(0);
        const Bytes whole = rpc(1, kNfs, 3, procedure, a);
        for (std::size_t n = 0; n < whole.size(); ++n) g.server.call(2049, Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n)));
        for (unsigned i = 0; i < 300; ++i) {
            Bytes b = whole;
            for (unsigned k = 0; k < 4; ++k) x = x * 1664525 + 1013904223, b[x % (b.size() - 24) + 24] = static_cast<u8>(x >> 24);
            g.server.call(2049, b);
        }
    }
    CHECK(Guest::read_host(g.top / "secret") == "secret");
}

TEST(nfs_datagrams_larger_than_a_frame) {
    Guest g;
    std::string big;
    for (unsigned i = 0; i < 30000; ++i) big += static_cast<char>(i * 13 + i / 97);
    Guest::write(g.dir / "big", big);
    const std::string h = g.file("big");
    CHECK(g.send(rpc(5, kNfs, 3, 6, Args().s(h).d(0).w(32768)), 2049));
    Reply r{g.receive()};
    CHECK(r.b.size() > big.size());
    if (r.b.size() <= big.size()) return;
    r.at = 24;
    CHECK_EQ(r.w(), kOk);
    r.post(), r.d();
    CHECK(r.s() == big);
    // And from the guest.
    std::reverse(big.begin(), big.end());
    CHECK(g.send(rpc(6, kNfs, 3, 7, Args().s(h).d(0).w(30000).w(2).s(big)), 2049));
    r = Reply{g.receive()};
    CHECK(r.b.size() > 28);
    CHECK(Guest::read_host(g.dir / "big") == big);
    // Other ports and addresses are not this server's.
    CHECK(!g.send(Bytes(4000), 53));
    CHECK(!g.send(Bytes(40), 2049, 1500, 0x0A000203));
}

#endif
