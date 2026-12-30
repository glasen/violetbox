// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip22/impact_gpu.h"

#ifdef VB_HAVE_VULKAN
#include <cstring>

#include "core/vulkan_card.h"

namespace vb::ip22 {

namespace {

// The shaders, compiled by the build.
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
constexpr VkDeviceSize kBinBytes = VkDeviceSize{ImpactGpu::kFbSize / 8} * (ImpactGpu::kFbSize / 8) * gpu::kBinWords * 4;
constexpr VkDeviceSize kLargeBytes = 2 * gpu::kItemWords * 4;

// An item whose box has more tiles than this is large (see gpu/large.comp).
constexpr int kLargeTiles = 48;
// A batch is sent off when it has this many pixels to draw (roughly), for
// the card to answer in good time, or, looked at every so many items, when
// the card has nothing to do.
constexpr double kBatchWork = 5e7;
constexpr u32 kEarlyItems = 128;

}  // namespace

struct ImpactGpu::Card : VulkanCard {
    struct Own {
        Buffer items, states, large;
    };
    VkPipeline small, large, draw;
    Buffer bins, pixels, zst, cid, tram, down;
    Buffer board;  // the board's pixel memory, laid out like `pixels`
    std::array<Own, kSlots> own;  // by slot

    Card() : VulkanCard(8, sizeof(gpu::Batch), kPixelBytes) {
        small = pipeline(kSmallCode), large = pipeline(kLargeCode), draw = pipeline(kDrawCode);
        bins = make(kBinBytes, kLocal, kLocal);
        pixels = make(kPixelBytes, kLocal, kLocal);
        zst = make(kZstBytes, kLocal, kLocal);
        board = make(kPixelBytes, kRead, kRead);
        cid = make(kCidBytes, kLocal, kLocal);
        tram = make(kTramBytes, kLocal, kLocal);
        for (unsigned i = 0; i < kSlots; ++i) {
            Own& o = own[i];
            o.items = make(gpu::kItems * sizeof(gpu::Item), kMapped | kLocal, kMapped);
            o.states = make(gpu::kStates * sizeof(gpu::State), kMapped | kLocal, kMapped);
            o.large = make(kLargeBytes, kMapped | kLocal, kMapped);
            bind(slot(i), std::array{o.items.buffer, o.states.buffer, bins.buffer, pixels.buffer, zst.buffer, cid.buffer, tram.buffer, o.large.buffer});
        }
        submit([this](VkCommandBuffer c) {
            for (const Buffer* b : {&pixels, &zst, &cid, &tram}) vkCmdFillBuffer(c, b->buffer, 0, VK_WHOLE_SIZE, 0);
        });
    }
    Own& mine() { return own[next()]; }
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
        error = e.text();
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
    std::memcpy(card_->mine().states.map + states_ * sizeof s, &s, sizeof s);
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
    std::memcpy(card_->mine().items.map + count_++ * sizeof item, &item, sizeof item);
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
        std::memcpy(card.mine().large.map, large_.data(), sizeof large_);

        card.submit([&](VkCommandBuffer c) {
            for (const Region& r : regions) vkCmdCopyBuffer(c, s.up.buffer, r.to, 1, &r.copy);
            const u32 tiles = static_cast<u32>(b.ntx * b.nty);
            vkCmdFillBuffer(c, card.bins.buffer, 0, VkDeviceSize{tiles} * gpu::kBinWords * 4, 0);
            Card::barrier(c);
            card.start(c, s, &b);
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

}  // namespace vb::ip22

#else

namespace vb::ip22 {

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

}  // namespace vb::ip22

#endif
