// SPDX-License-Identifier: GPL-2.0-or-later
// The buffers that every board's shaders have, for the Batch, Item and State
// of the board's layout.h. Its common.glsl also has these two for small.comp and large.comp:
//   ivec4 box(uint i)                   item i's box on the screen: x and y of the first pixel, x and y of the last
//   bool touches(uint i, int x, int y)  whether item i may touch the tile whose first pixel is (x, y)
layout(push_constant) uniform Push { Batch batch; };
#ifdef VB_ITEMS_CHANGE
layout(std430, binding = 0) buffer Items { Item item[]; };
#else
layout(std430, binding = 0) readonly buffer Items { Item item[]; };
#endif
layout(std430, binding = 1) readonly buffer States { State st[]; };
layout(std430, binding = 2) buffer Bins { uint bins[]; };
// Words of items with large ones among them, then a bit for each large item.
layout(std430, binding = 3) readonly buffer Large { uint large_word[kItemWords]; uint large[kItemWords]; };

void put_in_bin(uint tile, uint word, uint bits) {
    atomicOr(bins[tile * kBinWords], 1u << word);
    atomicOr(bins[tile * kBinWords + 1 + word], bits);
}
