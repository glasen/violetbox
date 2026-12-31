// SPDX-License-Identifier: GPL-2.0-or-later
// Drawing in tiles on the host's graphics card: what all boards' batches have,
// in the layout that both the C++ side and the shaders use.
#ifndef VB_GRAPHICS_TILES_H
#define VB_GRAPHICS_TILES_H
#ifdef __cplusplus
#include "core/types.h"
namespace vb::gpu {
using uint = u32;
#endif

const uint kItems = 1024u;                 // to a batch, at most
const uint kItemWords = kItems / 32u;
const uint kBinWords = kItemWords + 1u;    // a tile's items: which words are not 0, then a bit an item

// The first member of every board's Batch.
struct Tiles {
    int tx0, ty0, ntx, nty;  // the batch's tiles of 8 x 8 pixels
    uint items, big_words;   // items, and words of them with large ones
    uint raws;               // items that the geometry shader makes (corners.h)
};

#ifdef __cplusplus
}  // namespace vb::gpu
#endif
#endif
