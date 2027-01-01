// SPDX-License-Identifier: GPL-2.0-or-later
// References: NetBSD sys/arch/sgimips/hpc/hpcreg.h, hpc.c; MAME sgi/hpc1.cpp.
#include "machine/ip12/hpc1.h"

#include <algorithm>

#include "core/log.h"
#include "machine/ip12/dma.h"

namespace vb::ip12 {

namespace {
constexpr int kClockYearBase = 1970;  // from which IRIX and the PROM count
constexpr double kSerialClock = 3.6864e6;  // of the baud rate generators
// A character takes a fixed time, far less than at the usual 9600 baud.
constexpr u64 kCharCycles = 2000;
constexpr u32 kRevision15 = 1u << 6;  // HPC1.5
constexpr u32 kScsiReset = 0x01, kScsiFlush = 0x02, kScsiActive = 0x80;
// The auxiliary register: the EEPROM's pins and a light
constexpr u8 kProtectAndLight = 0x01, kSelect = 0x02, kClockPin = 0x04, kDataToChip = 0x08, kDataFromChip = 0x10;

bool is_ethernet(u32 word) {
    return word < Ethernet::kDmaSize || (word >= Ethernet::kSeeq && word < Ethernet::kSeeq + Ethernet::kSeeqSize);
}
bool is_sound(u32 word) { return word >= Hpc1::kSound && word < Hpc1::kSound + 4 * Sound::kRegisters; }
// What an access of `size` bytes at `offset` sees of a word
u64 part_of(u32 word, unsigned size, u32 offset) {
    return (u64{word} >> ((4 - size - (offset & 3)) * 8)) & ((u64{1} << (size * 8)) - 1);
}
}  // namespace

Hpc1::Hpc1(Bus& bus, Int2& int2, Scheduler& scheduler, double cpu_hz)
    : bus_(bus), int2_(int2), clock_(kClockYearBase), scsi_(scheduler, cpu_hz / 1000.0),
      ethernet_(bus, scheduler, cpu_hz, [this](bool level) { int2_.set_local0(Int2::kEthernet, level); }),
      serial_{Z85230{scheduler, kCharCycles, cpu_hz / kSerialClock}, Z85230{scheduler, kCharCycles, cpu_hz / kSerialClock}},
      sound_(bus, scheduler, cpu_hz, [this](bool level) { int2_.set_local1(Int2::kDsp, level); }) {
    scsi_.set_irq_callback([this](bool level) { int2_.set_local0(Int2::kScsi, level); });
    scsi_.set_dma([this](const u8* data, u32 n) { return scsi_dma(data, nullptr, n); },
                  [this](u8* data, u32 n) { return scsi_dma(nullptr, data, n); });
    for (Z85230& chip : serial_)
        chip.set_irq_callback([this](bool) { int2_.set_local0(Int2::kSerial, serial_[0].irq() || serial_[1].irq()); });
}

void Hpc1::reset() {
    regs_.fill(0);
    aux_ = 0;
    eeprom_.set_lines(false, false, false);
    scsi_.reset();
    ethernet_.reset();
    for (Z85230& chip : serial_) chip.reset();
    sound_.reset();
}

// Starting reads the first descriptor when the first byte moves. The chip's
// buffer is not modelled: nothing is ever left in it, so flushing only stops.
void Hpc1::write_scsi_control(u32 value) {
    u32& control = regs_[kScsiControl / 4];
    if (value & kScsiReset) {
        if (!(control & kScsiReset)) scsi_.bus_reset();
        scsi_.reset();
    } else if (control & kScsiReset) {
        scsi_.reset_released();
    }
    if (value & (kScsiReset | kScsiFlush)) value &= ~(kScsiFlush | kScsiActive);
    if ((value & kScsiActive) && !(control & kScsiActive)) regs_[kScsiCount / 4] = regs_[kScsiBuffer / 4] = 0;
    control = value;
    if (value & kScsiActive) scsi_.dma_kick();
}

u32 Hpc1::scsi_dma(const u8* from, u8* to, u32 length) {
    u32 &count = regs_[kScsiCount / 4], &buffer = regs_[kScsiBuffer / 4], &next = regs_[kScsiNext / 4];
    u32& control = regs_[kScsiControl / 4];
    u32 moved = 0;
    while (moved < length && (control & kScsiActive)) {
        if (count) {
            const u32 n = std::min(count, length - moved);
            if (from) dma_write(bus_, buffer, from + moved, n);
            else dma_read(bus_, buffer, to + moved, n);
            moved += n, count -= n, buffer += n;
        } else if (!(buffer & kDmaLast)) {
            const Descriptor d = read_descriptor(bus_, next);
            count = d.count & kDmaCount, buffer = d.buffer, next = d.next;
        }
        if (!count && (buffer & kDmaLast)) control &= ~kScsiActive;
    }
    return moved;
}

// Of each chip: B's control and data port, then A's.
u8 Hpc1::read_serial(unsigned reg) {
    Z85230& chip = serial_[reg / 4];
    const unsigned channel = reg & 2 ? 0 : 1;
    return reg & 1 ? chip.read_data(channel) : chip.read_control(channel);
}

void Hpc1::write_serial(unsigned reg, u8 value) {
    Z85230& chip = serial_[reg / 4];
    const unsigned channel = reg & 2 ? 0 : 1;
    if (reg & 1) chip.write_data(channel, value);
    else chip.write_control(channel, value);
}

// The chips' registers are a byte in a word of their own. Most lie in its last
// byte, but software does not always ask for that one alone: any part will do.
bool Hpc1::read(u32 offset, unsigned size, u64& value) {
    const u32 word = offset & ~3u;
    const unsigned index = word / 4;
    if (word == kWdAddress || word == kWdData) {  // in the word's third byte
        const u8 byte = word == kWdAddress ? scsi_.read_aux_status() : scsi_.read_data();
        value = size == 1 ? byte : u32{byte} << 8;
    } else if (word == kAux) {
        value = static_cast<u8>((aux_ & ~kDataFromChip) | (eeprom_.data_out() ? kDataFromChip : 0));
    } else if (word >= kInt2 && word < kInt2 + 4 * Int2::kRegisters) {
        value = int2_.read(index - kInt2 / 4);
    } else if (is_ethernet(word)) {
        value = part_of(ethernet_.read(word), size, offset);
    } else if (is_sound(word)) {
        value = part_of(sound_.read_register(index - kSound / 4), size, offset);
    } else if (index < regs_.size()) {
        value = part_of(regs_[index], size, offset);
    } else if (word >= kSerial && word < kSerial + 0x20) {
        value = read_serial(index - kSerial / 4);
    } else if (word == kVolume || word == kVolume + 4) {
        value = sound_.volume(index - kVolume / 4);
    } else if (word >= kClock && word < kClock + 0x80) {
        value = clock_.read(index - kClock / 4);
    } else {
        VB_LOG(Debug, "hpc1", "read of register %04x", offset);
        value = 0;
    }
    return true;
}

bool Hpc1::write(u32 offset, unsigned size, u64 value) {
    const u32 word = offset & ~3u;
    const unsigned index = word / 4;
    const u8 byte = static_cast<u8>(value);
    if (word == kWdAddress || word == kWdData) {
        const u8 b = size == 1 ? byte : static_cast<u8>(value >> 8);
        if (word == kWdAddress) scsi_.write_address(b);
        else scsi_.write_data(b);
    } else if (word == kAux) {
        aux_ = byte;
        eeprom_.set_lines(byte & kSelect, byte & kClockPin, byte & kDataToChip, byte & kProtectAndLight);
    } else if (word >= kInt2 && word < kInt2 + 4 * Int2::kRegisters) {
        int2_.write(index - kInt2 / 4, byte);
    } else if (is_ethernet(word)) {
        ethernet_.write(word, static_cast<u32>(value));  // always whole words
    } else if (is_sound(word)) {
        sound_.write_register(index - kSound / 4, static_cast<u32>(value));
    } else if (index < regs_.size()) {
        const unsigned shift = (4 - size - (offset & 3)) * 8;
        const u32 mask = static_cast<u32>(((u64{1} << (size * 8)) - 1) << shift);
        const u32 v = (regs_[index] & ~mask) | (static_cast<u32>(value << shift) & mask);
        if (word == kScsiControl) write_scsi_control(v);
        else regs_[index] = word == kRevision ? (v & 0x3F) | kRevision15 : v;
    } else if (word >= kSerial && word < kSerial + 0x20) {
        write_serial(index - kSerial / 4, byte);
    } else if (word == kVolume || word == kVolume + 4) {
        sound_.set_volume(index - kVolume / 4, byte);
    } else if (word >= kClock && word < kClock + 0x80) {
        clock_.write(index - kClock / 4, byte);
    } else {
        VB_LOG(Debug, "hpc1", "write to register %04x = %llx", offset, static_cast<unsigned long long>(value));
    }
    return true;
}

}  // namespace vb::ip12
