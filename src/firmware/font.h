// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "core/types.h"

namespace sg::firmware {

constexpr int kFontWidth = 10, kFontHeight = 20;
extern const u16 kFont[95][kFontHeight];

// A letter as outlines: each the number of its points, then for every point x
// (times 2, plus 1 if it lies on the curve) and y; 0 ends the letter.
struct Outline {
    s16 start;    // in kOutlinePoints
    s16 advance;  // to the next letter
};
constexpr int kOutlineUnits = 2048;  // the height of a line
extern const Outline kOutlines[95];
extern const s16 kOutlinePoints[];

}  // namespace sg::firmware
