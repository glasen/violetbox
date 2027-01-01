// SPDX-License-Identifier: GPL-2.0-or-later
#include "net/install_server.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>

#include "core/log.h"

namespace vb::net {

namespace fs = std::filesystem;

namespace {

constexpr u32 kServerIp = 0x0A000202, kGuestIp = 0x0A00020F, kNetmask = 0xFFFFFF00;
constexpr u8 kServerMac[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};  // as libslirp has it
constexpr u16 kBootpServer = 67, kBootpClient = 68, kTftp = 69, kShell = 514;
constexpr u8 kFin = 1, kSyn = 2, kRst = 4, kPsh = 8, kAck = 16;
constexpr std::size_t kWindow = 24 * 1024;  // what may be on its way to the guest
constexpr s64 kRetryMs = 400;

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

std::string text_at(const u8* p, std::size_t n) {
    const u8* end = std::find(p, p + n, u8{0});
    return std::string(p, end);
}

// The words of a command line. Operators (| ; && || & ( ) < > and newline)
// are words of their own, marked so that a quoted one is not mistaken for one.
struct Word {
    std::string text;
    bool op = false;
};

std::vector<Word> words_of(const std::string& line) {
    std::vector<Word> out;
    std::string w;
    bool in_word = false;
    const auto end_word = [&] {
        if (in_word) out.push_back({w, false});
        w.clear(), in_word = false;
    };
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\'' || c == '"') {
            in_word = true;
            for (++i; i < line.size() && line[i] != c; ++i) {
                if (c == '"' && line[i] == '\\' && i + 1 < line.size() && std::strchr("\"\\$`", line[i + 1])) ++i;
                w += line[i];
            }
        } else if (c == '\\' && i + 1 < line.size()) {
            w += line[++i], in_word = true;
        } else if (c == ' ' || c == '\t') {
            end_word();
        } else if (std::strchr("|;&()<>\n", c)) {
            const bool number = (c == '<' || c == '>') && w.size() == 1 && w[0] >= '0' && w[0] <= '9';
            std::string op = number ? w : "";
            if (number) w.clear(), in_word = false;
            end_word();
            op += c;
            if (i + 1 < line.size() && ((line[i + 1] == c && c != '(' && c != ')' && c != '\n' && c != ';') || (c == '>' && line[i + 1] == '&')))
                op += line[++i];
            out.push_back({op, true});
        } else {
            w += c, in_word = true;
        }
    }
    end_word();
    return out;
}

u64 number(const std::string& s) {
    char* end = nullptr;
    u64 v = std::strtoull(s.c_str(), &end, 10);
    if (*end == 'k') v *= 1024;
    else if (*end == 'b') v *= 512;
    else if (*end == 'w') v *= 2;
    else if (*end == 'm') v *= 1024 * 1024;
    return v;
}

}  // namespace

// One TCP connection. The link loses nothing on the way, but the guest's
// interface may: everything is kept until it is acknowledged.
struct InstallServer::Tcp {
    u16 port = 0, guest_port = 0;
    bool open = false, active = false;  // active: this end opened it
    u32 una = 0, nxt = 0, rcv = 0;      // oldest unacknowledged, next to send, next expected
    u32 window = 0;
    std::size_t mss = 1460;
    std::string in;
    std::deque<u8> out;                 // from `una` on (the SYN and FIN apart)
    // What is still to be read into `out`: bytes, or a stretch of a file.
    struct Piece {
        std::string bytes, path;
        u64 at = 0, left = 0;
    };
    std::deque<Piece> pieces;
    std::ifstream file;
    std::string file_path;
    bool close_after = false, fin_sent = false, guest_done = false, dead = false;
    int duplicates = 0, tries = 0;
    u32 recover = 0;                    // a loss is not looked for again until this is acknowledged
    s64 moved = 0;                      // when `una` last advanced or data was resent
    Shell* shell = nullptr;

    void write(const std::string& s) {
        if (!s.empty()) pieces.push_back({s, "", 0, s.size()});
    }
    void write_file(const std::string& path, u64 at, u64 n) {
        if (n) pieces.push_back({"", path, at, n});
    }
    void fill() {
        while (out.size() < kWindow && !pieces.empty()) {
            Piece& p = pieces.front();
            const std::size_t n = static_cast<std::size_t>(std::min<u64>(p.left, kWindow));
            std::vector<char> buf(n);
            if (p.path.empty()) {
                std::copy_n(p.bytes.begin() + static_cast<std::ptrdiff_t>(p.at), n, buf.begin());
            } else {
                if (file_path != p.path) {
                    file.close(), file.clear();
                    file.open(p.path, std::ios::binary);
                    file_path = p.path;
                }
                file.clear();
                file.seekg(static_cast<std::streamoff>(p.at));
                file.read(buf.data(), static_cast<std::streamsize>(n));
                if (static_cast<std::size_t>(file.gcount()) != n) {  // it shrank: end the connection, not send rubbish
                    VB_LOG(Error, "install", "cannot read %s", p.path.c_str());
                    pieces.clear(), close_after = true;
                    return;
                }
            }
            out.insert(out.end(), buf.begin(), buf.end());
            p.at += n, p.left -= n;
            if (!p.left) pieces.pop_front();
        }
    }
};

// One rsh session: the command given, or with "/bin/sh" those on its input.
struct InstallServer::Shell {
    Tcp* main = nullptr;
    Tcp* err = nullptr;  // rsh's second connection, for standard error
    int stage = 0;       // 0: the port for `err`, 1: the names and command, 2: running
    bool script = false;
    bool ended = false;
    int status = 0;
};

InstallServer::InstallServer(std::string folder, Deliver deliver) : deliver_(std::move(deliver)) {
    std::error_code ec;
    folder_ = fs::canonical(folder, ec).string();
    if (ec) folder_.clear();
    guest_ip_ = kGuestIp;
}

InstallServer::~InstallServer() = default;

std::string InstallServer::resolve(const std::string& path) const {
    if (folder_.empty()) return "";
    std::error_code ec;
    const fs::path root(folder_);
    const fs::path p = fs::canonical(root / fs::path(path).relative_path(), ec);
    if (ec) return "";
    const auto end = std::mismatch(root.begin(), root.end(), p.begin(), p.end());
    return end.first == root.end() ? p.string() : "";
}

std::vector<std::string> InstallServer::distributions() const {
    constexpr int kDeepest = 3;  // such as disc1/overlay/dist
    std::vector<std::string> found;
    std::error_code ec;
    const std::function<void(const std::string&, int)> search = [&](const std::string& path, int depth) {
        const std::string folder = resolve(path), tools = resolve(path + "/sa");
        if (!tools.empty() && fs::is_regular_file(tools, ec)) return found.push_back(path);
        if (folder.empty() || depth == kDeepest) return;
        for (fs::directory_iterator i(folder, ec), end; !ec && i != end; i.increment(ec))
            if (std::error_code none; i->is_directory(none)) search(path + "/" + i->path().filename().string(), depth + 1);
        ec.clear();
    };
    search("", 0);
    // Whole systems first: patches lie deeper.
    const auto place = [](const std::string& path) { return std::pair(std::count(path.begin(), path.end(), '/'), path); };
    std::sort(found.begin(), found.end(), [&](const auto& a, const auto& b) { return place(a) < place(b); });
    return found;
}

// --- Frames ---------------------------------------------------------------

void InstallServer::send_ip(u8 protocol, const std::vector<u8>& segment, bool broadcast) {
    std::vector<u8> f(34 + segment.size());
    if (broadcast) std::fill_n(f.begin(), 6, u8{0xFF});
    else std::copy_n(guest_mac_, 6, f.begin());
    std::copy_n(kServerMac, 6, f.begin() + 6);
    put16(&f[12], 0x0800);
    u8* ip = &f[14];
    ip[0] = 0x45, ip[8] = 64, ip[9] = protocol;
    put16(ip + 2, static_cast<u32>(20 + segment.size()));
    put16(ip + 4, ip_id_++);
    put32(ip + 12, kServerIp);
    put32(ip + 16, broadcast ? 0xFFFFFFFFu : guest_ip_);
    put16(ip + 10, fold(sum16(ip, 20)));
    std::copy(segment.begin(), segment.end(), f.begin() + 34);
    // The checksum, over a header of the addresses too.
    const u32 pseudo = sum16(ip + 12, 8, protocol + static_cast<u32>(segment.size()));
    u16 sum = fold(sum16(&f[34], segment.size(), pseudo));
    if (protocol == 17 && !sum) sum = 0xFFFF;
    put16(&f[34 + (protocol == 17 ? 6u : 16u)], sum);
    if (f.size() < 60) f.resize(60);
    deliver_(f.data(), f.size());
}

void InstallServer::send_udp(u16 from, u16 to, const std::vector<u8>& payload, bool broadcast) {
    std::vector<u8> s(8 + payload.size());
    put16(&s[0], from), put16(&s[2], to), put16(&s[4], static_cast<u32>(s.size()));
    std::copy(payload.begin(), payload.end(), s.begin() + 8);
    send_ip(17, s, broadcast);
}

bool InstallServer::frame(const u8* f, std::size_t length, s64 now) {
    if (length < 42 || get16(f + 12) != 0x0800 || (f[14] & 0xF0) != 0x40) return false;
    const u8* ip = f + 14;
    const std::size_t header = (ip[0] & 15) * 4u, total = get16(ip + 2);
    if (header < 20 || total < header + 8 || total > length - 14 || (get16(ip + 6) & 0x3FFF)) return false;
    const u32 to = get32(ip + 16);
    const u8* p = ip + header;
    const std::size_t n = total - header;
    const auto from_guest = [&] {
        std::copy_n(f + 6, 6, guest_mac_);
        if (const u32 a = get32(ip + 12)) guest_ip_ = a;
    };
    if (ip[9] == 17) {
        const u16 from_port = get16(p), port = get16(p + 2);
        const std::size_t size = get16(p + 4);
        if (size < 8 || size > n) return false;
        if (port == kBootpServer && (to == 0xFFFFFFFFu || to == kServerIp || to == (kServerIp | ~kNetmask))) {
            std::copy_n(f + 6, 6, guest_mac_);
            bootp(p + 8, size - 8);
            return true;
        }
        if (to != kServerIp) return false;
        if (port == kTftp) {
            from_guest();
            tftp_request(p + 8, size - 8, from_port, now);
            return true;
        }
        if (tftp_.count(port)) {
            tftp_packet(p + 8, size - 8, port, now);
            return true;
        }
        return false;
    }
    if (ip[9] == 6 && to == kServerIp && n >= 20) {
        const u16 port = get16(p + 2);
        if (port != kShell && !tcp_.count(static_cast<u32>(port) << 16 | get16(p))) return false;
        from_guest();
        return tcp(p, n, now);
    }
    return false;
}

void InstallServer::tick(s64 now) {
    for (auto it = tftp_.begin(); it != tftp_.end();) {
        Tftp& t = it->second;
        if (now - t.sent > 1000) {
            if (++t.tries > 8) {
                it = tftp_.erase(it);
                continue;
            }
            tftp_block(it->first, now);
        }
        ++it;
    }
    for (auto& [key, c] : tcp_) {
        if (now - c->moved <= kRetryMs || (c->nxt == c->una && c->out.empty() && c->pieces.empty())) continue;
        c->moved = now;
        if (++c->tries > 100) c->dead = true;
        if (!c->open) {  // a SYN of ours
            tcp_send(*c, c->active ? kSyn : static_cast<u8>(kSyn | kAck), nullptr, 0, c->una);
            continue;
        }
        c->recover = c->nxt;
        c->nxt = c->una, c->fin_sent = false;
        if (!c->window) {  // probe a closed window
            c->window = 1;
        }
        tcp_push(*c, now);
    }
    for (auto it = shells_.begin(); it != shells_.end();) {
        Shell& s = **it;
        const auto over = [](const Tcp* c) { return !c || c->dead; };
        if (over(s.main)) {
            if (s.err) s.err->close_after = true, tcp_push(*s.err, now);
            for (auto& [key, c] : tcp_)
                if (c->shell == &s) c->shell = nullptr;
            it = shells_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = tcp_.begin(); it != tcp_.end();) {
        if (it->second->dead && !it->second->shell) it = tcp_.erase(it);
        else ++it;
    }
}

// --- BOOTP and TFTP -------------------------------------------------------

void InstallServer::bootp(const u8* p, std::size_t n) {
    if (n < 236 || p[0] != 1) return;
    const std::string file = text_at(p + 108, 128);
    const std::string found = file.empty() ? "" : resolve(file);
    VB_LOG(Info, "install", "BOOTP: \"%s\"%s", file.c_str(), file.empty() || !found.empty() ? "" : " (not in the folder)");
    std::vector<u8> r(300);
    std::copy_n(p, 236, r.begin());
    r[0] = 2;
    const u32 own = get32(p + 12);  // the address it has already (the PROM's netaddr)
    put32(&r[16], own ? own : kGuestIp);
    put32(&r[20], kServerIp);
    put32(&r[24], 0);
    // The name of the server the guest asked for stays: this one is any.
    if (!r[44]) std::memcpy(&r[44], "host", 4);
    static constexpr u8 kOptions[] = {99, 130, 83, 99, 1, 4, 255, 255, 255, 0, 3, 4, 10, 0, 2, 2, 6, 4, 10, 0, 2, 3, 255};
    std::copy(std::begin(kOptions), std::end(kOptions), r.begin() + 236);
    if (!file.empty() && found.empty()) return;  // as a server without the file does
    if (own) guest_ip_ = own;
    send_udp(kBootpServer, kBootpClient, r, !own);
}

void InstallServer::tftp_request(const u8* p, std::size_t n, u16 from, s64 now) {
    if (n < 4 || get16(p) != 1) return;
    const std::string name = text_at(p + 2, n - 2);
    const std::string path = resolve(name);
    std::error_code ec;
    if (path.empty() || !fs::is_regular_file(path, ec)) {
        VB_LOG(Warn, "install", "TFTP: no file \"%s\"", name.c_str());
        std::vector<u8> r = {0, 5, 0, 1};
        for (const char c : std::string("File not found")) r.push_back(static_cast<u8>(c));
        r.push_back(0);
        send_udp(kTftp, from, r, false);
        return;
    }
    for (auto it = tftp_.begin(); it != tftp_.end();) it = it->second.client_port == from ? tftp_.erase(it) : std::next(it);
    const u16 port = next_tftp_port_++;
    if (next_tftp_port_ >= 32768) next_tftp_port_ = kFirstTftpPort;
    Tftp t;
    t.path = path, t.size = fs::file_size(path, ec), t.client_port = from, t.block = 1;
    VB_LOG(Info, "install", "TFTP: %s, %llu bytes", name.c_str(), static_cast<unsigned long long>(t.size));
    tftp_[port] = t;
    tftp_block(port, now);
}

void InstallServer::tftp_packet(const u8* p, std::size_t n, u16 port, s64 now) {
    if (n < 4) return;
    Tftp& t = tftp_[port];
    if (get16(p) == 5) {  // it has what it wants
        tftp_.erase(port);
        return;
    }
    if (get16(p) != 4 || get16(p + 2) != (t.block & 0xFFFF)) return;
    if (u64{t.block} * 512 > t.size) {  // the last block was short
        tftp_.erase(port);
        return;
    }
    ++t.block, t.tries = 0;
    tftp_block(port, now);
}

void InstallServer::tftp_block(u16 port, s64 now) {
    Tftp& t = tftp_[port];
    const u64 at = u64{t.block - 1} * 512;
    std::vector<u8> r(4 + static_cast<std::size_t>(std::min<u64>(512, t.size - at)));
    put16(&r[0], 3), put16(&r[2], t.block);
    if (r.size() > 4) {
        std::ifstream f(t.path, std::ios::binary);
        f.seekg(static_cast<std::streamoff>(at));
        f.read(reinterpret_cast<char*>(&r[4]), static_cast<std::streamsize>(r.size() - 4));
    }
    t.sent = now;
    send_udp(port, t.client_port, r, false);
}

// --- TCP ------------------------------------------------------------------

void InstallServer::tcp_send(Tcp& c, u8 flags, const u8* data, std::size_t n, u32 seq) {
    const std::size_t header = (flags & kSyn) ? 24 : 20;
    std::vector<u8> s(header + n);
    put16(&s[0], c.port), put16(&s[2], c.guest_port);
    put32(&s[4], seq);
    if (flags & kAck) put32(&s[8], c.rcv);
    s[12] = static_cast<u8>(header / 4 << 4), s[13] = flags;
    put16(&s[14], 32768);
    if (flags & kSyn) s[20] = 2, s[21] = 4, put16(&s[22], 1460);
    if (n) std::copy_n(data, n, s.begin() + static_cast<std::ptrdiff_t>(header));
    send_ip(6, s, false);
}

// Sends what the window allows.
void InstallServer::tcp_push(Tcp& c, s64 now) {
    if (!c.open || c.dead) return;
    c.fill();
    const std::size_t window = std::min<std::size_t>(c.window, kWindow);
    std::vector<u8> buf;
    if (c.fin_sent) return;
    std::size_t sent = c.nxt - c.una;
    if (c.nxt == c.una) c.moved = now;
    while (sent < c.out.size() && sent < window) {
        const std::size_t n = std::min({c.mss, c.out.size() - sent, window - sent});
        buf.assign(c.out.begin() + static_cast<std::ptrdiff_t>(sent), c.out.begin() + static_cast<std::ptrdiff_t>(sent + n));
        tcp_send(c, sent + n == c.out.size() ? static_cast<u8>(kAck | kPsh) : kAck, buf.data(), n, c.nxt);
        c.nxt += static_cast<u32>(n), sent += n;
    }
    if (c.close_after && c.pieces.empty() && sent == c.out.size()) {
        tcp_send(c, kFin | kAck, nullptr, 0, c.nxt);
        ++c.nxt, c.fin_sent = true;
    }
}

bool InstallServer::tcp(const u8* p, std::size_t n, s64 now) {
    const u16 guest_port = get16(p), port = get16(p + 2);
    const u32 key = static_cast<u32>(port) << 16 | guest_port;
    const u32 seq = get32(p + 4), ack = get32(p + 8);
    const std::size_t header = (p[12] >> 4) * 4u;
    const u8 flags = p[13];
    if (header < 20 || header > n) return true;
    p += header, n -= header;
    std::size_t mss = 536;
    if (flags & kSyn)
        for (const u8* o = p - header + 20; o + 1 < p && *o;) {
            if (*o == 1) {
                ++o;
                continue;
            }
            if (*o == 2 && o + 4 <= p) mss = get16(o + 2);
            if (o[1] < 2) break;
            o += o[1];
        }

    auto it = tcp_.find(key);
    if (port == kShell && (flags & (kSyn | kAck)) == kSyn && (it == tcp_.end() || it->second->open)) {
        if (it != tcp_.end()) {  // the port used again
            it->second->dead = true;
            tick(now);
            tcp_.erase(key);
        }
        auto c = std::make_unique<Tcp>();
        c->port = port, c->guest_port = guest_port;
        c->rcv = seq + 1, c->window = get16(p - header + 14), c->mss = std::min<std::size_t>(mss, 1460);
        c->una = c->nxt = c->recover = static_cast<u32>(now) * 64000u;
        c->moved = now;
        auto s = std::make_unique<Shell>();
        s->main = c.get(), c->shell = s.get();
        shells_.push_back(std::move(s));
        tcp_send(*c, kSyn | kAck, nullptr, 0, c->nxt++);
        tcp_[key] = std::move(c);
        return true;
    }
    if (it == tcp_.end()) {
        if (!(flags & kRst)) {
            Tcp none;
            none.port = port, none.guest_port = guest_port;
            none.rcv = seq + static_cast<u32>(n) + ((flags & (kSyn | kFin)) ? 1 : 0);
            tcp_send(none, kRst | kAck, nullptr, 0, (flags & kAck) ? ack : 0);
        }
        return true;
    }
    Tcp& c = *it->second;
    if (n || (flags & ~kAck)) VB_LOG(Debug, "install", "TCP %u->%u flags %02x, %zu bytes, urgent %u", guest_port, port, flags, n, get16(p - header + 18));
    if (flags & kRst) {
        c.dead = true;
        tick(now);
        return true;
    }
    if (c.active && !c.open) {  // the answer to our SYN
        if ((flags & (kSyn | kAck)) != (kSyn | kAck) || ack != c.nxt) return true;
        c.rcv = seq + 1, c.mss = std::min<std::size_t>(mss, 1460);
        c.open = true, c.una = ack, c.window = get16(p - header + 14), c.moved = now;
        tcp_send(c, kAck, nullptr, 0, c.nxt);
        if (c.shell) shell_input(*c.shell, now);
        tcp_push(c, now);
        return true;
    }
    if (flags & kSyn) {
        tcp_send(c, kAck, nullptr, 0, c.nxt);
        return true;
    }
    if (flags & kAck) {
        // It is still there, even if it takes nothing: inst stops reading in
        // the middle of a file while it waits for an answer from the user.
        if (c.open) c.tries = 0;
        if (!c.open && ack == c.nxt) c.open = true, c.una = ack, c.moved = now;
        else if (c.open) {
            const u32 room = static_cast<u32>(c.out.size()) + (c.close_after ? 1u : 0u);
            const u32 taken = ack - c.una;
            if (taken && taken <= room) {
                const std::size_t bytes = std::min<std::size_t>(taken, c.out.size());
                c.out.erase(c.out.begin(), c.out.begin() + static_cast<std::ptrdiff_t>(bytes));
                c.una = ack;
                if (static_cast<s32>(c.nxt - ack) < 0) c.nxt = ack;  // it had more than was resent
                c.moved = now, c.duplicates = c.tries = 0;
                if (taken > bytes) {  // our FIN too
                    c.fin_sent = true;
                    if (c.guest_done) c.dead = true;
                }
            } else if (!taken && !n && c.nxt != c.una && !(flags & kFin) && c.window == get16(p - header + 14) &&
                       static_cast<s32>(c.una - c.recover) >= 0 && ++c.duplicates == 3) {
                c.recover = c.nxt, c.duplicates = 0;
                c.nxt = c.una, c.fin_sent = false;
            }
        }
        c.window = get16(p - header + 14);
    }
    bool answer = n > 0;
    if (seq == c.rcv && !c.guest_done) {
        c.in.append(reinterpret_cast<const char*>(p), n);
        c.rcv += static_cast<u32>(n);
        if (flags & kFin) ++c.rcv, c.guest_done = true, answer = true;
    } else if (flags & kFin) {
        answer = true;
    }
    const u32 before = c.nxt;
    if (c.shell && c.shell->err == &c && n) {
        // A signal for the command that runs, here always an interrupt: what
        // it has still to read from a file is not wanted. inst does this to
        // go to another place in one.
        VB_LOG(Debug, "install", "rsh: signal %d", p[n - 1]);
        c.in.clear();
        std::erase_if(c.shell->main->pieces, [](const Tcp::Piece& piece) { return !piece.path.empty(); });
    }
    if (c.shell && c.open && (n || (flags & kFin))) shell_input(*c.shell, now);
    tcp_push(c, now);
    if (answer && c.nxt == before) tcp_send(c, kAck, nullptr, 0, c.nxt);
    if (c.guest_done && c.fin_sent && c.una == c.nxt) c.dead = true;
    if (c.dead) tick(now);
    return true;
}

// --- The remote shell -----------------------------------------------------

namespace {

// What a command writes: bytes, or a stretch of a file not yet read.
struct Out {
    std::string bytes, path;
    u64 at = 0, left = 0;
};

// `ls -l` as IRIX prints it: inst reads the size and, with -i, the inode.
std::string long_line(const std::string& path, const std::string& name, bool inode, bool numeric) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return "";
    char mode[11] = "----------";
    if (S_ISDIR(st.st_mode)) mode[0] = 'd';
    for (int i = 0; i < 9; ++i)
        if (st.st_mode >> (8 - i) & 1) mode[i + 1] = "rwxrwxrwx"[i];
    char date[32] = "";
    const std::time_t t = st.st_mtime;
    if (const std::tm* tm = std::localtime(&t)) {
        const bool recent = std::time(nullptr) - t < 180 * 86400;
        std::strftime(date, sizeof date, recent ? "%b %e %H:%M" : "%b %e  %Y", tm);
    }
    char line[256];
    std::snprintf(line, sizeof line, "%s %4lu %-8s %-8s %7llu %s ", mode, static_cast<unsigned long>(st.st_nlink), numeric ? "0" : "root",
                  numeric ? "0" : "sys", static_cast<unsigned long long>(st.st_size), date);
    char number[24] = "";
    if (inode) std::snprintf(number, sizeof number, "%10lu ", static_cast<unsigned long>(st.st_ino & 0x7FFFFFFF));
    return std::string(number) + line + name + "\n";
}

struct Runner {
    std::function<std::string(const std::string&)> resolve;
    std::vector<Out> out;
    std::string err;
    int status = 0;
    bool exit = false;

    static std::string flat(const std::vector<Out>& o, u64 limit = 1 << 20) {
        std::string s;
        for (const Out& p : o) {
            if (p.path.empty()) {
                s += p.bytes;
                continue;
            }
            std::string b(static_cast<std::size_t>(std::min(p.left, limit)), '\0');
            std::ifstream f(p.path, std::ios::binary);
            f.seekg(static_cast<std::streamoff>(p.at));
            f.read(b.data(), static_cast<std::streamsize>(b.size()));
            b.resize(static_cast<std::size_t>(f.gcount()));
            s += b;
        }
        return s;
    }

    static void records(std::string& err, u64 bytes, u64 bs) {
        const std::string n = std::to_string(bytes / bs) + "+" + (bytes % bs ? "1" : "0") + " records ";
        err += n + "in\n" + n + "out\n";
    }

    // One command. `in`: the output of the one before it in a pipe, or null.
    std::vector<Out> run(std::vector<std::string> a, const std::vector<Out>* in, bool& known) {
        known = true;
        status = 0;
        std::vector<Out> o;
        const auto text = [&](const std::string& s) { o.push_back({s, "", 0, s.size()}); };
        std::string name = a[0].substr(a[0].rfind('/') == std::string::npos ? 0 : a[0].rfind('/') + 1);
        if (name == "exec" && a.size() > 1) {
            a.erase(a.begin());
            return run(a, in, known);
        }
        if (name == "echo") {
            std::string s;
            bool newline = true;
            for (std::size_t i = 1; i < a.size(); ++i) {
                std::string w = a[i] == "$status" || a[i] == "$?" ? std::to_string(last) : a[i];
                for (const char* v : {"$status", "$?"})
                    for (auto at = w.find(v); at != std::string::npos; at = w.find(v)) w.replace(at, std::strlen(v), std::to_string(last));
                s += (i > 1 ? " " : "") + w;
            }
            if (s.size() >= 2 && s.compare(s.size() - 2, 2, "\\c") == 0) s.resize(s.size() - 2), newline = false;
            text(newline ? s + "\n" : s);
        } else if (name == "dd") {
            std::string file;
            u64 bs = 512, count = ~0ull, skip = 0;
            for (std::size_t i = 1; i < a.size(); ++i) {
                const auto eq = a[i].find('=');
                const std::string k = a[i].substr(0, eq), v = eq == std::string::npos ? "" : a[i].substr(eq + 1);
                if (k == "if") file = v;
                else if (k == "bs" || k == "ibs") bs = std::max<u64>(1, number(v));
                else if (k == "count") count = number(v);
                else if (k == "iseek" || k == "skip") skip = number(v);
            }
            u64 size = 0;
            const u64 most = count == ~0ull ? ~0ull : count * bs;
            if (file.empty()) {
                const std::string s = in ? flat(*in) : "";
                const std::string part = s.substr(static_cast<std::size_t>(std::min<u64>(skip * bs, s.size())), static_cast<std::size_t>(std::min<u64>(most, s.size())));
                size = part.size();
                text(part);
            } else {
                const std::string path = resolve(file);
                std::error_code ec;
                if (path.empty() || !fs::is_regular_file(path, ec)) {
                    err += "dd: cannot open " + file + ": No such file or directory\n";
                    status = 2;
                    return o;
                }
                const u64 all = fs::file_size(path, ec), at = std::min(all, skip * bs);
                size = std::min(all - at, most);
                o.push_back({"", path, at, size});
            }
            records(err, size, bs);
        } else if (name == "cat") {
            if (a.size() == 1 && in) o = *in;
            for (std::size_t i = 1; i < a.size(); ++i) {
                const std::string path = resolve(a[i]);
                std::error_code ec;
                if (path.empty() || !fs::is_regular_file(path, ec)) {
                    err += "cat: cannot open " + a[i] + ": No such file or directory\n";
                    status = 2;
                } else {
                    o.push_back({"", path, 0, fs::file_size(path, ec)});
                }
            }
        } else if (name == "ls") {
            bool all = false, longer = false, itself = false, inode = false, numeric = false;
            std::vector<std::string> paths;
            for (std::size_t i = 1; i < a.size(); ++i) {
                if (a[i].size() > 1 && a[i][0] == '-') {
                    for (const char c : a[i].substr(1)) {
                        all |= c == 'a' || c == 'A';
                        longer |= c == 'l' || c == 'n' || c == 'g' || c == 'o';
                        itself |= c == 'd';
                        inode |= c == 'i';
                        numeric |= c == 'n';
                    }
                } else {
                    paths.push_back(a[i]);
                }
            }
            if (paths.empty()) paths.push_back("/");
            std::string s;
            for (const std::string& p : paths) {
                const std::string path = resolve(p);
                std::error_code ec;
                if (path.empty()) {
                    err += "Cannot access " + p + ": No such file or directory\n";
                    status = 2;
                    continue;
                }
                const auto line = [&](const std::string& full, const std::string& shown) {
                    if (longer) s += long_line(full, shown, inode, numeric);
                    else s += shown + "\n";
                };
                if (itself || !fs::is_directory(path, ec)) {
                    line(path, p);
                    continue;
                }
                std::vector<std::string> names;
                if (all) names = {".", ".."};
                for (const auto& e : fs::directory_iterator(path, ec)) {
                    const std::string n = e.path().filename().string();
                    if (all || n[0] != '.') names.push_back(n);
                }
                std::sort(names.begin(), names.end());
                if (longer) s += "total 0\n";
                for (const std::string& n : names) line(n == ".." ? path : path + "/" + n, n);
            }
            text(s);
        } else if (name == "grep" || name == "fgrep" || name == "egrep") {
            const std::string s = in ? flat(*in, 64 << 20) : "";
            std::string found, pattern = a.size() > 1 ? a.back() : "";
            for (std::size_t at = 0; at < s.size();) {
                const std::size_t end = std::min(s.find('\n', at), s.size());
                const std::string l = s.substr(at, end - at);
                if (l.find(pattern) != std::string::npos) found += l + "\n";
                at = end + 1;
            }
            status = found.empty() ? 1 : 0;
            text(found);
        } else if (name == "pwd") {
            text("/\n");
        } else if (name == "exit" || name == "logout") {
            if (a.size() > 1) status = std::atoi(a[1].c_str());
            exit = true;
        } else if (name == "false") {
            status = 1;
        } else if (name != "true" && name != ":" && name != "trap" && name != "export" && name != "set" && name != "unset" && name != "umask" &&
                   !(a.size() == 1 && a[0].find('=') != std::string::npos)) {
            err += a[0] + ": Command not found.\n";
            status = 1;
            known = false;
        }
        return o;
    }

    int last = 0;  // the status `$?` stands for

    // A line of commands. False if one of them is not known.
    bool line(const std::string& l) {
        const std::vector<Word> w = words_of(l);
        bool all_known = true, skip = false;
        std::vector<Out> piped;
        bool have_pipe = false;
        std::vector<std::string> a;
        bool to_err = false, drop_out = false, drop_err = false, err_to_out = false;
        const auto finish = [&](const std::string& op) {
            if (!a.empty() && !skip) {
                const std::string err_before = err;
                bool known = true;
                std::vector<Out> o = run(a, have_pipe ? &piped : nullptr, known);
                all_known &= known;
                last = status;
                std::string said = err.substr(err_before.size());
                if (drop_err || err_to_out) err = err_before;
                if (err_to_out && !said.empty()) o.push_back({said, "", 0, said.size()});
                if (to_err) err += flat(o), o.clear();
                if (drop_out) o.clear();
                if (op == "|") piped = o;
                else out.insert(out.end(), o.begin(), o.end());
            }
            have_pipe = op == "|";
            if (op == "&&") skip = last != 0;
            else if (op == "||") skip = last == 0;
            else if (op != "|" && op != "(" && op != ")") skip = false;
            a.clear();
            to_err = drop_out = drop_err = err_to_out = false;
        };
        for (std::size_t i = 0; i < w.size() && !exit; ++i) {
            if (!w[i].op) {
                a.push_back(w[i].text);
                continue;
            }
            const std::string& op = w[i].text;
            if (op.find('>') != std::string::npos || op.find('<') != std::string::npos) {
                const std::string to = i + 1 < w.size() ? w[++i].text : "";
                if (op.find(">&") != std::string::npos) {
                    if (op[0] == '2' && to == "1") err_to_out = !drop_out, drop_err |= drop_out;
                    else if (to == "2") to_err = true;
                } else if (op.find('>') != std::string::npos) {
                    (op[0] == '2' ? drop_err : drop_out) = true;  // nothing is written: only /dev/null makes sense
                }
                continue;
            }
            finish(op);
        }
        if (!exit) finish("");
        return all_known;
    }
};

}  // namespace

void InstallServer::shell_input(Shell& s, s64 now) {
    Tcp& c = *s.main;
    if (s.stage == 0) {
        const auto end = c.in.find('\0');
        if (end == std::string::npos) return;
        const int back = std::atoi(c.in.c_str());
        c.in.erase(0, end + 1);
        s.stage = 1;
        if (back > 0 && back < 65536) {
            // The guest waits for this one before it says more, and wants it
            // to come from a privileged port.
            auto e = std::make_unique<Tcp>();
            e->port = next_back_port_, e->guest_port = static_cast<u16>(back);
            next_back_port_ = next_back_port_ > 700 ? static_cast<u16>(next_back_port_ - 1) : u16{1023};
            e->active = true, e->shell = &s, e->moved = now;
            e->una = e->nxt = e->recover = static_cast<u32>(now) * 64000u + 7;
            s.err = e.get();
            const u32 key = static_cast<u32>(e->port) << 16 | e->guest_port;
            tcp_[key] = std::move(e);
            tcp_send(*s.err, kSyn, nullptr, 0, s.err->nxt++);
        }
    }
    if (s.err && !s.err->open) return;
    const auto execute = [&](const std::string& line) {
        VB_LOG(Info, "install", "rsh: %s", line.c_str());
        Runner r;
        r.resolve = [this](const std::string& p) { return resolve(p); };
        r.last = s.status;
        if (!r.line(line)) VB_LOG(Warn, "install", "rsh: not understood: %s", line.c_str());
        s.status = r.last;
        for (const Out& o : r.out) {
            if (o.path.empty()) c.write(o.bytes);
            else c.write_file(o.path, o.at, o.left);
        }
        (s.err ? s.err : &c)->write(r.err);
        if (r.exit) s.ended = true;
    };
    if (s.stage == 1) {
        std::size_t at = 0;
        std::string field[3];
        for (std::string& f : field) {
            const auto end = c.in.find('\0', at);
            if (end == std::string::npos) return;
            f = c.in.substr(at, end - at);
            at = end + 1;
        }
        c.in.erase(0, at);
        s.stage = 2;
        VB_LOG(Info, "install", "rsh from %s as %s: \"%s\"", field[0].c_str(), field[1].c_str(), field[2].c_str());
        c.write(std::string(1, '\0'));
        const std::vector<Word> w = words_of(field[2]);
        std::string program;
        for (const Word& x : w)
            if (!x.op && x.text != "exec") {
                program = x.text;
                break;
            }
        program = program.substr(program.rfind('/') == std::string::npos ? 0 : program.rfind('/') + 1);
        s.script = w.size() <= 2 && (program == "sh" || program == "ksh" || program == "csh");
        if (!s.script) execute(field[2]), s.ended = true;
    }
    if (s.script && !s.ended) {
        for (auto end = c.in.find('\n'); end != std::string::npos && !s.ended; end = c.in.find('\n')) {
            const std::string line = c.in.substr(0, end);
            c.in.erase(0, end + 1);
            execute(line);
        }
        if (c.guest_done) s.ended = true;
    }
    if (s.ended) {
        c.close_after = true;
        if (s.err) s.err->close_after = true;
    }
    tcp_push(c, now);
    if (s.err) tcp_push(*s.err, now);
}

}  // namespace vb::net
