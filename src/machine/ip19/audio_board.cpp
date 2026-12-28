// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/audio_board.h"

#include <utility>

namespace sg::ip19 {

namespace {
constexpr u32 kVersion = 0x0000;     // bits 11:8
constexpr u32 kGioUpper = 0x0018;    // bits 31:26 of the GIO address
constexpr u32 kGioMiddle = 0x0020;   // bits 21:11, for the small window
constexpr u32 kClearStatus = 0x0070;
constexpr u32 kStatus = 0x1800;
constexpr u64 kTimeout = 0x2000;
constexpr u32 kGioWindow = 0x8000;   // of the small window: bits 14:11 are 25:22 of the GIO address
constexpr u32 kHpc3 = 0x1FB80000, kHpc3Size = 0x80000;
constexpr u32 kPbusDevices = 0x58000, kPbusDevicesEnd = 0x5C000;  // within the HPC3's space
constexpr u32 kPbusConfig = 0x5D000;  // of each channel, 0x100 apart
constexpr u32 kEvenHigh = 0x80000;   // its even byte is on the bus's upper half
constexpr u32 kChipVersion = 2;
}  // namespace

AudioBoard::AudioBoard(Scheduler& scheduler, double cpu_hz, Bus& bus)
    : ioc_(scheduler, cpu_hz, static_cast<u64>(cpu_hz / 960)), hpc3_(bus, ioc_, scheduler, cpu_hz) {}

u32 AudioBoard::large(u32 off) const {
    const auto upper = regs_.find(kGioUpper);
    return (upper == regs_.end() ? 0 : static_cast<u32>(upper->second) << 26) | (off & 0x3FFFFFF);
}

u32 AudioBoard::small(u32 off) const {
    const auto middle = regs_.find(kGioMiddle);
    return large((off & 0x7800) << 11 | (middle == regs_.end() ? 0 : (static_cast<u32>(middle->second) & 0x7FF) << 11) | (off & 0x7FF));
}

u64 AudioBoard::gio_read(u32 addr, unsigned size) {
    u64 v = 0;
    const u32 at = addr - kHpc3;
    if (at >= kHpc3Size || !hpc3_.read(at, size, v)) status_ |= kTimeout;
    if (at < kPbusDevices || at >= kPbusDevicesEnd) return v;
    // The empty address's own channel has the bytes in their normal order.
    if (u64 config = 0; hpc3_.read(kPbusConfig + (at - kPbusDevices) / 0x400 * 0x100, 4, config) && config & kEvenHigh)
        v = (v & 0x00FF00FF) << 8 | (v >> 8 & 0x00FF00FF);
    return std::exchange(pbus_value_, v);
}

void AudioBoard::gio_write(u32 addr, unsigned size, u64 v) {
    if (addr - kHpc3 >= kHpc3Size || !hpc3_.write(addr - kHpc3, size, v)) status_ |= kTimeout;
}

u64 AudioBoard::read(u32 off, unsigned size) {
    if (off >= kGioWindow) return gio_read(small(off), size);
    u64 v = 0;
    switch (off & ~7u) {
        case kVersion: v = kChipVersion << 8; break;
        case kStatus: v = status_; break;
        default:
            if (const auto it = regs_.find(off & ~7u); it != regs_.end()) v = it->second;
            break;
    }
    return size == 8 ? v : v >> (8 * (8 - size - (off & 7))) & ((u64{1} << (8 * size)) - 1);
}

void AudioBoard::write(u32 off, unsigned size, u64 v) {
    if (off >= kGioWindow) return gio_write(small(off), size, v);
    if (off == kClearStatus) status_ &= ~v;
    else regs_[off & ~7u] = v;
}

}  // namespace sg::ip19
