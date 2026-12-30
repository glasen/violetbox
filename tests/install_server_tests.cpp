// SPDX-License-Identifier: GPL-2.0-or-later
// The server for installing IRIX over the network, seen from the guest.
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "net/install_server.h"
#include "test.h"

using namespace vb;
namespace fs = std::filesystem;

namespace {

using Frame = std::vector<u8>;
constexpr u32 kGuest = 0x0A00020F, kServer = 0x0A000202;

u32 be(const Frame& f, std::size_t at, unsigned n) {
    u32 v = 0;
    for (unsigned i = 0; i < n; ++i) v = v << 8 | f.at(at + i);
    return v;
}
void set(Frame& f, std::size_t at, u32 v, unsigned n) {
    for (unsigned i = 0; i < n; ++i) f.at(at + i) = static_cast<u8>(v >> (8 * (n - 1 - i)));
}

// Ones' complement sum of a received packet with its pseudo header: 0xFFFF when right.
u32 checksum(const Frame& f) {
    const std::size_t end = 14 + be(f, 16, 2);
    u32 sum = be(f, 23, 1) + static_cast<u32>(end - 34);
    for (std::size_t i = 26; i < end; ++i) sum += static_cast<u32>(f[i]) << (i & 1 ? 0 : 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return sum;
}

struct Client {
    fs::path root = fs::temp_directory_path() / "vb_install_test";
    std::string big;
    std::vector<Frame> got;
    s64 now = 1000;
    net::InstallServer server;

    static fs::path prepare(const fs::path& root) {
        fs::remove_all(root);
        fs::create_directories(root / "in" / "dist");
        std::ofstream(root / "secret") << "secret";
        std::string s;
        for (unsigned i = 0; i < 100000; ++i) s += static_cast<char>(i * 7 + i / 251);
        std::ofstream(root / "in" / "dist" / "sa", std::ios::binary) << s;
        return root / "in";
    }
    Client() : server(prepare(root).string(), [this](const u8* p, std::size_t n) { got.emplace_back(p, p + n); }) {
        std::ifstream f(root / "in" / "dist" / "sa", std::ios::binary);
        big.assign(std::istreambuf_iterator<char>(f), {});
    }
    ~Client() { fs::remove_all(root); }

    bool send(u8 protocol, const Frame& segment, u32 to = kServer) {
        Frame f(34);
        set(f, 6, 0x0800690C, 4), set(f, 12, 0x0800, 2), f[14] = 0x45, f[23] = protocol;
        set(f, 16, static_cast<u32>(20 + segment.size()), 2), set(f, 26, kGuest, 4), set(f, 30, to, 4);
        f.insert(f.end(), segment.begin(), segment.end());
        if (f.size() < 60) f.resize(60);
        return server.frame(f.data(), f.size(), now);
    }
    bool udp(u16 from, u16 to, const Frame& data) {
        Frame s(8);
        set(s, 0, from, 2), set(s, 2, to, 2), set(s, 4, static_cast<u32>(8 + data.size()), 2);
        s.insert(s.end(), data.begin(), data.end());
        return send(17, s);
    }
    static Frame bytes(const std::string& s) { return Frame(s.begin(), s.end()); }

    // Reads a file; every `lose`th block is lost on the way.
    std::string tftp(const std::string& name, unsigned lose = 0) {
        got.clear();
        udp(2000, 69, bytes(std::string("\0\1", 2) + name + std::string("\0octet\0", 7)));
        std::string file;
        unsigned count = 0;
        for (u32 block = 1; !got.empty();) {
            const Frame f = got.back();
            got.clear();
            CHECK_EQ(checksum(f), 0xFFFFu);
            if (be(f, 42, 2) != 3) return "error";
            if (lose && ++count % lose == 0) {
                now += 1100;
                server.tick(now);
                continue;
            }
            CHECK_EQ(be(f, 44, 2), block);
            const std::size_t n = be(f, 38, 2) - 12;
            file.append(reinterpret_cast<const char*>(&f[46]), n);
            udp(2000, static_cast<u16>(be(f, 34, 2)), {0, 4, static_cast<u8>(block >> 8), static_cast<u8>(block)});
            ++block;
            if (n < 512) break;
        }
        return file;
    }

    u32 seq = 5000, ack = 0, window = 16384;
    int pause = 0;  // looks at the server, reading nothing, half way through
    bool tcp(u8 flags, const std::string& data = "", u16 from = 1000, u16 to = 514) {
        Frame s(20);
        set(s, 0, from, 2), set(s, 2, to, 2), set(s, 4, seq, 4), set(s, 8, ack, 4), s[12] = 0x50, s[13] = flags;
        set(s, 14, window, 2);
        s.insert(s.end(), data.begin(), data.end());
        seq += static_cast<u32>(data.size()) + (flags & 3 ? 1 : 0);
        return send(6, s);
    }
    // Runs commands in the remote shell; about one in `lose` segments to the guest is lost.
    std::string rsh(const std::string& command, const std::string& input, unsigned lose = 0) {
        got.clear();
        seq += 1000, ack = 0;
        tcp(2);
        CHECK_EQ(got.size(), 1u);
        CHECK_EQ(be(got[0], 47, 1), 0x12u);
        ack = be(got[0], 38, 4) + 1;
        got.clear();
        tcp(16);
        tcp(24, std::string("0\0root\0guest\0", 13) + command + std::string(1, '\0'));
        if (!input.empty()) tcp(24, input);
        std::string out;
        unsigned random = 1;
        for (int rounds = 0; rounds < 10000; ++rounds) {
            std::vector<Frame> in;
            in.swap(got);
            if (pause && out.size() > 50000) {
                window = --pause ? 0 : 16384;
                now += 500;
                server.tick(now);
                tcp(16);
                continue;
            }
            if (in.empty()) {
                now += 500;
                server.tick(now);
                in.swap(got);
            }
            for (const Frame& f : in) {
                CHECK_EQ(checksum(f), 0xFFFFu);
                const std::size_t n = be(f, 16, 2) - 20 - (f[46] >> 4) * 4u;
                random = random * 1103515245u + 12345u;
                if (lose && n && (random >> 16) % lose == 0) continue;
                if (be(f, 38, 4) != ack) {
                    tcp(16);
                    continue;
                }
                out.append(reinterpret_cast<const char*>(&f[54]), n);
                ack += static_cast<u32>(n);
                if (f[47] & 1) {
                    ++ack;
                    tcp(17);
                    return out;
                }
                tcp(16);
            }
        }
        return out + "(no end)";
    }
};

}  // namespace

TEST(install_server_answers_bootp_for_files_it_has) {
    Client c;
    Frame r(300);
    r[0] = r[1] = 1, r[2] = 6;
    set(r, 4, 0x12345678, 4);
    const std::string file = "/dist/sa";
    std::copy(file.begin(), file.end(), r.begin() + 108);
    CHECK(c.udp(68, 67, r));
    CHECK_EQ(c.got.size(), 1u);
    const Frame f = c.got[0];
    CHECK_EQ(checksum(f), 0xFFFFu);
    CHECK_EQ(be(f, 42, 1), 2u);
    CHECK_EQ(be(f, 46, 4), 0x12345678u);
    CHECK_EQ(be(f, 58, 4), kGuest);
    CHECK_EQ(be(f, 62, 4), kServer);
    CHECK_EQ(be(f, 30, 4), 0xFFFFFFFFu);
    set(r, 12, kGuest, 4);  // with an address of its own it expects the answer there
    c.udp(68, 67, r);
    CHECK_EQ(be(c.got.at(1), 30, 4), kGuest);
    r[108 + 6] = 'x';
    c.udp(68, 67, r);
    CHECK_EQ(c.got.size(), 2u);
}

TEST(install_server_sends_files_by_tftp) {
    Client c;
    CHECK(c.tftp("/dist/sa") == c.big);
    CHECK(c.tftp("dist/sa", 7) == c.big);
    CHECK(c.tftp("/dist/none") == "error");
}

TEST(install_server_stays_in_its_folder) {
    Client c;
    CHECK(c.server.resolve("/dist/../dist/sa") == fs::canonical(c.root / "in/dist/sa").string());
    CHECK(c.server.resolve("/../secret").empty());
    CHECK(c.server.resolve((c.root / "secret").string()).empty());
    std::error_code ec;
    fs::create_symlink(c.root / "secret", c.root / "in" / "link", ec);
    CHECK(c.server.resolve("/link").empty());
    CHECK(c.tftp("/../secret") == "error");
    CHECK(c.rsh("cat /../secret", "").find("secret:") != std::string::npos);
}

TEST(install_server_runs_the_commands_of_inst) {
    Client c;
    const std::string ok(1, '\0');  // rshd's word that the command has begun
    CHECK(c.rsh("exec /bin/sh", "echo abc|dd iseek=0 ; ( status=$? ; trap '' 2 ; echo 'Done\\c' ; echo 'Done'$status'\\c' 1>&2 )\nexit\n") ==
          ok + "abc\n0+1 records in\n0+1 records out\nDoneDone0" ||
          c.rsh("exec /bin/sh", "echo abc|dd iseek=0 2>/dev/null\nexit\n") == ok + "abc\n");
    CHECK(c.rsh("dd if=/dist/sa bs=1000 iseek=3 count=2 2>/dev/null", "") == ok + c.big.substr(3000, 2000));
    CHECK(c.rsh("cat /dist/sa", "") == ok + c.big);
    CHECK(c.rsh("cat /dist/sa", "", 5) == ok + c.big);
    const std::string ls = c.rsh("ls -inldL /dist/sa", "");
    CHECK(ls.find(" 100000 ") != std::string::npos && ls.find("-rw") != std::string::npos);
    CHECK(c.rsh("rm /dist/sa", "") == ok + "rm: Command not found.\n");
    CHECK(fs::exists(c.root / "in/dist/sa"));
}

// inst goes to another place in a file by interrupting dd, with a byte on
// the connection for standard error, and starting it anew.
TEST(install_server_interrupts_a_transfer) {
    Client c;
    c.tcp(2);
    c.ack = be(c.got.at(0), 38, 4) + 1;
    c.tcp(16);
    c.got.clear();
    c.tcp(24, std::string("999\0", 4));
    const u32 main_seq = c.seq, main_ack = c.ack;
    Frame syn;
    for (const Frame& f : c.got)
        if (f[47] == 2) syn = f;
    CHECK_EQ(syn.size() ? be(syn, 36, 2) : 0u, 999u);
    const u16 back = static_cast<u16>(be(syn, 34, 2));
    CHECK(back >= 512 && back < 1024);
    c.seq = 77, c.ack = be(syn, 38, 4) + 1;
    c.tcp(0x12, "", 999, back);
    const u32 err_seq = c.seq, err_ack = c.ack;
    c.seq = main_seq, c.ack = main_ack;
    c.tcp(24, std::string("root\0guest\0/bin/sh\0", 19));
    c.got.clear();
    c.tcp(24, "dd if=/dist/sa ; echo end\n");
    const u32 after = c.seq;
    c.seq = err_seq, c.ack = err_ack;
    c.tcp(24, "\2", 999, back);
    c.seq = after, c.ack = main_ack;
    std::string out;
    for (int i = 0; i < 1000 && out.find("end\n") == std::string::npos; ++i) {
        std::vector<Frame> in;
        in.swap(c.got);
        if (in.empty()) {
            c.now += 500;
            c.server.tick(c.now);
            in.swap(c.got);
        }
        for (const Frame& f : in) {
            if (be(f, 36, 2) != 1000) continue;
            const std::size_t n = be(f, 16, 2) - 20 - (f[46] >> 4) * 4u;
            if (be(f, 38, 4) == c.ack) out.append(reinterpret_cast<const char*>(&f[54]), n), c.ack += static_cast<u32>(n);
            c.tcp(16);
        }
    }
    CHECK(out.size() > 4 && out.substr(out.size() - 4) == "end\n");
    CHECK(out.size() < 60000);  // of the 100000 in the file
}

// inst stops reading when it asks something, for as long as the user thinks.
TEST(install_server_waits_for_the_user) {
    Client c;
    c.pause = 2000;  // a quarter of an hour
    CHECK(c.rsh("cat /dist/sa", "") == std::string(1, '\0') + c.big);
}
