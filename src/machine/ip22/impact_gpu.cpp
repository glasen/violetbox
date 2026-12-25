// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip22/impact_gpu.h"

#ifdef SG_HAVE_VULKAN
#include <vulkan/vulkan.h>

#include <cstdlib>
#include <cstring>

namespace sg::ip22 {

namespace {

// The shaders, compiled by the build.
constexpr u32 kSmallCode[] =
#include "small.spv.inc"
    ;
constexpr u32 kLargeCode[] =
#include "large.spv.inc"
    ;
constexpr u32 kDrawCode[] =
#include "draw.spv.inc"
    ;

constexpr VkDeviceSize kPixelBytes = VkDeviceSize{2} * ImpactGpu::kPages * ImpactGpu::kPageWords * 8;
constexpr VkDeviceSize kPageBytes = ImpactGpu::kPageWords * 8;
constexpr VkDeviceSize kZstBytes = VkDeviceSize{ImpactGpu::kFbSize} * ImpactGpu::kFbSize * 4;
constexpr VkDeviceSize kZstChunk = VkDeviceSize{ImpactGpu::kFbSize} * ImpactGpu::kZstRows * 4;
constexpr VkDeviceSize kCidBytes = kZstBytes / 4, kCidChunk = kZstChunk / 4;
constexpr VkDeviceSize kTramBytes = VkDeviceSize{ImpactGpu::kTramPage} * ImpactGpu::kTramPages;
constexpr VkDeviceSize kBinBytes = VkDeviceSize{ImpactGpu::kFbSize / 8} * (ImpactGpu::kFbSize / 8) * gpu::kBinWords * 4;
constexpr VkDeviceSize kLargeBytes = 2 * gpu::kItemWords * 4;

constexpr unsigned kBuffers = 8;  // the shaders' bindings
constexpr unsigned kSlots = 16;   // batches the card may have waiting
// An item whose box has more tiles than this is large (see gpu/large.comp).
constexpr int kLargeTiles = 48;
// A batch is sent off when it has this many pixels to draw (roughly), for
// the card to answer in good time, or, looked at every so many items, when
// the card has nothing to do.
constexpr double kBatchWork = 5e7;
constexpr u32 kEarlyItems = 128;

struct VulkanError {
    VkResult result;
};
void check(VkResult r) {
    if (r != VK_SUCCESS) throw VulkanError{r};
}

template <typename T>
T info(VkStructureType type) {
    T t{};
    t.sType = type;
    return t;
}

}  // namespace

struct ImpactGpu::Card {
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        u8* map = nullptr;
    };
    struct Slot {
        Buffer items, states, large, up;
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        bool busy = false;
    };

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_types{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    u32 family = 0;
    VkCommandPool commands = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool sets = VK_NULL_HANDLE;
    VkPipeline small = VK_NULL_HANDLE, large = VK_NULL_HANDLE, draw = VK_NULL_HANDLE;
    Buffer bins, pixels, zst, cid, tram, down;
    Buffer board;  // the board's pixel memory, laid out like `pixels`
    std::array<Slot, kSlots> slots;
    unsigned next = 0;  // the slot being filled
    std::string name;

    static constexpr VkMemoryPropertyFlags kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    static constexpr VkMemoryPropertyFlags kMapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    static constexpr VkMemoryPropertyFlags kRead = kMapped | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;  // for the host to read

    Card() {
        try {
            open();
        } catch (...) {
            close();
            throw;
        }
    }
    ~Card() { close(); }
    Card(const Card&) = delete;
    Card& operator=(const Card&) = delete;

    // The first real card, a separate one before one built in.
    // SG_VULKAN_SOFTWARE=1 (for tests) takes a software implementation.
    void choose() {
        u32 n = 0;
        check(vkEnumeratePhysicalDevices(instance, &n, nullptr));
        std::vector<VkPhysicalDevice> all(n);
        if (n) check(vkEnumeratePhysicalDevices(instance, &n, all.data()));
        const bool software = std::getenv("SG_VULKAN_SOFTWARE");
        int best = 0;
        for (VkPhysicalDevice d : all) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            int rank = 0;
            if (software) rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
            else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) rank = 3;
            else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) rank = 2;
            else if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) rank = 1;
            if (p.apiVersion < VK_API_VERSION_1_2 || p.limits.maxPerStageDescriptorStorageBuffers < kBuffers ||
                p.limits.maxStorageBufferRange < kPixelBytes)
                continue;
            u32 families = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(d, &families, nullptr);
            std::vector<VkQueueFamilyProperties> q(families);
            vkGetPhysicalDeviceQueueFamilyProperties(d, &families, q.data());
            for (u32 f = 0; f < families && rank > best; ++f)
                if (q[f].queueFlags & VK_QUEUE_COMPUTE_BIT) best = rank, physical = d, family = f, name = p.deviceName;
        }
        if (!physical) throw VulkanError{VK_ERROR_INCOMPATIBLE_DRIVER};
        vkGetPhysicalDeviceMemoryProperties(physical, &memory_types);
    }

    // Memory with the properties `best`, or at least `need`.
    Buffer make(VkDeviceSize size, VkMemoryPropertyFlags best, VkMemoryPropertyFlags need) {
        Buffer b;
        try {
            auto bi = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
            bi.size = b.size = size;
            bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            check(vkCreateBuffer(device, &bi, nullptr, &b.buffer));
            VkMemoryRequirements r;
            vkGetBufferMemoryRequirements(device, b.buffer, &r);
            VkResult got = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            for (const VkMemoryPropertyFlags want : {best, need})
                for (u32 t = 0; t < memory_types.memoryTypeCount && got != VK_SUCCESS; ++t) {
                    if (!(r.memoryTypeBits >> t & 1) || (memory_types.memoryTypes[t].propertyFlags & want) != want) continue;
                    auto a = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
                    a.allocationSize = r.size;
                    a.memoryTypeIndex = t;
                    got = vkAllocateMemory(device, &a, nullptr, &b.memory);
                }
            check(got);
            check(vkBindBufferMemory(device, b.buffer, b.memory, 0));
            if (need & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
                void* p = nullptr;
                check(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &p));
                b.map = static_cast<u8*>(p);
            }
        } catch (...) {
            drop(b);
            throw;
        }
        return b;
    }
    void drop(Buffer& b) {
        vkDestroyBuffer(device, b.buffer, nullptr);
        vkFreeMemory(device, b.memory, nullptr);
        b = Buffer{};
    }
    // At least `size` bytes the host can write (or read) quickly.
    void grow(Buffer& b, VkDeviceSize size, bool read) {
        if (b.size >= size) return;
        drop(b);
        b = make(std::max(size * 3 / 2, VkDeviceSize{1} << 20), read ? kRead : kMapped, kMapped);
    }

    template <std::size_t N>
    VkPipeline pipeline(const u32 (&code)[N]) {
        auto mi = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        mi.codeSize = sizeof code;
        mi.pCode = code;
        VkShaderModule module;
        check(vkCreateShaderModule(device, &mi, nullptr, &module));
        auto ci = info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        ci.stage = info<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = "main";
        ci.layout = layout;
        VkPipeline p = VK_NULL_HANDLE;
        const VkResult r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
        vkDestroyShaderModule(device, module, nullptr);
        check(r);
        return p;
    }

    void open() {
        auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.apiVersion = VK_API_VERSION_1_2;
        auto ii = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        ii.pApplicationInfo = &app;
        check(vkCreateInstance(&ii, nullptr, &instance));
        choose();
        const float priority = 1;
        auto qi = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        qi.queueFamilyIndex = family;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        auto di = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        check(vkCreateDevice(physical, &di, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);

        auto pi = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = family;
        check(vkCreateCommandPool(device, &pi, nullptr, &commands));
        std::array<VkDescriptorSetLayoutBinding, kBuffers> bindings;
        for (u32 i = 0; i < kBuffers; ++i) bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        auto li = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        li.bindingCount = kBuffers;
        li.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(device, &li, nullptr, &set_layout));
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(gpu::Batch)};
        auto yi = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        yi.setLayoutCount = 1;
        yi.pSetLayouts = &set_layout;
        yi.pushConstantRangeCount = 1;
        yi.pPushConstantRanges = &push;
        check(vkCreatePipelineLayout(device, &yi, nullptr, &layout));
        small = pipeline(kSmallCode), large = pipeline(kLargeCode), draw = pipeline(kDrawCode);

        bins = make(kBinBytes, kLocal, kLocal);
        pixels = make(kPixelBytes, kLocal, kLocal);
        zst = make(kZstBytes, kLocal, kLocal);
        board = make(kPixelBytes, kRead, kRead);
        cid = make(kCidBytes, kLocal, kLocal);
        tram = make(kTramBytes, kLocal, kLocal);
        const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBuffers * kSlots};
        auto si = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        si.maxSets = kSlots;
        si.poolSizeCount = 1;
        si.pPoolSizes = &ps;
        check(vkCreateDescriptorPool(device, &si, nullptr, &sets));
        for (Slot& s : slots) {
            s.items = make(gpu::kItems * sizeof(gpu::Item), kMapped | kLocal, kMapped);
            s.states = make(gpu::kStates * sizeof(gpu::State), kMapped | kLocal, kMapped);
            s.large = make(kLargeBytes, kMapped | kLocal, kMapped);
            auto ci = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
            ci.commandPool = commands;
            ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ci.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(device, &ci, &s.commands));
            const auto fi = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
            check(vkCreateFence(device, &fi, nullptr, &s.fence));
            auto ai = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            ai.descriptorPool = sets;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &set_layout;
            check(vkAllocateDescriptorSets(device, &ai, &s.set));
            const std::array<VkBuffer, kBuffers> all{s.items.buffer, s.states.buffer, bins.buffer, pixels.buffer,
                                                     zst.buffer, cid.buffer, tram.buffer, s.large.buffer};
            for (u32 i = 0; i < kBuffers; ++i) {
                const VkDescriptorBufferInfo b{all[i], 0, VK_WHOLE_SIZE};
                auto w = info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                w.dstSet = s.set;
                w.dstBinding = i;
                w.descriptorCount = 1;
                w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                w.pBufferInfo = &b;
                vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
            }
        }
        submit([this](VkCommandBuffer c) {
            for (const Buffer* b : {&pixels, &zst, &cid, &tram}) vkCmdFillBuffer(c, b->buffer, 0, VK_WHOLE_SIZE, 0);
        });
    }

    void close() {
        if (device) {
            vkDeviceWaitIdle(device);
            for (Slot& s : slots) {
                for (Buffer* b : {&s.items, &s.states, &s.large, &s.up}) drop(*b);
                vkDestroyFence(device, s.fence, nullptr);
            }
            for (Buffer* b : {&bins, &pixels, &zst, &cid, &tram, &down, &board}) drop(*b);
            for (VkPipeline p : {small, large, draw}) vkDestroyPipeline(device, p, nullptr);
            vkDestroyDescriptorPool(device, sets, nullptr);
            vkDestroyPipelineLayout(device, layout, nullptr);
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
            vkDestroyCommandPool(device, commands, nullptr);
            vkDestroyDevice(device, nullptr);
            device = VK_NULL_HANDLE;
        }
        if (instance) vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
    }

    void wait(Slot& s) {
        if (!s.busy) return;
        check(vkWaitForFences(device, 1, &s.fence, VK_TRUE, ~u64{0}));
        check(vkResetFences(device, 1, &s.fence));
        s.busy = false;
    }
    bool idle() {
        const Slot& last = slots[(next + kSlots - 1) % kSlots];
        return !last.busy || vkGetFenceStatus(device, last.fence) == VK_SUCCESS;
    }
    Slot& filling() { return slots[next]; }

    // What came before is done and seen by what follows.
    static void barrier(VkCommandBuffer c) {
        auto m = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        m.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        m.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        constexpr VkPipelineStageFlags kWork = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        vkCmdPipelineBarrier(c, kWork, kWork | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
    }
    // Sends off the slot being filled with the commands `record` gives, and
    // makes the next one ready to fill; the one sent.
    template <typename Record>
    Slot& submit(Record record) {
        Slot& s = slots[next];
        auto bi = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(s.commands, &bi));
        barrier(s.commands);
        record(s.commands);
        barrier(s.commands);
        check(vkEndCommandBuffer(s.commands));
        auto si = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        si.commandBufferCount = 1;
        si.pCommandBuffers = &s.commands;
        check(vkQueueSubmit(queue, 1, &si, s.fence));
        s.busy = true;
        next = (next + 1) % kSlots;
        wait(slots[next]);
        return s;
    }
};

ImpactGpu::ImpactGpu(const Memory& memory) : memory_(memory), card_(std::make_unique<Card>()), device_(card_->name) {
    pixels_ = reinterpret_cast<u64*>(card_->board.map);
    std::fill_n(pixels_, kPixelBytes / 8, u64{0});
}
ImpactGpu::~ImpactGpu() = default;

std::unique_ptr<ImpactGpu> ImpactGpu::create(const Memory& memory, std::string& error) {
    try {
        return std::unique_ptr<ImpactGpu>(new ImpactGpu(memory));
    } catch (const VulkanError& e) {
        error = e.result == VK_ERROR_INCOMPATIBLE_DRIVER ? "no graphics card with Vulkan 1.2 found"
                                                         : "Vulkan error " + std::to_string(e.result);
        return nullptr;
    }
}

void ImpactGpu::restart() {
    count_ = states_ = 0, work_ = 0;
    large_.fill(0);
    pages_up_.clear(), zst_up_.clear();
    ++serial_;
}

u64 ImpactGpu::begin(const Target& t) {
    if (states_ && (!(t == target_) || count_ == gpu::kItems || states_ == gpu::kStates || work_ > kBatchWork ||
                   (count_ && count_ % kEarlyItems == 0 && card_->idle())))
        flush();
    target_ = t;
    return serial_;
}

u32 ImpactGpu::add_state(const gpu::State& s) {
    std::memcpy(card_->filling().states.map + states_ * sizeof s, &s, sizeof s);
    return states_++;
}

void ImpactGpu::add(const gpu::Item& item, bool pixels, bool zst, double work) {
    if (failed_) return;
    const int x0 = item.xa + item.ox, x1 = item.xb + item.ox, y0 = item.ya + item.oy, y1 = item.yb + item.oy;
    if (((x1 >> 3) - (x0 >> 3) + 1) * ((y1 >> 3) - (y0 >> 3) + 1) > kLargeTiles)
        large_[gpu::kItemWords + count_ / 32] |= 1u << (count_ % 32);
    if (pixels) {  // the pages it may write are the card's from here on
        const unsigned r0 = (static_cast<unsigned>(y0) >> target_.two) / kPageRows, r1 = (static_cast<unsigned>(y1) >> target_.two) / kPageRows;
        for (unsigned r = r0; r <= r1; ++r)
            for (unsigned x = static_cast<unsigned>(x0) / 192; x <= static_cast<unsigned>(x1) / 192; ++x) {
                const unsigned page = (target_.page + r * target_.tiles + x) % kPages;
                if (pages_[page] == Copy::Host) pages_up_.push_back(page);
                pages_[page] = Copy::Card;
            }
    }
    if (zst)
        for (unsigned c = static_cast<unsigned>(y0) / kZstRows; c <= static_cast<unsigned>(y1) / kZstRows; ++c) {
            if (zst_[c] == Copy::Host) zst_up_.push_back(c);
            zst_[c] = Copy::Card;
        }
    x0_ = count_ ? std::min(x0_, x0) : x0, x1_ = count_ ? std::max(x1_, x1) : x1;
    y0_ = count_ ? std::min(y0_, y0) : y0, y1_ = count_ ? std::max(y1_, y1) : y1;
    work_ += work;
    std::memcpy(card_->filling().items.map + count_++ * sizeof item, &item, sizeof item);
}

void ImpactGpu::flush() {
    if (!count_ && !states_) return;
    if (!count_ || failed_) return restart();
    try {
        // What the host has changed, through memory the card can see.
        struct Region {
            VkBuffer to;
            VkBufferCopy copy;
        };
        std::vector<Region> regions;
        struct Source {
            const void* from;
            VkDeviceSize size;
        };
        std::vector<Source> sources;
        VkDeviceSize size = 0;
        auto take = [&](const VkBuffer to, const void* from, VkDeviceSize at, VkDeviceSize n) {
            regions.push_back({to, {size, at, n}});
            sources.push_back({from, n});
            size += n;
        };
        Card& card = *card_;
        for (const unsigned p : pages_up_)
            for (unsigned e = 0; e < 2; ++e)
                take(card.pixels.buffer, pixels(e) + std::size_t{p} * kPageWords, (VkDeviceSize{e} * kPages + p) * kPageBytes, kPageBytes);
        for (const unsigned c : zst_up_) take(card.zst.buffer, memory_.zst + c * kZstChunk / 4, c * kZstChunk, kZstChunk);
        for (unsigned c = 0; c < cid_dirty_.size(); ++c)
            if (std::exchange(cid_dirty_[c], false)) take(card.cid.buffer, memory_.cid + c * kCidChunk, c * kCidChunk, kCidChunk);
        for (unsigned p = 0; p < kTramPages; ++p)
            if (std::exchange(tram_dirty_[p], false)) take(card.tram.buffer, tram_ + std::size_t{p} * kTramPage, VkDeviceSize{p} * kTramPage, kTramPage);
        Card::Slot& s = card.filling();
        card.grow(s.up, size, false);
        for (std::size_t i = 0; i < sources.size(); ++i) std::memcpy(s.up.map + regions[i].copy.srcOffset, sources[i].from, sources[i].size);

        gpu::Batch b{};
        b.tx0 = x0_ >> 3, b.ty0 = y0_ >> 3;
        b.ntx = (x1_ >> 3) - b.tx0 + 1, b.nty = (y1_ >> 3) - b.ty0 + 1;
        b.items = count_;
        for (u32 w = 0; w < gpu::kItemWords; ++w)
            if (large_[gpu::kItemWords + w]) large_[b.big_words++] = w;
        b.page = target_.page, b.tiles = target_.tiles, b.two = target_.two;
        std::memcpy(s.large.map, large_.data(), sizeof large_);

        card.submit([&](VkCommandBuffer c) {
            for (const Region& r : regions) vkCmdCopyBuffer(c, s.up.buffer, r.to, 1, &r.copy);
            const u32 tiles = static_cast<u32>(b.ntx * b.nty);
            vkCmdFillBuffer(c, card.bins.buffer, 0, VkDeviceSize{tiles} * gpu::kBinWords * 4, 0);
            Card::barrier(c);
            vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, card.layout, 0, 1, &s.set, 0, nullptr);
            vkCmdPushConstants(c, card.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof b, &b);
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, card.small);
            vkCmdDispatch(c, (b.items + 63) / 64, 1, 1);
            if (const u32 groups = (tiles * b.big_words + 63) / 64) {
                constexpr u32 kAcross = 1024;  // (a dispatch may be no more than 65535 wide)
                vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, card.large);
                vkCmdDispatch(c, std::min(groups, kAcross), (groups + kAcross - 1) / kAcross, 1);
            }
            Card::barrier(c);
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, card.draw);
            vkCmdDispatch(c, static_cast<u32>(b.ntx), static_cast<u32>(b.nty), 1);
        });
    } catch (const VulkanError&) {
        failed_ = true;
    }
    restart();
}

// The page asked for is likely not the only one: with it come others the
// card has drawn, a stretch of rows' worth.
void ImpactGpu::fetch_pages(unsigned page) {
    constexpr unsigned kTogether = 64;
    std::vector<unsigned> pages;
    for (unsigned p = page / kTogether * kTogether, end = p + kTogether; p < end; ++p)
        if (pages_[p] == Copy::Card) pages.push_back(p);
    copy_back(pages, {});
}

void ImpactGpu::fetch_zst(unsigned chunk) {
    constexpr unsigned kTogether = 8;
    std::vector<unsigned> chunks;
    for (unsigned c = chunk / kTogether * kTogether, end = c + kTogether; c < end; ++c)
        if (zst_[c] == Copy::Card) chunks.push_back(c);
    copy_back({}, chunks);
}

void ImpactGpu::copy_back(const std::vector<unsigned>& pages, const std::vector<unsigned>& chunks) {
    flush();
    // (Should the card fail, the host's old copy has to do.)
    for (const unsigned p : pages) pages_[p] = Copy::Same;
    for (const unsigned c : chunks) zst_[c] = Copy::Same;
    if (failed_ || (pages.empty() && chunks.empty())) return;
    try {
        Card& card = *card_;
        std::vector<VkBufferCopy> pixels, zst;
        VkDeviceSize size = 0;
        for (unsigned e = 0; e < 2; ++e)
            for (std::size_t i = 0, n; i < pages.size(); i += n) {  // neighbours together
                for (n = 1; i + n < pages.size() && pages[i + n] == pages[i] + n;) ++n;
                const VkDeviceSize at = (VkDeviceSize{e} * kPages + pages[i]) * kPageBytes;
                pixels.push_back({at, at, n * kPageBytes});
            }
        for (const unsigned c : chunks) zst.push_back({c * kZstChunk, size, kZstChunk}), size += kZstChunk;
        card.grow(card.down, size, true);  // (nothing uses it: every copy back is waited for)
        card.wait(card.submit([&](VkCommandBuffer c) {
            if (!pixels.empty()) vkCmdCopyBuffer(c, card.pixels.buffer, card.board.buffer, static_cast<u32>(pixels.size()), pixels.data());
            if (!zst.empty()) vkCmdCopyBuffer(c, card.zst.buffer, card.down.buffer, static_cast<u32>(zst.size()), zst.data());
        }));
        for (const unsigned p : pages)
            for (unsigned e = 0; e < 2; ++e) std::fill_n(memory_.rows[e] + std::size_t{p} * kPageRows, kPageRows, u8{1});
        const u8* from = card.down.map;
        for (const unsigned c : chunks) std::memcpy(memory_.zst + c * kZstChunk / 4, from, kZstChunk), from += kZstChunk;
    } catch (const VulkanError&) {
        failed_ = true;
    }
}

void ImpactGpu::cleared() {
    restart();
    pages_.fill(Copy::Same), zst_.fill(Copy::Same), cid_dirty_.fill(false);
    if (failed_) return;
    try {
        card_->submit([this](VkCommandBuffer c) {
            for (const Card::Buffer* b : {&card_->pixels, &card_->zst, &card_->cid}) vkCmdFillBuffer(c, b->buffer, 0, VK_WHOLE_SIZE, 0);
        });
    } catch (const VulkanError&) {
        failed_ = true;
    }
}

}  // namespace sg::ip22

#else

namespace sg::ip22 {

struct ImpactGpu::Card {};
ImpactGpu::ImpactGpu(const Memory& memory) : memory_(memory) {}
ImpactGpu::~ImpactGpu() = default;
std::unique_ptr<ImpactGpu> ImpactGpu::create(const Memory&, std::string& error) {
    error = "this program was built without Vulkan";
    return nullptr;
}
u64 ImpactGpu::begin(const Target&) { return 0; }
u32 ImpactGpu::add_state(const gpu::State&) { return 0; }
void ImpactGpu::add(const gpu::Item&, bool, bool, double) {}
void ImpactGpu::flush() {}
void ImpactGpu::fetch_pages(unsigned) {}
void ImpactGpu::fetch_zst(unsigned) {}
void ImpactGpu::copy_back(const std::vector<unsigned>&, const std::vector<unsigned>&) {}
void ImpactGpu::restart() {}
void ImpactGpu::cleared() {}

}  // namespace sg::ip22

#endif
