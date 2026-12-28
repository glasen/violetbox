// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/s1.h"

#include <algorithm>
#include <cstdio>

namespace sg::ip19 {

namespace {
enum : u32 { kDmaWrite = 0x00, kDmaRead = 0x08, kTableLow = 0x10, kTableHigh = 0x18, kFlush = 0x20, kChannelReset = 0x28 };
constexpr u32 kDmaBase = 0x2000, kStatus = 0x6000, kVectors = 0x7000, kPioClear = 0x7020, kBusError = 0x7028;
constexpr u32 kStatusReadOnly = 0x007F0000;  // interrupt and DMA activity bits, and the IBus error
constexpr u32 kPage = 4096;
}  // namespace

S1::S1(Scheduler& scheduler, double cycles_per_us, Bus& bus, std::function<void(u32)> interrupt)
    : bus_(bus), interrupt_(std::move(interrupt)) {
    for (unsigned i = 0; i < kChannels; ++i) {
        Channel& c = ch_[i];
        c.chip = std::make_unique<Wd95a>(scheduler, cycles_per_us);
        c.chip->set_dma([this, &c](const u8* p, u32 n) { return dma(c, p, nullptr, n); },
                        [this, &c](u8* p, u32 n) { return dma(c, nullptr, p, n); });
        c.chip->set_irq_callback([this, i](bool level) {
            if (level) interrupt_(regs_[kVectors + 8 * i]);
        });
    }
}

void S1::set_trace(std::function<void(const std::string&)> cb) {
    trace_ = cb;
    for (Channel& c : ch_) c.chip->on_trace = cb;
}

// The page table holds one word per 4 KiB page: the page number, shifted left
// by 4. The transfer starts at an offset within the first page.
u32 S1::dma(Channel& c, const u8* from, u8* to, u32 length) {
    if (!c.active || c.to_memory != (from != nullptr)) return 0;
    u32 done = 0;
    while (done < length) {
        u32 entry = 0;
        if (!bus_.read(c.table, entry)) break;
        const u64 page = u64{entry >> 4} << 12;
        const u32 n = std::min(length - done, kPage - c.offset);
        if (from) {
            if (!bus_.write_block(page + c.offset, from + done, n)) break;
        } else {
            const u8* const p = bus_.host_read_ptr(page + c.offset);
            if (!p) break;
            std::copy_n(p, n, to + done);
        }
        done += n;
        c.offset += n;
        if (c.offset == kPage) {
            c.offset = 0;
            c.table += 4;
        }
    }
    if (done < length && trace_) {
        char s[96];
        std::snprintf(s, sizeof s, "s1: DMA stopped after %u of %u bytes, table %llx", done, length,
                      static_cast<unsigned long long>(c.table));
        trace_(s);
    }
    return done;
}

// Bit 0 says whether the other bits written are set or cleared. The SCSI reset
// bits (1-3) are active low.
void S1::control(u32 v) {
    const u32 bits = v & ~1u & ~kStatusReadOnly, before = status_;
    status_ = v & 1 ? status_ | bits : status_ & ~bits;
    for (unsigned i = 0; i < kChannels; ++i)
        if ((before & ~status_) >> (1 + i) & 1) ch_[i].chip->bus_reset();
}

bool S1::read(u32 off, u64& v) {
    v = 0;
    if (off < kDmaBase) {
        if (off >> 11 < kChannels) v = ch_[off >> 11].chip->read((off & 0x7FF) >> 3);
        return true;
    }
    if (off == kStatus) {
        v = status_;
        for (unsigned i = 0; i < kChannels; ++i) v |= u64{ch_[i].chip->irq()} << (20 + i);
        return true;
    }
    if (off == kBusError) return true;
    const auto it = regs_.find(off);
    if (it != regs_.end()) v = it->second;
    return it != regs_.end();
}

bool S1::write(u32 off, u64 value) {
    const u32 v = static_cast<u32>(value);
    if (off < kDmaBase) {
        if (off >> 11 < kChannels) ch_[off >> 11].chip->write((off & 0x7FF) >> 3, static_cast<u8>(v));
        return true;
    }
    if (off < 0x4000) {
        const unsigned i = (off - kDmaBase) >> 11;
        if (i >= kChannels) return true;
        Channel& c = ch_[i];
        switch (off & 0x7F8) {
            case kDmaWrite: case kDmaRead:
                c.offset = v & (kPage - 1);
                c.to_memory = (off & 0x7F8) == kDmaWrite;
                c.active = true;
                c.chip->dma_started();
                return true;
            case kTableLow: c.table = (c.table & ~u64{0xFFFFFFFF}) | v; return true;
            case kTableHigh: c.table = (c.table & 0xFFFFFFFF) | u64{v & 0xFF} << 32; return true;
            case kFlush: case kChannelReset: c.active = false; return true;
            default: return false;
        }
    }
    if (off == kStatus) control(v);
    else if (off != kPioClear) regs_[off] = v;
    return true;
}

}  // namespace sg::ip19
