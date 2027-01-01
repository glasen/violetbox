// SPDX-License-Identifier: GPL-2.0-or-later
// There is no public document on this hardware. References: the notes of
// Rob Lucencic's esp32sgi (MIT licence), NetBSD sys/arch/sgimips/hpc/hpcreg.h,
// and what IRIX's driver and DSP program do.
#include "machine/ip12/sound.h"

#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "core/endian.h"
#include "machine/ip12/dma.h"

namespace vb::ip12 {

namespace {
constexpr double kDspHz = 20.0e6;
constexpr double kSlice = 100e-6;  // the DSP runs in steps of this length
constexpr u16 kStart = 0xE000;
constexpr unsigned kCounterShift = 9;  // (Its real rate is unknown; IRIX's program measures it.)
constexpr u32 kGo = 1, kToMemory = 2;  // kDmaControl
constexpr u32 kSignExtend = 0x40;      // kControl
// Interrupts: to the main processor and to the DSP
constexpr u32 kCpuDma = 1, kCpuHandTx = 2, kCpuHandRx = 4;
constexpr u32 kDspDma = 0x01, kDspHandTx = 0x20, kDspHandRx = 0x40, kDspSoftware = 0x80;
constexpr u16 kDspRegisters = 0xFFE0, kDspVolume = 0xFFFC;
// The sound chip on the DSP's port B: data in bits 0-7, register in 8-12
constexpr u16 kReadStrobe = 1u << 13, kWriteStrobe = 1u << 14;  // active low
enum ChipRegister : unsigned { kLeftInput, kRightInput, kChipControl, kReceivedStatus, kChipRevision = 5, kChipEvents = 8, kInputRate = 9, kOutputRate = 10 };
constexpr u8 kDigitalInput = 0x10;  // kChipControl
// kLeftInput also selects the source. Of a microphone the chip delivers what it
// is given, and the DSP's program amplifies it 16 times: the host has already.
constexpr u8 kMicrophone = 0x02;
constexpr double kMicrophoneLevel = 1.0 / 16;
// Nothing from the digital input; the digital output always takes more (low: bits 2 and 3)
constexpr u8 kEvents = 0xF3;

double sample_rate(u8 code) {
    const double base = (code >> 2 & 3) == 1 ? 44100.0 : 48000.0;  // (3: the digital input's, here 48 kHz)
    return base * (code & 2 ? 2.0 / 3.0 : 1.0) / ((code >> 4 & 7) + 1);
}
// 1.5 dB a step, down to nothing. What IRIX sets by itself counts as full level.
double input_level(u8 attenuation) {
    constexpr int kUsual = 3, kNothing = 15;
    const int steps = attenuation >> 4;
    return steps == kNothing ? 0.0 : std::pow(10.0, -1.5 * (steps - kUsual) / 20);
}
// Each sample is a frame of its own.
double frame_clocks(u8 code) { return kDspHz / (2 * sample_rate(code)); }
}  // namespace

Sound::Sound(Bus& bus, Scheduler& scheduler, double cpu_hz, std::function<void(bool)> interrupt)
    : bus_(bus), scheduler_(scheduler), cpu_hz_(cpu_hz), interrupt_(std::move(interrupt)), dsp_(*this),
      timer_(scheduler, [this] {
          catch_up();
          timer_.schedule_in(static_cast<u64>(cpu_hz_ * kSlice));
      }),
      memory_(kMemorySize / 4) {}

void Sound::reset() {
    timer_.cancel();
    regs_.fill(0);
    regs_[kControl] = kHeld;
    std::fill(memory_.begin(), memory_.end(), 0);
    chip_.fill(0);
    volume_ = {};
    cpu_interrupts_ = cpu_mask_ = dsp_interrupts_ = dsp_mask_ = 0;
    dma_done_ = ~u64{0};
    out_.clear(), in_.clear();
    in_at_ = 0;
    sending_ = false;
    update_interrupts();
}

// --- Time ---

// The DSP is brought up to the main processor's present, which happens in
// small steps and whenever that one looks.
void Sound::catch_up() {
    if (regs_[kControl] & kHeld) return;
    const u64 target = start_clock_ + static_cast<u64>(static_cast<double>(scheduler_.now() - start_cycle_) * kDspHz / cpu_hz_);
    while (dsp_.clock() < target && !(regs_[kControl] & kHeld)) {
        const double next = std::min({static_cast<double>(target), static_cast<double>(dma_done_), std::ceil(next_out_), std::ceil(next_in_)});
        dsp_.run_until(static_cast<u64>(next));
        const double now = static_cast<double>(dsp_.clock());
        if (dsp_.clock() >= dma_done_) finish_dma();
        if (now >= next_out_) next_out_ += frame_clocks(chip_[kOutputRate]), transmit();
        if (now >= next_in_) next_in_ += frame_clocks(chip_[kInputRate]), receive();
    }
}

void Sound::set_control(u32 value) {
    const bool was_held = regs_[kControl] & kHeld;
    regs_[kControl] = value;
    if (was_held == static_cast<bool>(value & kHeld)) return;
    if (value & kHeld) {
        timer_.cancel();
        dma_done_ = ~u64{0};
        dsp_.stop();
        return;
    }
    dsp_.reset(kStart);
    start_cycle_ = scheduler_.now(), start_clock_ = dsp_.clock();
    next_out_ = next_in_ = static_cast<double>(start_clock_);
    sending_ = false;
    timer_.schedule_in(static_cast<u64>(cpu_hz_ * kSlice));
}

// --- Between the two processors ---

void Sound::raise(u32 for_cpu, u32 for_dsp) {
    cpu_interrupts_ |= for_cpu;
    dsp_interrupts_ |= for_dsp;
    update_interrupts();
}

void Sound::update_interrupts() {
    interrupt_(cpu_interrupts_ & cpu_mask_);
    dsp_.set_irq(Dsp56001::kIrqA, dsp_interrupts_ & dsp_mask_);
}

void Sound::start_dma(u32 control) {
    regs_[kDmaControl] = control;
    if (!(control & kGo)) return;
    dma_done_ = dsp_.clock() + 16 + 3 * (regs_[kDmaWords] & 0xFFFF);
    dsp_.stop();  // catch_up() goes on and sees the new event
}

void Sound::finish_dma() {
    const u32 address = (regs_[kDmaAddressHigh] & 0xFFFF) << 16 | (regs_[kDmaAddressLow] & 0xFFFF), words = regs_[kDmaWords] & 0xFFFF;
    std::vector<u8> bytes(words * 4);
    const auto local = [&](u32 i) -> u32& { return memory_[(regs_[kDmaLocal] + i) & (memory_.size() - 1)]; };
    if (regs_[kDmaControl] & kToMemory) {
        for (u32 i = 0; i < words; ++i) {
            const u32 w = local(i);
            store_be<u32>(&bytes[i * 4], (regs_[kControl] & kSignExtend) && (w & 0x800000) ? w | 0xFF000000 : w);
        }
        dma_write(bus_, address, bytes.data(), words * 4);
    } else {
        dma_read(bus_, address, bytes.data(), words * 4);
        for (u32 i = 0; i < words; ++i) local(i) = load_be<u32>(&bytes[i * 4]) & 0xFFFFFF;
    }
    dma_done_ = ~u64{0};
    regs_[kDmaControl] &= ~kGo;
    raise(kCpuDma, kDspDma);
}

u32 Sound::read_register(unsigned reg) {
    catch_up();
    switch (reg) {
        case kCounter: return static_cast<u32>(dsp_.clock() >> kCounterShift) & 0xFFFFFF;
        case kInterrupts: return cpu_interrupts_;
        case kInterruptMask: return cpu_mask_;
        case kHandTx: raise(0, kDspHandTx); break;
        default: break;
    }
    return regs_[reg];
}

// Interrupts are cleared by writing 0 to their bits.
void Sound::write_register(unsigned reg, u32 value) {
    catch_up();
    switch (reg) {
        case kInterrupts: cpu_interrupts_ &= value; break;
        case kInterruptMask: cpu_mask_ = value; break;
        case kControl: set_control(value); return;
        case kDmaControl: start_dma(value); return;
        case kHandRx: regs_[reg] = value, raise(0, kDspHandRx); return;
        default: regs_[reg] = value; return;
    }
    update_interrupts();
}

u8 Sound::volume(unsigned side) { return volume_[side]; }

void Sound::set_volume(unsigned side, u8 value) {
    catch_up();
    volume_[side] = value;
}

bool Sound::read(u32 offset, unsigned size, u64& value) {
    catch_up();
    value = (u64{memory_[offset / 4]} >> ((4 - size - (offset & 3)) * 8)) & ((u64{1} << (size * 8)) - 1);
    return true;
}

bool Sound::write(u32 offset, unsigned size, u64 value) {
    catch_up();
    const unsigned shift = (4 - size - (offset & 3)) * 8;
    const u32 mask = static_cast<u32>(((u64{1} << (size * 8)) - 1) << shift);
    u32& word = memory_[offset / 4];
    word = ((word & ~mask) | (static_cast<u32>(value << shift) & mask)) & 0xFFFFFF;
    return true;
}

// X and programs see the memory's two halves the other way round than Y does.
u32 Sound::read(Dsp56001::Space space, u16 address) {
    if (space != Dsp56001::kY) return memory_[(address ^ 0x4000) & 0x7FFF];
    if (address < 0xFFC0) return memory_[address & 0x7FFF];
    if (address >= kDspVolume && address < kDspVolume + 2) return volume_[address - kDspVolume];
    const unsigned reg = address - kDspRegisters;
    if (address < kDspRegisters || reg >= kRegisters) return 0;
    switch (reg) {
        case kCounter: return static_cast<u32>(dsp_.clock() >> kCounterShift) & 0xFFFFFF;
        case kInterrupts: return dsp_interrupts_;
        case kInterruptMask: return dsp_mask_;
        case kHandRx: raise(kCpuHandRx, 0); break;
        default: break;
    }
    return regs_[reg];
}

void Sound::write(Dsp56001::Space space, u16 address, u32 value) {
    if (space != Dsp56001::kY) {
        memory_[(address ^ 0x4000) & 0x7FFF] = value;
        return;
    }
    if (address < 0xFFC0) {
        memory_[address & 0x7FFF] = value;
        return;
    }
    if (address >= kDspVolume && address < kDspVolume + 2) {
        volume_[address - kDspVolume] = static_cast<u8>(value);
        return;
    }
    const unsigned reg = address - kDspRegisters;
    if (address < kDspRegisters || reg >= kRegisters) return;
    switch (reg) {
        case kInterrupts: dsp_interrupts_ &= value, update_interrupts(); return;
        case kInterruptMask: dsp_mask_ = value, update_interrupts(); return;
        case kControl: set_control(value); return;
        case kDmaControl: start_dma(value); return;
        case kHandTx: regs_[reg] = value, raise(kCpuHandTx, 0); return;
        case kInterruptPolarity: {  // a rising edge here is the DSP's way to interrupt itself
            const bool rises = value & ~regs_[reg] & 0x80;
            regs_[reg] = value;
            if (rises) raise(0, kDspSoftware);
            return;
        }
        default: regs_[reg] = value; return;
    }
}

// --- The sound chip ---

void Sound::port_b_changed(u16 pins) {
    const unsigned reg = pins >> 8 & 31;
    if ((pins_ & ~pins & kWriteStrobe)) {
        if (reg == kOutputRate && chip_[reg] != static_cast<u8>(pins)) flush();
        chip_[reg] = static_cast<u8>(pins);
        VB_LOG(Debug, "sound", "chip register %u = %02x", reg, pins & 0xFF);
    }
    pins_ = pins;
}

u16 Sound::port_b_input() {
    if (pins_ & kReadStrobe) return 0x7FFF;
    const unsigned reg = pins_ >> 8 & 31;
    const u8 value = reg == kChipRevision ? kRevision : reg == kChipEvents ? kEvents : reg == kReceivedStatus ? 0 : chip_[reg];
    return static_cast<u16>((pins_ & 0x7F00) | value);
}

void Sound::transmit() {
    if (!dsp_.transmitting()) {
        if (sending_) flush();
        sending_ = false;
        return;
    }
    if (!sending_) sending_ = left_next_ = true;
    const s16 sample = static_cast<s16>(dsp_.transmit_frame() >> 8);
    if (left_next_) {
        left_ = sample;
    } else if (sink_) {
        out_.push_back(static_cast<s16>(left_ * volume_[1] / 255));
        out_.push_back(static_cast<s16>(sample * volume_[0] / 255));
        if (static_cast<double>(out_.size()) >= 2 * 0.002 * sample_rate(chip_[kOutputRate])) flush();
    }
    left_next_ = !left_next_;
}

void Sound::flush() {
    if (sink_ && !out_.empty()) sink_(out_.data(), out_.size() / 2, 2, sample_rate(chip_[kOutputRate]));
    out_.clear();
}

void Sound::receive() {
    if (!dsp_.receiving()) {
        in_left_next_ = true;
        return;
    }
    if (in_at_ >= in_.size() && in_left_next_) {
        const double rate = sample_rate(chip_[kInputRate]);
        in_.assign(2 * static_cast<std::size_t>(rate * 0.002), 0);
        in_at_ = 0;
        if (source_ && !(chip_[kChipControl] & kDigitalInput)) source_(in_.data(), in_.size() / 2, 2, rate);
    }
    const double level = input_level(chip_[in_left_next_ ? kLeftInput : kRightInput]) * (chip_[kLeftInput] & kMicrophone ? kMicrophoneLevel : 1.0);
    in_left_next_ = !in_left_next_;
    dsp_.receive_frame(static_cast<u32>(static_cast<s32>(std::clamp(in_[in_at_++] * 256 * level, -8388608.0, 8388607.0))));
}

}  // namespace vb::ip12
