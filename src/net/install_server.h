// SPDX-License-Identifier: GPL-2.0-or-later
// What an SGI needs of a server to install IRIX over the network, out of a
// folder on the host and without any of the host's own services: BOOTP and
// TFTP for the PROM (fx, sash and the miniroot), and rsh on TCP port 514 for
// inst, which reads its distributions with dd, ls and echo. Read-only, and
// nothing outside the folder can be reached. It answers as 10.0.2.2, the
// address the user-mode network uses for the host, by taking the guest's
// frames for these ports before libslirp sees them.
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/types.h"

namespace vb::net {

class InstallServer {
public:
    using Deliver = std::function<void(const u8*, std::size_t)>;

    InstallServer(std::string folder, Deliver deliver);
    ~InstallServer();

    // A frame from the guest. True if it was for this server.
    bool frame(const u8* data, std::size_t length, s64 now_ms);
    // Repeats what the guest has not acknowledged; call it now and then.
    void tick(s64 now_ms);

    // The file or folder a guest's path names, or empty if there is none or
    // it lies outside the folder served.
    std::string resolve(const std::string& path) const;
    // The paths of what can be installed from: the folders with the installation tools ("sa") in them.
    std::vector<std::string> distributions() const;

private:
    struct Tcp;
    struct Shell;
    struct Tftp {
        std::string path;
        u64 size = 0;
        u16 client_port = 0;
        u32 block = 0;  // the one sent last
        s64 sent = 0;
        int tries = 0;
    };

    void bootp(const u8* p, std::size_t n);
    void tftp_request(const u8* p, std::size_t n, u16 from, s64 now);
    void tftp_packet(const u8* p, std::size_t n, u16 port, s64 now);
    void tftp_block(u16 port, s64 now);
    void send_udp(u16 from, u16 to, const std::vector<u8>& payload, bool broadcast);
    void send_ip(u8 protocol, const std::vector<u8>& segment, bool broadcast);

    bool tcp(const u8* p, std::size_t n, s64 now);
    void tcp_send(Tcp& c, u8 flags, const u8* data, std::size_t n, u32 seq);
    void tcp_push(Tcp& c, s64 now);
    void shell_input(Shell& s, s64 now);

    std::string folder_;  // canonical
    Deliver deliver_;
    u8 guest_mac_[6] = {};
    u32 guest_ip_ = 0;
    // Not above 32767: the R3000 Indigo's PROM takes ports for signed numbers.
    static constexpr u16 kFirstTftpPort = 20000;
    u16 ip_id_ = 1, next_tftp_port_ = kFirstTftpPort, next_back_port_ = 1023;
    std::map<u16, Tftp> tftp_;                          // by the server's port
    std::map<u32, std::unique_ptr<Tcp>> tcp_;           // by server port and guest port
    std::vector<std::unique_ptr<Shell>> shells_;
};

}  // namespace vb::net
