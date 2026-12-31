// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip22/impact_gpu.h"

#include <cstring>

#include "graphics/tile_card.h"

namespace vb::ip22 {

namespace {

// The shaders, compiled by the build.
constexpr u32 kGeometryCode[] =
#include "ip22/geometry.spv.inc"
    ;
constexpr u32 kSmallCode[] =
#include "ip22/small.spv.inc"
    ;
constexpr u32 kLargeCode[] =
#include "ip22/large.spv.inc"
    ;
constexpr u32 kDrawCode[] =
#include "ip22/draw.spv.inc"
    ;

constexpr VkDeviceSize kPixelBytes = VkDeviceSize{2} * ImpactGpu::kPages * ImpactGpu::kPageWords * 8;
constexpr VkDeviceSize kPageBytes = ImpactGpu::kPageWords * 8;
constexpr VkDeviceSize kZstBytes = VkDeviceSize{ImpactGpu::kFbSize} * ImpactGpu::kFbSize * 4;
constexpr VkDeviceSize kZstChunk = VkDeviceSize{ImpactGpu::kFbSize} * ImpactGpu::kZstRows * 4;
constexpr VkDeviceSize kCidBytes = kZstBytes / 4, kCidChunk = kZstChunk / 4;
constexpr VkDeviceSize kTramBytes = VkDeviceSize{ImpactGpu::kTramPage} * ImpactGpu::kTramPages;

}  // namespace

struct ImpactGpu::Card : TileCard {
    Buffer pixels, zst, cid, tram, down;
    Buffer board;  // the board's pixel memory, laid out like `pixels`

    Card() : TileCard({kGeometryCode, kSmallCode, kLargeCode, kDrawCode},
                      {sizeof(gpu::Item), sizeof(gpu::State), sizeof(gpu::Batch), gpu::kStates, (kFbSize / 8) * (kFbSize / 8), 4, kPixelBytes}) {
        pixels = make(kPixelBytes, kLocal, kLocal);
        zst = make(kZstBytes, kLocal, kLocal);
        board = make(kPixelBytes, kRead, kRead);
        cid = make(kCidBytes, kLocal, kLocal);
        tram = make(kTramBytes, kLocal, kLocal);
        for (unsigned i = 0; i < kSlots; ++i) bind_own(i, std::array{pixels.buffer, zst.buffer, cid.buffer, tram.buffer});
        submit([this](VkCommandBuffer c) {
            for (const Buffer* b : {&pixels, &zst, &cid, &tram}) vkCmdFillBuffer(c, b->buffer, 0, VK_WHOLE_SIZE, 0);
        });
    }
};

ImpactGpu::ImpactGpu(const Memory& memory) : TileBatch(std::make_unique<Card>(), gpu::kStates), memory_(memory) {
    pixels_ = reinterpret_cast<u64*>(card().board.map);
    std::fill_n(pixels_, kPixelBytes / 8, u64{0});
}
ImpactGpu::~ImpactGpu() = default;

ImpactGpu::Card& ImpactGpu::card() { return static_cast<Card&>(*tile_card_); }

std::unique_ptr<ImpactGpu> ImpactGpu::create(const Memory& memory, std::string& error) {
    try {
        return std::unique_ptr<ImpactGpu>(new ImpactGpu(memory));
    } catch (const VulkanError& e) {
        error = e.text();
        return nullptr;
    }
}

void ImpactGpu::restart() {
    TileBatch::restart();
    pages_.sent(), zst_.sent();
}

u64 ImpactGpu::begin(const Target& t) {
    if (!empty() && (!(t == target_) || full())) flush();
    target_ = t;
    return serial();
}

void ImpactGpu::add(const gpu::Item& item, int ox, int oy, bool pixels, bool zst, double work) {
    if (failed()) return;
    put_item(item);
    placed(item.xa + ox, item.xb + ox, item.ya + oy, item.yb + oy, pixels, zst, work);
}

void ImpactGpu::add(const gpu::Raw& raw, int ox, int oy, bool zst, double work) {
    if (failed()) return;
    put_raw(raw);
    placed(raw.xa + ox, raw.xb + ox, raw.ya + oy, raw.yb + oy, true, zst, work);
}

void ImpactGpu::placed(int x0, int x1, int y0, int y1, bool pixels, bool zst, double work) {
    if (pixels) {  // the pages it may write are the card's from here on
        const unsigned r0 = (static_cast<unsigned>(y0) >> target_.two) / kPageRows, r1 = (static_cast<unsigned>(y1) >> target_.two) / kPageRows;
        for (unsigned r = r0; r <= r1; ++r)
            for (unsigned x = static_cast<unsigned>(x0) / 192; x <= static_cast<unsigned>(x1) / 192; ++x)
                pages_.drawn((target_.page + r * target_.tiles + x) % kPages);
    }
    if (zst) for (unsigned c = static_cast<unsigned>(y0) / kZstRows; c <= static_cast<unsigned>(y1) / kZstRows; ++c) zst_.drawn(c);
    place(x0, x1, y0, y1, work);
}

void ImpactGpu::flush() {
    if (empty()) return;
    if (count()) guarded([&] {
        // What the host has changed goes along.
        std::vector<TileCard::Upload> up;
        Card& card = this->card();
        for (const unsigned p : pages_.going_up())
            for (unsigned e = 0; e < 2; ++e)
                up.push_back({card.pixels.buffer, (VkDeviceSize{e} * kPages + p) * kPageBytes, kPageBytes, pixels(e) + std::size_t{p} * kPageWords});
        for (const unsigned c : zst_.going_up()) up.push_back({card.zst.buffer, c * kZstChunk, kZstChunk, memory_.zst + c * kZstChunk / 4});
        for (unsigned c = 0; c < cid_dirty_.size(); ++c)
            if (std::exchange(cid_dirty_[c], false)) up.push_back({card.cid.buffer, c * kCidChunk, kCidChunk, memory_.cid + c * kCidChunk});
        for (unsigned p = 0; p < kTramPages; ++p)
            if (std::exchange(tram_dirty_[p], false)) up.push_back({card.tram.buffer, VkDeviceSize{p} * kTramPage, kTramPage, tram_ + std::size_t{p} * kTramPage});
        const gpu::Batch b{tiles(), target_.page, target_.tiles, target_.two};
        card.send(up, b.at, &b);
    });
    restart();
}

void ImpactGpu::copy_back(const std::vector<unsigned>& pages, const std::vector<unsigned>& chunks) {
    flush();
    // (Should the card fail, the host's old copy has to do.)
    for (const unsigned p : pages) pages_.same(p);
    for (const unsigned c : chunks) zst_.same(c);
    if (pages.empty() && chunks.empty()) return;
    guarded([&] {
        Card& card = this->card();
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
    });
}

void ImpactGpu::cleared() {
    restart();
    pages_.all_same(), zst_.all_same(), cid_dirty_.fill(false);
    guarded([&] {
        Card& card = this->card();
        card.submit([&](VkCommandBuffer c) {
            for (const Card::Buffer* b : {&card.pixels, &card.zst, &card.cid}) vkCmdFillBuffer(c, b->buffer, 0, VK_WHOLE_SIZE, 0);
        });
    });
}

}  // namespace vb::ip22
