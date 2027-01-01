// SPDX-License-Identifier: GPL-2.0-or-later
// References: NetBSD sys/arch/sgimips/dev/picreg.h, pic.c; MAME sgi/pic1.cpp.
#include "machine/ip12/pic1.h"

#include <algorithm>

#include "core/log.h"

namespace vb::ip12 {

namespace {
constexpr u32 kControlAtReset = 0x0002;      // big endian
constexpr u32 kControlReset = 0x0200;        // resets the machine
constexpr u32 kIdDmaIdle = 1u << 3, kIdRevisionC = 2u << 6;  // (bit 0 would be: no FPU)
// Half a memory configuration register: a bank's address and size - 1, in units of 4 MiB.
constexpr u32 kBankBase = 0x3F, kBankSizeShift = 8, kBankSize = 0xF, kNoBank = 0x3F;
constexpr u32 kUnit = 4u << 20;
// A graphics DMA descriptor: the address in memory; bytes in a line and flags;
// the address on the GIO bus; what to add to the memory address after each line
// (signed) and the lines less one; the next descriptor. (Learnt from IRIX's drivers.)
constexpr u32 kDescriptorWords = 5, kLineBytes = 0x1FFF, kWholePage = 0x1000, kToMemory = 0x2000, kLastDescriptor = 0x8000;
constexpr u64 kMemorySpace = u64{kUnit} * 64;
}  // namespace

std::array<unsigned, kBanks> ram_banks(unsigned mb) {
    std::array<unsigned, kBanks> banks{};
    for (unsigned& bank : banks)
        for (const unsigned size : {32u, 16u, 8u})
            if (size <= mb) {
                bank = size;
                mb -= size;
                break;
            }
    return mb ? std::array<unsigned, kBanks>{} : banks;
}

Pic1::Pic1(Bus& bus, u8* ram, unsigned ram_mb) : bus_(bus), ram_(ram), banks_(ram_banks(ram_mb)) {
    bus_.add_host_region(ram_, u64{ram_mb} << 20);
    bus_.map_device(0, u64{1} << 32, &nothing_);
}

void Pic1::reset() {
    cpu_control_ = kControlAtReset;
    mode_ = descriptor_base_ = error_address_ = 0;
    mem_config_.fill(kNoBank << 16 | kNoBank);
    arbitration_.fill(0);
    set_error(false);
    map_memory();
}

// The PROM gives every bank room for the largest SIMMs and finds out how big
// it is by where its contents appear again.
void Pic1::map_memory() {
    bus_.map_device(0, kMemorySpace, &nothing_);
    u8* host = ram_;
    for (unsigned i = 0; i < 4; ++i) {
        const u32 half = mem_config_[i / 2] >> (i % 2 ? 0 : 16);
        const u32 fitted = i < kBanks ? banks_[i] << 20 : 0;
        const u32 base = (half & kBankBase) * kUnit;
        const u32 size = std::min<u32>(((half >> kBankSizeShift & kBankSize) + 1) * kUnit, static_cast<u32>(kMemorySpace) - base);
        if ((half & kBankBase) != kNoBank) {
            if (!fitted) bus_.map_device(base, size, &empty_);
            else
                for (u32 at = 0; at < size; at += fitted) bus_.map_ram(base + at, std::min(fitted, size - at), host);
        }
        host += fitted;
    }
}

void Pic1::set_error(bool pending) {
    if (pending == error_) return;
    error_ = pending;
    if (on_irq_) on_irq_(pending);
}

bool Pic1::Nothing::read(u32 address, unsigned size, u64& value) {
    value = (u64{1} << (size * 8)) - 1;
    return write(address, size, value);
}

bool Pic1::Nothing::write(u32 address, unsigned, u64) {
    VB_LOG(Debug, "pic1", "nothing answers at %08x", address);
    if (!pic1_.error_) pic1_.error_address_ = address;  // the first one
    pic1_.set_error(true);
    return true;
}

void Pic1::graphics_dma() {
    u32 at = descriptor_base_;
    for (unsigned n = 0; n < 0x10000; ++n) {  // (a chain in a circle would never end)
        std::array<u32, kDescriptorWords> d{};
        for (unsigned i = 0; i < d.size(); ++i) bus_.read<u32>(at + 4 * i, d[i]);
        auto [memory, control, gio, shape, next] = d;
        const u32 bytes = control & kLineBytes ? control & kLineBytes : kWholePage;
        for (u32 line = 0; line <= (shape & 0xFFFF); ++line) {
            for (u32 i = 0; i < bytes; i += 4, memory += 4) {
                u32 word = 0;
                bus_.read<u32>(control & kToMemory ? gio : memory, word);
                bus_.write<u32>(control & kToMemory ? memory : gio, word);
            }
            memory += static_cast<u32>(static_cast<s16>(shape >> 16));
        }
        VB_LOG(Trace, "pic1", "DMA %s %08x, %u bytes by %u, flags %08x", control & kToMemory ? "to" : "from", d[0], bytes, (shape & 0xFFFF) + 1, control & ~kLineBytes);
        if (control & kLastDescriptor) return;
        at = next;
    }
    VB_LOG(Warn, "pic1", "graphics DMA without an end at %08x", descriptor_base_);
}

u32 Pic1::read_word(u32 offset) const {
    switch (offset) {
        case kCpuControl: return cpu_control_;
        case kMode: return mode_;
        case kSysId: return kIdDmaIdle | kIdRevisionC;
        case kMemConfig0: return mem_config_[0];
        case kMemConfig1: return mem_config_[1];
        case kCpuErrorAddress: return error_address_;
        case kArbitration: case kArbitration + 4: case kArbitration + 8: case kArbitration + 12:
            return arbitration_[(offset - kArbitration) / 4];
        case kDescriptorBase: return descriptor_base_;
        default: return 0;  // the error status among them: its bits tell of parity errors and of DMA
    }
}

void Pic1::write_word(u32 offset, u32 value) {
    switch (offset) {
        case kCpuControl:
            cpu_control_ = value & ~kControlReset;
            if ((value & kControlReset) && on_reset_) on_reset_();
            return;
        case kMode: mode_ = value; return;
        case kMemConfig0: case kMemConfig1:
            mem_config_[(offset - kMemConfig0) / 4] = value;
            VB_LOG(Debug, "pic1", "memory configuration %08x %08x", mem_config_[0], mem_config_[1]);
            map_memory();
            return;
        case kErrorClear: set_error(false); return;
        case kArbitration: case kArbitration + 4: case kArbitration + 8: case kArbitration + 12:
            arbitration_[(offset - kArbitration) / 4] = value;
            return;
        case kDescriptorBase: descriptor_base_ = value; return;
        case kDmaStart: return graphics_dma();
        default: VB_LOG(Debug, "pic1", "write to register %05x = %08x", offset, value); return;
    }
}

bool Pic1::read(u32 offset, unsigned size, u64& value) {
    const unsigned shift = (4 - size - (offset & 3)) * 8;
    value = (u64{read_word(offset & ~3u)} >> shift) & ((u64{1} << (size * 8)) - 1);
    return true;
}

// Part of a word leaves the rest as it is.
bool Pic1::write(u32 offset, unsigned size, u64 value) {
    const unsigned shift = (4 - size - (offset & 3)) * 8;
    const u32 mask = static_cast<u32>(((u64{1} << (size * 8)) - 1) << shift);
    const u32 word = offset & ~3u;
    write_word(word, size == 4 ? static_cast<u32>(value) : (read_word(word) & ~mask) | (static_cast<u32>(value << shift) & mask));
    return true;
}

}  // namespace vb::ip12
