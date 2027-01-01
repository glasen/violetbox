// SPDX-License-Identifier: GPL-2.0-or-later
// What HPC1's DMA channels share: their descriptors, in a chain of
// {count and flags, buffer address and "last" mark, next descriptor}, and
// copying to and from the machine's memory.
#pragma once

#include <algorithm>
#include <cstring>

#include "core/types.h"
#include "mem/bus.h"

namespace vb::ip12 {

constexpr u32 kDmaCount = 0x1FFF, kDmaLast = 1u << 31, kDmaAddress = 0x0FFFFFFF;

struct Descriptor {
    u32 count = 0, buffer = 0, next = 0;
    bool last() const { return buffer & kDmaLast; }
};

inline Descriptor read_descriptor(Bus& bus, u32 at) {
    at &= kDmaAddress & ~3u;
    Descriptor d;
    bus.read<u32>(at, d.count);
    bus.read<u32>(at + 4, d.buffer);
    bus.read<u32>(at + 8, d.next);
    return d;
}

// `copy(address, done, n)` for each piece that stays within a page
template <typename Copy>
void for_each_page(u32 address, u32 length, Copy copy) {
    for (u32 done = 0; done < length;) {
        const u32 at = (address + done) & kDmaAddress;
        const u32 n = std::min(length - done, static_cast<u32>(Bus::kPageSize - (at & Bus::kPageMask)));
        copy(at, done, n);
        done += n;
    }
}

inline void dma_write(Bus& bus, u32 address, const u8* data, u32 length) {
    for_each_page(address, length, [&](u32 at, u32 done, u32 n) {
        if (bus.write_block(at, data + done, n)) return;
        for (u32 i = 0; i < n; ++i) bus.write<u8>(at + i, data[done + i]);
    });
}

inline void dma_read(Bus& bus, u32 address, u8* data, u32 length) {
    for_each_page(address, length, [&](u32 at, u32 done, u32 n) {
        if (const u8* const host = bus.host_read_ptr(at)) std::memcpy(data + done, host, n);
        else for (u32 i = 0; i < n; ++i) bus.read<u8>(at + i, data[done + i]);
    });
}

}  // namespace vb::ip12
