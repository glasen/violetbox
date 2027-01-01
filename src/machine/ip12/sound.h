// SPDX-License-Identifier: GPL-2.0-or-later
// The Indigo's sound: a DSP56001 with 32K words of memory that it shares with
// the main processor, HPC1's interface between the two, and SGI's sound chip,
// which the DSP serves sample by sample. IRIX loads a program of its own.
//
// Of the sound chip, the digital (AES) input and output are not connected.
#pragma once

#include <array>
#include <functional>
#include <vector>

#include "core/scheduler.h"
#include "cpu/dsp56001/dsp56001.h"
#include "machine/ip22/hpc3.h"
#include "mem/bus.h"

namespace vb::ip12 {

class Sound final : public Device, private Dsp56001::Board {
public:
    static constexpr u32 kMemory = 0x1FBE0000, kMemorySize = 0x20000;  // one DSP word in four bytes
    // HPC1's registers, in steps of 4 bytes; the DSP sees them from Y:$FFE0 on.
    enum Register : unsigned {
        kDmaWords, kDmaAddressLow, kDmaAddressHigh, kDmaLocal, kDmaControl, kCounter, kHandTx, kHandRx,
        kInterrupts, kInterruptMask,  // each side has its own
        kInterruptConfig, kInterruptPolarity, kControl, kBurst,
        kRegisters,
    };
    static constexpr u32 kHeld = 1;  // in kControl: the DSP is in reset
    static constexpr unsigned kRevision = 10;

    Sound(Bus& bus, Scheduler& scheduler, double cpu_hz, std::function<void(bool)> interrupt);

    void reset();
    void set_audio(ip22::Hpc3::AudioSink sink, ip22::Hpc3::AudioSource source) { sink_ = std::move(sink), source_ = std::move(source); }

    // The main processor's side
    const char* name() const override { return "sound-memory"; }
    bool read(u32 offset, unsigned size, u64& value) override;
    bool write(u32 offset, unsigned size, u64 value) override;
    u32 read_register(unsigned reg);
    void write_register(unsigned reg, u32 value);
    u8 volume(unsigned side);  // of the loudspeaker and headphones: right, left
    void set_volume(unsigned side, u8 value);

    Dsp56001& dsp() { return dsp_; }

private:
    // The DSP's side
    u32 read(Dsp56001::Space space, u16 address) override;
    void write(Dsp56001::Space space, u16 address, u32 value) override;
    void port_b_changed(u16 pins) override;
    u16 port_b_input() override;

    void catch_up();
    void start_dma(u32 control);
    void finish_dma();
    void set_control(u32 value);
    void raise(u32 for_cpu, u32 for_dsp);
    void update_interrupts();
    void transmit();
    void receive();
    void flush();

    Bus& bus_;
    Scheduler& scheduler_;
    const double cpu_hz_;
    std::function<void(bool)> interrupt_;
    Dsp56001 dsp_;
    Timer timer_;
    u64 start_cycle_ = 0, start_clock_ = 0;  // when the DSP was let go, on both clocks

    std::vector<u32> memory_;
    std::array<u32, kRegisters> regs_{};  // those both sides share
    u32 cpu_interrupts_ = 0, cpu_mask_ = 0, dsp_interrupts_ = 0, dsp_mask_ = 0;
    u64 dma_done_ = ~u64{0};

    std::array<u8, 32> chip_{};  // SGI's sound chip
    u16 pins_ = 0x7FFF;
    std::array<u8, 2> volume_{};
    double next_out_ = 0, next_in_ = 0;  // the next frame of each direction, on the DSP's clock
    bool sending_ = false, left_next_ = true, in_left_next_ = true;
    s16 left_ = 0;
    std::vector<s16> out_, in_;
    std::size_t in_at_ = 0;
    ip22::Hpc3::AudioSink sink_;
    ip22::Hpc3::AudioSource source_;
};

}  // namespace vb::ip12
