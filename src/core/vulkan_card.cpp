// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/vulkan_card.h"

#include <cstdlib>
#include <utility>

namespace vb {

namespace {

template <typename T>
T info(VkStructureType type) {
    T t{};
    t.sType = type;
    return t;
}

}  // namespace

std::string VulkanError::text() const {
    return result == VK_ERROR_INCOMPATIBLE_DRIVER ? "no graphics card with Vulkan 1.2 found" : "Vulkan error " + std::to_string(result);
}

VulkanCard::VulkanCard(u32 buffers, u32 push, VkDeviceSize range) {
    try {
        open(buffers, push, range);
    } catch (...) {
        close();
        throw;
    }
}

// The first real card, a separate one before one built in.
// VB_VULKAN_SOFTWARE=1 (for tests) takes a software implementation.
void VulkanCard::choose(u32 buffers, VkDeviceSize range) {
    u32 n = 0;
    check(vkEnumeratePhysicalDevices(instance_, &n, nullptr));
    std::vector<VkPhysicalDevice> all(n);
    if (n) check(vkEnumeratePhysicalDevices(instance_, &n, all.data()));
    const bool software = std::getenv("VB_VULKAN_SOFTWARE");
    int best = 0;
    for (VkPhysicalDevice d : all) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        int rank = 0;
        if (software) rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) rank = 3;
        else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) rank = 2;
        else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) rank = 1;
        if (p.apiVersion < VK_API_VERSION_1_2 || p.limits.maxPerStageDescriptorStorageBuffers < buffers ||
            p.limits.maxStorageBufferRange < range)
            continue;
        u32 families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &families, nullptr);
        std::vector<VkQueueFamilyProperties> q(families);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &families, q.data());
        for (u32 f = 0; f < families && rank > best; ++f)
            if (q[f].queueFlags & VK_QUEUE_COMPUTE_BIT) best = rank, physical_ = d, family_ = f, name = p.deviceName;
    }
    if (!physical_) throw VulkanError{VK_ERROR_INCOMPATIBLE_DRIVER};
    vkGetPhysicalDeviceMemoryProperties(physical_, &memory_types_);
}

VulkanCard::Buffer VulkanCard::make(VkDeviceSize size, VkMemoryPropertyFlags best, VkMemoryPropertyFlags need) {
    Buffer b;
    try {
        auto bi = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bi.size = b.size = size;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        check(vkCreateBuffer(device_, &bi, nullptr, &b.buffer));
        made_.emplace_back(b.buffer, VkDeviceMemory{});
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(device_, b.buffer, &r);
        VkResult got = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        for (const VkMemoryPropertyFlags want : {best, need})
            for (u32 t = 0; t < memory_types_.memoryTypeCount && got != VK_SUCCESS; ++t) {
                if (!(r.memoryTypeBits >> t & 1) || (memory_types_.memoryTypes[t].propertyFlags & want) != want) continue;
                auto a = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
                a.allocationSize = r.size;
                a.memoryTypeIndex = t;
                got = vkAllocateMemory(device_, &a, nullptr, &b.memory);
            }
        check(got);
        made_.back().second = b.memory;
        check(vkBindBufferMemory(device_, b.buffer, b.memory, 0));
        if (need & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
            void* p = nullptr;
            check(vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &p));
            b.map = static_cast<u8*>(p);
        }
    } catch (...) {
        drop(b);
        throw;
    }
    return b;
}

void VulkanCard::drop(Buffer& b) {
    std::erase_if(made_, [&](const auto& m) { return m.first == b.buffer; });
    vkDestroyBuffer(device_, b.buffer, nullptr);
    vkFreeMemory(device_, b.memory, nullptr);
    b = Buffer{};
}

void VulkanCard::grow(Buffer& b, VkDeviceSize size, bool read) {
    if (b.size >= size) return;
    drop(b);
    b = make(std::max(size * 3 / 2, VkDeviceSize{1} << 20), read ? kRead : kMapped, kMapped);
}

VkPipeline VulkanCard::pipeline(std::span<const u32> code) {
    auto mi = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    mi.codeSize = code.size_bytes();
    mi.pCode = code.data();
    VkShaderModule module;
    check(vkCreateShaderModule(device_, &mi, nullptr, &module));
    auto ci = info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    ci.stage = info<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module;
    ci.stage.pName = "main";
    ci.layout = layout_;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult r = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
    vkDestroyShaderModule(device_, module, nullptr);
    check(r);
    pipelines_.push_back(p);
    return p;
}

void VulkanCard::open(u32 buffers, u32 push, VkDeviceSize range) {
    auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.apiVersion = VK_API_VERSION_1_2;
    auto ii = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ii.pApplicationInfo = &app;
    check(vkCreateInstance(&ii, nullptr, &instance_));
    choose(buffers, range);
    const float priority = 1;
    auto qi = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qi.queueFamilyIndex = family_;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    auto di = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    check(vkCreateDevice(physical_, &di, nullptr, &device_));
    vkGetDeviceQueue(device_, family_, 0, &queue_);

    auto pi = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = family_;
    check(vkCreateCommandPool(device_, &pi, nullptr, &commands_));
    std::vector<VkDescriptorSetLayoutBinding> bindings(buffers);
    for (u32 i = 0; i < buffers; ++i) bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    auto li = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    li.bindingCount = buffers;
    li.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device_, &li, nullptr, &set_layout_));
    push_ = push;
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    auto yi = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    yi.setLayoutCount = 1;
    yi.pSetLayouts = &set_layout_;
    yi.pushConstantRangeCount = 1;
    yi.pPushConstantRanges = &constants;
    check(vkCreatePipelineLayout(device_, &yi, nullptr, &layout_));
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, buffers * kSlots};
    auto si = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    si.maxSets = kSlots;
    si.poolSizeCount = 1;
    si.pPoolSizes = &ps;
    check(vkCreateDescriptorPool(device_, &si, nullptr, &sets_));
    for (Slot& s : slots_) {
        auto ci = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ci.commandPool = commands_;
        ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ci.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device_, &ci, &s.commands));
        const auto fi = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        check(vkCreateFence(device_, &fi, nullptr, &s.fence));
        auto ai = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        ai.descriptorPool = sets_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout_;
        check(vkAllocateDescriptorSets(device_, &ai, &s.set));
    }
}

void VulkanCard::close() {
    if (device_) {
        vkDeviceWaitIdle(device_);
        for (Slot& s : slots_) vkDestroyFence(device_, s.fence, nullptr);
        for (const auto& [buffer, memory] : made_) vkDestroyBuffer(device_, buffer, nullptr), vkFreeMemory(device_, memory, nullptr);
        for (VkPipeline p : pipelines_) vkDestroyPipeline(device_, p, nullptr);
        vkDestroyDescriptorPool(device_, sets_, nullptr);
        vkDestroyPipelineLayout(device_, layout_, nullptr);
        vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
        vkDestroyCommandPool(device_, commands_, nullptr);
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (instance_) vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
}

void VulkanCard::bind(const Slot& s, std::span<const VkBuffer> buffers) {
    for (u32 i = 0; i < buffers.size(); ++i) {
        const VkDescriptorBufferInfo b{buffers[i], 0, VK_WHOLE_SIZE};
        auto w = info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = s.set;
        w.dstBinding = i;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &b;
        vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
    }
}

void VulkanCard::wait(Slot& s) {
    if (!s.busy) return;
    check(vkWaitForFences(device_, 1, &s.fence, VK_TRUE, ~u64{0}));
    check(vkResetFences(device_, 1, &s.fence));
    s.busy = false;
}

bool VulkanCard::idle() {
    const Slot& last = slots_[(next_ + kSlots - 1) % kSlots];
    return !last.busy || vkGetFenceStatus(device_, last.fence) == VK_SUCCESS;
}

void VulkanCard::barrier(VkCommandBuffer c) {
    auto m = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    m.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                      VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    constexpr VkPipelineStageFlags kWork = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    vkCmdPipelineBarrier(c, kWork, kWork | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
}

void VulkanCard::start(VkCommandBuffer c, const Slot& s, const void* push) {
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &s.set, 0, nullptr);
    vkCmdPushConstants(c, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_, push);
}

VulkanCard::Slot& VulkanCard::open_commands() {
    Slot& s = slots_[next_];
    auto bi = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(s.commands, &bi));
    barrier(s.commands);
    return s;
}

void VulkanCard::send(Slot& s) {
    barrier(s.commands);
    check(vkEndCommandBuffer(s.commands));
    auto si = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s.commands;
    check(vkQueueSubmit(queue_, 1, &si, s.fence));
    s.busy = true;
    next_ = (next_ + 1) % kSlots;
    wait(slots_[next_]);
}

}  // namespace vb
