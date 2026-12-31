// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/venice_gpu.h"

#include "machine/ip19/venice_gl.h"

#include <algorithm>
#include <cstring>

#include "graphics/tile_card.h"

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
constexpr VkDeviceSize kSampleBytes = sizeof(VeniceSample);
static_assert(sizeof(VeniceSample) == gpu::kSampleWords * 4 && VeniceSample::kMost == gpu::kSamples);
constexpr u32 kSpanPixels = 1u << 15;  // to a batch

}  // namespace

struct VeniceGpu::Card : TileCard {
    struct Own {
        Buffer spans, corners, lightings, raws;
    };
    Buffer colours, depth, stencil, windows, texels, samples, down;
    VkDeviceSize room = 0;  // for samples, to a pixel
    std::array<Own, kSlots> own;  // by slot

    Card() : TileCard({kSmallCode, kLargeCode, kDrawCode, kGeometryCode},
                      {sizeof(gpu::Item), sizeof(gpu::State), sizeof(gpu::Batch), gpu::kStates, static_cast<u32>(kPixels / 64), 10, kPixels * gpu::kSamples * kSampleBytes}) {
        colours = make(kPixels * 4 * VeniceGpu::kColors, kLocal, kLocal);
        depth = make(kPixels * 4, kLocal, kLocal);
        stencil = make(kPixels * 4, kLocal, kLocal);
        windows = make(kPixels, kLocal, kLocal);
        texels = make(kTexels * 4, kLocal, kLocal);
        for (unsigned i = 0; i < kSlots; ++i) {
            Own& o = own[i];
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
            bind_own(i, std::array{colours.buffer, depth.buffer, stencil.buffer, windows.buffer, texels.buffer, o.spans.buffer, samples.buffer,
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

VeniceGpu::VeniceGpu(VenicePlanes& planes) : TileBatch(std::make_unique<Card>(), gpu::kStates), planes_(planes) {
    for (auto& plane : copies_) plane.all_host();
    windows_.fill(true);
}
VeniceGpu::~VeniceGpu() = default;

VeniceGpu::Card& VeniceGpu::card() { return static_cast<Card&>(*tile_card_); }

std::unique_ptr<VeniceGpu> VeniceGpu::create(VenicePlanes& planes, std::string& error) {
    try {
        return std::unique_ptr<VeniceGpu>(new VeniceGpu(planes));
    } catch (const VulkanError& e) {
        error = e.text();
        return nullptr;
    }
}

void VeniceGpu::restart() {
    TileBatch::restart();
    spans_ = 0;
    raws_.clear(), corners_.clear(), lightings_.clear();
    right_eye_ = false;
    for (auto& plane : copies_) plane.sent();
    textures_up_.clear();
}

u64 VeniceGpu::begin(unsigned span) {
    if (lightings_.size() == gpu::kLightings || spans_ + span > kSpanPixels || full()) flush();
    return serial();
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
    return reinterpret_cast<float*>(card().mine().spans.map) + at;
}

void VeniceGpu::add(const gpu::Item& item, u32 planes, double work) {
    if (failed()) return;
    drawn(item.ya, item.yb, planes);
    put_item(item);
    place(item.xa, item.xb, item.ya, item.yb, work);
}

void VeniceGpu::add(gpu::Raw raw, u32 planes, double work) {
    if (failed()) return;
    drawn(raw.ya, raw.yb, planes);
    raw.item = count();
    raws_.push_back(raw);
    place(raw.xa, raw.xb, raw.ya, raw.yb, work);
}

void VeniceGpu::drawn(int ya, int yb, u32 planes) {
    for (unsigned plane = 0; plane < kPlanes; ++plane) {
        if (!(planes >> plane & 1)) continue;
        for (unsigned c = static_cast<unsigned>(ya) / kChunkRows; c <= static_cast<unsigned>(yb) / kChunkRows; ++c) copies_[plane].drawn(c);
    }
    right_eye_ |= (planes & 0xC) != 0;
}

void VeniceGpu::flush() {
    if (!count() || failed()) {
        // (Textures that no item needed yet have to go with the next batch.)
        auto waiting = std::move(textures_up_);
        restart();
        textures_up_ = std::move(waiting);
        return;
    }
    guarded([&] {
        Card& card = this->card();
        std::vector<TileCard::Upload> up;
        std::vector<u32> wide(copies_[kStencils].going_up().size() * kChunkPixels);  // the card has a word for each stencil value
        u32* next = wide.data();
        for (unsigned plane = 0; plane < kPlanes; ++plane)
            for (const unsigned chunk : copies_[plane].going_up()) {
                const std::size_t first = chunk * kChunkPixels;
                const void* from = next;
                if (plane < kColors) from = &planes_.color[plane][first];
                else if (plane == kDepths) from = &planes_.depth[first];
                else if (plane == kStencils) next = std::copy_n(&planes_.stencil[first], kChunkPixels, next);
                else if (card.room) from = &planes_.samples[first * card.room];
                else continue;
                const auto [buffer, at] = card.place(plane, chunk);
                up.push_back({buffer, at, card.chunk_bytes(plane), from});
            }
        for (unsigned c = 0; c < kChunks; ++c)
            if (std::exchange(windows_[c], false)) up.push_back({card.windows.buffer, c * kChunkPixels, kChunkPixels, &planes_.window[c * kChunkPixels]});
        for (const auto& [image, at] : textures_up_) up.push_back({card.texels.buffer, VkDeviceSize{at} * 4, image->texels.size() * 4, image->texels.data()});
        const auto copy = [](const Card::Buffer& into, const auto& from) { if (!from.empty()) std::memcpy(into.map, from.data(), from.size() * sizeof from[0]); };
        const Card::Own& own = card.mine();
        copy(own.raws, raws_), copy(own.corners, corners_), copy(own.lightings, lightings_);
        const gpu::Batch b{tiles(), static_cast<u32>(card.room), right_eye_ ? 4u : 2u, static_cast<u32>(raws_.size())};
        card.send(up, b.at, &b, b.raws);
    });
    restart();
}

// The rows asked for are likely not the only ones: with them come others of that plane.
void VeniceGpu::fetch(unsigned plane, unsigned chunk) {
    std::vector<std::pair<unsigned, unsigned>> all;
    for (const unsigned c : copies_[plane].around(chunk, 16)) all.emplace_back(plane, c);
    fetch(all);
}

void VeniceGpu::fetch(const std::vector<std::pair<unsigned, unsigned>>& chunks) {
    if (chunks.empty()) return;
    flush();
    for (const auto& [plane, c] : chunks) copies_[plane].same(c);
    guarded([&] {
        Card& card = this->card();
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
    });
}

void VeniceGpu::sample_room(unsigned room) {
    flush();
    copies_[kSamplesAt].all_same();
    guarded([&] {
        Card& card = this->card();
        card.make_samples(room);
        card.submit([&](VkCommandBuffer c) { vkCmdFillBuffer(c, card.samples.buffer, 0, VK_WHOLE_SIZE, 0); });
    });
}

void VeniceGpu::windows_changing(unsigned chunk) {
    if (windows_[chunk] && !count()) return;
    flush();
    windows_[chunk] = true;
}

}  // namespace vb::ip19
