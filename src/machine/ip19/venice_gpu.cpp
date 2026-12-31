// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice_gpu.h"

#include "machine/ip19/venice_gl.h"

#include <algorithm>
#include <cstring>

#include "core/vulkan_card.h"

namespace vb::ip19 {

namespace {

// The shaders, compiled by the build.
constexpr u32 kSmallCode[] =
#include "ip19/small.spv.inc"
    ;
constexpr u32 kLargeCode[] =
#include "ip19/large.spv.inc"
    ;
constexpr u32 kDrawCode[] =
#include "ip19/draw.spv.inc"
    ;

constexpr u32 kGeometryCode[] =
#include "ip19/geometry.spv.inc"
    ;

constexpr VkDeviceSize kPixels = VkDeviceSize{gpu::kWidth} * gpu::kHeight;
constexpr VkDeviceSize kChunkPixels = VkDeviceSize{gpu::kWidth} * VeniceGpu::kChunkRows, kChunkBytes = kChunkPixels * 4;
constexpr VkDeviceSize kTexels = VkDeviceSize{1} << 24;  // twice what the largest board holds, for old ones to stay a while
constexpr VkDeviceSize kBinBytes = kPixels / 64 * gpu::kBinWords * 4;
constexpr VkDeviceSize kSampleBytes = sizeof(VeniceSample);
static_assert(sizeof(VeniceSample) == gpu::kSampleWords * 4 && VeniceSample::kMost == gpu::kSamples);
constexpr VkDeviceSize kLargeBytes = 2 * gpu::kItemWords * 4;
constexpr u32 kSpanPixels = 1u << 15;  // to a batch

// An item whose box has more tiles than this is large (see gpu/large.comp).
constexpr int kLargeTiles = 48;
// A batch is sent off when it has this many pixels to draw (roughly), for the card to answer in good time, or, looked at
// every so many items, when the card has nothing to do.
constexpr double kBatchWork = 5e7;
constexpr u32 kEarlyItems = 128;

}  // namespace

struct VeniceGpu::Card : VulkanCard {
    struct Own {
        Buffer items, states, large, spans, corners, lightings, raws;
    };
    VkPipeline geometry, small, large, draw;
    Buffer bins, colours, depth, stencil, windows, texels, samples, down;
    VkDeviceSize room = 0;  // for samples, to a pixel
    std::array<Own, kSlots> own;  // by slot

    Card() : VulkanCard(14, sizeof(gpu::Batch), kPixels * gpu::kSamples * kSampleBytes) {
        geometry = pipeline(kGeometryCode), small = pipeline(kSmallCode), large = pipeline(kLargeCode), draw = pipeline(kDrawCode);
        bins = make(kBinBytes, kLocal, kLocal);
        colours = make(kPixels * 4 * VeniceGpu::kColors, kLocal, kLocal);
        depth = make(kPixels * 4, kLocal, kLocal);
        stencil = make(kPixels * 4, kLocal, kLocal);
        windows = make(kPixels, kLocal, kLocal);
        texels = make(kTexels * 4, kLocal, kLocal);
        for (unsigned i = 0; i < kSlots; ++i) {
            Own& o = own[i];
            o.items = make(gpu::kItems * sizeof(gpu::Item), kMapped | kLocal, kMapped);
            o.states = make(gpu::kStates * sizeof(gpu::State), kMapped | kLocal, kMapped);
            o.large = make(kLargeBytes, kMapped | kLocal, kMapped);
            o.spans = make(VkDeviceSize{kSpanPixels} * gpu::kSpanWords * 4, kMapped | kLocal, kMapped);
            o.corners = make(gpu::kCorners * sizeof(gpu::Corner), kMapped | kLocal, kMapped);
            o.raws = make(gpu::kItems * sizeof(gpu::Raw), kMapped | kLocal, kMapped);
            o.lightings = make(gpu::kLightings * sizeof(gpu::Lighting), kMapped | kLocal, kMapped);
        }
        make_samples(0);
    }
    void make_samples(unsigned wanted) {
        for (unsigned i = 0; i < kSlots; ++i) wait(slot(i));
        drop(samples);
        room = wanted;
        samples = make(std::max<VkDeviceSize>(kPixels * room * kSampleBytes, 4), kLocal, kLocal);
        for (unsigned i = 0; i < kSlots; ++i) {
            const Own& o = own[i];
            bind(slot(i), std::array{o.items.buffer, o.states.buffer, bins.buffer, o.large.buffer, colours.buffer, depth.buffer,
                                     stencil.buffer, windows.buffer, texels.buffer, o.spans.buffer, samples.buffer,
                                     o.corners.buffer, o.lightings.buffer, o.raws.buffer});
        }
    }
    Own& mine() { return own[next()]; }

    VkDeviceSize chunk_bytes(unsigned plane) const { return plane == kSamplesAt ? kChunkPixels * room * kSampleBytes : kChunkBytes; }
    std::pair<VkBuffer, VkDeviceSize> place(unsigned plane, unsigned chunk) const {
        if (plane == kSamplesAt) return {samples.buffer, chunk * chunk_bytes(plane)};
        const VkBuffer b = plane < kColors ? colours.buffer : plane == kDepths ? depth.buffer : stencil.buffer;
        return {b, ((plane < kColors ? plane * kPixels : 0) + chunk * kChunkPixels) * 4};
    }
};

VeniceGpu::VeniceGpu(VenicePlanes& planes) : planes_(planes), card_(std::make_unique<Card>()), device_(card_->name) {
    for (auto& plane : copies_) plane.fill(Copy::Host);
    windows_.fill(true);
}
VeniceGpu::~VeniceGpu() = default;

std::unique_ptr<VeniceGpu> VeniceGpu::create(VenicePlanes& planes, std::string& error) {
    try {
        return std::unique_ptr<VeniceGpu>(new VeniceGpu(planes));
    } catch (const VulkanError& e) {
        error = e.text();
        return nullptr;
    }
}

void VeniceGpu::restart() {
    count_ = states_ = spans_ = 0, work_ = 0;
    raws_.clear(), corners_.clear(), lightings_.clear();
    right_eye_ = false;
    large_.fill(0);
    up_.clear(), textures_up_.clear();
    ++serial_;
}

u64 VeniceGpu::begin(unsigned span) {
    if (count_ == gpu::kItems || states_ == gpu::kStates || lightings_.size() == gpu::kLightings || spans_ + span > kSpanPixels || work_ > kBatchWork ||
        (count_ && count_ % kEarlyItems == 0 && card_->idle()))
        flush();
    return serial_;
}

u32 VeniceGpu::add_state(const gpu::State& s) {
    std::memcpy(card_->mine().states.map + states_ * sizeof s, &s, sizeof s);
    return states_++;
}

u32 VeniceGpu::add_corner(const gpu::Corner& c) {
    corners_.push_back(c);
    return static_cast<u32>(corners_.size() - 1);
}

u32 VeniceGpu::add_lighting(const gpu::Lighting& l) {
    lightings_.push_back(l);
    return static_cast<u32>(lightings_.size() - 1);
}

bool VeniceGpu::textures(std::span<const std::shared_ptr<const VeniceTexels>> images, u32* at) {
    std::size_t wanted = 0, all = 0;
    for (const auto& image : images) {
        if (!image) continue;
        const std::size_t size = image->texels.size();
        if (size == 0 || size < static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height) * static_cast<std::size_t>(image->depth)) return false;
        all += size;
        if (!textures_.contains(image.get())) wanted += size;
    }
    if (all > kTexels) return false;
    if (texels_ + wanted > kTexels) {  // full: start again. What has been sent off is drawn before anything new arrives.
        flush();
        textures_up_.clear(), textures_.clear();
        texels_ = 0;
        ++forgotten_;
    }
    for (const auto& image : images) {
        if (!image) {
            *at++ = 0;
            continue;
        }
        auto& known = textures_[image.get()];
        if (!known.first) {
            known = {image, texels_};
            texels_ += static_cast<u32>(image->texels.size());
            textures_up_.emplace_back(image.get(), known.second);
        }
        *at++ = known.second;
    }
    return true;
}

float* VeniceGpu::span(unsigned pixels, int& at) {
    at = static_cast<int>(spans_ * gpu::kSpanWords);
    spans_ += pixels;
    return reinterpret_cast<float*>(card_->mine().spans.map) + at;
}

void VeniceGpu::add(const gpu::Item& item, u32 planes, double work) {
    if (failed_) return;
    std::memcpy(card_->mine().items.map + count_ * sizeof item, &item, sizeof item);
    placed(item.xa, item.xb, item.ya, item.yb, planes, work);
}

void VeniceGpu::add(gpu::Raw raw, u32 planes, double work) {
    if (failed_) return;
    raw.item = count_;
    raws_.push_back(raw);
    placed(raw.xa, raw.xb, raw.ya, raw.yb, planes, work);
}

void VeniceGpu::placed(int xa, int xb, int ya, int yb, u32 planes, double work) {
    if (((xb >> 3) - (xa >> 3) + 1) * ((yb >> 3) - (ya >> 3) + 1) > kLargeTiles)
        large_[gpu::kItemWords + count_ / 32] |= 1u << (count_ % 32);
    for (unsigned plane = 0; plane < kPlanes; ++plane) {
        if (!(planes >> plane & 1)) continue;
        for (unsigned c = static_cast<unsigned>(ya) / kChunkRows; c <= static_cast<unsigned>(yb) / kChunkRows; ++c) {
            if (copies_[plane][c] == Copy::Host) up_.emplace_back(plane, c);
            copies_[plane][c] = Copy::Card;
        }
    }
    x0_ = count_ ? std::min(x0_, xa) : xa, x1_ = count_ ? std::max(x1_, xb) : xb;
    y0_ = count_ ? std::min(y0_, ya) : ya, y1_ = count_ ? std::max(y1_, yb) : yb;
    work_ += work;
    right_eye_ |= (planes & 0xC) != 0;
    ++count_;
}

void VeniceGpu::flush() {
    if (!count_ || failed_) {
        // (Textures that no item needed yet have to go with the next batch.)
        auto waiting = std::move(textures_up_);
        restart();
        textures_up_ = std::move(waiting);
        return;
    }
    try {
        Card& card = *card_;
        Card::Own& own = card.mine();
        struct Region {
            VkBuffer to;
            VkBufferCopy copy;
        };
        std::vector<Region> regions;
        VkDeviceSize size = 0;
        const auto take = [&](VkBuffer to, VkDeviceSize at, VkDeviceSize n) {
            if (!n) return;
            regions.push_back({to, {size, at, n}});
            size += n;
        };
        for (const auto& [plane, chunk] : up_) {
            const auto [buffer, at] = card.place(plane, chunk);
            take(buffer, at, card.chunk_bytes(plane));
        }
        for (unsigned c = 0; c < kChunks; ++c)
            if (windows_[c]) take(card.windows.buffer, c * kChunkPixels, kChunkPixels);
        for (const auto& [image, at] : textures_up_) take(card.texels.buffer, VkDeviceSize{at} * 4, image->texels.size() * 4);
        Card::Slot& s = card.filling();
        card.grow(s.up, size, false);
        u8* to = s.up.map;
        const auto put = [&](const void* from, std::size_t n) { std::memcpy(to, from, n), to += n; };
        for (const auto& [plane, chunk] : up_) {
            const std::size_t first = chunk * kChunkPixels;
            if (plane < kColors) put(&planes_.color[plane][first], kChunkBytes);
            else if (plane == kDepths) put(&planes_.depth[first], kChunkBytes);
            else if (plane == kSamplesAt) put(&planes_.samples[first * card.room], card.chunk_bytes(plane));
            else {
                std::array<u32, kChunkPixels> wide;
                std::copy_n(&planes_.stencil[first], kChunkPixels, wide.begin());
                put(wide.data(), kChunkBytes);
            }
        }
        for (unsigned c = 0; c < kChunks; ++c)
            if (std::exchange(windows_[c], false)) put(&planes_.window[c * kChunkPixels], kChunkPixels);
        for (const auto& [image, at] : textures_up_) put(image->texels.data(), image->texels.size() * 4);

        gpu::Batch b{};
        b.tx0 = x0_ >> 3, b.ty0 = y0_ >> 3;
        b.ntx = (x1_ >> 3) - b.tx0 + 1, b.nty = (y1_ >> 3) - b.ty0 + 1;
        b.items = count_, b.raws = static_cast<u32>(raws_.size());
        b.sample_room = static_cast<u32>(card.room);
        b.colours = right_eye_ ? 4 : 2;
        for (u32 w = 0; w < gpu::kItemWords; ++w)
            if (large_[gpu::kItemWords + w]) large_[b.big_words++] = w;
        std::memcpy(own.large.map, large_.data(), sizeof large_);
        const auto copy = [](const Card::Buffer& into, const auto& from) { if (!from.empty()) std::memcpy(into.map, from.data(), from.size() * sizeof from[0]); };
        copy(own.raws, raws_), copy(own.corners, corners_), copy(own.lightings, lightings_);

        card.submit([&](VkCommandBuffer c) {
            for (const Region& r : regions) vkCmdCopyBuffer(c, s.up.buffer, r.to, 1, &r.copy);
            const u32 tiles = static_cast<u32>(b.ntx * b.nty);
            vkCmdFillBuffer(c, card.bins.buffer, 0, VkDeviceSize{tiles} * gpu::kBinWords * 4, 0);
            Card::barrier(c);
            card.start(c, s, &b);
            if (b.raws) {
                vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, card.geometry);
                vkCmdDispatch(c, (b.raws + 63) / 64, 1, 1);
                Card::barrier(c);
            }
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

// The rows asked for are likely not the only ones: with them come others of that plane.
void VeniceGpu::fetch(unsigned plane, unsigned chunk) {
    constexpr unsigned kTogether = 16;
    std::vector<std::pair<unsigned, unsigned>> all;
    for (unsigned c = chunk / kTogether * kTogether, end = c + kTogether; c < end; ++c)
        if (on_card(plane, c)) all.emplace_back(plane, c);
    fetch(all);
}

void VeniceGpu::fetch(const std::vector<std::pair<unsigned, unsigned>>& chunks) {
    if (chunks.empty()) return;
    flush();
    for (const auto& [plane, c] : chunks) copies_[plane][c] = Copy::Same;
    if (failed_) return;
    try {
        Card& card = *card_;
        VkDeviceSize size = 0;
        for (const auto& [plane, c] : chunks) size += card.chunk_bytes(plane);
        card.grow(card.down, size, true);  // (nothing uses it: every copy back is waited for)
        card.wait(card.submit([&](VkCommandBuffer c) {
            VkDeviceSize to = 0;
            for (const auto& [plane, chunk] : chunks) {
                const auto [buffer, at] = card.place(plane, chunk);
                const VkBufferCopy copy{at, to, card.chunk_bytes(plane)};
                to += copy.size;
                vkCmdCopyBuffer(c, buffer, card.down.buffer, 1, &copy);
            }
        }));
        const u8* from = card.down.map;
        for (const auto& [plane, chunk] : chunks) {
            const std::size_t first = chunk * kChunkPixels;
            if (plane < kColors) std::memcpy(&planes_.color[plane][first], from, kChunkBytes);
            else if (plane == kDepths) std::memcpy(&planes_.depth[first], from, kChunkBytes);
            else if (plane == kSamplesAt) std::memcpy(&planes_.samples[first * card.room], from, card.chunk_bytes(plane));
            else for (std::size_t i = 0; i < kChunkPixels; ++i) planes_.stencil[first + i] = from[i * 4];
            from += card.chunk_bytes(plane);
        }
    } catch (const VulkanError&) {
        failed_ = true;
    }
}

void VeniceGpu::sample_room(unsigned room) {
    flush();
    copies_[kSamplesAt].fill(Copy::Same);
    if (failed_) return;
    try {
        card_->make_samples(room);
        card_->submit([&](VkCommandBuffer c) { vkCmdFillBuffer(c, card_->samples.buffer, 0, VK_WHOLE_SIZE, 0); });
    } catch (const VulkanError&) {
        failed_ = true;
    }
}

void VeniceGpu::windows_changing(unsigned chunk) {
    if (windows_[chunk] && !count_) return;
    flush();
    windows_[chunk] = true;
}

}  // namespace vb::ip19
