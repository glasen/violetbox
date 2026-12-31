// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip22/gr2_gpu.h"

#include <algorithm>
#include <cstring>

#include "graphics/tile_card.h"

namespace vb::ip22 {

namespace {

// The shaders, compiled by the build.
constexpr u32 kGeometryCode[] =
#include "gr2/geometry.spv.inc"
    ;
constexpr u32 kSmallCode[] =
#include "gr2/small.spv.inc"
    ;
constexpr u32 kLargeCode[] =
#include "gr2/large.spv.inc"
    ;
constexpr u32 kDrawCode[] =
#include "gr2/draw.spv.inc"
    ;

constexpr VkDeviceSize kPlaneBytes = VkDeviceSize{gr2gpu::kWidth} * gr2gpu::kHeight * 4;

}  // namespace

struct Gr2Gpu::Card : TileCard {
    static constexpr VkDeviceSize kChunkBytes = kPlaneBytes / kChunks;
    std::array<Buffer, kPlanes> planes;
    Buffer down;

    Card() : TileCard({kGeometryCode, kSmallCode, kLargeCode, kDrawCode},
                      {sizeof(gr2gpu::Item), sizeof(gr2gpu::State), sizeof(gr2gpu::Batch), gr2gpu::kStates,
                       static_cast<u32>(gr2gpu::kWidth * gr2gpu::kHeight / 64), kPlanes, kPlaneBytes}) {
        for (Buffer& b : planes) b = make(kPlaneBytes, kLocal, kLocal);
        for (unsigned i = 0; i < kSlots; ++i) bind_own(i, std::array{planes[kPixels].buffer, planes[kDepth].buffer});
    }
};

Gr2Gpu::Gr2Gpu(const Memory& memory) : TileBatch(std::make_unique<Card>(), gr2gpu::kStates), memory_(memory) {
    for (auto& plane : copies_) plane.all_host();
}
Gr2Gpu::~Gr2Gpu() = default;

Gr2Gpu::Card& Gr2Gpu::card() { return static_cast<Card&>(*tile_card_); }

std::unique_ptr<Gr2Gpu> Gr2Gpu::create(const Memory& memory, std::string& error) {
    try {
        return std::unique_ptr<Gr2Gpu>(new Gr2Gpu(memory));
    } catch (const VulkanError& e) {
        error = e.text();
        return nullptr;
    }
}

void Gr2Gpu::restart() {
    TileBatch::restart();
    for (auto& plane : copies_) plane.sent();
}

void Gr2Gpu::all_new() {
    restart();
    for (auto& plane : copies_) plane.all_host();
}

u64 Gr2Gpu::begin() {
    if (full()) flush();
    return serial();
}

void Gr2Gpu::add(const gr2gpu::Item& item, bool pixels, bool depth, double work) {
    if (failed()) return;
    put_item(item);
    placed(item.xa, item.xb, item.ya, item.yb, pixels, depth, work);
}

void Gr2Gpu::add(const gpu::Raw& raw, bool depth, double work) {
    if (failed()) return;
    put_raw(raw);
    placed(raw.xa, raw.xb, raw.ya, raw.yb, true, depth, work);
}

void Gr2Gpu::placed(int x0, int x1, int y0, int y1, bool pixels, bool depth, double work) {
    for (unsigned c = static_cast<unsigned>(y0) / kRows; c <= static_cast<unsigned>(y1) / kRows; ++c) {
        if (pixels) copies_[kPixels].drawn(c);
        if (depth) copies_[kDepth].drawn(c);
    }
    place(x0, x1, y0, y1, work);
}

void Gr2Gpu::flush() {
    if (count()) guarded([&] {
        Card& card = this->card();
        std::vector<TileCard::Upload> up;
        for (unsigned p = 0; p < kPlanes; ++p)
            for (const unsigned c : copies_[p].going_up())
                up.push_back({card.planes[p].buffer, c * Card::kChunkBytes, Card::kChunkBytes, memory_[p] + c * Card::kChunkBytes / 4});
        const gr2gpu::Batch b{tiles()};
        card.send(up, b.at, &b);
    });
    restart();
}

// The rows asked for are likely not the only ones: with them come others around.
void Gr2Gpu::fetch(Plane plane, unsigned c0, unsigned c1) {
    flush();
    std::vector<unsigned> chunks;
    for (unsigned c = c0 / 16 * 16; c < std::min((c1 / 16 + 1) * 16, kChunks); ++c)
        if (copies_[plane].on_card(c)) chunks.push_back(c), copies_[plane].same(c);
    // (Should the card fail, the host's old copy has to do.)
    guarded([&] {
        Card& card = this->card();
        card.grow(card.down, chunks.size() * Card::kChunkBytes, true);  // (nothing uses it: every copy back is waited for)
        std::vector<VkBufferCopy> parts;
        for (const unsigned c : chunks) parts.push_back({c * Card::kChunkBytes, parts.size() * Card::kChunkBytes, Card::kChunkBytes});
        card.wait(card.submit([&](VkCommandBuffer c) {
            vkCmdCopyBuffer(c, card.planes[plane].buffer, card.down.buffer, static_cast<u32>(parts.size()), parts.data());
        }));
        for (const VkBufferCopy& p : parts) std::memcpy(memory_[plane] + p.srcOffset / 4, card.down.map + p.dstOffset, p.size);
    });
}

}  // namespace vb::ip22
