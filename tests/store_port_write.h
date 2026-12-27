// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// A write as translated code makes it: through the device's StorePort where
// there is one, it takes the register and has room, else by its write().
#pragma once

#include "mem/bus.h"

namespace sg::test {

// Whether the port took it.
inline bool port_write(Device& device, u32 offset, unsigned size, u64 value) {
    const StorePort* const p = size >= 4 ? device.store_port(offset & ~0xFFFu) : nullptr;
    const u32 low = offset & 0xFFF, words = size / 4 + (p && !p->bare);
    if (!p || p->not_queued[low / 8] || !p->tail->end || p->tail->end - p->tail->at <= static_cast<std::ptrdiff_t>(words)) {
        device.write(offset, size, value);
        return false;
    }
    u32* to = p->tail->at;
    p->tail->at += words;
    if (!p->bare) *to++ = (size == 8 ? p->header8 : p->header4) + low;
    if (size == 8) *to++ = static_cast<u32>(value >> 32);
    *to = static_cast<u32>(value);
    return true;
}

}  // namespace sg::test
