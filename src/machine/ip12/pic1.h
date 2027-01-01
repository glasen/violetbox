// SPDX-License-Identifier: GPL-2.0-or-later
// PIC1, the Indigo's processor and memory controller at 0x1FA00000: where the
// memory banks lie, the reset, parity and bus errors, and the GIO bus with
// the DMA between memory and graphics, which is over as soon as it is
// started.
//
// Not modelled: parity errors, the refresh and the GIO bus' arbitration (its
// registers keep what is written).
#pragma once

#include <array>
#include <functional>

#include "core/types.h"
#include "mem/bus.h"

namespace vb::ip12 {

// The banks that `mb` MiB of memory fill, the largest first; all 0 if they
// cannot make that much. A bank has four SIMMs of 2, 4 or 8 MiB.
constexpr unsigned kBanks = 3;
constexpr unsigned kLargestRam = 96;
std::array<unsigned, kBanks> ram_banks(unsigned mb);

class Pic1 final : public Device {
public:
    static constexpr u32 kBase = 0x1FA00000;
    static constexpr u32 kSize = 0x100000;
    // Registers
    static constexpr u32 kCpuControl = 0x0, kMode = 0x4, kSysId = 0x8;
    static constexpr u32 kMemConfig0 = 0x10000, kMemConfig1 = 0x10004;
    static constexpr u32 kErrorStatus = 0x10200, kCpuErrorAddress = 0x10204, kDmaErrorAddress = 0x10208, kErrorClear = 0x10210;
    static constexpr u32 kArbitration = 0x20000;  // four words
    static constexpr u32 kDescriptorBase = 0xA0000, kDmaStart = 0xA0100;

    // `ram` holds `ram_mb` MiB. Devices are to be mapped after this.
    Pic1(Bus& bus, u8* ram, unsigned ram_mb);

    void reset();
    const char* name() const override { return "pic1"; }
    bool read(u32 offset, unsigned size, u64& value) override;
    bool write(u32 offset, unsigned size, u64 value) override;

    void set_irq_callback(std::function<void(bool level)> cb) { on_irq_ = std::move(cb); }
    void set_reset_callback(std::function<void()> cb) { on_reset_ = std::move(cb); }

private:
    u32 read_word(u32 offset) const;
    void write_word(u32 offset, u32 value);
    void map_memory();
    void set_error(bool pending);
    void graphics_dma();

    // Wherever nothing else lies. The processor does not get an exception,
    // not even for a read: the interrupt tells it. (SGI's PROM looks for LG1
    // graphics by reading without any precaution, and IRIX looks at the
    // interrupt's line after it has tried an address.)
    class Nothing final : public Device {
    public:
        explicit Nothing(Pic1& pic1) : pic1_(pic1) {}
        const char* name() const override { return "nothing"; }
        bool read(u32 address, unsigned size, u64& value) override;
        bool write(u32 address, unsigned size, u64 value) override;

    private:
        Pic1& pic1_;
    };

    // A bank without SIMMs: nothing drives the lines.
    class EmptyBank final : public Device {
    public:
        const char* name() const override { return "empty-bank"; }
        bool read(u32, unsigned size, u64& value) override {
            value = (u64{1} << (size * 8)) - 1;
            return true;
        }
        bool write(u32, unsigned, u64) override { return true; }
    };

    Bus& bus_;
    u8* ram_;
    std::array<unsigned, kBanks> banks_;  // MiB fitted
    EmptyBank empty_;
    Nothing nothing_{*this};
    u32 cpu_control_ = 0, mode_ = 0, descriptor_base_ = 0, error_address_ = 0;
    std::array<u32, 2> mem_config_{};
    std::array<u32, 4> arbitration_{};
    bool error_ = false;
    std::function<void(bool)> on_irq_;
    std::function<void()> on_reset_;
};

}  // namespace vb::ip12
