// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include "core/command_queue.h"

#include <algorithm>
#include <utility>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace sg {

namespace {

// How often to look before sleeping: some 50 us, several times what waking
// a thread takes.
constexpr int kLooks = 1000;

void rest() {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

}  // namespace

CommandQueue::CommandQueue(Sink sink, bool threaded)
    : sink_(std::move(sink)), threaded_(threaded), ring_(std::make_unique<u32[]>(threaded ? kLap : kMaxCommand)) {}

CommandQueue::~CommandQueue() {
    if (!thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
    }
    work_.notify_one();
    thread_.join();
}

void CommandQueue::hand_over() {
    if (!thread_.joinable()) thread_ = std::thread([this] { loop(); });
    const u64 n = queued_.load(std::memory_order_relaxed);
    Batch& b = batches_[n % kBatches];
    b.at = static_cast<u32>(handed_ % kLap), b.words = static_cast<u32>(head_ - handed_);
    if (head_ % kLap >= kSize) head_ += kLap - head_ % kLap;  // the next lap
    b.next = handed_ = head_;
    queued_.store(n + 1);
    if (asleep_.load()) {
        { std::lock_guard<std::mutex> lock(mutex_); }  // it is waiting, or will look again
        work_.notify_one();
    }
    // Room for the next batch and the command that ends it.
    constexpr u64 kRoom = kBatch + kMaxCommand;
    if (handed_ + kRoom - finished_ > kLap) {
        finished_ = done_.load(std::memory_order_acquire);
        if (handed_ + kRoom - finished_ > kLap) wait_for(handed_ + kRoom - kLap / 2);
    }
}

void CommandQueue::settle() {
    finished_ = done_.load(std::memory_order_acquire);
    if (finished_ == handed_) {  // the thread has nothing to do, so these are done here
        const u64 from = handed_;
        const unsigned words = static_cast<unsigned>(head_ - from);
        head_ = from;  // it never sees them
        if (words) sink_(&ring_[from % kLap], words);
        return;
    }
    if (head_ != handed_) hand_over();
    wait_for(handed_);
}

void CommandQueue::wait_for(u64 position) {
    for (int i = 0; i < kLooks; ++i) {
        finished_ = done_.load(std::memory_order_acquire);
        if (finished_ >= position) return;
        rest();
    }
    std::unique_lock<std::mutex> lock(mutex_);
    wanted_.store(position);
    progress_.wait(lock, [&] { return done_.load() >= position; });
    wanted_.store(0);
    finished_ = done_.load();
}

void CommandQueue::loop() {
    u64 n = 0;  // batches done
    for (;;) {
        u64 queued = queued_.load(std::memory_order_acquire);
        for (int i = 0; queued == n && i < kLooks; ++i) {
            rest();
            queued = queued_.load(std::memory_order_acquire);
        }
        if (queued == n) {
            std::unique_lock<std::mutex> lock(mutex_);
            asleep_.store(true);
            work_.wait(lock, [&] { return quit_ || queued_.load() != n; });
            asleep_.store(false);
            if (quit_) return;
            continue;
        }
        const Batch& b = batches_[n % kBatches];
        const u64 at = b.next;
        sink_(&ring_[b.at], b.words);
        ++n;
        done_.store(at);
        const u64 wanted = wanted_.load();
        if (wanted && at >= wanted) {
            { std::lock_guard<std::mutex> lock(mutex_); }
            progress_.notify_one();
        }
    }
}

}  // namespace sg
