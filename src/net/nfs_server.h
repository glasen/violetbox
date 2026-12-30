// SPDX-License-Identifier: GPL-2.0-or-later
// A folder of the host shared with the guest: an NFS version 3 server on
// UDP (RFC 1813), with the port mapper and mount service a client asks
// first. It answers as 10.0.2.2, the address the user-mode network uses for
// the host, by taking the guest's packets for these ports before libslirp
// sees them, so it needs no service and no rights on the host and only the
// guest can reach it. In IRIX: mount 10.0.2.2:/share /mnt
//
// Nothing outside the folder can be reached: every path is walked from the
// folder down without following symbolic links (the guest follows them
// itself, in its own file system). Files belong to root in the guest, and
// whatever the emulator's user may do with one, every user of the guest may.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/types.h"

namespace vb::net {

// False where the server is not implemented (Windows).
bool nfs_available();

class NfsServer {
public:
    using Deliver = std::function<void(const u8*, std::size_t)>;  // called on the server's own thread

    explicit NfsServer(Deliver deliver);
    ~NfsServer();
    NfsServer(const NfsServer&) = delete;
    NfsServer& operator=(const NfsServer&) = delete;

    // Shares `folder`, or none if empty (a guest that has it mounted is then
    // told so). A mount stays valid when the folder changes.
    bool share(const std::string& folder, bool read_only, std::string& error);

    // A frame from the guest. True if it was for this server, which answers
    // later, from its own thread.
    bool frame(const u8* data, std::size_t length);

    // The answer to a remote procedure call sent to `port`; empty for none.
    std::vector<u8> call(u16 port, const std::vector<u8>& request);

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vb::net
