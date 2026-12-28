// SPDX-License-Identifier: GPL-2.0-or-later
// The Audio/Serial Option of the Onyx: a DANG chip, which leads from the IO4
// to a GIO bus, with an HPC3 and a HAL2 on it, as in the Indy. The serial
// ports are not there.
//
// The DANG has registers in the adapter's small window. GIO addresses are
// reached through the upper half of that window, in pieces of 2 KiB (this is
// how the kernel looks for boards), and through the large window, 64 MiB at a
// time. What nobody answers sets a bit in the status register. The value of a
// device on the HPC3's PBUS, as the HAL2 is, comes with the read after it: the
// driver always reads the register it wants and then an empty address.
//
// References: IRIX 5.3's kernel (dang_init, dang_doprobe) and its driver for
// this board (kdsp_a2), read as machine code.
#pragma once

#include <map>

#include "core/scheduler.h"
#include "machine/ip22/hpc3.h"
#include "machine/ip22/ioc2.h"
#include "mem/bus.h"

namespace sg::ip19 {

class AudioBoard {
public:
    static constexpr u32 kAdapterType = 0x2B;

    AudioBoard(Scheduler& scheduler, double cpu_hz, Bus& bus);

    // `off` within the small window (64 KiB) and the large one (128 MiB).
    u64 read(u32 off, unsigned size);
    void write(u32 off, unsigned size, u64 v);
    u64 window_read(u32 off, unsigned size) { return gio_read(large(off), size); }
    void window_write(u32 off, unsigned size, u64 v) { gio_write(large(off), size, v); }

    ip22::Hpc3& hpc3() { return hpc3_; }

private:
    u32 large(u32 off) const;
    u32 small(u32 off) const;
    u64 gio_read(u32 addr, unsigned size);
    void gio_write(u32 addr, unsigned size, u64 v);

    std::map<u32, u64> regs_;
    u64 status_ = 0;
    u64 pbus_value_ = 0;  // of the last read from a device on the PBUS
    ip22::Ioc2 ioc_;  // the HPC3 needs one for its interrupts, which the driver does not use
    ip22::Hpc3 hpc3_;
};

}  // namespace sg::ip19
