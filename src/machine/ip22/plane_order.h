// SPDX-License-Identifier: GPL-2.0-or-later
// How the graphics boards number the bit planes of an RGB pixel.
#pragma once

#include "core/types.h"

namespace vb::ip22 {

// Write masks name planes, in which green, red and blue take turns, the top bits first: of a 24-bit pixel plane 0 is green's
// bit 7, plane 1 red's, plane 2 blue's, plane 3 green's bit 6. This makes a mask of pixel bits of one, red lowest, for pixels
// of so many bits a component; a narrower pixel's planes repeat for the other buffers in the 24. What lies above stays.
constexpr u32 pixel_bits_of_planes(u32 planes, unsigned red, unsigned green, unsigned blue) {
    const unsigned width = red + green + blue;
    const u32 all = (1u << width) - 1;
    u32 bits = planes & 0xFF000000;
    for (unsigned at = 0; at + width <= 24; at += width) {
        const u32 part = planes >> at & all;
        if (part == 0 || part == all) {
            bits |= part << at;
            continue;
        }
        unsigned left[3] = {green, red, blue}, plane = 0;
        const unsigned lowest[3] = {red, 0, red + green};
        while (plane < width)
            for (unsigned c = 0; c < 3; ++c)
                if (left[c]) bits |= (part >> plane++ & 1) << (at + lowest[c] + --left[c]);
    }
    return bits;
}

// As the X server and OpenGL of IRIX send them.
static_assert(pixel_bits_of_planes(0x9246DB, 8, 8, 8) == 0x0FF0F0 && pixel_bits_of_planes(0x2496DB, 8, 8, 8) == 0x00FFF0);
static_assert(pixel_bits_of_planes(0x000410, 4, 4, 4) == 0x005 && pixel_bits_of_planes(0x492000, 4, 4, 4) == 0x00F000);
static_assert(pixel_bits_of_planes(0x000082, 3, 3, 2) == 0x05 && pixel_bits_of_planes(0x000090, 1, 2, 1) == 0x60);

}  // namespace vb::ip22
