// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// A page of a device's registers whose plain writes only wait in a queue:
// what translated code needs to put one there itself.
#pragma once

#include <array>

#include "core/types.h"

namespace vb {

// Where a queue's next words go. Those that reach `end` have to be handed
// over, so they are left to the queue itself.
struct QueueTail {
    u32* at = nullptr;
    u32* end = nullptr;
};

// For the 4 KiB from a page boundary. A word written at offset x goes into
// the queue as header4 + x and the word; a doubleword as header8 + x and
// its two words, the high one first. `bare`: the words alone.
struct StorePort {
    QueueTail* tail = nullptr;
    bool bare = false;
    u32 header4 = 0, header8 = 0;
    std::array<u8, 512> not_queued{};  // for each doubleword: the device takes the write itself
};

}  // namespace vb
