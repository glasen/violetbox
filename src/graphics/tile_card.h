// SPDX-License-Identifier: GPL-2.0-or-later
// The Vulkan side of TileBatch: the shaders and buffers that every board has,
// and how a batch is sent off. A board adds its own memory.
#pragma once

#include <span>
#include <vector>

#include "core/vulkan_card.h"
#include "graphics/tile_batch.h"

namespace vb {

class TileCard : public VulkanCard {
public:
    struct Shaders {
        std::span<const u32> small, large, draw;
        std::span<const u32> geometry = {};  // makes items before they are sorted; not every board has one
    };
    struct Sizes {
        std::size_t item, state, batch;
        u32 states;         // to a batch
        u32 tiles;          // on the largest screen
        u32 buffers;        // of the board's own, from binding kOwnBuffers
        VkDeviceSize range; // the largest of them
    };
    static constexpr u32 kOwnBuffers = 4;

    TileCard(const Shaders& shaders, const Sizes& sizes);
    virtual ~TileCard() = default;

    // The board's own buffers in this slot, for the shaders.
    void bind_own(unsigned slot, std::span<const VkBuffer> buffers);

    // Host memory that a batch needs on the card.
    struct Upload {
        VkBuffer to;
        VkDeviceSize at, size;
        const void* from;
    };
    // Sends off the batch: `batch` is the board's Batch, `made` the items that the geometry shader makes.
    void send(std::span<const Upload> uploads, const gpu::Tiles& tiles, const void* batch, u32 made = 0);

    struct Common {
        Buffer items, states, large;
    };
    Common& common() { return common_[next()]; }

private:
    VkPipeline geometry_ = VK_NULL_HANDLE, small_, large_, draw_;
    Buffer bins_;
    std::array<Common, kSlots> common_;  // by slot
};

template <typename Work>
void TileBatch::guarded(Work work) {
    if (failed_) return;
    try {
        work();
    } catch (const VulkanError&) {
        failed_ = true;
    }
}

}  // namespace vb
