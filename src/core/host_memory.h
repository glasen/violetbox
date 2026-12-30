// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Large zero-filled host memory (the guest's RAM): taken from the operating
// system page by page as it is first touched, so there is nothing to clear
// up front, and on Linux in huge pages where the system allows, which
// spares the host's TLB on guests that roam over their memory.
#pragma once

#include <cstddef>
#include <new>

#include "core/types.h"

namespace vb {

class HostMemory {
public:
    explicit HostMemory(std::size_t size);
    ~HostMemory();
    HostMemory(const HostMemory&) = delete;
    HostMemory& operator=(const HostMemory&) = delete;

    u8* get() const { return data_; }
    std::size_t size() const { return size_; }

private:
    u8* data_ = nullptr;
    std::size_t size_ = 0;
    bool mapped_ = false;  // from the system's page allocator (else operator new)
};

// Memory of `size` bytes, not cleared, in huge pages where the system allows, and
// its release: for the emulator's own large tables, looked up at random.
void* large_page_alloc(std::size_t size);  // throws std::bad_alloc
void large_page_free(void* p, std::size_t size);

template <typename T>
struct LargePageAllocator {
    using value_type = T;
    LargePageAllocator() = default;
    template <typename U>
    LargePageAllocator(const LargePageAllocator<U>&) {}
    T* allocate(std::size_t n) {
        if (n > static_cast<std::size_t>(-1) / sizeof(T)) throw std::bad_alloc();
        return static_cast<T*>(large_page_alloc(n * sizeof(T)));
    }
    void deallocate(T* p, std::size_t n) { large_page_free(p, n * sizeof(T)); }
    friend bool operator==(const LargePageAllocator&, const LargePageAllocator&) { return true; }
};

}  // namespace vb
