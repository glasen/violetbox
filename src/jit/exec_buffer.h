// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Memory for generated code, never writable and executable at once (W^X).
// Linux: the same pages are mapped twice, writable and executable; code is
// written through one view and run through the other (Windows: the same
// with a paging-file section). macOS: one MAP_JIT
// mapping, made writable for the calling thread while code is copied in.
// Elsewhere there is no buffer (ok() is false) and the recompiler is off.
#pragma once

#include <cstddef>

#include "core/types.h"

namespace sg::jit {

class ExecBuffer {
public:
    explicit ExecBuffer(std::size_t size);
    ~ExecBuffer();
    ExecBuffer(const ExecBuffer&) = delete;
    ExecBuffer& operator=(const ExecBuffer&) = delete;

    bool ok() const { return exec_ != nullptr; }
    // Copies `size` bytes of code in and returns its executable address, or
    // nullptr when the buffer is full. Code that seldom runs can go to an
    // area of its own, which keeps the rest close together in the host's
    // instruction cache.
    enum Area : unsigned { kHot, kCold };
    const void* add(const u8* code, std::size_t size, Area area = kHot);
    // Where the next add() will place its code.
    const u8* next(Area area = kHot) const { return exec_ + begin(area) + start(area); }
    // Discards all code; addresses returned earlier become invalid.
    void clear() { used_[kHot] = used_[kCold] = 0; }

private:
    static constexpr std::size_t kAlign = 16;
    static constexpr std::size_t kLargePage = std::size_t{2} << 20;
    std::size_t size_ = 0, used_[2]{};
    // Two fifths: both areas then fill up at about the same time (x86-64: 70
    // and 110 bytes for each guest instruction). All code goes when one does.
    std::size_t hot_size() const { return size_ / 5 * 2 & ~(kLargePage - 1); }
    std::size_t begin(Area area) const { return area == kHot ? 0 : hot_size(); }
    std::size_t start(Area area) const { return (used_[area] + kAlign - 1) & ~(kAlign - 1); }
    // Linux: of each area, how much is in large pages, if they are to be had.
    std::size_t prepared_[2]{};
    void prepare(Area area, std::size_t end);
    u8* write_ = nullptr;
    u8* exec_ = nullptr;
    [[maybe_unused]] int fd_ = -1;  // Linux: the memfd behind both views
    [[maybe_unused]] void* section_ = nullptr;  // Windows: the section behind both views
};

}  // namespace sg::jit
