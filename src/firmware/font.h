// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <string>

#include "core/types.h"

namespace vb::firmware {

constexpr int kFontWidth = 10, kFontHeight = 20;
extern const u16 kFont[95][kFontHeight];

// Letters of different widths, as bitmaps.
struct Letter {
    u16 start;     // its lines from the top, in Face::rows; the leftmost pixel is the highest bit
    s8 left, top;  // where they begin, from the pen; up from the line the letters stand on
    u8 lines;
    u8 advance;  // to the next letter
};
struct Face {
    const Letter* letters;
    const u32* rows;
    const Letter* letter(char c) const { return c >= 32 && c < 127 ? &letters[c - 32] : nullptr; }
    int width(const std::string& s) const;
};
extern const Face kLabelFace, kSmallFace;  // for labels and messages; for small text

}  // namespace vb::firmware
