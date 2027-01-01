// SPDX-License-Identifier: GPL-2.0-or-later
// HPC1, the Indigo's peripheral controller at 0x1FB80000, with what hangs on
// it: the settings' EEPROM, the disk controller, two serial chips (keyboard
// and mouse, the two serial ports), the clock and the INT2.
//
// Its DMA channels walk chains of descriptors (see dma.h). That of the parallel
// port is not there yet: its registers keep what is written. Sound has its own
// class.
#pragma once

#include <array>

#include "core/scheduler.h"
#include "core/types.h"
#include "devices/dp8572.h"
#include "devices/eeprom93cxx.h"
#include "devices/wd33c93.h"
#include "devices/z85230.h"
#include "machine/ip12/ethernet.h"
#include "machine/ip12/int2.h"
#include "machine/ip12/sound.h"
#include "mem/bus.h"

namespace vb::ip12 {

class Hpc1 final : public Device {
public:
    static constexpr u32 kBase = 0x1FB80000;
    static constexpr u32 kSize = 0x10000;
    // Registers
    static constexpr u32 kScsiCount = 0x88, kScsiBuffer = 0x8C, kScsiNext = 0x90, kScsiControl = 0x94, kRevision = 0xC0;
    static constexpr u32 kWdAddress = 0x120, kWdData = 0x124;
    static constexpr u32 kSound = 0x180;  // see Sound::Register
    static constexpr u32 kAux = 0x1BC, kInt2 = 0x1C0;
    static constexpr u32 kSerial = 0xD00, kVolume = 0xD30, kClock = 0xE00;

    Hpc1(Bus& bus, Int2& int2, Scheduler& scheduler, double cpu_hz);

    void reset();
    const char* name() const override { return "hpc1"; }
    bool read(u32 offset, unsigned size, u64& value) override;
    bool write(u32 offset, unsigned size, u64 value) override;

    Eeprom93Cxx& eeprom() { return eeprom_; }
    const Eeprom93Cxx& eeprom() const { return eeprom_; }
    Dp8572& clock() { return clock_; }
    Wd33c93& scsi() { return scsi_; }
    Sound& sound() { return sound_; }
    Ethernet& ethernet() { return ethernet_; }
    const Ethernet& ethernet() const { return ethernet_; }
    Z85230& input_serial() { return serial_[0]; }  // the keyboard on channel A, the mouse on B
    Z85230& serial_ports() { return serial_[1]; }  // the second port on channel A, the first (the console) on B

private:
    u8 read_serial(unsigned reg);
    void write_serial(unsigned reg, u8 value);
    void write_scsi_control(u32 value);
    // Between the disk controller and memory: one of `from` and `to` is set.
    u32 scsi_dma(const u8* from, u8* to, u32 length);

    Bus& bus_;
    Int2& int2_;
    Eeprom93Cxx eeprom_;
    Dp8572 clock_;
    Wd33c93 scsi_;
    Ethernet ethernet_;
    std::array<Z85230, 2> serial_;
    Sound sound_;
    std::array<u32, 0x200 / 4> regs_{};  // those that only keep their value
    u8 aux_ = 0;
};

}  // namespace vb::ip12
