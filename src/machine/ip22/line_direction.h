// SPDX-License-Identifier: GPL-2.0-or-later
// The eight directions of a line, as the graphics boards and the X server number them.
#pragma once

namespace sg::ip22 {

// Counter-clockwise from the right, y going down: 0 right and a little up, 1 up and a little right, ...
// 7 right and a little down. Where a line passes halfway between two pixels, one bit for each says which it takes.
constexpr unsigned line_direction(bool left, bool up, bool flat) {
    const unsigned mirrored = left ? (flat ? 3 : 2) : (flat ? 0 : 1);
    return up ? mirrored : 7 - mirrored;
}

}  // namespace sg::ip22
