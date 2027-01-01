// SPDX-License-Identifier: GPL-2.0-or-later
// What a front end needs of a machine's processor, whichever kind it is: time,
// speed, and a look at its state.
#pragma once

#include "core/types.h"

namespace vb::mips {

class Processor {
public:
    virtual ~Processor() = default;

    virtual u64 cycles() const = 0;        // the machine's master clock
    virtual u64 instructions() const = 0;  // executed
    virtual u64 idle_skipped_cycles() const { return 0; }
    virtual void set_cycles_per_instruction(double cpi) = 0;
    virtual void request_stop() = 0;

    // What only some have: a minimum time for delay loops, and the ways to run faster.
    virtual void set_delay_cycles_per_instruction(double) {}
    virtual void set_idle_skip(bool) {}
    virtual void set_block_cache(bool) {}
    virtual void set_jit(bool) {}

    // For tracing and for the built-in PROM. Addresses and registers of 32-bit processors are sign-extended.
    virtual u64 program_counter() const = 0;  // of the next instruction
    virtual void set_pc(u64 address) = 0;
    virtual u64 general_register(unsigned n) const = 0;
    virtual void set_general_register(unsigned n, u64 value) = 0;
    virtual u64 cp0_read(unsigned reg) const = 0;
    virtual void cp0_write(unsigned reg, u64 value) = 0;
    virtual bool debug_read32(u64 vaddr, u32& value) const = 0;  // no side effects
};

}  // namespace vb::mips
