// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Host side of an emulated Ethernet interface. Frames the guest sends go to
// send() (called on the emulation thread); a backend queues frames for the
// guest from any thread with deliver(), and the emulation thread collects
// them with receive().
#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "core/types.h"

namespace vb::net {

class NetBackend {
public:
    virtual ~NetBackend() = default;
    virtual void send(const u8* frame, std::size_t length) = 0;
    // Shares a folder of the host with the guest (see nfs_server.h), in place
    // of any before; none if empty. For the emulation thread.
    virtual bool share(const std::string& folder, bool read_only, std::string& error) {
        (void)read_only;
        if (!folder.empty()) error = "sharing a folder needs the network connection through this computer (user)";
        return folder.empty();
    }
    // Takes the oldest frame for the guest; false if there is none.
    bool receive(std::vector<u8>& frame);
    // Whether frames are waiting (cheap; any thread).
    bool pending() const { return pending_.load(std::memory_order_acquire); }

protected:
    // Thread-safe. When the guest is not collecting frames, the oldest are
    // dropped beyond a limit, as a full receive ring would.
    void deliver(const u8* frame, std::size_t length);

private:
    static constexpr std::size_t kMaxQueued = 256;
    std::mutex mutex_;
    std::deque<std::vector<u8>> queue_;
    std::atomic<bool> pending_{false};
};

}  // namespace vb::net
