// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Commands a device's port takes on the machine's thread and a thread of the
// device's own carries out, in order: the work of a graphics board beside the
// processor's, as on the real machine.
//
// The owner calls drain() before it looks at anything the commands change.
// So the machine sees the same as if each were carried out at once, however
// the threads run. A few commands on their own are not worth waking a thread
// for: drain() carries them out itself when the other has nothing to do.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "core/store_port.h"
#include "core/types.h"

namespace sg {

class CommandQueue {
public:
    static constexpr unsigned kMaxCommand = 80;  // words
    // Takes whole commands, one after the other: `n` words of them.
    using Sink = std::function<void(const u32* words, unsigned n)>;

    // Without `threaded` every command is carried out as it is added.
    explicit CommandQueue(Sink sink, bool threaded = std::thread::hardware_concurrency() > 1);
    ~CommandQueue();
    CommandQueue(const CommandQueue&) = delete;
    CommandQueue& operator=(const CommandQueue&) = delete;

    // A command is written to claim(), up to kMaxCommand words, then added.
    u32* claim() { return tail_.at; }
    void add(unsigned words) {
        if (!threaded_) return sink_(ring_.get(), words);
        tail_.at += words;
        if (SG_UNLIKELY(tail_.at >= tail_.end)) hand_over();
    }
    void drain() {
        if (head() != finished_) settle();
    }
    // Whether the thread carries them out, if there is to be one at all, or
    // add() itself does.
    void set_threaded(bool threaded);
    // For adding commands without a call (see StorePort). Without a thread
    // there is never room.
    QueueTail* tail() { return &tail_; }

private:
    // The ring is filled a lap at a time. A lap ends with the command that
    // reaches kSize, so that each lies in one piece; positions count whole
    // laps, whatever was left of them.
    static constexpr u64 kSize = 1 << 15, kLap = kSize + kMaxCommand;
    static constexpr u64 kBatch = 512;  // words handed over at a time
    struct Batch {
        u32 at, words;  // in the ring
        u64 next;       // the position after it
    };
    static constexpr u64 kBatches = 128;  // more than the ring has room for

    void hand_over();
    void settle();
    void loop();
    void wait_for(u64 position);  // until the thread has got so far

    Sink sink_;
    const bool has_thread_;
    bool threaded_;
    std::unique_ptr<u32[]> ring_;
    std::array<Batch, kBatches> batches_;
    // The machine's thread: how far commands were added, given to the other
    // thread, and known to be done.
    u64 head() const { return lap_ + static_cast<u64>(tail_.at - ring_.get()); }
    void set_end();
    QueueTail tail_;
    u64 lap_ = 0;  // the position the lap being filled begins at
    u64 handed_ = 0, finished_ = 0;
    alignas(64) std::atomic<u64> queued_{0};  // batches
    alignas(64) std::atomic<u64> done_{0};    // the position the thread has got to
    alignas(64) std::atomic<u64> wanted_{0};  // the one the machine's thread sleeps for (0: awake)
    std::atomic<bool> asleep_{false};         // the thread
    std::mutex mutex_;
    std::condition_variable work_, progress_;
    bool quit_ = false;
    std::thread thread_;
};

}  // namespace sg
