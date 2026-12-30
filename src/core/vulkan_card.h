// SPDX-License-Identifier: GPL-2.0-or-later
// The host's graphics card for compute shaders: what the boards that draw
// with it have in common. Only in builds with Vulkan.
#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <vector>

#include "core/types.h"

namespace vb {

struct VulkanError {
    VkResult result;
    std::string text() const;
};

class VulkanCard {
public:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        u8* map = nullptr;
    };
    // A batch of commands on its way. A board puts what the batch reads into buffers of the slot's own.
    struct Slot {
        Buffer up;  // for copies to the card
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        bool busy = false;
    };
    static constexpr unsigned kSlots = 16;  // batches the card may have waiting

    // For shaders with this many buffers, none larger than `range`, and `push` bytes of constants. Throws VulkanError.
    VulkanCard(u32 buffers, u32 push, VkDeviceSize range);
    ~VulkanCard() { close(); }
    VulkanCard(const VulkanCard&) = delete;
    VulkanCard& operator=(const VulkanCard&) = delete;

    static constexpr VkMemoryPropertyFlags kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    static constexpr VkMemoryPropertyFlags kMapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    static constexpr VkMemoryPropertyFlags kRead = kMapped | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;  // for the host to read

    static void check(VkResult r) {
        if (r != VK_SUCCESS) throw VulkanError{r};
    }
    // Memory with the properties `best`, or at least `need`. What is not dropped goes with the card.
    Buffer make(VkDeviceSize size, VkMemoryPropertyFlags best, VkMemoryPropertyFlags need);
    void drop(Buffer& b);
    // At least `size` bytes the host can write (or read) quickly.
    void grow(Buffer& b, VkDeviceSize size, bool read);
    VkPipeline pipeline(std::span<const u32> code);
    // The buffers that the shaders see in this slot.
    void bind(const Slot& s, std::span<const VkBuffer> buffers);

    void wait(Slot& s);
    bool idle();
    unsigned next() const { return next_; }  // the slot being filled
    Slot& filling() { return slots_[next_]; }
    Slot& slot(unsigned i) { return slots_[i]; }

    // What came before is done and seen by what follows.
    static void barrier(VkCommandBuffer c);
    void start(VkCommandBuffer c, const Slot& s, const void* push);  // the shaders' buffers and constants
    // Sends off the slot being filled with the commands `record` gives, and
    // makes the next one ready to fill; the one sent.
    template <typename Record>
    Slot& submit(Record record) {
        Slot& s = open_commands();
        record(s.commands);
        send(s);
        return s;
    }

    std::string name;

private:
    void open(u32 buffers, u32 push, VkDeviceSize range);
    void choose(u32 buffers, VkDeviceSize range);
    void close();
    Slot& open_commands();
    void send(Slot& s);

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_types_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    u32 family_ = 0, push_ = 0;
    VkCommandPool commands_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool sets_ = VK_NULL_HANDLE;
    std::vector<VkPipeline> pipelines_;
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> made_;
    std::array<Slot, kSlots> slots_;
    unsigned next_ = 0;
};

}  // namespace vb
