// SPDX-License-Identifier: GPL-2.0-or-later
// Colours as RealityEngine2's pixels hold them: a byte each, R lowest.
#pragma once

#include <algorithm>
#include <array>

#include "core/types.h"

namespace vb::ip19 {

inline u32 pack_color(const float* c) {
    u32 v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= static_cast<u32>(std::clamp(c[i], 0.0f, 1.0f) * 255.0f + 0.5f) << 8 * i;
    return v;
}

inline std::array<float, 4> unpack_color(u32 v) {
    const auto part = [v](unsigned shift) { return static_cast<float>(v >> shift & 0xFF) / 255.0f; };
    return {part(0), part(8), part(16), part(24)};
}

}  // namespace vb::ip19
