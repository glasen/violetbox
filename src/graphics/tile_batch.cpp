// SPDX-License-Identifier: GPL-2.0-or-later
#include "graphics/tile_batch.h"

#include <cstring>

#include "graphics/tile_card.h"

namespace vb {

namespace {

constexpr VkDeviceSize kLargeBytes = 2 * gpu::kItemWords * 4;

// An item whose box has more tiles than this is large (see gpu/large.comp).
constexpr int kLargeTiles = 48;
// A batch is sent off when it has this many pixels to draw (roughly), for the card to answer in good time, or, looked at
// every so many items, when the card has nothing to do.
constexpr double kBatchWork = 5e7;
constexpr u32 kEarlyItems = 128;

}  // namespace

TileCard::TileCard(const Shaders& shaders, const Sizes& sizes)
    : VulkanCard(kOwnBuffers + sizes.buffers, static_cast<u32>(sizes.batch), sizes.range) {
    geometry_ = pipeline(shaders.geometry), small_ = pipeline(shaders.small), large_ = pipeline(shaders.large), draw_ = pipeline(shaders.draw);
    bins_ = make(VkDeviceSize{sizes.tiles} * gpu::kBinWords * 4, kLocal, kLocal);
    for (Common& o : common_) {
        o.items = make(gpu::kItems * sizes.item, kMapped | kLocal, kMapped);
        o.states = make(sizes.states * sizes.state, kMapped | kLocal, kMapped);
        o.large = make(kLargeBytes, kMapped | kLocal, kMapped);
        o.corners = make(gpu::kCorners * sizeof(gpu::Corner), kMapped | kLocal, kMapped);
        o.lightings = make(gpu::kLightings * sizeof(gpu::Lighting), kMapped | kLocal, kMapped);
        o.raws = make(gpu::kItems * sizeof(gpu::Raw), kMapped | kLocal, kMapped);
    }
}

void TileCard::bind_own(unsigned i, std::span<const VkBuffer> buffers) {
    const Common& o = common_[i];
    std::vector<VkBuffer> all{o.items.buffer, o.states.buffer, bins_.buffer, o.large.buffer, o.corners.buffer, o.lightings.buffer, o.raws.buffer};
    all.insert(all.end(), buffers.begin(), buffers.end());
    bind(slot(i), all);
}

void TileCard::send(std::span<const Upload> uploads, const gpu::Tiles& tiles, const void* batch) {
    VkDeviceSize size = 0;
    for (const Upload& u : uploads) size += u.size;
    Slot& s = filling();
    grow(s.up, size, false);
    u8* to = s.up.map;
    for (const Upload& u : uploads) std::memcpy(to, u.from, u.size), to += u.size;
    submit([&](VkCommandBuffer c) {
        VkDeviceSize from = 0;
        for (const Upload& u : uploads) {
            const VkBufferCopy copy{from, u.at, u.size};
            vkCmdCopyBuffer(c, s.up.buffer, u.to, 1, &copy);
            from += u.size;
        }
        const u32 count = static_cast<u32>(tiles.ntx * tiles.nty);
        vkCmdFillBuffer(c, bins_.buffer, 0, VkDeviceSize{count} * gpu::kBinWords * 4, 0);
        barrier(c);
        start(c, s, batch);
        if (tiles.raws) {
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, geometry_);
            vkCmdDispatch(c, (tiles.raws + 63) / 64, 1, 1);
            barrier(c);
        }
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, small_);
        vkCmdDispatch(c, (tiles.items + 63) / 64, 1, 1);
        if (const u32 groups = (count * tiles.big_words + 63) / 64) {
            constexpr u32 kAcross = 1024;  // (a dispatch may be no more than 65535 wide)
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, large_);
            vkCmdDispatch(c, std::min(groups, kAcross), (groups + kAcross - 1) / kAcross, 1);
        }
        barrier(c);
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, draw_);
        vkCmdDispatch(c, static_cast<u32>(tiles.ntx), static_cast<u32>(tiles.nty), 1);
    });
}

TileBatch::TileBatch(std::unique_ptr<TileCard> card, u32 states) : tile_card_(std::move(card)), device_(tile_card_->name), most_states_(states) {}
TileBatch::~TileBatch() = default;

bool TileBatch::full() const {
    return count_ == gpu::kItems || states_ == most_states_ || lightings_.size() == gpu::kLightings || work_ > kBatchWork || (count_ && count_ % kEarlyItems == 0 && tile_card_->idle());
}

u32 TileBatch::put_state(const void* s, std::size_t size) {
    std::memcpy(tile_card_->common().states.map + states_ * size, s, size);
    return states_++;
}

void TileBatch::put_item(const void* item, std::size_t size) {
    std::memcpy(tile_card_->common().items.map + count_ * size, item, size);
}

void TileBatch::place(int x0, int x1, int y0, int y1, double work) {
    if (((x1 >> 3) - (x0 >> 3) + 1) * ((y1 >> 3) - (y0 >> 3) + 1) > kLargeTiles) large_[gpu::kItemWords + count_ / 32] |= 1u << (count_ % 32);
    x0_ = count_ ? std::min(x0_, x0) : x0, x1_ = count_ ? std::max(x1_, x1) : x1;
    y0_ = count_ ? std::min(y0_, y0) : y0, y1_ = count_ ? std::max(y1_, y1) : y1;
    work_ += work;
    ++count_;
}

u32 TileBatch::add_corner(const gpu::Corner& c) {
    corners_.push_back(c);
    return static_cast<u32>(corners_.size() - 1);
}

u32 TileBatch::add_lighting(const gpu::Lighting& l) {
    lightings_.push_back(l);
    return static_cast<u32>(lightings_.size() - 1);
}

gpu::Tiles TileBatch::tiles() {
    gpu::Tiles t{};
    t.tx0 = x0_ >> 3, t.ty0 = y0_ >> 3;
    t.ntx = (x1_ >> 3) - t.tx0 + 1, t.nty = (y1_ >> 3) - t.ty0 + 1;
    t.items = count_;
    for (u32 w = 0; w < gpu::kItemWords; ++w) if (large_[gpu::kItemWords + w]) large_[t.big_words++] = w;
    t.raws = static_cast<u32>(raws_.size());
    const TileCard::Common& common = tile_card_->common();
    std::memcpy(common.large.map, large_.data(), sizeof large_);
    const auto copy = [](const auto& into, const auto& from) { if (!from.empty()) std::memcpy(into.map, from.data(), from.size() * sizeof from[0]); };
    copy(common.corners, corners_), copy(common.lightings, lightings_), copy(common.raws, raws_);
    return t;
}

void TileBatch::restart() {
    count_ = states_ = 0, work_ = 0;
    large_.fill(0);
    corners_.clear(), lightings_.clear(), raws_.clear();
    ++serial_;
}

}  // namespace vb
