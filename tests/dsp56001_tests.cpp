// SPDX-License-Identifier: GPL-2.0-or-later
// The signal processor by itself: small programs in hand-assembled words.
#include <map>
#include <vector>

#include "cpu/dsp56001/dsp56001.h"
#include "test.h"

using namespace vb;

namespace {

struct Rig final : Dsp56001::Board {
    std::map<u32, u32> memory;
    u16 pins = 0;
    Dsp56001 dsp{*this};

    u32 read(Dsp56001::Space space, u16 a) override { return memory[space << 16 | a]; }
    void write(Dsp56001::Space space, u16 a, u32 v) override { memory[space << 16 | a] = v; }
    void port_b_changed(u16 p) override { pins = p; }
    u16 port_b_input() override { return 0x55; }

    // Puts the program at $E000, ends it by a jump to itself, and runs it.
    void load(const std::vector<u32>& program, u16 at = 0xE000) {
        for (u32 w : program) write(Dsp56001::kP, at++, w);
        write(Dsp56001::kP, at, 0x0AF080), write(Dsp56001::kP, static_cast<u16>(at + 1), at);
    }
    void run(const std::vector<u32>& program, u64 clocks = 2000) {
        load(program);
        dsp.reset(0xE000);
        dsp.run_until(dsp.clock() + clocks);
    }
    u32 flags() { return dsp.reg(Dsp56001::kSr) & 0x7F; }
};
using D = Dsp56001;

}  // namespace

TEST(dsp56001_multiplies_rounds_and_limits) {
    Rig r;
    // move #$40,x0  move #$60,y0  mpy x0,y0,a  mac x0,y0,a  move a,x1
    r.run({0x244000, 0x266000, 0x2000D0, 0x2000D2, 0x21C500});
    CHECK_EQ(r.dsp.reg(D::kA1), 0x600000u);  // 0.5 * 0.75, twice
    CHECK_EQ(r.dsp.reg(D::kX1), 0x600000u);
    CHECK_EQ(r.flags(), 0u);
    // once more: 1.125 does not fit
    r.run({0x244000, 0x266000, 0x2000D0, 0x2000D2, 0x2000D2, 0x21C500});
    CHECK_EQ(r.dsp.reg(D::kA1), 0x900000u);
    CHECK_EQ(r.dsp.reg(D::kX1), 0x7FFFFFu);
    CHECK_EQ(r.flags(), D::kL | D::kE);
    // move #$800000,x0  mpy -x0,x0,a: only minus one fits
    r.run({0x44F400, 0x800000, 0x200084, 0x21C500});
    CHECK_EQ(r.dsp.reg(D::kA2), 0xFFFFFFu);
    CHECK_EQ(r.dsp.reg(D::kX1), 0x800000u);
    // Rounding to even: $000001.800000 up, $000002.800000 down
    r.run({0x2C0100, 0x50F400, 0x800000, 0x2D0200, 0x51F400, 0x800000, 0x200011, 0x200019});
    CHECK_EQ(r.dsp.reg(D::kA1), 2u);
    CHECK_EQ(r.dsp.reg(D::kB1), 2u);
    CHECK_EQ(r.dsp.reg(D::kB0), 0u);
}

TEST(dsp56001_carries_compares_and_divides) {
    Rig r;
    // 0.1875 / 0.25 by 24 steps: move #$20,x0  move #$18,a  andi #$FE,ccr  rep #24  div x0,a  move a0,x1
    r.run({0x242000, 0x2E1800, 0x00FEB9, 0x0618A0, 0x018040, 0x210500});
    CHECK_EQ(r.dsp.reg(D::kX1), 0x600000u);  // 0.75
    // clr a  move #$01,x0  sub x0,a: borrows
    r.run({0x200013, 0x240100, 0x200044});
    CHECK_EQ(r.dsp.reg(D::kA), 0xFF0000u);
    CHECK_EQ(r.flags() & (D::kC | D::kN | D::kZ | D::kV), D::kC | D::kN);
    // x0 and a equal, b = 0: cmp x0,a  teq x0,b
    r.run({0x240100, 0x2E0100, 0x20001B, 0x200045, 0x02A048});
    CHECK(r.flags() & D::kZ);
    CHECK_EQ(r.dsp.reg(D::kB), 0x010000u);
    // cmpm: -2 is the larger
    r.run({0x240100, 0x2EFE00, 0x200047});
    CHECK_EQ(r.flags() & (D::kC | D::kN | D::kZ), 0u);
}

TEST(dsp56001_addresses_rings_and_reversed_carry) {
    Rig r;
    // r0 = $13 in a ring of 5 (m0 = 4) from $10; (r0)+ twice; n1 = 2, (r1)-n1 from $20 in a ring of 6
    r.run({0x301300, 0x0504A0, 0x205800, 0x205800, 0x312000, 0x0505A1, 0x390200, 0x204100});
    CHECK_EQ(r.dsp.reg(D::kR0), 0x10u);
    CHECK_EQ(r.dsp.reg(D::kR0 + 1), 0x24u);
    // m0 = 0, n0 = 4: 0, 4, 2, 6 (of eight)
    r.run({0x300000, 0x0500A0, 0x380400, 0x204800, 0x204800, 0x204800});
    CHECK_EQ(r.dsp.reg(D::kR0), 6u);
}

TEST(dsp56001_moves_in_parallel) {
    Rig r;
    r.memory[D::kX << 16 | 0x1000] = 0x111111;
    r.memory[D::kY << 16 | 0x2000] = 0x222222;
    // r0 = $1000, r4 = $2000, x0 = 1/128; clr b  x:(r0)+,x0 y:(r4)+,y0; then both stored by a and x0
    r.run({0x60F400, 0x1000, 0x64F400, 0x2000, 0x2E7F00, 0xF0981B, 0x5E7013, 0x3000});
    CHECK_EQ(r.dsp.reg(D::kX0), 0x111111u);
    CHECK_EQ(r.dsp.reg(D::kY0), 0x222222u);
    CHECK_EQ(r.dsp.reg(D::kR0), 0x1001u);
    CHECK_EQ(r.dsp.reg(D::kR0 + 4), 0x2001u);
    CHECK_EQ(r.memory[D::kY << 16 | 0x3000], 0x7F0000u);  // A before CLR A beside the move
    CHECK_EQ(r.dsp.reg(D::kA), 0u);
    // A long word: its upper half in X, its lower in Y
    r.run({0x42F000, 0x1000, 0x437000, 0x1800}, 400);
    CHECK_EQ(r.dsp.reg(D::kX1), 0x111111u);
}

TEST(dsp56001_loops_and_calls) {
    Rig r;
    // clr a  move #$01,x0  do #3,end { do #2,inner { add x0,a  nop } nop }
    r.run({0x200013, 0x240100, 0x060380, 0xE008, 0x060280, 0xE007, 0x200040, 0x000000, 0x000000});
    CHECK_EQ(r.dsp.reg(D::kA), 0x060000u);
    CHECK_EQ(r.dsp.reg(D::kSp), 0u);
    CHECK_EQ(r.dsp.reg(D::kSr) & D::kLoop, 0u);
    // jsr $E100 (long form); there: bset #3,y:$FFC5 and rts
    r.load({0x0BF080, 0xE100});
    r.memory[D::kP << 16 | 0xE100] = 0x0A8563;
    r.memory[D::kP << 16 | 0xE101] = 0x00000C;
    r.dsp.reset(0xE000);
    r.dsp.run_until(r.dsp.clock() + 200);
    CHECK_EQ(r.memory[D::kY << 16 | 0xFFC5], 8u);
    CHECK_EQ(r.dsp.reg(D::kSp), 0u);
}

TEST(dsp56001_takes_short_and_long_interrupts) {
    Rig r;
    // ipr: IRQA at level 0, SSI at 2, SSI sends with interrupts; r7 counts; mask off
    // movep #$3001,x:$FFFF  movep #$5000,x:$FFED  move #$100,r7  andi #$FC,mr
    const std::vector<u32> start{0x08F4BF, 0x3001, 0x08F4AD, 0x5000, 0x67F400, 0x0100, 0x00FCB8};
    const auto put = [&r](u16 at, u32 w) { r.dsp.write(D::kP, at, w); };
    put(0x10, 0x08DFAF), put(0x11, 0x000000);  // movep x:(r7)+,x:$FFEF
    put(0x08, 0x0BF080), put(0x09, 0xE200);    // jsr
    r.memory[D::kP << 16 | 0xE200] = 0x205E00;  // (r6)+
    r.memory[D::kP << 16 | 0xE201] = 0x000004;  // rti
    for (u32 i = 0; i < 4; ++i) r.memory[D::kX << 16 | (0x100 + i)] = 0x100 * (i + 1);
    r.run(start, 200);
    CHECK_EQ(r.dsp.transmit_frame(), 0x100u);
    r.dsp.run_until(r.dsp.clock() + 20);
    CHECK_EQ(r.dsp.transmit_frame(), 0x200u);
    r.dsp.run_until(r.dsp.clock() + 20);
    const u32 before = r.dsp.reg(D::kR0 + 6);
    r.dsp.set_irq(D::kIrqA, true);
    r.dsp.run_until(r.dsp.clock() + 4);
    r.dsp.set_irq(D::kIrqA, false);
    CHECK_EQ(r.dsp.reg(D::kSr) >> 8 & 3, 1u);  // inside: its own level is masked
    r.dsp.run_until(r.dsp.clock() + 100);
    CHECK_EQ(r.dsp.reg(D::kR0 + 6), before + 1);
    CHECK_EQ(r.dsp.reg(D::kSr) >> 8 & 3, 0u);
    CHECK_EQ(r.dsp.reg(D::kSp), 0u);
}

TEST(dsp56001_has_its_tables_and_pins) {
    Rig r;
    // ori #4,omr; move y:$140,x0 ($140 = a quarter of the sine), x:$100,x1; PBDDR = $7F00, PBD = $1234, read it back
    r.run({0x0004FA, 0x4CF000, 0x140, 0x45F000, 0x100, 0x08F4A2, 0x7F00, 0x08F4A4, 0x1234});
    CHECK_EQ(r.dsp.reg(D::kX0), 0x7FFFFFu);
    CHECK_EQ(r.dsp.reg(D::kX1), 0x7D7C00u);
    CHECK_EQ(r.pins, 0x12FF);
    CHECK_EQ(r.dsp.read(D::kX, 0xFFE4), 0x1255u);
}
