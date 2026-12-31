// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// R4000 interpreter tests: hand-assembled programs run from kseg0 in kernel mode.
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <tuple>
#include <vector>

#include "core/command_queue.h"
#include "core/endian.h"
#include "cpu/r4000/r4000.h"
#include "mem/bus.h"
#include "mips_asm.h"
#include "test.h"

using namespace vb;
using namespace vb::mips;
using namespace vb::test::as;

namespace {

constexpr u64 kCode = 0xFFFFFFFF80001000ull;  // physical 0x1000
constexpr u64 kGeneralVector = 0xFFFFFFFF80000180ull;
constexpr u64 kRefillVector = 0xFFFFFFFF80000000ull;

struct Rig {
    static constexpr u64 kRamSize = 8u << 20;
    std::vector<u8> ram = std::vector<u8>(kRamSize);
    Bus bus;
    R4000 cpu;

    // A small block table: many tests set up hundreds of CPUs. (The emulator's
    // table size: cpu_every_engine_matches_with_the_full_block_table, and the
    // machines' tests.)
    static inline unsigned block_bits = 16;
    static R4000::Options sized(R4000::Options o) {
        o.block_bits = block_bits;
        o.jit_threshold = 8;  // most of their code runs only a few times
        return o;
    }
    explicit Rig(const R4000::Options& options = R4000::Options{}) : cpu(bus, sized(options)) {
        bus.map_ram(0, kRamSize, ram.data());
        cpu.cp0_write(cop0::Status, 0);  // kernel mode, BEV=0, ERL=0, interrupts off
        cpu.set_pc(kCode);
    }
    void load(std::initializer_list<u32> prog, u64 paddr = 0x1000) {
        for (u32 w : prog) {
            store_be<u32>(&ram[paddr], w);
            paddr += 4;
        }
    }
    void steps(int n) {
        for (int i = 0; i < n; ++i) cpu.step();
    }
    u32 r32(u64 paddr) const { return load_be<u32>(&ram[paddr]); }
    void w32(u64 paddr, u32 v) { store_be<u32>(&ram[paddr], v); }
    unsigned exc_code() const { return (cpu.cp0_read(cop0::Cause) >> 2) & 31; }
    bool bd() const { return (cpu.cp0_read(cop0::Cause) >> 31) & 1; }
};

}  // namespace

TEST(cpu_basic_arithmetic) {
    Rig t;
    t.load({LUI(t0, 0x1234), ORI(t0, t0, 0x5678), ADDIU(t1, zero, -1), ADDU(t2, t0, t1), ADDIU(zero, zero, 5)});
    t.steps(5);
    CHECK_EQ(t.cpu.gpr[t0], 0x12345678ull);
    CHECK_EQ(t.cpu.gpr[t1], ~0ull);
    CHECK_EQ(t.cpu.gpr[t2], 0x12345677ull);
    CHECK_EQ(t.cpu.gpr[zero], 0ull);
    CHECK_EQ(t.cpu.pc, kCode + 20);
}

TEST(cpu_32bit_results_are_sign_extended) {
    Rig t;
    t.load({LUI(t0, 0x7FFF), ORI(t0, t0, 0xFFFF), ADDIU(t1, t0, 1), DSLL32(t2, t0, 0)});
    t.steps(4);
    CHECK_EQ(t.cpu.gpr[t1], 0xFFFFFFFF80000000ull);
    CHECK_EQ(t.cpu.gpr[t2], 0x7FFFFFFF00000000ull);
}

TEST(cpu_add_overflow_traps_without_writing) {
    Rig t;
    t.load({LUI(t0, 0x7FFF), ORI(t0, t0, 0xFFFF), ADDIU(t1, zero, 1), ADD(t2, t0, t1)});
    t.cpu.gpr[t2] = 0x55;
    t.steps(4);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Ov));
    CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode + 12);
    CHECK(!t.bd());
    CHECK(t.cpu.cp0_read(cop0::Status) & sr::EXL);
    CHECK_EQ(t.cpu.gpr[t2], 0x55ull);
}

TEST(cpu_branch_delay_slot_executes) {
    Rig t;
    t.load({ADDIU(t0, zero, 0), BEQ(zero, zero, 2), ADDIU(t0, t0, 1), ADDIU(t0, t0, 10), ADDIU(t0, t0, 100)});
    t.steps(4);
    CHECK_EQ(t.cpu.gpr[t0], 101ull);
    CHECK_EQ(t.cpu.pc, kCode + 0x14);
}

TEST(cpu_branch_likely_nullifies_delay_slot) {
    Rig t;
    t.load({ADDIU(t0, zero, 0), ADDIU(t1, zero, 1), BEQL(t1, zero, 5), ADDIU(t0, t0, 1), ADDIU(t0, t0, 10)});
    t.steps(4);
    CHECK_EQ(t.cpu.gpr[t0], 10ull);
    CHECK_EQ(t.cpu.pc, kCode + 0x14);
}

TEST(cpu_exception_in_delay_slot_sets_bd) {
    Rig t;
    t.load({LUI(t0, 0x7FFF), ORI(t0, t0, 0xFFFF), BEQ(zero, zero, 4), ADD(t1, t0, t0)});
    t.steps(4);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Ov));
    CHECK(t.bd());
    CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode + 8);
}

TEST(cpu_unaligned_word_load_store) {
    Rig t;
    const u8 bytes[8] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    for (int i = 0; i < 8; ++i) t.ram[0x2000 + i] = bytes[i];
    for (int i = 0; i < 8; ++i) t.ram[0x3000 + i] = 0xFF;
    t.cpu.gpr[t0] = 0xFFFFFFFF80002000ull;
    t.cpu.gpr[t3] = 0xFFFFFFFF80003000ull;
    t.cpu.gpr[t2] = sext32(0xDEADBEEF);
    t.load({LWL(t1, 1, t0), LWR(t1, 4, t0), SWL(t2, 1, t3), SWR(t2, 4, t3)});
    t.steps(4);
    CHECK_EQ(t.cpu.gpr[t1], 0x11223344ull);
    CHECK_EQ(t.r32(0x3000), 0xFFDEADBEu);
    CHECK_EQ(t.r32(0x3004), 0xEFFFFFFFu);
}

TEST(cpu_partial_lwr_preserves_upper_bits) {
    Rig t;
    t.w32(0x2000, 0xAABBCCDD);
    t.cpu.gpr[t0] = 0xFFFFFFFF80002000ull;
    t.cpu.gpr[t1] = 0x0123456789ABCDEFull;
    t.load({LWR(t1, 1, t0)});  // loads bytes AA BB into the low half
    t.steps(1);
    CHECK_EQ(t.cpu.gpr[t1], 0x0123456789ABAABBull);
}

TEST(cpu_multiply_divide) {
    Rig t;
    t.cpu.gpr[t0] = sext32(static_cast<u32>(-3));
    t.cpu.gpr[t1] = 7;
    t.load({MULT(t0, t1), MFLO(t2), MFHI(t3), DIV(t1, t0), MFLO(t4), MFHI(t5)});
    t.steps(6);
    CHECK_EQ(t.cpu.gpr[t2], static_cast<u64>(-21));
    CHECK_EQ(t.cpu.gpr[t3], ~0ull);
    CHECK_EQ(t.cpu.gpr[t4], static_cast<u64>(-2));
    CHECK_EQ(t.cpu.gpr[t5], 1ull);

    Rig u;
    u.cpu.gpr[t0] = ~0ull;
    u.cpu.gpr[t1] = 2;
    u.cpu.gpr[t2] = 0x8000000000000000ull;
    u.cpu.gpr[t3] = ~0ull;
    u.load({DMULTU(t0, t1), MFHI(t4), MFLO(t5), DDIV(t2, t3), MFHI(t6), MFLO(t7)});
    u.steps(6);
    CHECK_EQ(u.cpu.gpr[t4], 1ull);
    CHECK_EQ(u.cpu.gpr[t5], 0xFFFFFFFFFFFFFFFEull);
    CHECK_EQ(u.cpu.gpr[t6], 0ull);
    CHECK_EQ(u.cpu.gpr[t7], 0x8000000000000000ull);
}

TEST(cpu_misaligned_load_raises_adel) {
    Rig t;
    t.cpu.gpr[t0] = 0xFFFFFFFF80002001ull;
    t.load({LW(t1, 0, t0)});
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::AdEL));
    CHECK_EQ(t.cpu.cp0_read(cop0::BadVAddr), 0xFFFFFFFF80002001ull);
}

TEST(cpu_32bit_addressing_wraps_effective_address) {
    Rig t;
    t.w32(0x2010, 0xCAFEF00D);
    t.cpu.gpr[t0] = 0x000000007FFFFFF0ull;  // base + offset crosses 2 GiB
    t.load({LW(t1, 0x2020, t0)});
    t.steps(1);
    CHECK_EQ(t.cpu.gpr[t1], 0xFFFFFFFFCAFEF00Dull);  // read from kseg0 0x80002010
    CHECK_EQ(t.cpu.pc, kCode + 4);
}

TEST(cpu_64bit_addressing_does_not_wrap) {
    Rig t;
    t.cpu.cp0_write(cop0::Status, sr::KX);
    t.cpu.gpr[t0] = 0x000000007FFFFFF0ull;
    t.load({LW(t1, 0x2020, t0)});
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kRefillVector + 0x80);  // xkuseg 0x80002010: XTLB refill
}

// The soft TLB keeps translations across changes of addressing mode, but one
// only 64-bit addressing reaches must not outlive it. (Loads and stores
// cannot reach one in 32-bit addressing, which wraps their addresses; an
// instruction fetch from a 64-bit pc can.)
TEST(cpu_narrowed_addressing_drops_64bit_translations) {
    Rig t;
    t.cpu.cp0_write(cop0::Status, sr::KX);
    t.cpu.cp0_write(cop0::Index, 0);
    t.cpu.cp0_write(cop0::PageMask, 0);
    t.cpu.cp0_write(cop0::EntryHi, 0x0000000100000000ull);  // xkuseg, above 4 GiB
    t.cpu.cp0_write(cop0::EntryLo0, (0x200u << 6) | (3u << 3) | 7u);
    t.cpu.cp0_write(cop0::EntryLo1, 1);
    t.load({TLBWI});
    t.load({ADDIU(t1, t1, 1)}, 0x200000);
    t.steps(1);
    t.cpu.pc = 0x0000000100000000ull;
    t.steps(1);
    CHECK_EQ(t.cpu.gpr[t1], 1ull);
    t.cpu.cp0_write(cop0::Status, 0);  // 32-bit addressing: the address is out of reach
    t.cpu.pc = 0x0000000100000000ull;
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::AdEL));
    CHECK_EQ(t.cpu.gpr[t1], 1ull);
    t.cpu.cp0_write(cop0::Status, sr::KX);  // and widened again
    t.cpu.pc = 0x0000000100000000ull;
    t.steps(1);
    CHECK_EQ(t.cpu.gpr[t1], 2ull);
}

TEST(cpu_kseg0_kseg1_alias) {
    Rig t;
    t.cpu.gpr[t0] = 0xFFFFFFFF80002000ull;
    t.cpu.gpr[t1] = 0xFFFFFFFFA0002000ull;
    t.cpu.gpr[t2] = 0x1234;
    t.load({SW(t2, 0, t0), LW(t3, 0, t1)});
    t.steps(2);
    CHECK_EQ(t.cpu.gpr[t3], 0x1234ull);
}

namespace {
// Maps VA 0x00400000 (even page, valid, dirty per `dirty`) -> PA 0x00200000;
// the odd page 0x00401000 is invalid. ASID 5, written via a TLBWI instruction.
void setup_tlb(Rig& t, bool dirty) {
    t.cpu.cp0_write(cop0::Index, 3);
    t.cpu.cp0_write(cop0::PageMask, 0);
    t.cpu.cp0_write(cop0::EntryHi, 0x00400000 | 5);
    t.cpu.cp0_write(cop0::EntryLo0, (0x200u << 6) | (3u << 3) | (dirty ? 4u : 0u) | 2u);
    t.cpu.cp0_write(cop0::EntryLo1, 0);
}
}  // namespace

TEST(cpu_tlb_mapped_access_and_invalid_page) {
    Rig t;
    setup_tlb(t, true);
    t.w32(0x200010, 0xCAFEBABE);
    t.load({TLBWI, LUI(t0, 0x0040), LW(t1, 0x10, t0), SW(t1, 0x14, t0), LW(t2, 0x1000, t0)});
    t.steps(5);
    CHECK_EQ(t.cpu.gpr[t1], sext32(0xCAFEBABE));
    CHECK_EQ(t.r32(0x200014), 0xCAFEBABEu);
    CHECK_EQ(t.cpu.pc, kGeneralVector);  // invalid entry: not a refill
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::TLBL));
    CHECK_EQ(t.cpu.cp0_read(cop0::BadVAddr), 0x00401000ull);
    CHECK_EQ(t.cpu.cp0_read(cop0::EntryHi), 0x00400000ull | 5);
}

// The R4000 keeps one PTEBase for Context and XContext (IRIX's IP19 kernel
// writes the one and reads the other); the later processors keep two.
TEST(cpu_context_and_xcontext_share_the_r4000s_ptebase) {
    constexpr u64 kBase = 0x3F000000000ull, kOther = 0x6000000000ull;
    {
        Rig t;
        t.cpu.cp0_write(cop0::Context, kBase);
        CHECK_EQ(t.cpu.cp0_read(cop0::XContext), kBase);
        t.cpu.cp0_write(cop0::Context, kBase | 0x7800000);  // bits 32:23 are Context's alone
        CHECK_EQ(t.cpu.cp0_read(cop0::XContext), kBase);
        t.cpu.cp0_write(cop0::XContext, kOther);
        CHECK_EQ(t.cpu.cp0_read(cop0::Context), kOther | 0x7800000);
    }
    R4000::Options o;
    o.core = Core::R10000;
    o.prid = 0x0925;
    o.config = R4000::kR10000Config;
    Rig t(o);
    t.cpu.cp0_write(cop0::XContext, kOther);
    t.cpu.cp0_write(cop0::Context, kBase);
    CHECK_EQ(t.cpu.cp0_read(cop0::XContext), kOther);
}

TEST(cpu_tlb_refill_sets_context) {
    Rig t;
    setup_tlb(t, true);
    t.load({TLBWI, LUI(t0, 0x0080), LW(t1, 0, t0)});
    t.steps(3);
    CHECK_EQ(t.cpu.pc, kRefillVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::TLBL));
    CHECK_EQ(t.cpu.cp0_read(cop0::Context) & 0x7FFFF0, (0x00800000ull >> 9) & 0x7FFFF0);
}

TEST(cpu_tlb_asid_change_invalidates_soft_tlb) {
    Rig t;
    setup_tlb(t, true);
    t.load({TLBWI, LUI(t0, 0x0040), LW(t1, 0, t0), ADDIU(t2, zero, 6), MTC0(t2, cop0::EntryHi), LW(t1, 0, t0)});
    t.steps(4);
    CHECK_EQ(t.cpu.pc, kCode + 0x10);  // first access hit
    t.steps(2);
    CHECK_EQ(t.cpu.pc, kRefillVector);  // ASID 6 must not reuse the cached ASID 5 translation
}

TEST(cpu_tlb_store_to_clean_page_raises_mod) {
    Rig t;
    setup_tlb(t, false);
    t.load({TLBWI, LUI(t0, 0x0040), LW(t1, 0, t0), SW(t1, 0, t0)});
    t.steps(4);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Mod));
}

TEST(cpu_tlbp_finds_entry) {
    Rig t;
    setup_tlb(t, true);
    t.load({TLBWI, TLBP});
    t.steps(1);
    t.cpu.cp0_write(cop0::Index, 0);
    t.steps(1);
    CHECK_EQ(t.cpu.cp0_read(cop0::Index), 3ull);
}

TEST(cpu_eret_to_user_mode_and_64bit_op_is_reserved) {
    Rig t;
    // Global, valid, dirty mapping of user VA 0x10000 -> PA 0x10000.
    t.cpu.cp0_write(cop0::Index, 0);
    t.cpu.cp0_write(cop0::EntryHi, 0x00010000);
    t.cpu.cp0_write(cop0::EntryLo0, (0x10u << 6) | (3u << 3) | 7u);
    t.cpu.cp0_write(cop0::EntryLo1, 1);
    t.cpu.cp0_write(cop0::EPC, 0x10000);
    t.cpu.cp0_write(cop0::Status, sr::KSU_USER | sr::EXL);
    t.load({TLBWI, ERET});
    t.load({ADDIU(t0, zero, 1), DADDU(t1, t0, t0)}, 0x10000);
    t.steps(2);
    CHECK_EQ(t.cpu.pc, 0x10000ull);
    CHECK(!(t.cpu.cp0_read(cop0::Status) & sr::EXL));
    t.steps(2);
    CHECK_EQ(t.cpu.gpr[t0], 1ull);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::RI));
    CHECK_EQ(t.cpu.cp0_read(cop0::EPC), 0x10004ull);
}

TEST(cpu_user_mode_cannot_touch_kseg0) {
    Rig t;
    t.cpu.cp0_write(cop0::Index, 0);
    t.cpu.cp0_write(cop0::EntryHi, 0x00010000);
    t.cpu.cp0_write(cop0::EntryLo0, (0x10u << 6) | (3u << 3) | 7u);
    t.cpu.cp0_write(cop0::EntryLo1, 1);
    t.cpu.cp0_write(cop0::EPC, 0x10000);
    t.cpu.cp0_write(cop0::Status, sr::KSU_USER | sr::EXL);
    t.cpu.gpr[t0] = 0xFFFFFFFF80002000ull;
    t.load({TLBWI, ERET});
    t.load({LW(t1, 0, t0)}, 0x10000);
    t.steps(3);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::AdEL));
}

TEST(cpu_syscall_and_eret_round_trip) {
    Rig t;
    t.load({SYSCALL, ADDIU(t0, zero, 42)});
    t.load({MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), ERET}, 0x180);
    t.steps(1);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Sys));
    t.steps(5);
    CHECK_EQ(t.cpu.gpr[t0], 42ull);
    CHECK_EQ(t.cpu.pc, kCode + 8);
}

TEST(cpu_timer_interrupt) {
    Rig t;
    t.cpu.cp0_write(cop0::Count, 0);
    t.cpu.cp0_write(cop0::Compare, 10);
    t.cpu.cp0_write(cop0::Status, sr::IE | (0x80u << 8));  // IM7
    t.steps(19);
    CHECK(t.cpu.pc < kGeneralVector || t.cpu.pc >= kCode);  // not yet
    t.steps(2);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Int));
    CHECK(t.cpu.cp0_read(cop0::Cause) & (1u << 15));
    CHECK(t.cpu.cp0_read(cop0::Status) & sr::EXL);
    // Writing Compare acknowledges the interrupt.
    t.cpu.cp0_write(cop0::Compare, 0);
    CHECK(!(t.cpu.cp0_read(cop0::Cause) & (1u << 15)));
}

TEST(cpu_external_interrupt_line) {
    Rig t;
    t.load({NOP, NOP, NOP});
    t.cpu.cp0_write(cop0::Status, sr::IE | (0x04u << 8));  // IM2 = Int0
    t.steps(1);
    t.cpu.set_int_line(0, true);
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kGeneralVector);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Int));
    CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode + 4);
}

TEST(cpu_bev_vectors_and_reset_state) {
    Bus bus;
    R4000 cpu(bus);
    CHECK_EQ(cpu.pc, R4000::kResetVector);
    CHECK(cpu.cp0_read(cop0::Status) & sr::BEV);
    CHECK(cpu.cp0_read(cop0::Status) & sr::ERL);
    CHECK_EQ(cpu.cp0_read(cop0::PRId), 0x450ull);
    // Fetch from an unmapped PROM address -> instruction bus error via BEV vector.
    cpu.step();
    CHECK_EQ(cpu.pc, 0xFFFFFFFFBFC00380ull);
    CHECK_EQ((cpu.cp0_read(cop0::Cause) >> 2) & 31, static_cast<u64>(Exc::IBE));
}

namespace {
// Polls a RAM word that stays zero until the Compare interrupt (IP7) fires;
// the exception vector then spins too.
void load_spin_program(Rig& t) {
    t.cpu.gpr[t0] = 0xFFFFFFFF80002000ull;
    t.load({LW(t1, 0, t0), BEQ(t1, zero, -2), NOP});
    t.load({BEQ(zero, zero, -1), NOP}, 0x180);
    t.cpu.cp0_write(cop0::Compare, 50000);  // Count == Compare at cycle 100000
    t.cpu.cp0_write(cop0::Status, sr::IE | (1u << 15));
}
}  // namespace

TEST(cpu_idle_skip_is_exact) {
    Rig fast, slow;
    load_spin_program(fast);
    load_spin_program(slow);
    slow.cpu.set_idle_skip(false);
    fast.cpu.run_until(150000);
    slow.cpu.run_until(150000);
    CHECK_EQ(fast.cpu.cycles(), slow.cpu.cycles());
    CHECK_EQ(fast.cpu.pc, slow.cpu.pc);
    CHECK_EQ(fast.cpu.cp0_read(cop0::EPC), slow.cpu.cp0_read(cop0::EPC));
    CHECK_EQ(fast.cpu.cp0_read(cop0::Cause), slow.cpu.cp0_read(cop0::Cause));
    CHECK_EQ(fast.cpu.cp0_read(cop0::Count), slow.cpu.cp0_read(cop0::Count));
    CHECK_EQ(fast.cpu.cp0_read(cop0::Random), slow.cpu.cp0_read(cop0::Random));
    CHECK(fast.cpu.cp0_read(cop0::EPC) == kCode || fast.cpu.cp0_read(cop0::EPC) == kCode + 4 ||
          fast.cpu.cp0_read(cop0::EPC) == kCode + 8);
    CHECK(fast.cpu.idle_skipped_cycles() > 140000);
    CHECK(fast.cpu.instructions() < 1000);
    CHECK_EQ(slow.cpu.idle_skipped_cycles(), 0u);
}

TEST(cpu_idle_skip_ignores_loops_that_progress_or_store) {
    // Count t2 up to 1000, storing it each time, then spin.
    auto storing = [](Rig& t) {
        t.cpu.gpr[t0] = 0xFFFFFFFF80002000ull;
        t.cpu.gpr[t3] = 1000;
        t.load({ADDIU(t2, t2, 1), SW(t2, 0, t0), BNE(t2, t3, -3), NOP, BEQ(zero, zero, -1), NOP});
    };
    Rig a, b;
    storing(a);
    storing(b);
    b.cpu.set_idle_skip(false);
    a.cpu.run_until(3999);  // still counting
    b.cpu.run_until(3999);
    CHECK_EQ(a.cpu.instructions(), 3999u);
    CHECK_EQ(a.cpu.gpr[t2], b.cpu.gpr[t2]);
    a.cpu.run_until(100000);  // finished; the final spin is skipped
    b.cpu.run_until(100000);
    CHECK_EQ(a.cpu.gpr[t2], 1000u);
    CHECK_EQ(a.r32(0x2000), 1000u);
    CHECK_EQ(a.cpu.pc, b.cpu.pc);
    CHECK(a.cpu.instructions() < 4100);

    Rig u;  // a counting loop without stores makes progress: never skipped
    u.load({ADDIU(t2, t2, 1), BNE(t2, t3, -2), NOP, BEQ(zero, zero, -1), NOP});
    u.cpu.gpr[t3] = 5000;
    u.cpu.run_until(10002);
    CHECK_EQ(u.cpu.gpr[t2], 3334u);
    CHECK_EQ(u.cpu.instructions(), 10002u);
}

// Loops that come round with the same registers: one that counts in memory
// is no idle loop, whatever the size of the store; one that stores the same
// each time is.
TEST(cpu_idle_skip_sees_what_a_loop_stores) {
    const u64 at = 0xFFFFFFFF80002000ull;
    struct Case {
        u32 load, store;
    };
    const Case cases[] = {{LW(t1, 0, t0), SW(t1, 0, t0)}, {LD(t1, 0, t0), SD(t1, 0, t0)}, 
                          {I(0x25, t0, t1, 0), I(0x29, t0, t1, 0)}, {I(0x24, t0, t1, 0), I(0x28, t0, t1, 0)}};
    for (const Case& c : cases)
        for (int engine = 0; engine < 3; ++engine)
            for (const int step : {1, 0}) {
                Rig a, b;
                for (Rig* t : {&a, &b}) {
                    t->cpu.set_block_cache(engine > 0);
                    t->cpu.set_jit(engine > 1);
                    t->cpu.gpr[t0] = at;
                    t->load({c.load, ADDIU(t1, t1, step), c.store, ADDIU(t1, zero, 0), BEQ(zero, zero, -5), NOP});
                }
                b.cpu.set_idle_skip(false);
                for (u64 stop : {200u, 5000u, 30011u, 60000u}) {
                    a.cpu.run_until(stop), b.cpu.run_until(stop);
                    CHECK(std::equal(a.ram.begin() + 0x2000, a.ram.begin() + 0x2008, b.ram.begin() + 0x2000));
                    CHECK_EQ(a.cpu.cycles(), b.cpu.cycles());
                }
                if (step) CHECK_EQ(a.cpu.idle_skipped_cycles(), 0u);
                else CHECK(a.cpu.idle_skipped_cycles() > 40000);
            }
}

// A delay slot that needs its handler (here a load or store in a page not
// looked up yet, or one that changes the mode) goes on where the branch
// chose, taken or not, and in the mode it left.
TEST(cpu_jit_delay_slot_by_handler_goes_on_where_the_branch_chose) {
    const u32 modes = (2u << 3) | sr::EXL;  // user mode once EXL goes
    for (const u32 slot : {LW(t1, 0, t0), SW(s0, 0, t0), I(0x10, 4, t2, 12 << 11)})  // the last: MTC0 t2, Status
        for (const bool likely : {false, true}) {
            Rig jit, plain;
            for (Rig* t : {&jit, &plain}) {
                t->cpu.set_block_cache(t == &jit);
                t->cpu.set_jit(t == &jit);
                t->cpu.set_idle_skip(false);
                t->cpu.gpr[t0] = 0xFFFFFFFF80010000ull;
                t->cpu.gpr[t2] = 2u << 3;
                // Taken every other time round; the page moves on each time.
                t->load({ADDIU(s0, s0, 1), I(0x0C, s0, t3, 1), ADDIU(t0, t0, 0x1000), I(0x0C, t0, t4, 0),
                         I(likely ? 0x15 : 0x05, t3, zero, 3), slot, BEQ(zero, zero, -7), ADDIU(s1, s1, 1),
                         BEQ(zero, zero, -9), ADDIU(s2, s2, 1)});
                // An exception (the user may not fetch here): counted, and back to the start in kernel mode.
                t->load({ADDIU(s3, s3, 1), LUI(t5, 0x8000), ORI(t5, t5, 0x1000), I(0, t5, 0, 8), NOP}, 0x180);
                t->cpu.cp0_write(cop0::Status, modes);
            }
            for (u64 stop = 7; stop < 9000; stop += 97) {
                jit.cpu.run_until(stop), plain.cpu.run_until(stop);
                CHECK_EQ(jit.cpu.pc, plain.cpu.pc);
                CHECK(jit.cpu.gpr == plain.cpu.gpr);
                CHECK_EQ(jit.cpu.cp0_read(cop0::Status), plain.cpu.cp0_read(cop0::Status));
            }
            CHECK(plain.cpu.gpr[s1] > 10 || plain.cpu.gpr[s3] > 10);
        }
}

TEST(cpu_fractional_cycles_per_instruction) {
    Rig t;
    t.load({BEQ(zero, zero, -1), NOP});
    t.cpu.set_idle_skip(false);
    t.cpu.set_cycles_per_instruction(0.25);
    t.cpu.run_until(1000);
    CHECK_EQ(t.cpu.cycles(), 1000u);
    CHECK_EQ(t.cpu.instructions(), 4000u);
    CHECK_EQ(t.cpu.cp0_read(cop0::Count), 500u);  // Count follows guest cycles, not instructions
}

namespace {
// A device register whose value never changes; `pure` says whether reading
// it is declared side-effect free.
struct StatusDevice final : Device {
    bool pure;
    unsigned reads = 0;
    explicit StatusDevice(bool p) : pure(p) {}
    const char* name() const override { return "status"; }
    bool read(u32, unsigned, u64& v) override {
        ++reads;
        v = 0x80;
        return true;
    }
    bool write(u32, unsigned, u64) override { return true; }
    bool read_is_pure(u32, unsigned) const override { return pure; }
};

// The PROM's console wait in miniature: poll a status register, store two
// different values to the same stack slot (as calls at the same depth do),
// count down a delay, repeat.
void load_poll_program(Rig& t, StatusDevice& dev) {
    t.bus.map_device(0x1F000000, Bus::kPageSize, &dev);
    t.cpu.gpr[t0] = 0xFFFFFFFFBF000000ull;  // kseg1: the device
    t.cpu.gpr[sp] = 0xFFFFFFFF80003000ull;
    t.cpu.gpr[s0] = 0x1234;
    t.cpu.gpr[s1] = 0x5678;
    t.load({
        LW(t1, 0, t0),             // 1000: poll
        SW(s0, 0, sp),             // 1004: the slot changes within a pass...
        SW(s1, 0, sp),             // 1008: ...but ends each pass the same
        ADDIU(t4, zero, 20),       // 100c: delay count
        ADDIU(t4, t4, -1),         // 1010: delay loop
        BNE(t4, zero, -2), NOP,    // 1014
        BEQ(zero, zero, -8), NOP,  // 101c: back to the poll
    });
    t.load({BEQ(zero, zero, -1), NOP}, 0x180);
    t.cpu.cp0_write(cop0::Compare, 50000);
    t.cpu.cp0_write(cop0::Status, sr::IE | (1u << 15));
}
}  // namespace

TEST(cpu_idle_skip_nested_poll_loop_with_pure_device_read) {
    Rig fast, slow;
    StatusDevice dev_fast(true), dev_slow(true);
    load_poll_program(fast, dev_fast);
    load_poll_program(slow, dev_slow);
    slow.cpu.set_idle_skip(false);
    fast.cpu.run_until(150000);
    slow.cpu.run_until(150000);
    CHECK_EQ(fast.cpu.cycles(), slow.cpu.cycles());
    CHECK_EQ(fast.cpu.pc, slow.cpu.pc);
    CHECK_EQ(fast.cpu.cp0_read(cop0::EPC), slow.cpu.cp0_read(cop0::EPC));
    CHECK_EQ(fast.cpu.cp0_read(cop0::Cause), slow.cpu.cp0_read(cop0::Cause));
    CHECK_EQ(fast.cpu.gpr[t4], slow.cpu.gpr[t4]);
    CHECK(fast.cpu.idle_skipped_cycles() > 140000);
    CHECK(dev_fast.reads < dev_slow.reads / 50);  // found within a few spans of iterations
}

TEST(cpu_idle_skip_never_skips_impure_device_reads) {
    Rig t;
    StatusDevice dev(false);
    load_poll_program(t, dev);
    t.cpu.run_until(40000);
    CHECK_EQ(t.cpu.idle_skipped_cycles(), 0u);
    CHECK_EQ(t.cpu.instructions(), 40000u);
}

TEST(cpu_block_cache_sees_code_written_inside_the_running_block) {
    for (bool blocks : {false, true}) {
        Rig t;
        t.cpu.set_block_cache(blocks);
        t.cpu.set_idle_skip(false);
        t.w32(0x2000, ADDIU(t2, zero, 42));  // the replacement instruction
        t.load({
            LUI(t0, 0x8000), ORI(t0, t0, 0x1018),
            LUI(t3, 0x8000), LW(t1, 0x2000, t3),   // 1008, 100c
            SW(t1, 0, t0),                         // 1010: overwrite 0x1018
            NOP,                                   // 1014
            ADDIU(t2, zero, 7),                    // 1018: replaced before it runs
            BEQ(zero, zero, -1), NOP,              // 101c
        });
        t.cpu.run_until(20);
        CHECK_EQ(t.cpu.gpr[t2], 42u);
    }
}

TEST(cpu_block_cache_drops_code_overwritten_later_and_by_dma) {
    Rig t;
    t.cpu.set_idle_skip(false);
    t.load({ADDIU(t2, zero, 1), BEQ(zero, zero, -1), NOP});
    t.cpu.run_until(10);
    CHECK_EQ(t.cpu.gpr[t2], 1u);
    // Overwritten by the CPU (from elsewhere), then run again
    t.cpu.gpr[t0] = kCode;
    t.load({SW(t1, 0, t0), BEQ(zero, zero, -1), NOP}, 0x3000);
    t.cpu.gpr[t1] = ADDIU(t2, zero, 2);
    t.cpu.set_pc(0xFFFFFFFF80003000ull);
    t.cpu.run_until(20);
    t.cpu.set_pc(kCode);
    t.cpu.run_until(30);
    CHECK_EQ(t.cpu.gpr[t2], 2u);
    // Overwritten by DMA
    u8 word[4];
    store_be<u32>(word, ADDIU(t2, zero, 3));
    CHECK(t.bus.write_block(0x1000, word, 4));
    t.cpu.set_pc(kCode);
    t.cpu.run_until(40);
    CHECK_EQ(t.cpu.gpr[t2], 3u);
}

TEST(cpu_block_cache_matches_interpreter_on_exception_in_delay_slot) {
    auto run = [](bool blocks) {
        Rig t;
        t.cpu.set_block_cache(blocks);
        t.cpu.set_idle_skip(false);
        t.cpu.gpr[t0] = 0xFFFFFFFF80002001ull;  // misaligned
        t.load({ADDIU(t1, zero, 5), BNE(t1, zero, 4), LW(t2, 0, t0), NOP, NOP, NOP, NOP});
        t.load({BEQ(zero, zero, -1), NOP}, 0x180);
        t.cpu.run_until(50);
        return std::make_tuple(t.cpu.pc, t.cpu.cp0_read(cop0::EPC), t.cpu.cp0_read(cop0::Cause), t.cpu.cycles(),
                               t.cpu.gpr[t1]);
    };
    CHECK(run(false) == run(true));
    CHECK_EQ(std::get<1>(run(true)), kCode + 4);  // EPC at the branch, BD set
    CHECK(std::get<2>(run(true)) >> 31);
}

TEST(cpu_tlb_rewrite_takes_effect_for_cached_translation) {
    Rig t;
    setup_tlb(t, true);
    t.w32(0x200010, 0x11111111);
    t.w32(0x300010, 0x22222222);
    // Read through the mapping (now in the soft TLB), remap the same entry
    // to PA 0x300000 and read again.
    t.load({TLBWI, LUI(t0, 0x0040), LW(t1, 0x10, t0), TLBWI, LW(t2, 0x10, t0), NOP});
    t.steps(3);
    t.cpu.cp0_write(cop0::EntryLo0, (0x300u << 6) | (3u << 3) | 4u | 2u);
    t.steps(2);
    CHECK_EQ(t.cpu.gpr[t1], 0x11111111u);
    CHECK_EQ(t.cpu.gpr[t2], 0x22222222u);
}

TEST(cpu_bus_remap_drops_cached_host_pointers) {
    Rig t;
    std::vector<u8> other(Bus::kPageSize);
    store_be<u32>(&other[0x2010], 0x22222222);
    t.w32(0x22010, 0x11111111);
    t.cpu.gpr[t0] = 0xFFFFFFFF80022000ull;  // data in the second 64 KiB bus page
    t.load({LW(t1, 0x10, t0), LW(t2, 0x10, t0), NOP});
    t.cpu.step();  // translation of 0x80002000 now cached
    t.bus.map_ram(0x20000, Bus::kPageSize, other.data());  // the memory controller remaps
    t.cpu.step();
    CHECK_EQ(t.cpu.gpr[t1], 0x11111111u);
    CHECK_EQ(t.cpu.gpr[t2], 0x22222222u);
}

namespace {

// Final state of a run, for comparing the block cache with step().
struct CpuState {
    std::array<u64, 32> gpr{};
    std::array<u64, 32> fpr{};
    u32 fcr31 = 0;
    u64 hi = 0, lo = 0, pc = 0, cycles = 0, epc = 0, cause = 0;
    std::vector<u8> data;
    bool operator==(const CpuState&) const = default;
};

CpuState capture(Rig& t, u64 data_paddr, std::size_t data_size) {
    CpuState s;
    s.gpr = t.cpu.gpr;
    s.fpr = t.cpu.fpr;
    s.fcr31 = t.cpu.fcr31;
    s.hi = t.cpu.hi;
    s.lo = t.cpu.lo;
    s.pc = t.cpu.pc;
    s.cycles = t.cpu.cycles();
    s.epc = t.cpu.cp0_read(cop0::EPC);
    s.cause = t.cpu.cp0_read(cop0::Cause);
    s.data.assign(t.ram.begin() + static_cast<std::ptrdiff_t>(data_paddr),
                  t.ram.begin() + static_cast<std::ptrdiff_t>(data_paddr + data_size));
    return s;
}

// A random straight-line program with forward branches, using every
// instruction the block cache decodes ahead (and a few it does not).
// Runs from `base` (kseg0), which may be anywhere in the first 64 KiB.
std::vector<u32> random_program(u32 seed, unsigned length, u64 base = kCode, bool mips4 = false) {
    u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
    auto rnd = [&](u32 n) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        return static_cast<u32>(x % n);
    };
    auto reg = [&] { return rnd(32); };
    auto dst = [&] {  // never s0 (the data pointer), s1 (the loop counter) or s2 (jump targets)
        unsigned r;
        do r = rnd(32);
        while (r == s0 || r == s1 || r == s2);
        return r;
    };
    static constexpr unsigned kRFuncts[] = {0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x10, 0x12, 0x18, 0x19,
                                            0x21, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2B, 0x2D, 0x2F,
                                            0x38, 0x3A, 0x3B, 0x3C, 0x3E, 0x3F, 0x11, 0x13, 0x1A, 0x1B,
                                            0x14, 0x16, 0x17, 0x1C, 0x1D, 0x1E, 0x1F, 0x34};
    // ADD, SUB, DADD, DSUB; TGE, TGEU, TLT, TLTU, TNE
    static constexpr unsigned kTrapping[] = {0x20, 0x22, 0x2C, 0x2E, 0x30, 0x31, 0x32, 0x33, 0x36};
    static constexpr unsigned kImmOps[] = {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x19, 0x08, 0x18};
    static constexpr unsigned kLoadStore[] = {0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x28, 0x29, 0x2B, 0x3F,
                                              0x22, 0x26, 0x2A, 0x2E, 0x1A, 0x1B, 0x2C, 0x2D};
    auto merge_op = [](unsigned op) { return op == 0x22 || op == 0x26 || op == 0x2A || op == 0x2E || (op >= 0x1A && op <= 0x1B) || op == 0x2C || op == 0x2D; };
    static constexpr unsigned kBranches[] = {0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17};

    // The body runs several times, so that its blocks become hot.
    std::vector<u32> prog{ADDIU(s1, zero, 12)};
    while (prog.size() + 5 < length) {
        const unsigned room = length - 5 - static_cast<unsigned>(prog.size());
        switch (rnd(8)) {
            case 0:
            case 1:
            case 2: {
                if (rnd(16) == 0) {  // may overflow (and end the run): mostly with a zero operand
                    const unsigned f = kTrapping[rnd(std::size(kTrapping))];
                    prog.push_back(R(f, reg(), rnd(4) ? 0 : reg(), dst(), 0));
                    break;
                }
                if (mips4 && rnd(4) == 0) {  // MOVZ, MOVN, MOVF/MOVT (on a random condition code), PREF
                    switch (rnd(4)) {
                        case 0: prog.push_back(R(0x0A, reg(), reg(), dst())); break;
                        case 1: prog.push_back(R(0x0B, reg(), reg(), dst())); break;
                        case 2: prog.push_back((reg() << 21) | (rnd(8) << 18) | (rnd(2) << 16) | (dst() << 11) | 0x01); break;
                        default: prog.push_back(I(0x33, reg(), rnd(32), static_cast<s32>(rnd(65536)) - 32768)); break;
                    }
                    break;
                }
                const unsigned f = kRFuncts[rnd(std::size(kRFuncts))];
                prog.push_back(R(f, reg(), reg(), dst(), rnd(32)));
                break;
            }
            case 3:
            case 4: prog.push_back(I(kImmOps[rnd(std::size(kImmOps))], reg(), dst(), static_cast<s32>(rnd(65536)) - 32768)); break;
            case 5: {  // within the data area; rarely misaligned (an address error)
                const unsigned op = kLoadStore[rnd(std::size(kLoadStore))];
                const s32 skew = merge_op(op) ? static_cast<s32>(rnd(8)) : rnd(150) == 0 ? 1 : 0;
                prog.push_back(I(op, s0, dst(), static_cast<s32>(rnd(128) * 8) + skew));
                break;
            }
            case 6: {  // forward branch or jump; the delay slot is a plain instruction
                if (room < 12) break;
                const s32 off = static_cast<s32>(1 + rnd(8));
                if (rnd(5) == 0) {  // JR or JALR through s2
                    const u64 target = base + 4 * (prog.size() + 3 + static_cast<unsigned>(off));
                    prog.push_back(LUI(s2, static_cast<u16>(target >> 16)));
                    prog.push_back(ORI(s2, s2, static_cast<u16>(target)));
                    prog.push_back(rnd(2) ? JR(s2) : R(0x09, s2, 0, dst()));
                } else if (rnd(4) == 0) {  // J or JAL
                    const u64 target = base + 4 * (prog.size() + 1 + static_cast<unsigned>(off));
                    prog.push_back(((0x02u + rnd(2)) << 26) | static_cast<u32>((target >> 2) & 0x03FFFFFF));
                } else if (rnd(3) == 0) {
                    static constexpr unsigned kRegimm[] = {0x00, 0x01, 0x02, 0x03, 0x10, 0x11, 0x12, 0x13};
                    prog.push_back(I(0x01, reg(), kRegimm[rnd(std::size(kRegimm))], off));  // BLTZ/BGEZ(AL)(L)
                    if (rnd(4) == 0) {  // TEQI or another immediate trap, mostly not taken
                        static constexpr unsigned kTraps[] = {0x0C, 0x0C, 0x0C, 0x08, 0x09, 0x0A, 0x0B, 0x0E};
                        prog.push_back(I(0x01, reg(), kTraps[rnd(std::size(kTraps))], static_cast<s32>(rnd(64))));
                        break;
                    }
                } else {
                    prog.push_back(I(kBranches[rnd(std::size(kBranches))], reg(), reg(), off));
                }
                prog.push_back(I(0x09, reg(), dst(), static_cast<s32>(rnd(256))));
                break;
            }
            default: prog.push_back(rnd(2) ? NOP : I(0x0D, reg(), dst(), static_cast<s32>(rnd(65536)))); break;
        }
    }
    prog.push_back(ADDIU(s1, s1, -1));
    prog.push_back(BNE(s1, zero, 1 - static_cast<s32>(prog.size() + 1)));
    prog.push_back(NOP);
    prog.push_back(BEQ(zero, zero, -1));
    prog.push_back(NOP);
    return prog;
}

}  // namespace

enum class Engine { Interpreter, Blocks, Jit };

void use_engine(Rig& t, Engine engine) {
    t.cpu.set_block_cache(engine != Engine::Interpreter);
    t.cpu.set_jit(engine == Engine::Jit);
}

R4000::Options r5000_options() {
    R4000::Options o;
    o.core = Core::R5000;
    o.prid = 0x2321;
    o.config = R4000::kR5000Config;
    o.scache_bytes = 512u << 10;
    return o;
}

// Each engine runs `seeds` random programs from physical address `base`;
// on an R5000 (with the FPU usable, for MOVF/MOVT) with `mips4`.
static void check_random_programs(u32 seeds, unsigned length, u64 base, bool mips4 = false) {
    constexpr u64 kData = 0x10000;
    for (u32 seed = 1; seed <= seeds; ++seed) {
        const std::vector<u32> prog = random_program(seed, length, 0xFFFFFFFF80000000ull + base, mips4);
        auto run = [&](Engine engine) {
            Rig t(mips4 ? r5000_options() : R4000::Options{});
            use_engine(t, engine);
            if (mips4) {
                t.cpu.cp0_write(cop0::Status, sr::CU1);
                t.cpu.fcr31 = static_cast<u32>(seed * 0x9E3779B9u) & 0xFE800000u;  // condition codes
            }
            t.cpu.set_idle_skip(false);
            u64 x = seed;
            for (unsigned i = 1; i < 32; ++i) {
                x = x * 6364136223846793005ull + 1442695040888963407ull;
                t.cpu.gpr[i] = (i & 1) ? sext32(x >> 17) : x;
            }
            t.cpu.gpr[s0] = 0xFFFFFFFF80000000ull + kData;
            for (u64 a = 0; a < 0x800; a += 4) t.w32(kData + a, static_cast<u32>(a * 0x01010101u ^ seed));
            u64 paddr = base;
            for (u32 w : prog) {
                t.w32(paddr, w);
                paddr += 4;
            }
            t.load({BEQ(zero, zero, -1), NOP}, 0x180);  // exceptions end up here
            t.cpu.set_pc(0xFFFFFFFF80000000ull + base);
            t.cpu.run_until(20 * length + 8000);
            return capture(t, kData, 0x800);
        };
        const CpuState reference = run(Engine::Interpreter);
        if (!(run(Engine::Blocks) == reference) || !(run(Engine::Jit) == reference)) {
            CHECK_EQ(seed, 0u);  // report the failing seed
            break;
        }
    }
}

TEST(cpu_every_engine_matches_with_the_full_block_table) {
    Rig::block_bits = R4000::Options{}.block_bits;
    check_random_programs(40, 600, 0x1000);
    Rig::block_bits = 16;
}
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_programs) { check_random_programs(200, 600, 0x1000); }

TEST(cpu_block_cache_and_jit_match_interpreter_on_random_programs_across_pages) {
    check_random_programs(60, 1500, 0x1E00);
}

// Kernel code: moves to and from CP0 with software interrupts coming and
// going, the FPU's register mode changing under FPU operations, LL and SC,
// and branches that link.
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_kernel_programs) {
    constexpr u64 kData = 0x10000;
    constexpr unsigned kLength = 300;
    unsigned interrupts = 0;
    for (u32 seed = 1; seed <= 100; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        // s0: the data, s1: the loop counter, s3-s7: values for Status and Cause
        auto src = [&] { return rnd(16); };
        auto dst = [&] { return rnd(3) ? 1 + rnd(15) : 31; };
        static constexpr unsigned kRead[] = {cop0::Index, cop0::EntryLo0, cop0::EntryLo1, cop0::Context, cop0::PageMask,
                                             cop0::BadVAddr, cop0::EntryHi, cop0::Status, cop0::Cause, cop0::EPC,
                                             cop0::PRId, cop0::Config, cop0::XContext, cop0::ErrorEPC, cop0::Count,
                                             cop0::LLAddr, cop0::Random};
        static constexpr unsigned kWrite[] = {cop0::Index, cop0::EntryLo0, cop0::EntryLo1, cop0::EPC, cop0::EntryHi, cop0::Context};
        const u32 dmove = 1u << 21;  // MFC0, MTC0 to DMFC0, DMTC0
        std::vector<u32> prog{ADDIU(s1, zero, 24)};
        while (prog.size() + 14 < kLength) {
            switch (rnd(9)) {
                case 0:
                case 1: prog.push_back(MFC0(rnd(12) ? dst() : 0u, kRead[rnd(std::size(kRead))]) | (rnd(2) ? dmove : 0)); break;
                case 2: prog.push_back(MTC0(src(), kWrite[rnd(std::size(kWrite))]) | (rnd(2) ? dmove : 0)); break;
                case 3: prog.push_back(MTC0(s3 + rnd(3), cop0::Status) | (rnd(4) ? 0 : dmove)); break;
                case 4: prog.push_back(MTC0(rnd(3) ? s7 : 0u, cop0::Cause)); break;
                case 5: {
                    const s32 at = static_cast<s32>(rnd(64) * 4);
                    if (rnd(3)) prog.push_back(I(0x30, s0, dst(), at));          // LL
                    if (rnd(3)) prog.push_back(I(0x0D, src(), dst(), 0x55));
                    if (rnd(3)) prog.push_back(I(0x38, s0, dst(), at));          // SC
                    break;
                }
                case 6: {  // BLTZAL, BGEZAL, BLTZALL, BGEZALL
                    prog.push_back(I(0x01, src(), 0x10 + rnd(4), static_cast<s32>(1 + rnd(5))));
                    prog.push_back(rnd(2) ? MFC0(dst(), kRead[rnd(std::size(kRead))]) : I(0x09, src(), dst(), 3));
                    break;
                }
                case 7: {  // FPU, in either register mode
                    prog.push_back((0x11u << 26) | (rnd(2) ? 0x00u : 0x04u) << 21 | dst() << 16 | rnd(16) << 11);  // MFC1, MTC1
                    prog.push_back((0x11u << 26) | 0x10u << 21 | rnd(16) << 16 | rnd(16) << 11 | rnd(16) << 6);  // ADD.S
                    prog.push_back((0x11u << 26) | 0x11u << 21 | (2 * rnd(8)) << 11 | (2 * rnd(8)) << 6 | 0x06);                // MOV.D
                    break;
                }
                default: prog.push_back(rnd(2) ? R(0x25, src(), src(), dst()) : I(0x09, src(), dst(), static_cast<s32>(rnd(4096)))); break;
            }
        }
        while (prog.size() < kLength - 10) prog.push_back(NOP);
        for (const unsigned a : {s4, s6}) {  // another register mode and another interrupt each time round
            prog.push_back(R(0x26, a, a + 1, a));
            prog.push_back(R(0x26, a, a + 1, a + 1));
            prog.push_back(R(0x26, a, a + 1, a));
        }
        prog.push_back(ADDIU(s1, s1, -1));
        prog.push_back(BNE(s1, zero, 1 - static_cast<s32>(prog.size() + 1)));
        prog.push_back(NOP);
        prog.push_back(BEQ(zero, zero, -1));
        prog.push_back(NOP);
        struct State {
            CpuState cpu;
            std::array<u64, 32> cp0{};
            bool operator==(const State&) const = default;
        };
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            for (unsigned i = 1; i < 16; ++i) t.cpu.gpr[i] = i * 0x0123456789ABCDEFull * seed;
            t.cpu.gpr[s0] = 0xFFFFFFFF80000000ull + kData;
            t.cpu.gpr[s3] = sr::CU1 | sr::IE | sr::IM_MASK;
            t.cpu.gpr[s4] = sr::CU1 | sr::IM_MASK;
            t.cpu.gpr[s5] = sr::CU1 | sr::FR | sr::IE | (1u << 8);
            t.cpu.gpr[s6] = 0x100;  // a software interrupt
            t.cpu.gpr[s7] = 0x200;
            for (u64 a = 0; a < 0x100; a += 4) t.w32(kData + a, static_cast<u32>(a * 0x01010101u ^ seed));
            for (u32 i = 0; i < prog.size(); ++i) t.w32(0x1000 + 4 * i, prog[i]);
            // Exceptions: counted in k1, software interrupts cleared; after
            // anything else but an interrupt, on after the instruction.
            t.load({MFC0(k0, cop0::Cause), ADDIU(k1, k1, 1), ANDI(k0, k0, 0x7C), BEQ(k0, zero, 4), NOP, MFC0(k0, cop0::EPC),
                    ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), MTC0(zero, cop0::Cause), ERET},
                   0x180);
            t.cpu.cp0_write(cop0::Status, sr::CU1);
            t.cpu.set_pc(0xFFFFFFFF80001000ull);
            t.cpu.run_until(60000);
            State s{capture(t, kData, 0x100)};
            for (unsigned r = 0; r < 32; ++r) s.cp0[r] = t.cpu.cp0_read(r);
            return s;
        };
        const State reference = run(Engine::Interpreter);
        interrupts += static_cast<unsigned>(reference.cpu.gpr[k1]);
        if (!(run(Engine::Blocks) == reference) || !(run(Engine::Jit) == reference)) {
            CHECK_EQ(seed, 0u);  // report the failing seed
            break;
        }
    }
    CHECK(interrupts > 1000);
}

// Runs of accesses through the same few base registers, around the borders of
// mapped pages: some pages read-only or missing, some addresses misaligned,
// the bases moving and the TLB entries changing in between.
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_mapped_accesses) {
    constexpr u64 kData = 0x10000;  // eight frames, also the virtual address
    constexpr unsigned kLength = 300;
    u64 faults = 0;
    for (u32 seed = 1; seed <= 200; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        auto lo = [&] { return ((0x10u + rnd(8)) << 6) | (3u << 3) | (rnd(4) ? 4u : 0u) | (rnd(8) ? 2u : 0u) | 1u; };
        auto val = [&] { return t0 + rnd(8); };
        std::vector<u32> prog{ADDIU(s4, zero, 24)};
        auto set_base = [&](unsigned r) {
            prog.push_back(LUI(r, 1));
            prog.push_back(ORI(r, r, 0x1000 * (1 + rnd(7)) - 0x20 + 8 * rnd(8)));
        };
        auto map = [&](unsigned pair) {
            prog.push_back(ADDIU(at, zero, static_cast<s32>(pair)));
            prog.push_back(MTC0(at, cop0::Index));
            prog.push_back(LUI(at, 1));
            prog.push_back(ORI(at, at, 0x2000 * pair));
            prog.push_back(MTC0(at, cop0::EntryHi));
            prog.push_back(ORI(at, zero, lo()));
            prog.push_back(MTC0(at, cop0::EntryLo0));
            prog.push_back(ORI(at, zero, lo()));
            prog.push_back(MTC0(at, cop0::EntryLo1));
            prog.push_back(TLBWI);
        };
        for (unsigned r = s0; r < s4; ++r) set_base(r);
        for (unsigned pair = 0; pair < 4; ++pair) map(pair);
        static constexpr struct {
            unsigned op, size;
        } kAccess[] = {{0x20, 1}, {0x24, 1}, {0x21, 2}, {0x25, 2}, {0x23, 4}, {0x27, 4}, {0x37, 8}, {0x31, 4}, {0x35, 8}, {0x22, 1},
                       {0x26, 1}, {0x28, 1}, {0x29, 2}, {0x2B, 4}, {0x2B, 4}, {0x3F, 8}, {0x3F, 8}, {0x39, 4}, {0x3D, 8}, {0x2A, 1}};
        while (prog.size() + 24 < kLength) {
            const unsigned base = s0 + rnd(rnd(3) ? 2 : 4);
            const u32 what = rnd(40);
            if (what < 30) {
                const auto a = kAccess[rnd(std::size(kAccess))];
                const s32 off = static_cast<s32>(a.size * rnd(64 / a.size)) - 32 + (rnd(30) ? 0 : 1);
                const bool fp = a.op == 0x31 || a.op == 0x35 || a.op == 0x39 || a.op == 0x3D;
                prog.push_back(I(a.op, base, fp ? 2 * rnd(8) : a.op < 0x28 && !rnd(60) ? base : val(), off));
            } else if (what < 34) {
                prog.push_back(I(rnd(2) ? 0x09 : 0x19, base, base, rnd(10) ? 8 * (static_cast<s32>(rnd(9)) - 4) : 4));
            } else if (what < 35) {
                prog.push_back(I(0x01, val(), 0x10 + rnd(4), static_cast<s32>(1 + rnd(5))));  // a linked branch
                prog.push_back(I(0x23, base, val(), 0));
            } else if (what < 37) {
                prog.push_back(BNE(val(), val(), static_cast<s32>(1 + rnd(5))));
                prog.push_back(I(rnd(2) ? 0x2B : 0x23, base, val(), 4));
            } else if (what < 38) {
                if (rnd(2)) map(rnd(4));
                else prog.push_back(I(rnd(2) ? 0x0D : 0x0E, base, base, 1 << rnd(3)));  // misaligned, or aligned again
            } else {
                set_base(base);
            }
        }
        while (prog.size() < kLength - 4) prog.push_back(NOP);
        prog.push_back(ADDIU(s4, s4, -1));
        prog.push_back(BNE(s4, zero, 1 - static_cast<s32>(prog.size() + 1)));
        prog.push_back(NOP);
        prog.push_back(BEQ(zero, zero, -1));
        prog.push_back(NOP);
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            for (unsigned i = 1; i < 16; ++i) t.cpu.gpr[i] = i * 0x0123456789ABCDEFull * seed;
            for (u64 a = 0; a < 0x8000; a += 4) t.w32(kData + a, static_cast<u32>(a * 0x01010101u ^ seed));
            for (u32 i = 0; i < prog.size(); ++i) t.w32(0x1000 + 4 * i, prog[i]);
            // Refused accesses are counted in k1 and skipped.
            for (const u64 vector : {0x000, 0x080, 0x180})
                t.load({MFC0(k0, cop0::EPC), ADDIU(k1, k1, 1), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), ERET}, vector);
            t.cpu.cp0_write(cop0::Status, sr::CU1 | sr::FR);
            t.cpu.set_pc(0xFFFFFFFF80001000ull);
            t.cpu.run_until(40000);
            return capture(t, kData, 0x8000);
        };
        const CpuState reference = run(Engine::Interpreter);
        faults += reference.gpr[k1];
        if (!(run(Engine::Blocks) == reference) || !(run(Engine::Jit) == reference)) {
            CHECK_EQ(seed, 0u);  // report the failing seed
            break;
        }
    }
    CHECK(faults > 1000);
}

// A user program on more pages than the TLB holds, with a page table and a
// refill handler as an operating system has them: every engine must miss,
// refill and go on in the same places. Missing and read-only pages go to the
// general handler, which skips the access and asks for a software interrupt,
// due as soon as ERET is back in user mode.
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_user_programs_with_refills) {
    constexpr u64 kUser = 0x40000000, kTable = 0x200000;  // Context points there for kUser
    constexpr unsigned kLength = 400, kPages = 98;
    constexpr u32 tlbwr = 0x42000006;
    u64 interrupts = 0;
    for (u32 seed = 1; seed <= 60; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        auto val = [&] { return t0 + rnd(8); };
        const unsigned pages = seed % 3 ? kPages : 40;  // now and then few enough to stay
        std::vector<u32> prog{ADDIU(s4, zero, 40)};
        auto set_base = [&](unsigned r) {
            const u32 at_page = static_cast<u32>(kUser) + (2 + rnd(pages - 2)) * 0x1000 + 8 * rnd(256);
            prog.push_back(LUI(r, at_page >> 16));
            prog.push_back(ORI(r, r, at_page & 0xFFFF));
        };
        for (unsigned r = s0; r < s4; ++r) set_base(r);
        static constexpr unsigned kOps[] = {0x23, 0x2B, 0x23, 0x2B, 0x25, 0x20, 0x28, 0x29};
        while (prog.size() + 8 < kLength) {
            const unsigned base = s0 + rnd(4);
            const u32 what = rnd(12);
            if (what < 6) {
                prog.push_back(I(kOps[rnd(std::size(kOps))], base, val(), static_cast<s32>(4 * rnd(64))));
            } else if (what < 9) {
                set_base(base);
                // The kernel's memory, which its handlers have just used: refused.
                if (!rnd(4)) prog.push_back(I(rnd(2) ? 0x23 : 0x2B, s5, val(), 0x700));
            } else if (what < 10) {
                prog.push_back(BNE(val(), val(), static_cast<s32>(1 + rnd(4))));
                prog.push_back(I(rnd(2) ? 0x2B : 0x23, base, val(), 4));
            } else {
                prog.push_back(R(0x21, val(), val(), val()));
            }
        }
        while (prog.size() < kLength - 5) prog.push_back(NOP);
        prog.push_back(ADDIU(s4, s4, -1));
        prog.push_back(BNE(s4, zero, 1 - static_cast<s32>(prog.size() + 1)));
        prog.push_back(NOP);
        prog.push_back(BEQ(zero, zero, -1));
        prog.push_back(NOP);
        std::vector<u32> table;
        for (unsigned page = 0; page < kPages; ++page) {
            const u32 frame = page < 2 ? 3 + page : 0x100 + rnd(0x40);
            table.push_back((frame << 6) | (3u << 3) | (page < 2 || rnd(8) ? 4u : 0u) | (page < 2 || rnd(10) ? 2u : 0u));
        }
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            for (unsigned i = 1; i < 16; ++i) t.cpu.gpr[i] = sext32(i * 0x01234567u * seed);
            t.cpu.gpr[s5] = 0xFFFFFFFF80000000ull;
            for (u64 a = 0; a < 0x40000; a += 4) t.w32(0x100000 + a, static_cast<u32>(a * 0x01010101u ^ seed));
            for (u32 i = 0; i < prog.size(); ++i) t.w32(0x3000 + 0xE00 + 4 * i, prog[i]);  // on both of its pages
            for (unsigned i = 0; i < kPages; ++i) t.w32(kTable + 8 * i + 4, table[i]);
            t.load({MFC0(k0, cop0::Context), LW(k1, 4, k0), LW(k0, 12, k0), MTC0(k1, cop0::EntryLo0), MTC0(k0, cop0::EntryLo1),
                    NOP, tlbwr, ERET},
                   0x000);
            t.load({MFC0(k0, cop0::Cause), ANDI(k0, k0, 0x7C), BEQ(k0, zero, 7), NOP, MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4),
                    MTC0(k0, cop0::EPC), ADDIU(k1, zero, 0x100), MTC0(k1, cop0::Cause), ERET,
                    MTC0(zero, cop0::Cause), LUI(k0, 0x8000), LW(k1, 0x700, k0), ADDIU(k1, k1, 1), SW(k1, 0x700, k0), ERET},
                   0x180);
            for (unsigned i = 0; i < 48; ++i) {  // nothing mapped
                t.cpu.cp0_write(cop0::Index, i);
                t.cpu.cp0_write(cop0::EntryHi, 0xFFFFFFFFC0000000ull + 0x2000 * i);
                t.load({TLBWI}, 0x800);
                t.cpu.set_pc(0xFFFFFFFF80000800ull);
                t.steps(1);
            }
            t.cpu.cp0_write(cop0::Context, 0xFFFFFFFF80000000ull);
            t.cpu.cp0_write(cop0::EntryHi, 5);
            t.cpu.cp0_write(cop0::Status, (2u << 3) | sr::IE | 0x100u);
            t.cpu.set_pc(kUser + 0xE00);
            t.cpu.run_until(60000);
            interrupts += t.r32(0x700);
            return capture(t, 0x100000, 0x40000);
        };
        const CpuState reference = run(Engine::Interpreter);
        if (!(run(Engine::Blocks) == reference) || !(run(Engine::Jit) == reference)) {
            CHECK_EQ(seed, 0u);  // report the failing seed
            break;
        }
    }
    CHECK(interrupts > 1000);
}

// Address spaces, modes and page sizes changing under code that runs from
// mapped pages: a kernel loop writes TLB entries (global or not, large or
// small, matching the same addresses), changes the ASID and Status's mode,
// addressing and FPU bits, calls routines through mapped and unmapped
// addresses from kernel and user mode, and rewrites them; now and then the
// memory behind the pages changes. What to do comes from a list, so that the
// loop is translated once and does something else each time round. The
// reference is the interpreter with every remembered translation dropped
// before each instruction.
static void check_random_address_spaces(u32 first_seed, u32 seeds, const R4000::Options& options) {
    constexpr u32 kWindow = 0x10000000, kList = 0x100000, kFrames = 0x200000, kSpare = 0x1E000000, kPage = 0x10000;
    constexpr u32 kCycles = 24000, kSlice = 3000;
    constexpr u32 kUserMode = 2u << 3;
    u64 faults = 0, moved_on = 0;
    for (u32 seed = first_seed; seed < first_seed + seeds; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        auto entry_lo = [&](u32 g) { return (((kWindow >> 12) + rnd(8)) << 6) | (3u << 3) | rnd(2) << 2 | (rnd(8) ? 2u : 0u) | g; };
        // Most seeds change little and call the same few routines, so that
        // translations live long enough to be wrong.
        const bool calm = seed % 3 != 0;
        const u32 first = rnd(4), routine = rnd(4);
        auto asid = [&] { return seed % 3 == 1 && rnd(200) ? 1u : rnd(3); };
        auto target = [&] {
            const u32 page = calm ? first * 2 + rnd(2) : rnd(8);
            return 0x40000000u + 0x1000 * page + 0x100 * (calm && rnd(4) ? routine : rnd(4));
        };
        auto modes = [&] { return (rnd(2) ? sr::KX : 0u) | (rnd(2) ? sr::UX : 0u) | (rnd(2) ? sr::FR : 0u) | (rnd(2) ? sr::CU1 : 0u); };
        auto add = [&] { return ADDIU(v0, v0, static_cast<s32>(1 + rnd(0x7000))); };
        // The loop; ra is always where to go on after an exception.
        std::vector<u32> prog;
        std::vector<unsigned> units;
        s32 taken = 0;
        auto take = [&](unsigned r) { prog.push_back(LW(r, 4 * taken++, s0)); };
        auto mix = [&](std::vector<u32>& to) {
            to.insert(to.end(), {R(0x26, v0, v1, v0), SLL(v1, v0, 1), ADDU(v0, v0, v1)});
        };
        auto return_after = [&](s32 instructions) {  // ra: after that many more
            prog.insert(prog.end(), {I(0x01, zero, 0x11, 1), NOP, ADDIU(ra, ra, 4 * (instructions + 1))});
        };
        for (unsigned n = 0; n < 36; ++n) {
            units.push_back(n < 7 ? n : !calm ? rnd(7) : rnd(3) ? 3 + rnd(3) : 1 + rnd(2));
            switch (units.back()) {
                case 0:  // a TLB entry, whose ASID becomes the current one
                    for (const unsigned r : {a0, a1, a2, a3, at}) take(r);
                    prog.insert(prog.end(), {MTC0(a0, cop0::Index), MTC0(a1, cop0::EntryHi), MTC0(a2, cop0::EntryLo0),
                                             MTC0(a3, cop0::EntryLo1), MTC0(at, cop0::PageMask), TLBWI});
                    break;
                case 1:  // another address space
                    take(a1);
                    prog.push_back(MTC0(a1, cop0::EntryHi));
                    break;
                case 2:  // Status, and an access that depends on the addressing mode straight after it
                    take(a1);
                    return_after(5);
                    prog.insert(prog.end(), {MTC0(a1, cop0::Status), LW(v1, 0x700, s5)});
                    mix(prog);
                    break;
                case 3:  // a call into a mapped page
                case 4:  // or to the kernel's own copy
                    take(t9);
                    prog.insert(prog.end(), {R(0x09, t9, 0, ra), NOP});
                    break;
                case 5:  // into user mode
                    take(a1), take(a2);
                    return_after(3);
                    prog.insert(prog.end(), {MTC0(a2, cop0::Status), MTC0(a1, cop0::EPC), ERET});
                    break;
                default:  // a routine's first instruction
                    take(a1), take(a2);
                    prog.push_back(SW(a2, 0, a1));
                    break;
            }
        }
        prog.push_back(ADDIU(s0, s0, 4 * taken));
        prog.push_back(BEQ(zero, zero, -static_cast<s32>(prog.size() + 1)));
        prog.push_back(NOP);
        std::vector<u32> list;
        while (list.size() < 0x10000) {
            const bool still = calm && rnd(6);  // the same TLB entry and instruction again: nothing changes
            for (const unsigned unit : units) {
                switch (unit) {
                    case 0: {
                        const u32 g = rnd(3) == 0;
                        if (still) {  // out of the way
                            list.insert(list.end(), {8, 0x50000000u | asid(), 0, 0, 0});
                            break;
                        }
                        const u32 even = entry_lo(g), odd = calm && rnd(2) ? even : entry_lo(g);  // one frame at two addresses
                        list.insert(list.end(), {rnd(8), (0x40000000u + 0x2000 * (calm ? first : rnd(4))) | asid(), even, odd, rnd(8) ? 0u : 0x6000u});
                        break;
                    }
                    case 1: list.push_back(asid()); break;
                    case 2: list.push_back(modes() | (rnd(2) ? sr::EXL | (rnd(2) ? kUserMode : 0u) : 0u)); break;
                    case 3: list.push_back(target()); break;
                    case 4: list.push_back(0x80003000u + 0x100 * rnd(2)); break;
                    case 5: list.insert(list.end(), {target(), modes() | sr::EXL | kUserMode}); break;
                    default:
                        if (still) list.insert(list.end(), {0x80000000u + kFrames + 0xF00, 0});  // no code there
                        else list.insert(list.end(), {0x80000000u + kWindow + 0x1000 * rnd(8) + 0x100 * (calm ? routine : rnd(4)), add()});
                        break;
                }
            }
        }
        // The routines: plain; with an access that depends on the addressing
        // mode; going on into the kernel's; and entering user mode where it
        // stands, before an access only the kernel may make.
        std::vector<std::vector<u32>> routines;
        for (unsigned n = 0; n < 2 * 8 * 4 + 2; ++n) {
            std::vector<u32> r{add()};
            if (n % 4 == 1) r.push_back(LW(v1, 0x700, s5));
            if (n % 4 == 3) r.insert(r.end(), {MTC0(gp, cop0::Status), LW(v1, 0, s0)});
            mix(r);
            r.insert(r.end(), {JR(n % 4 == 2 ? t8 : ra), NOP});
            routines.push_back(std::move(r));
        }
        auto run = [&](Engine engine, bool reference = false) {
            Rig t(options);
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            auto put = [&](u64 at_, const std::vector<u32>& words) {
                for (const u32 w : words) t.w32(at_, w), at_ += 4;
            };
            put(0x1000, prog);
            put(kList, list);
            for (unsigned n = 0; n < routines.size(); ++n)
                put(n < 64 ? kFrames + 0x1000 * (n / 4) + 0x100 * (n % 4) : 0x3000 + 0x100 * (n - 64), routines[n]);
            for (unsigned f = 0; f < 16; ++f) t.w32(kFrames + 0x1000 * f + 0x700, f * 0x01234567u);
            for (const u64 vector : {0x000, 0x080, 0x180})
                t.load({ADDIU(k1, k1, 1), MFC0(k0, cop0::Cause), ANDI(k0, k0, 0x7C), ADDU(v0, v0, k0), MTC0(s7, cop0::Status),
                        MTC0(ra, cop0::EPC), ERET},
                       vector);
            t.cpu.gpr[s0] = 0xFFFFFFFF80000000ull + kList;
            t.cpu.gpr[s5] = 0x140000000ull;  // with 32-bit addressing, a mapped page's
            t.cpu.gpr[s7] = sr::EXL;
            t.cpu.gpr[gp] = kUserMode | (seed % 2 ? sr::UX : 0u);
            t.cpu.gpr[t8] = 0xFFFFFFFF80003100ull;
            for (unsigned slice = 0; slice < kCycles / kSlice; ++slice) {
                t.bus.map_ram(kWindow, kPage, t.ram.data() + kFrames + (slice % 2) * 0x8000);
                const u64 end = (slice + 1) * kSlice;
                if (reference) {
                    while (t.cpu.cycles() < end) t.bus.unmap(kSpare, kPage), t.cpu.step();
                } else {
                    t.cpu.run_until(end);
                }
            }
            return capture(t, kFrames, 0x10000);
        };
        const CpuState reference = run(Engine::Interpreter, true);
        faults += reference.gpr[k1];
        moved_on += reference.gpr[s0] & 0xFFFFFF;
        for (const Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
            if (run(engine) == reference) continue;
            CHECK_EQ(seed, 0u);  // report the failing seed and engine
            CHECK_EQ(static_cast<int>(engine), -1);
            return;
        }
    }
    CHECK(faults > 100 * seeds);
    CHECK(moved_on > (kList + 0x1000) * u64{seeds});
}
TEST(cpu_every_engine_keeps_random_address_spaces_apart) { check_random_address_spaces(1, 40, R4000::Options{}); }
TEST(cpu_every_engine_keeps_random_r10000_address_spaces_apart) {
    R4000::Options o;
    o.core = Core::R10000;
    o.prid = 0x0925;
    o.config = R4000::kR10000Config;
    check_random_address_spaces(1001, 40, o);
}

// Accesses through one base register, which translated code looks up as a
// group: the register is anywhere around the border of two pages whose memory
// lies apart, at times misaligned, or in a page that is missing or may not
// be written; entries change in the middle of a group; a register moves on,
// or is loaded, between two accesses.
static void check_random_access_groups(u32 first_seed, u32 seeds, u32 status) {
    constexpr u32 kList = 0x100000, kFrames = 0x200000, kCycles = 60000;
    u64 faults = 0, rounds = 0;
    for (u32 seed = first_seed; seed < first_seed + seeds; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        auto entry_lo = [&](u32 frame, u32 bits) { return (((kFrames >> 12) + frame) << 6) | (3u << 3) | bits | 1u; };
        // s0 and s1 come from a list, a new pair every round; v0 mixes what was read.
        std::vector<u32> prog{LW(s0, 0, s5), LW(s1, 4, s5), ADDIU(s5, s5, 8)};
        for (unsigned n = 0, ops = 10 + rnd(14); n < ops; ++n) {
            const unsigned base = rnd(3) ? s0 : s1;
            const u32 kind = rnd(26);
            auto at = [&](u32 size) { return static_cast<s32>(size * rnd(96 / size)) - 48 + (rnd(40) ? 0 : 1); };
            const unsigned opcode[] = {0x23, 0x23, 0x23, 0x37, 0x20, 0x24, 0x21, 0x25, 0x27, 0x2B, 0x2B, 0x2B, 0x3F, 0x28, 0x29};
            const u32 size[] = {4, 4, 4, 8, 1, 1, 2, 2, 4, 4, 4, 4, 8, 1, 2};
            if (kind < 15) {
                prog.push_back(I(opcode[kind], base, v1, at(size[kind])));
                if (kind < 9) prog.push_back(R(0x26, v0, v1, v0));
            } else if (kind < 18) {
                prog.push_back(ADDIU(base, base, 8 * (static_cast<s32>(rnd(9)) - 4)));
            } else if (kind < 20) {
                prog.push_back(I(0x19, base, base, 8 * (static_cast<s32>(rnd(9)) - 4)));  // DADDIU
            } else if (kind == 20) {
                prog.push_back(LW(s0, 4, s5));  // another base
            } else if (kind == 21) {
                prog.insert(prog.end(), {MTC0(rnd(2) ? a2 : a3, cop0::EntryLo1), TLBWI});  // the second page elsewhere, or gone
            } else {
                prog.push_back(ADDIU(v0, v0, static_cast<s32>(rnd(0x7000))));
            }
        }
        prog.push_back(BEQ(zero, zero, -static_cast<s32>(prog.size() + 1)));
        prog.push_back(rnd(2) ? NOP : SW(v0, 16, s1));
        std::vector<u32> list;
        const u32 often = rnd(4);  // how often near the border
        while (list.size() < 0x8000) list.push_back(0x00400000u + (rnd(4) < often ? 0xFC0 + 4 * rnd(32) : 0x40 + 8 * rnd(0x3E0)) + (rnd(50) ? 0 : 0x1000 + rnd(8)));
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            auto put = [&](u64 to, const std::vector<u32>& words) {
                for (const u32 w : words) t.w32(to, w), to += 4;
            };
            put(0x1000, prog);
            put(kList, list);
            for (u32 a = 0; a < 0x6000; a += 4) t.w32(kFrames + a, a * 0x01234567u);
            for (const u64 vector : {0x000, 0x080, 0x180})  // skip the access; the second page is there again
                t.load({ADDIU(k1, k1, 1), MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), MTC0(a0, cop0::EntryHi),
                        MTC0(a1, cop0::EntryLo0), MTC0(a2, cop0::EntryLo1), TLBWI, ERET},
                       vector);
            t.cpu.gpr[a0] = 0x00400000;
            t.cpu.gpr[a1] = entry_lo(0, 6);
            t.cpu.gpr[a2] = entry_lo(3, 6);
            t.cpu.gpr[a3] = entry_lo(5, seed % 3 == 0 ? 0 : seed % 3 == 1 ? 2 : 6);  // missing, read-only, another frame
            t.cpu.gpr[s5] = 0xFFFFFFFF80000000ull + kList;
            t.cpu.cp0_write(cop0::EntryHi, t.cpu.gpr[a0]);
            t.cpu.cp0_write(cop0::EntryLo0, t.cpu.gpr[a1]);
            t.cpu.cp0_write(cop0::EntryLo1, t.cpu.gpr[a2]);
            t.load({TLBWI});
            t.steps(1);
            t.cpu.cp0_write(cop0::Status, status);
            t.cpu.set_pc(0xFFFFFFFF80001000ull);
            t.cpu.run_until(kCycles);
            return capture(t, kFrames, 0x6000);
        };
        const CpuState reference = run(Engine::Interpreter);
        faults += reference.gpr[k1];
        rounds += ((reference.gpr[s5] & 0xFFFFFF) - kList) / 8;
        for (const Engine engine : {Engine::Blocks, Engine::Jit}) {
            if (run(engine) == reference) continue;
            CHECK_EQ(seed, 0u);  // report the failing seed and engine
            CHECK_EQ(static_cast<int>(engine), -1);
            return;
        }
    }
    CHECK(faults > 50 * seeds);
    CHECK(rounds > 300 * u64{seeds});
}
TEST(cpu_every_engine_matches_on_random_access_groups) { check_random_access_groups(1, 120, 0); }
TEST(cpu_every_engine_matches_on_random_access_groups_in_64_bit_addressing) { check_random_access_groups(1001, 120, sr::KX); }

// Stores through one base register, looked up as a group, into code that is
// translated by then: what they write is what runs next.
TEST(cpu_every_engine_notices_a_group_of_stores_into_translated_code) {
    constexpr u32 kLoop = 0x1000, kRoutine = 0x3000, kRounds = 3000;
    auto run = [&](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        auto put = [&](u32 to, const std::vector<u32>& words) {
            for (const u32 w : words) t.w32(to, w), to += 4;
        };
        // Every 64th round s0 leads to the routine, else to plain data; the
        // three words stored there are its additions, with new amounts.
        put(kLoop, {ANDI(t0, s2, 63), I(0x0B, t0, t0, 1), SUBU(t0, zero, t0), R(0x24, t0, s4, t0), ADDU(s0, s3, t0),
                    ADDIU(s5, s5, 1), ADDIU(s6, s6, 3), ADDIU(s7, s7, 5),
                    ANDI(t1, s5, 0xFFF), ANDI(t2, s6, 0xFFF), ANDI(t3, s7, 0xFFF),
                    R(0x25, t1, a0, t1), R(0x25, t2, a0, t2), R(0x25, t3, a0, t3),
                    SW(t1, 0, s0), SW(t2, 4, s0), SW(t3, 8, s0),
                    R(0x09, s1, 0, ra), ADDIU(s2, s2, 1),
                    BNE(s2, a1, -20), NOP, BEQ(zero, zero, -1), NOP});
        put(kRoutine, {ADDIU(v0, v0, 1), ADDIU(v0, v0, 1), ADDIU(v0, v0, 1), JR(ra), NOP});
        t.cpu.gpr[a0] = ADDIU(v0, v0, 0);
        t.cpu.gpr[a1] = kRounds;
        t.cpu.gpr[s1] = 0xFFFFFFFF80000000ull + kRoutine;
        t.cpu.gpr[s3] = 0xFFFFFFFF80000000ull + 0x200000;
        t.cpu.gpr[s4] = static_cast<u64>(static_cast<s64>(static_cast<s32>(kRoutine - 0x200000)));
        t.cpu.set_pc(0xFFFFFFFF80000000ull + kLoop);
        t.cpu.run_until(kRounds * 40);
        return capture(t, kRoutine, 0x20);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK_EQ(reference.gpr[s2], u64{kRounds});
    CHECK(reference.gpr[v0] > 3 * kRounds);  // not the amounts it began with
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
}

// One routine, called at two addresses until it is translated and both calls
// go straight to it, then rewritten: neither may still find the old one.
// (The addresses share no soft-TLB slot with the loop's.)
TEST(cpu_jit_rewritten_routine_is_new_at_every_address) {
    for (const Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        constexpr u32 kLo = (0x200u << 6) | (3u << 3) | 7;  // both pages of the pair: the frame at 0x200000
        t.load({
            LUI(t0, 0x4001), MTC0(t0, cop0::EntryHi), LUI(a0, kLo >> 16), ORI(a0, a0, kLo & 0xFFFF),
            MTC0(a0, cop0::EntryLo0), MTC0(a0, cop0::EntryLo1), MTC0(zero, cop0::Index), TLBWI,
            ORI(t1, t0, 0x1840), ORI(t0, t0, 0x840), ADDIU(s1, zero, 3),
            ADDIU(s2, zero, 100),  // three times: 100 calls to each, then other code
            R(0x09, t0, 0, ra), NOP,
            R(0x09, t1, 0, ra), NOP,
            ADDIU(s2, s2, -1), BNE(s2, zero, -6), NOP,
            SW(s4, 0, s3), ADDIU(s4, s4, 1), ADDIU(s1, s1, -1), BNE(s1, zero, -12), NOP,
            BEQ(zero, zero, -1), NOP,
        });
        t.load({ADDIU(v0, v0, 1), JR(ra), NOP}, 0x200840);
        t.cpu.gpr[s3] = 0xFFFFFFFF80200840ull;
        t.cpu.gpr[s4] = ADDIU(v0, v0, 0x101);
        t.cpu.run_until(20000);
        CHECK_EQ(t.cpu.gpr[s1], 0u);
        CHECK_EQ(t.cpu.gpr[v0], 200u * (1 + 0x101 + 0x102));
    }
}

// Code run straight from a device, which has no host page, then a jump to a
// misaligned address there: an address error in every engine.
TEST(cpu_jit_misaligned_jump_into_a_device_page_is_refused) {
    struct Returns final : Device {
        const char* name() const override { return "returns"; }
        bool read(u32 offset, unsigned, u64& value) override { return value = offset & 4 ? NOP : JR(ra), true; }
        bool write(u32, unsigned, u64) override { return true; }
    } dev;
    for (const Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.bus.map_device(0x1F000000, Bus::kPageSize, &dev);
        t.load({
            LUI(t0, 0xBF00), ORI(t1, t0, 2), ADDIU(s1, zero, 100),
            R(0x09, t0, 0, ra), ADDIU(v0, v0, 1),
            R(0x09, t1, 0, ra), ADDIU(v0, v0, 0x100),  // refused: on after the delay slot
            ADDIU(s1, s1, -1), BNE(s1, zero, -6), NOP,
            BEQ(zero, zero, -1), NOP,
        });
        t.load({MFC0(k0, cop0::BadVAddr), ADDU(k1, k1, k0), MTC0(ra, cop0::EPC), ERET}, 0x180);
        t.cpu.run_until(20000);
        CHECK_EQ(t.cpu.gpr[s1], 0u);
        CHECK_EQ(t.cpu.gpr[v0], 100u * 0x101);
        CHECK_EQ(t.cpu.gpr[k1], sext32(100u * 0xBF000002u));
    }
}

// The same moves in user mode, where each is refused.
TEST(cpu_jit_refuses_cp0_moves_in_user_mode) {
    for (const bool refused : {true, false}) {
        Rig t;
        use_engine(t, Engine::Jit);
        t.cpu.cp0_write(cop0::EntryHi, 0x10000);
        t.cpu.cp0_write(cop0::EntryLo0, (0x4u << 6) | (3u << 3) | 7u);
        t.cpu.cp0_write(cop0::EntryLo1, (0x5u << 6) | (3u << 3) | 7u);
        t.load({TLBWI});
        t.steps(1);
        t.load({MFC0(t0, cop0::PRId), ADDIU(t1, t1, 1), MTC0(t1, cop0::EntryLo0), BNE(t1, t2, -4), NOP, BEQ(zero, zero, -1), NOP}, 0x4000);
        t.load({MFC0(k0, cop0::EPC), ADDIU(k1, k1, 1), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), ERET}, 0x180);
        t.cpu.gpr[t2] = 100;
        t.cpu.cp0_write(cop0::Status, (2u << 3) | (refused ? 0 : sr::CU0));
        t.cpu.set_pc(0x10000);
        t.cpu.run_until(20000);
        CHECK_EQ(t.cpu.gpr[t1], 100u);
        CHECK_EQ(t.cpu.gpr[k1], refused ? 200u : 0u);
        CHECK_EQ(t.cpu.gpr[t0], refused ? 0u : t.cpu.cp0_read(cop0::PRId));
        CHECK_EQ(t.cpu.cp0_read(cop0::EntryLo0), refused ? (0x4u << 6) | (3u << 3) | 7u : 100u);
    }
}

// User mode allowed to make them, which gives that up in the middle of the
// block: the next one is refused, and the handler allows them again.
TEST(cpu_every_engine_refuses_cp0_moves_once_user_mode_gives_them_up) {
    for (const Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        Rig t;
        use_engine(t, engine);
        t.cpu.cp0_write(cop0::EntryHi, 0x10000);
        t.cpu.cp0_write(cop0::EntryLo0, (0x4u << 6) | (3u << 3) | 7u);
        t.cpu.cp0_write(cop0::EntryLo1, (0x5u << 6) | (3u << 3) | 7u);
        t.load({TLBWI});
        t.steps(1);
        t.load({MFC0(t0, cop0::PRId), MTC0(a0, cop0::Status), MFC0(t3, cop0::PRId), MFC0(t4, cop0::Count), ADDIU(t1, t1, 1),
                MTC0(t1, cop0::EntryLo0), MTC0(s0, cop0::EntryHi), BNE(t1, t2, -8), NOP, BEQ(zero, zero, -1), NOP},
               0x4000);
        t.load({MFC0(k0, cop0::EPC), ADDIU(k1, k1, 1), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), MTC0(a1, cop0::Status), ERET}, 0x180);
        const u32 user = 2u << 3;
        t.cpu.gpr[a0] = user;
        t.cpu.gpr[a1] = sext32(user | sr::CU0 | sr::EXL);
        t.cpu.gpr[s0] = 0x20000;
        t.cpu.gpr[t2] = 100;
        t.cpu.cp0_write(cop0::Status, user | sr::CU0);
        t.cpu.set_pc(0x10000);
        t.cpu.run_until(20000);
        CHECK_EQ(t.cpu.gpr[t1], 100u);
        CHECK_EQ(t.cpu.gpr[k1], 100u);  // t3's, each time round
        CHECK_EQ(t.cpu.gpr[t0], t.cpu.cp0_read(cop0::PRId));
        CHECK_EQ(t.cpu.gpr[t3], 0u);
        CHECK(t.cpu.gpr[t4] != 0);
        CHECK_EQ(t.cpu.cp0_read(cop0::EntryLo0), 100u);
        CHECK_EQ(t.cpu.cp0_read(cop0::EntryHi), 0x20000u);
    }
}

TEST(cpu_block_cache_and_jit_match_interpreter_on_random_mips4_programs) {
    check_random_programs(150, 600, 0x1000, true);
}

namespace {

// A random program of FPU operations: arithmetic, conversions, compares and
// branches on the condition, moves and loads/stores, on values mostly in a
// moderate range (sometimes special: zeros, infinities, NaNs, denormals),
// with the FPU enabled in either register mode.
std::vector<u32> random_fp_program(u32 seed, unsigned length, u64 base, bool mips4 = false) {
    u64 x = seed * 0x9E3779B97F4A7C15ull + 7;
    auto rnd = [&](u32 n) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        return static_cast<u32>(x % n);
    };
    auto dst = [&] {  // never s0 (the data pointer), s1 (the loop counter) or s2 (an index into the data)
        unsigned r;
        do r = rnd(32);
        while (r == s0 || r == s1 || r == s2);
        return r;
    };
    static constexpr unsigned kFuncs[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x0C, 0x0D, 0x0E, 0x0F,
                                          0x20, 0x21, 0x24, 0x25, 0x08, 0x09, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35,
                                          0x36, 0x37, 0x38, 0x3A, 0x3C, 0x3E, 0x3F};
    auto cop1 = [](unsigned fmt, unsigned ft, unsigned fs, unsigned fd, unsigned func) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    const unsigned main_fmt = 16 + (seed & 1);  // S or D
    std::vector<u32> prog{ADDIU(s1, zero, 12)};
    while (prog.size() + 5 < length) {
        const unsigned room = length - 5 - static_cast<unsigned>(prog.size());
        if (mips4 && rnd(4) == 0) {
            const unsigned fmt = rnd(6) ? main_fmt : 16 + rnd(2);
            switch (rnd(8)) {
                case 0: case 1: {  // LWXC1, LDXC1, SWXC1, SDXC1, PREFX through the index register
                    static constexpr unsigned kOps[] = {0x00, 0x01, 0x08, 0x09, 0x0F};
                    prog.push_back(ADDIU(s2, zero, static_cast<s32>(rnd(256) * 8 + (rnd(100) == 0 ? 4 : 0))));
                    prog.push_back((0x13u << 26) | (s0 << 21) | (s2 << 16) | (rnd(32) << 11) | (rnd(32) << 6) |
                                   kOps[rnd(std::size(kOps))]);
                    break;
                }
                case 2: case 3:  // MADD, MSUB, NMADD, NMSUB
                    prog.push_back((0x13u << 26) | (rnd(32) << 21) | (rnd(32) << 16) | (rnd(32) << 11) |
                                   (rnd(32) << 6) | (0x20 + 8 * rnd(4) + (fmt & 1)));
                    break;
                case 4:  // C.cond to any condition code
                    prog.push_back(cop1(fmt, rnd(32), rnd(32), rnd(8) << 2, 0x30 + rnd(16)));
                    break;
                case 5: {  // MOVF/MOVT.fmt, MOVZ/MOVN.fmt, RECIP, RSQRT
                    static constexpr unsigned kOps[] = {0x11, 0x12, 0x13, 0x15, 0x16};
                    prog.push_back(cop1(fmt, rnd(32), rnd(32), rnd(32), kOps[rnd(std::size(kOps))]));
                    break;
                }
                default:  // BC1 on any condition code
                    if (room < 12) break;
                    prog.push_back((0x11u << 26) | (0x08u << 21) | (rnd(8) << 18) | (rnd(4) << 16) | (1 + rnd(8)));
                    prog.push_back(cop1(main_fmt, rnd(32), rnd(32), rnd(32), rnd(8)));
                    break;
            }
            continue;
        }
        switch (rnd(10)) {
            case 0: case 1: case 2: case 3: {
                const unsigned fmt = rnd(6) ? main_fmt : 16 + rnd(2);
                prog.push_back(cop1(fmt, rnd(32), rnd(32), rnd(32), kFuncs[rnd(std::size(kFuncs))]));
                break;
            }
            case 4:  // CVT.S/D.W or .L
                prog.push_back(cop1(rnd(4) ? 20 : 21, 0, rnd(32), rnd(32), 0x20 + rnd(2)));
                break;
            case 5: {  // MFC1, DMFC1, CFC1, MTC1, DMTC1 (CTC1 rarely: it may set traps)
                static constexpr unsigned kMoves[] = {0x00, 0x01, 0x02, 0x04, 0x05, 0x00, 0x04};
                unsigned m = kMoves[rnd(std::size(kMoves))];
                if (rnd(40) == 0) m = 0x06;
                const unsigned rt = (m == 0x04 || m == 0x05 || m == 0x06) ? rnd(32) : dst();
                prog.push_back(cop1(m, rt, m == 0x02 || m == 0x06 ? (rnd(2) ? 31 : 0) : rnd(32), 0, 0));
                break;
            }
            case 6: {  // LWC1, LDC1, SWC1, SDC1 within the data area
                static constexpr unsigned kOps[] = {0x31, 0x35, 0x39, 0x3D};
                const unsigned op = kOps[rnd(4)];
                prog.push_back(I(op, s0, rnd(32), static_cast<s32>(rnd(128) * 8 + (rnd(100) == 0 ? 4 : 0))));
                break;
            }
            case 7: {  // BC1F, BC1T, BC1FL, BC1TL forwards; the delay slot is an FPU operation or a move
                if (room < 12) break;
                prog.push_back((0x11u << 26) | (0x08u << 21) | (rnd(4) << 16) | (1 + rnd(8)));
                prog.push_back(rnd(2) ? cop1(main_fmt, rnd(32), rnd(32), rnd(32), rnd(8))
                                      : I(0x09, rnd(32), dst(), static_cast<s32>(rnd(256))));
                break;
            }
            default: prog.push_back(I(0x09, rnd(32), dst(), static_cast<s32>(rnd(65536)) - 32768)); break;
        }
    }
    prog.push_back(ADDIU(s1, s1, -1));
    prog.push_back(BNE(s1, zero, 1 - static_cast<s32>(prog.size() + 1)));
    prog.push_back(NOP);
    prog.push_back(BEQ(zero, zero, -1));
    prog.push_back(NOP);
    (void)base;
    return prog;
}

}  // namespace

// The x86-64 recompiler checks FPU results with FMA where the host has it,
// else with the host's exception flags: both are run.
static R4000::Options r10000_cpu_options() {
    R4000::Options o;
    o.core = Core::R10000;
    o.prid = 0x0925;
    o.config = R4000::kR10000Config;
    return o;
}

// `first`: a third of the 300 seeds, so that these can run side by side
static void check_random_fpu_programs(u32 first, bool mips4 = false, bool r10k = false) {
    constexpr u64 kData = 0x10000, kBase = 0x1000;
    constexpr unsigned kLength = 400;
    for (u32 seed = first; seed < first + 100; ++seed) {
        const std::vector<u32> prog = random_fp_program(seed, kLength, kBase, mips4);
        auto run = [&](Engine engine) {
            Rig t(r10k ? r10000_cpu_options() : mips4 ? r5000_options() : R4000::Options{});
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            u64 x = seed;
            auto next = [&] {
                x = x * 6364136223846793005ull + 1442695040888963407ull;
                return x;
            };
            auto value = [&](bool dbl) -> u64 {  // mostly a moderate number, sometimes special
                const u64 r = next();
                switch ((r >> 58) & 63) {
                    case 0: return 0;
                    case 1: return dbl ? 0x7FF0000000000000ull : 0x7F800000u;     // infinity
                    case 2: return dbl ? 0x7FF8000000000001ull : 0x7FC00001u;     // NaN (signaling on MIPS)
                    case 3: return dbl ? 0x7FF0000000000001ull : 0x7F800001u;     // NaN (quiet on MIPS)
                    case 4: return dbl ? (r & 0x000FFFFFFFFFFFFFull) : (r & 0x007FFFFFu);  // denormal
                    case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12: {
                        // a small integer or a power of two: exact sums and products
                        const double v = (r & 1) ? static_cast<double>(1 + (r >> 8) % 16)
                                                 : std::ldexp(1.0, static_cast<int>((r >> 8) % 21) - 10);
                        const double sv = (r & 2) ? -v : v;
                        if (dbl) {
                            u64 bits;
                            std::memcpy(&bits, &sv, 8);
                            return bits;
                        }
                        const float f = static_cast<float>(sv);
                        u32 bits;
                        std::memcpy(&bits, &f, 4);
                        return bits;
                    }
                    default: {  // sign, exponent within 2^-20..2^20, random fraction
                        const u64 sign = (r >> 59) & 1, exp = (r >> 32) % 41;
                        if (dbl) return (sign << 63) | ((1003 + exp) << 52) | (r & 0x000FFFFFFFFFFFFFull);
                        return (sign << 31) | ((107 + exp) << 23) | (r & 0x007FFFFFu);
                    }
                }
            };
            const bool fr = (seed >> 1) & 1;
            for (unsigned i = 1; i < 32; ++i) t.cpu.gpr[i] = (i & 1) ? sext32(next() >> 17) : next();
            for (unsigned i = 0; i < 32; ++i)
                t.cpu.fpr[i] = (seed & 1) ? value(true) : (value(false) << 32) | value(false);
            t.cpu.gpr[s0] = 0xFFFFFFFF80000000ull + kData;
            t.cpu.gpr[s2] = 0;
            for (u64 a = 0; a < 0x800; a += 8) store_be<u64>(&t.ram[kData + a], value(seed & 1));
            // Mostly round to nearest without traps; sometimes another mode, FS, or a trap enabled.
            u32 fcsr = 0;
            if (seed % 5 == 0) fcsr |= 1 + seed / 5 % 3;
            if (seed % 7 == 0) fcsr |= 1u << 24;
            if (seed % 11 == 0) fcsr |= 0x80u << (seed / 11 % 5);
            t.cpu.fcr31 = fcsr;
            t.cpu.cp0_write(cop0::Status, sr::CU1 | (fr ? sr::FR : 0));
            u64 paddr = kBase;
            for (u32 w : prog) {
                t.w32(paddr, w);
                paddr += 4;
            }
            // Exceptions are counted (in the data area) and the faulting
            // instruction is skipped.
            t.load({MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), LUI(k1, 0x8001),
                    LW(k0, 0x7FC, k1), ADDIU(k0, k0, 1), SW(k0, 0x7FC, k1), ERET}, 0x180);
            t.cpu.set_pc(0xFFFFFFFF80000000ull + kBase);
            t.cpu.run_until(40 * kLength + 8000);
            return capture(t, kData, 0x800);
        };
        const CpuState reference = run(Engine::Interpreter);
        if (!(run(Engine::Blocks) == reference) || !(run(Engine::Jit) == reference)) {
            CHECK_EQ(seed, 0u);  // report the failing seed
            break;
        }
    }
}

// Each FPU operation the recompiler translates, on operands that give an
// exact and an inexact result, with FCR31 (Cause and the flags) read right
// after it: the same in every engine.
TEST(cpu_jit_fpu_cause_matches_interpreter) {
    auto cop1 = [](unsigned fmt, unsigned ft, unsigned fs, unsigned fd, unsigned func) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    auto cfc1 = [](unsigned rt) { return (0x11u << 26) | (0x02u << 21) | (rt << 16) | (31u << 11); };
    auto dbits = [](double v) {
        u64 b;
        std::memcpy(&b, &v, 8);
        return b;
    };
    auto fbits = [](float v) {
        u32 b;
        std::memcpy(&b, &v, 4);
        return u64{b};
    };
    // f0..f7: doubles 3, 4, 1/3, 2, 16777217, 2^-1000; f8..f13 singles 3, 4, 1/3, 2, 9
    const std::vector<u64> values = {dbits(3.0), dbits(4.0), dbits(1.0 / 3), dbits(2.0), dbits(16777217.0),
                                     dbits(std::ldexp(1.0, -1000)), dbits(2.5), dbits(0.1), fbits(3.0f),
                                     fbits(4.0f), fbits(1.0f / 3), fbits(2.0f), fbits(9.0f), fbits(0.1f),
                                     // f14..f19: products of long operands that are exact, or just not
                                     dbits(67108865.0), dbits(4503599761588225.0), dbits(134217729.0),
                                     fbits(2049.0f), fbits(4097.0f), fbits(4198401.0f)};
    std::vector<u32> body;
    s32 slot = 0;
    auto op = [&](u32 w) {  // the operation, then FCR31 to the next word of the data area
        body.push_back(w);
        body.push_back(cfc1(t0));
        body.push_back(SW(t0, slot, s0));
        slot += 4;
    };
    for (unsigned func : {0u, 1u, 2u, 3u}) {
        op(cop1(17, 1, 0, 20, func));   // 3 op 4: exact
        op(cop1(17, 2, 0, 20, func));   // 3 op 1/3
        op(cop1(16, 9, 8, 20, func));   // single 3 op 4
        op(cop1(16, 10, 8, 20, func));  // single 3 op 1/3
    }
    op(cop1(17, 0, 1, 20, 4));    // SQRT.D 4: exact
    op(cop1(17, 0, 3, 20, 4));    // SQRT.D 2: inexact
    op(cop1(16, 0, 9, 20, 4));    // SQRT.S 4
    op(cop1(16, 0, 11, 20, 4));   // SQRT.S 2
    op(cop1(17, 0, 0, 20, 0x20)); // CVT.S.D 3: exact
    op(cop1(17, 0, 4, 20, 0x20)); // CVT.S.D 16777217: inexact
    op(cop1(17, 0, 6, 20, 0x24)); // CVT.W.D 2.5: inexact (2)
    op(cop1(17, 0, 0, 20, 0x0D)); // TRUNC.W.D 3: exact
    op(cop1(16, 0, 13, 20, 0x0C)); // ROUND.W.S 0.1: inexact
    op(cop1(17, 0, 7, 20, 0x0D)); // TRUNC.W.D 0.1
    op(cop1(17, 14, 14, 20, 2));  // MUL.D (2^26 + 1)^2: exact
    op(cop1(17, 16, 14, 20, 2));  // MUL.D (2^26 + 1)(2^27 + 1): inexact by one
    op(cop1(17, 14, 15, 20, 3));  // DIV.D (2^26 + 1)^2 / (2^26 + 1): exact
    op(cop1(17, 16, 15, 20, 3));  // DIV.D by 2^27 + 1: inexact
    op(cop1(17, 0, 15, 20, 4));   // SQRT.D (2^26 + 1)^2: exact
    op(cop1(17, 0, 16, 20, 4));   // SQRT.D 2^27 + 1: inexact
    op(cop1(16, 18, 17, 20, 2));  // MUL.S 2049 * 4097: exact
    op(cop1(16, 18, 18, 20, 2));  // MUL.S 4097^2: inexact
    op(cop1(16, 17, 19, 20, 3));  // DIV.S 2049^2 / 2049: exact
    op(cop1(16, 0, 19, 20, 4));   // SQRT.S 2049^2: exact
    op(cop1(17, 0, 5, 20, 2));    // MUL.D tiny * 3: exact far down
    op(cop1(17, 5, 5, 20, 2));    // tiny * tiny: underflow
    std::vector<u32> prog = {ADDIU(s1, zero, 20)};
    const s32 loop = static_cast<s32>(prog.size());
    prog.insert(prog.end(), body.begin(), body.end());
    prog.push_back(ADDIU(s1, s1, -1));
    prog.push_back(BNE(s1, zero, loop - static_cast<s32>(prog.size()) - 1));
    prog.push_back(NOP);
    prog.push_back(BEQ(zero, zero, -1));
    prog.push_back(NOP);
    for (bool fma : {true, false}) {
        R4000::set_jit_fma(fma);
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            t.cpu.cp0_write(cop0::Status, sr::CU1 | sr::FR);
            t.cpu.fcr31 = 1u << 24;  // FS: tiny results flushed rather than trapped
            for (std::size_t i = 0; i < values.size(); ++i) t.cpu.fpr[i] = values[i];
            t.cpu.gpr[s0] = 0xFFFFFFFF80010000ull;
            u64 paddr = 0x1000;
            for (u32 w : prog) {
                t.w32(paddr, w);
                paddr += 4;
            }
            t.load({BEQ(zero, zero, -1), NOP}, 0x180);
            t.cpu.set_pc(0xFFFFFFFF80001000ull);
            t.cpu.run_until(20000);
            return capture(t, 0x10000, 0x100);
        };
        const CpuState reference = run(Engine::Interpreter);
        CHECK(run(Engine::Blocks) == reference);
        CHECK(run(Engine::Jit) == reference);
        CHECK_EQ(reference.cause, 0u);  // no exception
    }
    R4000::set_jit_fma(true);
}

// Rounding modes other than nearest, the integer conversions in every
// direction and width, RSQRT and the multiply-adds, and CFC1/CTC1: FCR31 and
// the result after each, in each rounding mode, the same in every engine.
TEST(cpu_jit_fpu_rounding_and_conversions_match_interpreter) {
    auto cop1 = [](unsigned fmt, unsigned ft, unsigned fs, unsigned fd, unsigned func) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    auto move = [](unsigned op, unsigned rt, unsigned fs) { return (0x11u << 26) | (op << 21) | (rt << 16) | (fs << 11); };
    auto dbits = [](double v) {
        u64 b;
        std::memcpy(&b, &v, 8);
        return b;
    };
    auto fbits = [](float v) {
        u32 b;
        std::memcpy(&b, &v, 4);
        return u64{b};
    };
    // f0..f5 doubles 3, 1/3, 2.5, -2.5, 2^40 + 0.5, 2; f6..f10 singles 3, 1/3, -2.5, 2, 1e10;
    // f11 the long 2^60 + 1, f12 the word 16777217
    const std::vector<u64> values = {dbits(3.0),  dbits(1.0 / 3), dbits(2.5),  dbits(-2.5),
                                     dbits(1099511627776.5), dbits(2.0), fbits(3.0f), fbits(1.0f / 3),
                                     fbits(-2.5f), fbits(2.0f), fbits(1e10f), (u64{1} << 60) + 1, 16777217};
    for (bool mips4 : {false, true}) {
        std::vector<u32> body;
        s32 slot = 0;
        auto op = [&](u32 w) {  // the operation, then FCR31 and the result to the data area
            body.push_back(w);
            body.push_back(move(0x02, t0, 31));  // CFC1
            body.push_back(SW(t0, slot, s0));
            body.push_back(move(0x01, t1, 20));  // DMFC1 f20
            body.push_back(SD(t1, slot + 8, s0));
            slot += 16;
        };
        for (unsigned func : {0u, 1u, 2u, 3u}) {
            op(cop1(17, 1, 0, 20, func));  // 3 op 1/3
            op(cop1(16, 7, 6, 20, func));  // single 3 op 1/3
        }
        op(cop1(17, 0, 5, 20, 4));     // SQRT.D 2
        op(cop1(16, 0, 9, 20, 4));     // SQRT.S 2
        op(cop1(17, 0, 1, 20, 0x20));  // CVT.S.D 1/3
        for (unsigned func : {0x08u, 0x09u, 0x0Au, 0x0Bu, 0x0Cu, 0x0Du, 0x0Eu, 0x0Fu, 0x24u, 0x25u}) {
            op(cop1(17, 0, 2, 20, func));  // 2.5
            op(cop1(17, 0, 3, 20, func));  // -2.5
            op(cop1(16, 0, 8, 20, func));  // single -2.5
        }
        op(cop1(17, 0, 4, 20, 0x25));  // CVT.L.D 2^40 + 0.5
        op(cop1(16, 0, 10, 20, 0x0B)); // FLOOR.L.S 1e10
        op(cop1(16, 0, 10, 20, 0x0C)); // ROUND.W.S 1e10: out of range
        op(cop1(21, 0, 11, 20, 0x21)); // CVT.D.L 2^60 + 1
        op(cop1(21, 0, 11, 20, 0x20)); // CVT.S.L
        op(cop1(20, 0, 12, 20, 0x20)); // CVT.S.W 16777217
        op(cop1(20, 0, 12, 20, 0x21)); // CVT.D.W
        op(move(0x02, t2, 0));         // CFC1 FIR
        if (mips4) {
            op(cop1(17, 0, 0, 20, 0x16));  // RSQRT.D 3
            op(cop1(16, 0, 6, 20, 0x16));  // RSQRT.S 3
            op(cop1(17, 0, 1, 20, 0x15));  // RECIP.D 1/3
            for (unsigned f : {0x21u, 0x29u, 0x31u, 0x39u})  // MADD, MSUB, NMADD, NMSUB.D: f1 * f0 +- f2
                op((0x13u << 26) | (2u << 21) | (0u << 16) | (1u << 11) | (20u << 6) | f);
            op((0x13u << 26) | (8u << 21) | (6u << 16) | (7u << 11) | (20u << 6) | 0x20);  // MADD.S
        }
        // CTC1: the next rounding mode, then back (Cause clear, so no trap).
        body.push_back(move(0x02, t0, 31));
        body.push_back(ADDIU(t1, t0, 1));
        body.push_back(move(0x06, t1, 31));
        body.push_back(move(0x02, t2, 31));
        body.push_back(SW(t2, slot, s0));
        body.push_back(move(0x06, t0, 31));
        std::vector<u32> prog = {ADDIU(s1, zero, 20)};
        const s32 loop = static_cast<s32>(prog.size());
        prog.insert(prog.end(), body.begin(), body.end());
        prog.push_back(ADDIU(s1, s1, -1));
        prog.push_back(BNE(s1, zero, loop - static_cast<s32>(prog.size()) - 1));
        prog.push_back(NOP);
        prog.push_back(BEQ(zero, zero, -1));
        prog.push_back(NOP);
        for (bool fma : {true, false}) {
            R4000::set_jit_fma(fma);
            for (u32 rm = 0; rm < 4; ++rm) {
                auto run = [&](Engine engine) {
                    Rig t(mips4 ? r5000_options() : R4000::Options{});
                    use_engine(t, engine);
                    t.cpu.set_idle_skip(false);
                    t.cpu.cp0_write(cop0::Status, sr::CU1 | sr::FR);
                    t.cpu.fcr31 = rm | (1u << 24);  // FS: tiny results flushed rather than trapped
                    for (std::size_t i = 0; i < values.size(); ++i) t.cpu.fpr[i] = values[i];
                    t.cpu.gpr[s0] = 0xFFFFFFFF80010000ull;
                    u64 paddr = 0x1000;
                    for (u32 w : prog) {
                        t.w32(paddr, w);
                        paddr += 4;
                    }
                    // Exceptions (out-of-range conversions) are counted and skipped.
                    t.load({MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), LUI(k1, 0x8001),
                            LW(k0, 0xFFC, k1), ADDIU(k0, k0, 1), SW(k0, 0xFFC, k1), ERET},
                           0x180);
                    t.cpu.set_pc(0xFFFFFFFF80001000ull);
                    t.cpu.run_until(60000);
                    return capture(t, 0x10000, 0x1000);
                };
                const CpuState reference = run(Engine::Interpreter);
                CHECK(run(Engine::Blocks) == reference);
                CHECK(run(Engine::Jit) == reference);
            }
        }
        R4000::set_jit_fma(true);
    }
}

// What translated code keeps of the FPU between operations: which registers
// need no check again, with 32-bit register pairs that doubles overlap, and
// the operation whose Cause.I is still to be worked out.
TEST(cpu_jit_fpu_state_between_operations_matches_interpreter) {
    auto cop1 = [](u32 fmt, u32 ft, u32 fs, u32 fd, u32 func) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    auto run = [](Engine engine, const std::vector<u32>& body, const std::vector<u64>& values, bool fr) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.cpu.cp0_write(cop0::Status, sr::CU1 | (fr ? sr::FR : 0));
        for (std::size_t i = 0; i < values.size(); ++i) t.cpu.fpr[i] = values[i];
        t.cpu.gpr[s0] = 0xFFFFFFFF80010000ull;
        std::vector<u32> prog = {ADDIU(s1, zero, 20)};
        prog.insert(prog.end(), body.begin(), body.end());
        prog.push_back(ADDIU(s1, s1, -1));
        prog.push_back(BNE(s1, zero, 1 - static_cast<s32>(prog.size()) - 1));
        prog.push_back(NOP);
        prog.push_back(BEQ(zero, zero, -1));
        prog.push_back(NOP);
        u64 paddr = 0x1000;
        for (u32 w : prog) {
            t.w32(paddr, w);
            paddr += 4;
        }
        // Exceptions are counted, and the instruction skipped.
        t.load({MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), LUI(k1, 0x8001), LW(k0, 0xFFC, k1),
                ADDIU(k0, k0, 1), SW(k0, 0xFFC, k1), ERET},
               0x180);
        t.cpu.set_pc(0xFFFFFFFF80001000ull);
        t.cpu.run_until(20000);
        return capture(t, 0x10000, 0x1000);
    };
    constexpr u32 kOne = 0x3F800000u, kTiny = 0x00100001u;  // as a single, a denormal
    // f2/f3 as singles (1.0 both), used, then a double over them whose
    // halves are denormal singles, then used again.
    std::vector<u64> regs(32, u64{kOne} << 32 | kOne);
    regs[4] = u64{kTiny} << 32 | kTiny;
    for (unsigned half : {2u, 3u}) {
        const std::vector<u32> body = {
            cop1(16, 8, 9, 2, 0), cop1(16, 8, 9, 3, 0),  // ADD.S f2, f3: checked
            cop1(17, 0, 4, 2, 6),                        // MOV.D f2, f4
            cop1(16, 8, half, 10, 0),                    // ADD.S f10, half, f8: an unimplemented operation
            SW(s1, 0, s0)};
        const CpuState reference = run(Engine::Interpreter, body, regs, false);
        CHECK(run(Engine::Blocks, body, regs, false) == reference);
        CHECK(run(Engine::Jit, body, regs, false) == reference);
    }
    // Each operation after each other, on operands that make it exact or
    // not, then FCR31.
    auto bits = [](float f) {
        u32 b;
        std::memcpy(&b, &f, 4);
        return u64{b};
    };
    std::vector<u64> v(32, bits(1.0f));
    v[1] = bits(3.0f), v[2] = bits(1.0f / 3.0f), v[3] = bits(1.5f), v[4] = bits(4.0f);
    std::vector<u32> body = {cop1(16, 1, 2, 20, 3)};  // DIV.S: the sticky flag set
    s32 slot = 0;
    for (unsigned first : {0u, 1u, 2u, 3u, 4u})
        for (unsigned second : {0u, 1u, 2u, 3u, 4u})
            for (unsigned fs : {2u, 3u, 4u}) {
                body.push_back(cop1(16, first == 4 ? 0 : 1, 2, 21, first));
                body.push_back(cop1(16, second == 4 ? 0 : 1, fs, 22, second));
                body.push_back(cop1(0x02, t0, 31, 0, 0));  // CFC1
                body.push_back(SW(t0, slot, s0));
                slot += 4;
            }
    for (bool fma : {true, false}) {
        R4000::set_jit_fma(fma);
        const CpuState reference = run(Engine::Interpreter, body, v, true);
        CHECK(run(Engine::Blocks, body, v, true) == reference);
        CHECK(run(Engine::Jit, body, v, true) == reference);
    }
    R4000::set_jit_fma(true);
}

// Results at both ends of the range, found with TestFloat's operands: exact
// ones just below the largest number are not inexact, and a double that only
// rounds up to the smallest single is still a tiny one (left to software).
TEST(cpu_jit_fpu_results_at_the_limits_of_the_range) {
    constexpr u32 kE = 1u << 17, kI = 1u << 12 | 1u << 2;
    struct Case {
        u32 fmt, func;
        u64 a, b;
        u32 want;  // FCR31
    };
    auto cop1 = [](u32 fmt, u32 ft, u32 fs, u32 fd, u32 func) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    const Case cases[] = {
        {16, 3, 0x7F7FFFFE, 0x4BFFFFFE, 0},                                  // DIV.S, exact
        {17, 3, 0x7FEFFFFFFFFFFFFEull, 0x434FFFFFFFFFFFFEull, 0},            // DIV.D, exact
        {16, 2, 0x5FFFFFFF, 0x5F000000, 0},                                  // MUL.S, exact
        {16, 4, 0x7F7FFFFF, 0, kI},                                          // SQRT.S, inexact
        {17, 0x20, 0xB80FFFFFEFFFFBFEull, 0, kE},                            // CVT.S.D, tiny
        {17, 0x20, 0x3810000000000000ull, 0, 0},                             // CVT.S.D, the smallest normal one
    };
    for (const Case& c : cases)
        for (Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit})
            for (bool fma : {true, false}) {
                R4000::set_jit_fma(fma);
                Rig t;
                use_engine(t, engine);
                t.cpu.set_idle_skip(false);
                t.cpu.cp0_write(cop0::Status, sr::CU1 | sr::FR);
                t.cpu.fpr[2] = c.a, t.cpu.fpr[4] = c.b;
                t.load({MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), ERET}, 0x180);
                t.load({ADDIU(s1, zero, 100), cop1(6, zero, 31, 0, 0), cop1(c.fmt, c.func < 4 ? 4 : 0, 2, 6, c.func),
                        cop1(2, t0, 31, 0, 0), ADDIU(s1, s1, -1), BNE(s1, zero, -5), NOP, BEQ(zero, zero, -1), NOP});
                t.cpu.run_until(20000);
                CHECK_EQ(t.cpu.gpr[s1], 0u);
                CHECK_EQ(t.cpu.gpr[t0], c.want);
            }
    R4000::set_jit_fma(true);
}

static void check_random_fpu_programs_both_ways(u32 first, bool mips4) {
    check_random_fpu_programs(first, mips4);
    R4000::set_jit_fma(false);
    check_random_fpu_programs(first, mips4);
    R4000::set_jit_fma(true);
}

TEST(cpu_block_cache_and_jit_match_interpreter_on_random_fpu_programs_1) { check_random_fpu_programs_both_ways(1, false); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_fpu_programs_2) { check_random_fpu_programs_both_ways(101, false); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_fpu_programs_3) { check_random_fpu_programs_both_ways(201, false); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_mips4_fpu_programs_1) { check_random_fpu_programs_both_ways(1, true); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_mips4_fpu_programs_2) { check_random_fpu_programs_both_ways(101, true); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_mips4_fpu_programs_3) { check_random_fpu_programs_both_ways(201, true); }

TEST(cpu_block_cache_and_jit_match_interpreter_on_random_r10000_fpu_programs_1) { check_random_fpu_programs(1, true, true); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_r10000_fpu_programs_2) { check_random_fpu_programs(101, true, true); }
TEST(cpu_block_cache_and_jit_match_interpreter_on_random_r10000_fpu_programs_3) { check_random_fpu_programs(201, true, true); }

// On the R10000 a 32-bit write clears a register's upper half. A loop's
// translation holds the registers it writes and stores them all on its way
// out, also those this run through it never wrote: a double in a register
// that is a single only on a path not taken has to survive that.
TEST(cpu_jit_r10000_double_survives_a_loop_that_writes_a_single_elsewhere) {
    for (const Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        Rig t(r10000_cpu_options());
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.cpu.cp0_write(cop0::Status, sr::CU1 | sr::FR | sr::KX);
        for (unsigned i = 0; i < 32; ++i) t.cpu.fpr[i] = 0x3FF0123456789ABCull + i;
        t.load({
            ADDIU(s1, zero, 1000),
            BEQ(t0, zero, 4), NOP,                              // always: past the singles
            0x44892000, 0x46042100, 0x46042100,                 // mtc1 t1, $f4; add.s $f4, $f4, $f4, twice
            ADDIU(s1, s1, -1), BNE(s1, zero, -7), NOP,
            BEQ(zero, zero, -1), NOP,
        });
        t.cpu.run_until(20000);
        CHECK_EQ(t.cpu.gpr[s1], 0u);
        for (unsigned i = 0; i < 32; ++i) CHECK_EQ(t.cpu.fpr[i], 0x3FF0123456789ABCull + i);
    }
}

// Each MIPS IV instruction the recompiler translates, both ways where it has
// two outcomes, in a hot loop that stores what it did: the same in every
// engine, with and without FMA.
TEST(cpu_jit_mips4_operations_match_interpreter) {
    auto cop1 = [](unsigned fmt, unsigned ft, unsigned fs, unsigned fd, unsigned func) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    auto cop1x = [](unsigned func, unsigned fr, unsigned ft, unsigned fs, unsigned fd) {
        return (0x13u << 26) | (fr << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    auto movci = [](unsigned rd, unsigned rs, unsigned cc, unsigned tf) {
        return (rs << 21) | (cc << 18) | (tf << 16) | (rd << 11) | 0x01u;
    };
    auto bc1 = [](unsigned cc, unsigned nd, unsigned tf, s32 off) {
        return (0x11u << 26) | (0x08u << 21) | (cc << 18) | (nd << 17) | (tf << 16) | (static_cast<u32>(off) & 0xFFFF);
    };
    auto cfc1 = [](unsigned rt) { return (0x11u << 26) | (0x02u << 21) | (rt << 16) | (31u << 11); };
    auto dbits = [](double v) {
        u64 b;
        std::memcpy(&b, &v, 8);
        return b;
    };
    auto fbits = [](float v) {
        u32 b;
        std::memcpy(&b, &v, 4);
        return u64{b};
    };
    std::vector<u32> body;
    s32 slot = 0;
    auto sw = [&](unsigned r) { body.push_back(SW(r, slot, s0)), slot += 4; };
    auto sd1 = [&](unsigned f) {
        slot = (slot + 7) & ~7;
        body.push_back(I(0x3D, s0, f, slot)), slot += 8;
    };
    for (unsigned f : {0x0Au, 0x0Bu})  // MOVZ, MOVN: on a zero and a nonzero rt
        for (unsigned rt : {t0, t1}) {
            body.push_back(ADDIU(a0, zero, 7));
            body.push_back(R(f, t2, rt, a0));
            sw(a0);
        }
    body.push_back(cop1(17, 2, 0, 3 << 2, 0x3C));  // C.LT.D f0 < f2 -> FCC3 set
    body.push_back(cop1(17, 2, 0, 5 << 2, 0x32));  // C.EQ.D -> FCC5 clear
    body.push_back(cop1(17, 2, 0, 0, 0x3C));       // C.LT.D -> FCC0 set
    body.push_back(cfc1(t4));
    sw(t4);
    for (unsigned cc : {0u, 3u, 5u})
        for (unsigned tf : {0u, 1u}) {
            body.push_back(ADDIU(a0, zero, 7));
            body.push_back(movci(a0, t2, cc, tf));
            sw(a0);
        }
    for (unsigned cc : {3u, 5u})
        for (unsigned tf : {0u, 1u})
            for (unsigned nd : {0u, 1u}) {
                body.push_back(ADDIU(a1, zero, 1));
                body.push_back(bc1(cc, nd, tf, 2));
                body.push_back(ADDIU(a1, a1, 2));  // delay slot
                body.push_back(ADDIU(a1, a1, 4));  // skipped if taken
                sw(a1);
            }
    for (unsigned cc : {3u, 5u})
        for (unsigned tf : {0u, 1u}) {
            body.push_back(cop1(17, 0, 4, 20, 0x06));                // MOV.D f20, f4
            body.push_back(cop1(17, (cc << 2) | tf, 2, 20, 0x11));   // MOVF/MOVT.D f20, f2
            sd1(20);
            body.push_back(cop1(16, 0, 13, 21, 0x06));               // MOV.S f21, f13
            body.push_back(cop1(16, (cc << 2) | tf, 12, 21, 0x11));  // MOVF/MOVT.S f21, f12
            sd1(21);
        }
    for (unsigned f : {0x12u, 0x13u})
        for (unsigned rt : {t0, t1}) {
            body.push_back(cop1(17, 0, 4, 20, 0x06));
            body.push_back(cop1(17, rt, 2, 20, f));  // MOVZ/MOVN.D f20, f2, rt
            sd1(20);
        }
    for (unsigned func : {0x21u, 0x29u, 0x31u, 0x39u}) {  // MADD/MSUB/NMADD/NMSUB.D: inexact and exact
        body.push_back(cop1x(func, 10, 8, 6, 22));
        sd1(22);
        body.push_back(cfc1(t4));
        sw(t4);
        body.push_back(cop1x(func, 0, 2, 0, 22));
        sd1(22);
        body.push_back(cfc1(t4));
        sw(t4);
    }
    for (unsigned func : {0x20u, 0x28u, 0x30u, 0x38u}) {  // .S
        body.push_back(cop1x(func, 12, 13, 14, 23));
        sd1(23);
        body.push_back(cfc1(t4));
        sw(t4);
    }
    for (unsigned fs : {2u, 4u}) {  // RECIP.D of 4 (exact) and 1/3
        body.push_back(cop1(17, 0, fs, 24, 0x15));
        sd1(24);
        body.push_back(cfc1(t4));
        sw(t4);
    }
    body.push_back(cop1(16, 0, 12, 25, 0x15));  // RECIP.S of 3
    sd1(25);
    body.push_back(cop1x(0x01, s0, t5, 0, 26));  // LDXC1 f26, t5(s0)
    body.push_back(cop1x(0x00, s0, t6, 0, 27));  // LWXC1 f27, t6(s0)
    body.push_back(cop1x(0x09, s0, t6, 2, 0));   // SDXC1 f2, t6(s0)
    body.push_back(cop1x(0x08, s0, t5, 12, 0));  // SWXC1 f12, t5(s0)
    body.push_back(cop1x(0x0F, s0, t5, 0, 0));   // PREFX
    body.push_back(I(0x33, s0, 0, 0x40));        // PREF
    sd1(26);
    sd1(27);
    std::vector<u32> prog = {ADDIU(s1, zero, 20)};
    const s32 loop = static_cast<s32>(prog.size());
    prog.insert(prog.end(), body.begin(), body.end());
    prog.push_back(ADDIU(s1, s1, -1));
    prog.push_back(BNE(s1, zero, loop - static_cast<s32>(prog.size()) - 1));
    prog.push_back(NOP);
    prog.push_back(BEQ(zero, zero, -1));
    prog.push_back(NOP);
    CHECK(slot + 0x200 < 0x800);
    for (bool fma : {true, false}) {
        R4000::set_jit_fma(fma);
        auto run = [&](Engine engine) {
            Rig t(r5000_options());
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            t.cpu.cp0_write(cop0::Status, sr::CU1 | sr::FR);
            const double third = 1.0 / 3;
            const u64 values[] = {dbits(3.0), 0, dbits(4.0), 0, dbits(third), 0, dbits(1.0 + std::ldexp(1.0, -30)), 0,
                                  dbits(1.0 - std::ldexp(1.0, -30)), 0, dbits(-1.0), 0, fbits(3.0f), fbits(0.1f),
                                  fbits(5.0f)};
            for (std::size_t i = 0; i < std::size(values); ++i) t.cpu.fpr[i] = values[i];
            t.cpu.gpr[s0] = 0xFFFFFFFF80010000ull;
            t.cpu.gpr[t0] = 0, t.cpu.gpr[t1] = 5, t.cpu.gpr[t2] = 0x1234, t.cpu.gpr[t5] = 0x700, t.cpu.gpr[t6] = 0x708;
            store_be<u64>(&t.ram[0x10700], dbits(2.5));
            store_be<u64>(&t.ram[0x10708], fbits(1.5f) << 32);
            u64 paddr = 0x1000;
            for (u32 w : prog) {
                t.w32(paddr, w);
                paddr += 4;
            }
            t.load({BEQ(zero, zero, -1), NOP}, 0x180);
            t.cpu.set_pc(0xFFFFFFFF80001000ull);
            t.cpu.run_until(60000);
            return capture(t, 0x10000, 0x800);
        };
        const CpuState reference = run(Engine::Interpreter);
        CHECK_EQ(reference.cause, 0u);  // no exception
        CHECK(run(Engine::Blocks) == reference);
        CHECK(run(Engine::Jit) == reference);
    }
    R4000::set_jit_fma(true);
}

// A translation of MIPS IV code made in kernel mode runs again for the same
// memory in user mode: reserved without Status.XX, allowed with it.
TEST(cpu_jit_mips4_reserved_in_user_mode_without_xx) {
    for (bool xx : {false, true})
        for (Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
            Rig t(r5000_options());
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            t.load({NOP, R(0x0B, t0, t0, t1), ADDIU(t2, t2, -1), BNE(t2, zero, -3), NOP, SYSCALL}, 0x10000);
            t.load({BEQ(zero, zero, -1), NOP}, 0x180);
            t.cpu.gpr[t0] = 9;
            t.cpu.gpr[t2] = 20;
            t.cpu.set_pc(0xFFFFFFFF80010000ull);
            t.cpu.run_until(2000);
            CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Sys));
            CHECK_EQ(t.cpu.gpr[t1], 9u);
            t.cpu.cp0_write(cop0::Index, 0);
            t.cpu.cp0_write(cop0::EntryHi, 0x00010000);
            t.cpu.cp0_write(cop0::EntryLo0, (0x10u << 6) | (3u << 3) | 7u);
            t.cpu.cp0_write(cop0::EntryLo1, 1);
            t.cpu.cp0_write(cop0::EPC, 0x10000);
            t.cpu.cp0_write(cop0::Status, sr::KSU_USER | sr::EXL | (xx ? sr::XX : 0));
            t.load({TLBWI, ERET}, 0x2000);
            t.cpu.set_pc(0xFFFFFFFF80002000ull);
            t.cpu.gpr[t1] = 0;
            t.cpu.gpr[t2] = 5;
            t.cpu.run_until(4000);
            CHECK_EQ(t.exc_code(), static_cast<unsigned>(xx ? Exc::Sys : Exc::RI));
            CHECK_EQ(t.cpu.gpr[t1], xx ? 9u : 0u);
        }
}

// Trap instructions in translated code: not taken while the loop is hot,
// then taken (Tr, with EPC at the trap) in every engine.
TEST(cpu_jit_trap_instructions_trap) {
    const u32 teq = R(0x34, t2, t3, 0);
    const u32 tlti = I(0x01, t2, 0x0A, 3);
    for (u32 trap : {teq, tlti}) {
        for (Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            t.load({NOP, ADDIU(t2, t2, -1), trap, BNE(t2, zero, -3), NOP, SYSCALL}, 0x1000);
            t.load({BEQ(zero, zero, -1), NOP}, 0x180);
            t.cpu.gpr[t2] = 30;
            t.cpu.gpr[t3] = 2;
            t.cpu.set_pc(0xFFFFFFFF80001000ull);
            t.cpu.run_until(4000);
            CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Tr));
            CHECK_EQ(t.cpu.cp0_read(cop0::EPC), 0xFFFFFFFF80001008ull);
            CHECK_EQ(t.cpu.gpr[t2], 2u);
        }
    }
}

// A translation made in kernel mode runs again for the same memory in user
// mode with 32-bit addressing, where its 64-bit operation is reserved.
TEST(cpu_jit_64bit_operation_reserved_in_user_mode) {
    for (Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        // The loop starts one instruction in: the first instruction on a page
        // newly in the soft TLB is interpreted.
        t.load({NOP, DADDU(t1, t0, t0), ADDIU(t2, t2, -1), BNE(t2, zero, -3), NOP, SYSCALL}, 0x10000);
        t.load({BEQ(zero, zero, -1), NOP}, 0x180);
        t.cpu.gpr[t0] = 0x0000000100000001ull;
        t.cpu.gpr[t2] = 20;
        t.cpu.set_pc(0xFFFFFFFF80010000ull);
        t.cpu.run_until(2000);
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::Sys));
        CHECK_EQ(t.cpu.gpr[t1], 0x0000000200000002ull);
        // Global, valid, dirty mapping of user VA 0x10000 -> PA 0x10000.
        t.cpu.cp0_write(cop0::Index, 0);
        t.cpu.cp0_write(cop0::EntryHi, 0x00010000);
        t.cpu.cp0_write(cop0::EntryLo0, (0x10u << 6) | (3u << 3) | 7u);
        t.cpu.cp0_write(cop0::EntryLo1, 1);
        t.cpu.cp0_write(cop0::EPC, 0x10000);
        t.cpu.cp0_write(cop0::Status, sr::KSU_USER | sr::EXL);
        t.load({TLBWI, ERET}, 0x2000);
        t.cpu.set_pc(0xFFFFFFFF80002000ull);
        t.cpu.gpr[t1] = 0;
        t.cpu.gpr[t2] = 5;
        t.cpu.run_until(4000);
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::RI));
        CHECK_EQ(t.cpu.cp0_read(cop0::EPC), 0x10004ull);
        CHECK_EQ(t.cpu.gpr[t1], 0u);
    }
}

TEST(cpu_linked_blocks_and_jit_match_interpreter_with_timer_interrupts) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        // Main loop: re-arm Compare every 8 iterations; t3 counts interrupts.
        t.load({
            ADDIU(t2, zero, 3000),
            ADDIU(t0, t0, 1),                       // 1004: loop
            ANDI(t1, t0, 7),
            BNE(t1, zero, 4), NOP,
            MFC0(t4, cop0::Count), ADDIU(t4, t4, 37), MTC0(t4, cop0::Compare), NOP,
            BNE(t0, t2, -9), NOP,                    // 1024 -> 1004
            BEQ(zero, zero, -1), NOP,
        });
        t.load({ADDIU(t3, t3, 1), MFC0(k0, cop0::Count), ADDIU(k0, k0, 500), MTC0(k0, cop0::Compare), ERET}, 0x180);
        t.cpu.cp0_write(cop0::Compare, 100);
        t.cpu.cp0_write(cop0::Status, sr::IE | (0x80u << 8));
        t.cpu.run_until(40000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK(reference.gpr[t3] > 10u);
    CHECK_EQ(reference.gpr[t0], 3000u);
}

TEST(cpu_jit_drops_translated_code_when_it_is_overwritten) {
    for (Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        // A hot loop adds t4 to t2; after 50 passes it patches its own add
        // into "addiu t2, t2, 100" and keeps going until t0 reaches 80.
        t.cpu.gpr[t5] = ADDIU(t2, t2, 100);
        t.cpu.gpr[t6] = 0xFFFFFFFF80001008ull;
        t.cpu.gpr[t4] = 1;
        t.load({
            ADDIU(t1, zero, 50), ADDIU(t3, zero, 80),
            ADDU(t2, t2, t4),          // 1008: patched
            ADDIU(t0, t0, 1),
            BNE(t0, t1, 2), NOP,       // 1010
            SW(t5, 0, t6), NOP,        // 1018: once, at t0 == 50
            BNE(t0, t3, -7), NOP,      // 1020 -> 1008
            BEQ(zero, zero, -1), NOP,
        });
        t.cpu.run_until(5000);
        CHECK_EQ(t.cpu.gpr[t0], 80u);
        CHECK_EQ(t.cpu.gpr[t2], 50u + 30u * 100u);
    }
}

TEST(cpu_jit_self_loop_takes_interrupts_where_the_interpreter_does) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.load({
            ADDIU(t1, zero, 5000),
            ADDIU(t0, t0, 1),     // 1004: a block that branches to itself
            ADDU(t2, t2, t0),
            BNE(t0, t1, -3), NOP,
            BEQ(zero, zero, -1), NOP,
        });
        t.load({ADDIU(t3, t3, 1), MFC0(k0, cop0::Count), ADDIU(k0, k0, 150), MTC0(k0, cop0::Compare), ERET}, 0x180);
        t.cpu.cp0_write(cop0::Compare, 77);
        t.cpu.cp0_write(cop0::Status, sr::IE | (0x80u << 8));
        t.cpu.run_until(30000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK(reference.gpr[t3] > 20u);
    CHECK_EQ(reference.gpr[t0], 5000u);
}

// A self-looping block whose loads and stores keep missing the soft-TLB
// (two data pages 4 MiB apart share its slots) and which calls a handler
// mid-way: registers held in host registers must survive both.
TEST(cpu_jit_keeps_registers_across_soft_tlb_refills_and_handler_calls) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.cpu.gpr[s0] = 0xFFFFFFFF80010000ull;
        t.cpu.gpr[s3] = 0xFFFFFFFF80410000ull;
        t.cpu.gpr[t4] = 300;
        t.cpu.gpr[t6] = 7;
        t.w32(0x10000, 5);
        t.load({
            ADDU(t2, t2, t6),       // 1000: loop
            ADDU(t7, t7, t6),
            LW(t1, 0, s0),
            ADDU(t2, t2, t1),
            R(0x2D, t5, t0, t5),    // daddu t5, t5, t0 (a handler)
            ADDIU(t0, t0, 1),
            SW(t0, 0, s3),
            LW(t3, 0, s3),
            ADDU(t2, t2, t3),
            BNE(t0, t4, -10), NOP,  // -> 1000
            BEQ(zero, zero, -1), NOP,
        });
        t.cpu.run_until(10000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK_EQ(reference.gpr[t0], 300u);
    CHECK_EQ(reference.gpr[t7], 2100u);
    CHECK_EQ(reference.gpr[t2], 300u * (7 + 5) + 300u * 301u / 2);
}

// A branch the translation leaves to its handler (BGEZAL) sets the
// delay-slot state that an inline delay slot after it must clear.
TEST(cpu_jit_delay_slot_after_a_branch_run_by_its_handler) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.cpu.gpr[t4] = 100000;
        t.cpu.gpr[t5] = 200;
        t.load({
            ADDIU(t0, t0, 1),           // 1000: loop
            I(0x01, zero, 0x11, 3),     // 1004: bgezal zero, 1014
            ADDIU(t1, t1, 2),           // 1008: delay slot
            BNE(t0, t4, -4), NOP,       // 100c: -> 1000
            R(0x34, t0, t5, 0),         // 1014: the subroutine: teq t0, t5 (traps on pass 200)
            JR(ra), NOP,                // back to 100c
        });
        t.load({BEQ(zero, zero, -1), NOP}, 0x180);
        t.cpu.run_until(20000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK_EQ(reference.gpr[t0], 200u);
    CHECK_EQ(reference.epc, 0xFFFFFFFF80001014ull);  // not in a delay slot
    CHECK_EQ(reference.cause >> 31, 0u);
}

// Translated code carries on after an access to a device or a TLB write
// unless something it relies on changed. Random programs of device
// accesses, RAM accesses and TLB misses, in delay slots too, on a device
// that now and then raises an interrupt, brings the next event closer, makes
// a read wait or changes the memory map: every engine must make the same
// accesses at the same cycles and end up the same.
TEST(cpu_device_accesses_happen_at_the_same_cycles_in_every_engine) {
    struct Busy final : Device {
        Rig& t;
        u64 deadline = ~u64{0};
        std::vector<u64> log;
        explicit Busy(Rig& rig) : t(rig) {}
        const char* name() const override { return "busy"; }
        void note(u64 what) { log.push_back(what << 40 ^ t.cpu.cycles()); }
        void act(u32 n) {
            if (n % 32 == 5) t.cpu.set_int_line(0, true);
            if (n % 32 == 6) deadline = std::min(deadline, t.cpu.cycles() + n / 32 % 64);
            if (n % 64 == 7) t.bus.map_ram(0x10000000, Bus::kPageSize, &t.ram[0x40000]);
        }
        bool read(u32 a, unsigned size, u64& v) override {
            v = log.size() * 0x9E3779B9u >> 7;
            note(a << 4 | size);
            act(static_cast<u32>(v));
            return true;
        }
        bool write(u32 a, unsigned size, u64 v) override {
            note(a << 4 | size | 1u << 20);
            if ((a & 0xFFF) == 0xFF8) t.cpu.set_int_line(0, false);  // acknowledged
            else act(static_cast<u32>(log.size() * 0x9E3779B9u >> 9 ^ v));
            return true;
        }
    };
    constexpr u32 kEret = 0x42000018, kTlbwr = 0x42000006;
    u64 events = 0, interrupts = 0, refills = 0;
    for (u32 seed = 1; seed <= 60; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        // t0: the device, t7: the same with reads that wait, t1: RAM,
        // t2: RAM through the TLB, s1: the loop counter.
        auto access = [&] {
            const unsigned r = t3 + rnd(4);
            const s32 off = static_cast<s32>(rnd(32) * 8);
            switch (rnd(8)) {
                case 0: return LW(r, off, t0);
                case 1: return LW(r, off, t7);
                case 2: case 3: return SW(r, off, t0);
                case 4: return LW(r, off, t1);
                case 5: return SW(r, off, t1);
                case 6: return rnd(2) ? LW(r, off, t2) : SW(r, off, t2);
                default: return ADDIU(r, t3 + rnd(4), static_cast<s32>(rnd(100)));
            }
        };
        std::vector<u32> prog;
        const unsigned length = 20 + rnd(60);
        while (prog.size() < length) {
            for (unsigned n = rnd(5); n; --n) prog.push_back(access());
            const s32 over = static_cast<s32>(1 + rnd(4));  // instructions a branch skips
            const unsigned a = t3 + rnd(4), b = rnd(2) ? zero : t3 + rnd(4);
            switch (rnd(4)) {
                case 0: prog.push_back(BNE(a, b, 1 + over)); break;
                case 1: prog.push_back(BEQ(a, b, 1 + over)); break;
                case 2: prog.push_back(I(rnd(2) ? 0x14 : 0x15, a, b, 1 + over)); break;  // BEQL, BNEL
                default:  // a call through a register, to the return below
                    prog.push_back(R(0x09, s2, zero, ra));
                    break;
            }
            prog.push_back(access());
            for (s32 n = 0; n < over; ++n) prog.push_back(access());
        }
        prog.push_back(ADDIU(s1, s1, -1));
        prog.push_back(BNE(s1, zero, -static_cast<s32>(prog.size()) - 1));
        prog.push_back(access());
        prog.push_back(BEQ(zero, zero, -1));
        prog.push_back(NOP);
        const u32 returned = access();
        const bool idle_skip = rnd(2);
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(idle_skip);
            Busy dev(t);
            t.bus.map_device(0x1F000000, 2 * Bus::kPageSize, &dev);
            t.bus.set_read_stall(0x1F010000, Bus::kPageSize, 7);
            for (std::size_t i = 0; i < prog.size(); ++i) t.w32(0x1000 + 4 * i, prog[i]);
            t.load({JR(ra), returned}, 0x5000);
            // TLB refill: the entry for the page, at a random place.
            t.load({ADDIU(k1, k1, 1), kTlbwr, NOP, kEret}, 0x000);
            // Anything else (the interrupt): count it, acknowledge it.
            t.load({ADDIU(k0, k0, 1), SW(k0, 0xFF8, t0), kEret}, 0x180);
            t.cpu.gpr[t0] = 0xFFFFFFFFBF000000ull;
            t.cpu.gpr[t7] = 0xFFFFFFFFBF010000ull;
            t.cpu.gpr[t1] = 0xFFFFFFFF80020000ull;
            t.cpu.gpr[t2] = 0x00400000;
            t.cpu.gpr[s1] = 60;
            t.cpu.gpr[s2] = 0xFFFFFFFF80005000ull;
            t.cpu.cp0_write(cop0::Wired, 46);  // two entries take turns
            t.cpu.cp0_write(cop0::EntryLo0, (0x30u << 6) | 0x1E);
            t.cpu.cp0_write(cop0::EntryLo1, 0);
            t.cpu.cp0_write(cop0::Compare, 3000);
            t.cpu.cp0_write(cop0::Status, sr::IE | (0x84u << 8));
            // As a machine runs it: up to the next event, which a device may
            // bring closer; every event here changes the address space, of
            // which the TLB has room for two.
            u64 stops = 0;
            while (t.cpu.cycles() < 40000) {
                t.cpu.run_until(40000, &dev.deadline);
                if (t.cpu.cycles() >= dev.deadline) dev.deadline = ~u64{0}, dev.note(0xE0), t.cpu.cp0_write(cop0::EntryHi, ++stops % 4);
                if (stops % 4 == 0 && t.cpu.cp0_read(cop0::Compare) != 0) t.cpu.cp0_write(cop0::Compare, t.cpu.cp0_read(cop0::Count) + 700);
            }
            if (engine == Engine::Interpreter) events += stops, interrupts += t.cpu.gpr[k0], refills += t.cpu.gpr[k1];
            return std::pair{capture(t, 0x20000, 0x20000), dev.log};
        };
        const auto reference = run(Engine::Interpreter);
        CHECK(run(Engine::Blocks) == reference);
        CHECK(run(Engine::Jit) == reference);
    }
    CHECK(events > 500 && interrupts > 500 && refills > 500);
}

// Stores to a device that offers its queue to translated code (StorePort),
// through registers that at other times point to memory, or to registers the
// device takes itself, across its pages and misaligned: it gets the same
// writes in the same order as from the interpreter, and reads see them all.
static void check_random_queued_stores(u32 first_seed, u32 seeds, const R4000::Options& options, u32 status) {
    struct Queueing final : Device {
        std::vector<u64> log;  // the queue's thread's, until it is drained
        std::array<StorePort, 3> ports{};
        u64 calls = 0;
        // The third page collects thirteen words at a time, without headers.
        std::array<u32, 13> words{};
        QueueTail collected{words.data(), words.data() + words.size()};
        void collect(u32 w) {
            *collected.at++ = w;
            if (collected.at != collected.end) return;
            queue.drain();
            log.insert(log.end(), words.begin(), words.end());
            collected.at = words.data();
        }
        CommandQueue queue{[this](const u32* w, unsigned n) {
            for (const u32* const end = w + n; w != end;) {
                const u32 size = *w >> 16;
                log.push_back(*w), log.push_back(size == 8 ? u64{w[1]} << 32 | w[2] : w[1]);
                w += size == 8 ? 3 : 2;
            }
        }, true};
        static bool own(u32 a) { return (a & 0x7F8) == 0x48 || (a & 0x7F8) == 0x100; }
        Queueing() {
            for (u32 a = 0; a < 0x2000; a += 8) ports[a >> 12].not_queued[(a & 0xFFF) / 8] = own(a);
            for (u32 p = 0; p < 2; ++p) ports[p].tail = queue.tail(), ports[p].header4 = 4u << 16 | p << 12, ports[p].header8 = 8u << 16 | p << 12;
            ports[2].not_queued = ports[0].not_queued, ports[2].tail = &collected, ports[2].bare = true;
        }
        const char* name() const override { return "queueing"; }
        const StorePort* store_port(u32 a) const override { return a < 0x3000 ? &ports[a >> 12] : nullptr; }
        bool read(u32 a, unsigned size, u64& v) override {
            queue.drain();
            v = (log.empty() ? a : log.back() * 77 + log.size()) >> (size == 8 ? 0 : 3);
            return true;
        }
        bool write(u32 a, unsigned size, u64 v) override {
            ++calls;
            if (own(a)) {
                queue.drain();
                log.push_back(u64{1} << 40 | a << 4 | size), log.push_back(v);
                return true;
            }
            if (a >> 12 == 2 && size >= 4) {
                if (size == 8) collect(static_cast<u32>(v >> 32));
                collect(static_cast<u32>(v));
                return true;
            }
            u32* const c = queue.claim();
            c[0] = size << 16 | a;
            if (size == 8) c[1] = static_cast<u32>(v >> 32), c[2] = static_cast<u32>(v);
            else c[1] = static_cast<u32>(v);
            queue.add(size == 8 ? 3 : 2);
            return true;
        }
    };
    constexpr u32 kList = 0x100000, kData = 0x200000, kPhys = 0x1F000000;
    u64 written = 0, by_call = 0, faults = 0;
    for (u32 seed = first_seed; seed < first_seed + seeds; ++seed) {
        u64 x = seed * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&](u32 n) {
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            return static_cast<u32>(x % n);
        };
        // s0 to s2 come from a list, new ones every round.
        std::vector<u32> prog{LW(s0, 0, s5), LW(s1, 4, s5), LW(s2, 8, s5), ADDIU(s5, s5, 12)};
        const unsigned regs[] = {zero, t0, t1, t2, t3, v0};
        for (unsigned n = 0, ops = 6 + rnd(30); n < ops; ++n) {
            const unsigned base = s0 + rnd(3), r = regs[rnd(6)], f = 2 * rnd(8);
            const auto at = [&](u32 size) { return static_cast<s32>(size * rnd(64 / size)) + (rnd(60) ? 0 : 1); };
            switch (rnd(21)) {
                case 20:  // the mapped pages change places
                    if (rnd(2)) break;
                    prog.insert(prog.end(), {MTC0(a2, cop0::EntryLo0), MTC0(a3, cop0::EntryLo1), TLBWI, R(0x26, a2, a3, a2), R(0x26, a2, a3, a3), R(0x26, a2, a3, a2)});
                    break;
                case 0: case 1: case 2: case 3: prog.push_back(I(0x2B, base, r, at(4))); break;  // SW
                case 4: case 5: prog.push_back(I(0x3F, base, r, at(8))); break;                 // SD
                case 6: case 7: case 8: prog.push_back(I(0x39, base, f, at(4))); break;         // SWC1
                case 9: prog.push_back(I(0x3D, base, f, at(8))); break;                         // SDC1
                case 10:  // SWXC1, SDXC1
                    if (options.core == Core::R10000) prog.push_back(0x13u << 26 | base << 21 | unsigned{t4} << 16 | f << 11 | (rnd(2) ? 8u : 9u));
                    break;
                case 11: prog.push_back(I(rnd(2) ? 0x28 : 0x29, base, r, at(2))); break;       // SB, SH
                case 12: prog.push_back(I(rnd(2) ? 0x2A : 0x2D, base, r, at(1))); break;       // SWL, SDR
                case 13: prog.insert(prog.end(), {LW(v1, at(4), base), R(0x26, v0, v1, v0)}); break;
                case 14: prog.push_back(I(0x31, base, f, at(4))); break;                        // LWC1
                case 15: prog.push_back(0x11u << 26 | 4u << 21 | r << 16 | f << 11); break;     // MTC1
                case 16: prog.push_back(ADDIU(base, base, 8 * (static_cast<s32>(rnd(9)) - 4))); break;
                case 17: prog.insert(prog.end(), {BNE(r, v0, 1), I(0x2B, base, t1, at(4) & ~3)}); prog.push_back(ADDIU(t2, t2, 5)); break;
                default: prog.push_back(ADDIU(t0 + rnd(4), regs[rnd(6)], static_cast<s32>(rnd(0x7000)))); break;
            }
        }
        for (int twice = 0; twice < 2; ++twice) {  // (a fault in the first one's delay slot goes on after it)
            prog.push_back(BEQ(zero, zero, -static_cast<s32>(prog.size() + 1)));
            prog.push_back(rnd(2) ? NOP : I(rnd(2) ? 0x2B : 0x39, s1, 2, 16));
        }
        std::vector<u32> list;
        const u32 mostly = 1 + rnd(12);
        while (list.size() < 0x9000) {
            const u32 page = rnd(mostly) ? 0xBF000000u : std::array<u32, 5>{0x80000000u + kData, 0x00400000u + 0x1000 * rnd(2), 0xBF000000u, 0xBF001000u, 0xBF002000u}[rnd(5)];
            list.push_back(page + 8 * rnd(0x1E0) + (rnd(30) ? 0 : 0xF80) + (rnd(200) ? 0 : 1 + rnd(7)));
        }
        auto run = [&](Engine engine) {
            Rig t(options);
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            Queueing dev;
            t.bus.map_device(kPhys, Bus::kPageSize, &dev);
            for (std::size_t i = 0; i < prog.size(); ++i) t.w32(0x1000 + 4 * i, prog[i]);
            for (std::size_t i = 0; i < list.size(); ++i) t.w32(kList + 4 * i, list[i]);
            for (const u64 vector : {0x000, 0x080, 0x180})  // skip the access
                t.load({ADDIU(k1, k1, 1), MFC0(k0, cop0::EPC), ADDIU(k0, k0, 4), MTC0(k0, cop0::EPC), ERET}, vector);
            // Mapped: a page of the device, then one of memory.
            t.cpu.gpr[t4] = 16;
            t.cpu.cp0_write(cop0::EntryHi, 0x00400000);
            t.cpu.gpr[a3] = ((kPhys >> 12) + 1) << 6 | 0x17;
            t.cpu.gpr[a2] = ((kData >> 12) + 1) << 6 | 0x1F;
            t.cpu.cp0_write(cop0::EntryLo0, t.cpu.gpr[a3]);
            t.cpu.cp0_write(cop0::EntryLo1, t.cpu.gpr[a2]);
            t.load({TLBWI});
            t.steps(1);
            t.w32(0x1000, prog[0]);
            t.cpu.cp0_write(cop0::Status, status);
            t.cpu.set_pc(kCode);
            t.cpu.gpr[s5] = 0xFFFFFFFF80000000ull + kList;
            t.cpu.run_until(60000);
            dev.queue.drain();
            dev.log.insert(dev.log.end(), dev.words.data(), dev.collected.at);
            if (engine == Engine::Interpreter) written += dev.log.size() / 2, faults += t.cpu.gpr[k1];
            if (engine == Engine::Jit) by_call += dev.calls;
            return std::pair{capture(t, kData, 0x3000), dev.log};
        };
        const auto reference = run(Engine::Interpreter);
        for (const Engine engine : {Engine::Blocks, Engine::Jit}) {
            if (run(engine) == reference) continue;
            CHECK_EQ(seed, 0u);  // report the failing seed and engine
            CHECK_EQ(static_cast<int>(engine), -1);
            return;
        }
    }
    CHECK(written > 5000 * u64{seeds});
    CHECK(faults > 10 * seeds);
    if (R4000::jit_available()) CHECK(by_call < written / 2);
}
// A loop that only stores to such a device is at work, not idle.
TEST(cpu_idle_skip_never_skips_queued_stores) {
    struct Counting final : Device {
        std::array<u32, 1 << 16> words{};
        QueueTail tail{words.data(), words.data() + words.size()};
        StorePort port;
        Counting() { port.tail = &tail; }
        const char* name() const override { return "counting"; }
        const StorePort* store_port(u32) const override { return &port; }
        bool read(u32, unsigned, u64& v) override { return v = 0, true; }
        bool write(u32 a, unsigned, u64 v) override { return *tail.at++ = a, *tail.at++ = static_cast<u32>(v), true; }
    };
    std::ptrdiff_t stored[2];
    for (const bool skip : {false, true}) {
        Rig t;
        use_engine(t, Engine::Jit);
        t.cpu.set_idle_skip(skip);
        Counting dev;
        t.bus.map_device(0x1F000000, Bus::kPageSize, &dev);
        t.cpu.gpr[t0] = 0xFFFFFFFFBF000000ull;
        t.load({BEQ(zero, zero, -1), SW(t1, 16, t0)});
        t.cpu.run_until(20000);
        stored[skip] = dev.tail.at - dev.words.data();
    }
    CHECK(stored[0] > 10000);
    CHECK_EQ(stored[1], stored[0]);
}
TEST(cpu_every_engine_queues_the_same_stores_for_a_device) {
    check_random_queued_stores(1, 60, R4000::Options{}, sr::CU1);
    check_random_queued_stores(1001, 60, R4000::Options{}, sr::CU1 | sr::FR | sr::KX);
}
TEST(cpu_every_engine_queues_the_same_stores_for_a_device_on_an_r10000) {
    R4000::Options o;
    o.core = Core::R10000, o.prid = 0x0925, o.config = R4000::kR10000Config;
    check_random_queued_stores(2001, 60, o, sr::CU1);
    check_random_queued_stores(3001, 60, o, sr::CU1 | sr::FR | sr::XX);
}

// A TLB write that maps the running code's own page elsewhere: the very next
// instruction comes from the new frame, in translated code too.
TEST(cpu_tlb_write_remaps_the_running_page_at_once_in_every_engine) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        for (const u64 frame : {0x20000, 0x30000})  // the same code but for what it adds
            t.load({MTC0(a0, cop0::EntryLo0), TLBWI, ADDIU(t1, t1, frame == 0x20000 ? 1 : 100), R(0x26, a0, a1, a0),
                    ADDIU(s1, s1, -1), BNE(s1, zero, -6), NOP, BEQ(zero, zero, -1), NOP}, frame);
        t.cpu.gpr[a0] = (0x20u << 6) | 0x1F;
        t.cpu.gpr[a1] = 0x10u << 6;
        t.cpu.gpr[s1] = 200;
        t.cpu.cp0_write(cop0::EntryHi, 0x00400000);
        t.cpu.cp0_write(cop0::EntryLo1, 1);
        t.load({MTC0(a0, cop0::EntryLo0), TLBWI, JR(t0), NOP});
        t.cpu.gpr[t0] = 0x00400000;
        t.cpu.run_until(5000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK_EQ(reference.gpr[t1], 100u * 1 + 100u * 100);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
}

// A user program whose stores in delay slots (taken branches, returns)
// miss in the TLB: the exception's mode and the return from it hold for
// what comes next, in translated code too.
TEST(cpu_tlb_misses_in_delay_slots_of_user_code_match_in_every_engine) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        auto map = [&](unsigned index, u32 va, u32 pa) {
            t.cpu.cp0_write(cop0::Index, index);
            t.cpu.cp0_write(cop0::EntryHi, va);
            t.cpu.cp0_write(cop0::EntryLo0, (pa >> 12) << 6 | 0x1F);
            t.cpu.cp0_write(cop0::EntryLo1, 1);
            t.load({TLBWI});
            t.cpu.set_pc(kCode);
            t.steps(1);
        };
        map(0, 0x00400000, 0x20000);
        t.cpu.cp0_write(cop0::Wired, 47);  // one entry for all the data
        t.load({
            ADDIU(t1, t1, 1),                   // 0: loop
            BNE(t1, zero, 2), SW(t1, 0, t2),    // a taken branch, a store that misses
            ADDIU(t3, t3, 1000),
            R(0x09, s2, zero, ra), SW(t1, 4, t4),  // a call and a return, likewise
            ADDIU(s1, s1, -1),
            BNE(s1, zero, -8), SW(t3, 8, t2),
            BEQ(zero, zero, -1), NOP,
        }, 0x20000);
        t.load({ADDIU(t3, t3, 1), JR(ra), SW(t3, 12, t2)}, 0x20800);
        // The refill: the page's own number as its frame.
        t.load({MFC0(k0, cop0::BadVAddr), R(0x02, zero, k0, k1, 12), SLL(k1, k1, 6), ORI(k1, k1, 0x1E), MTC0(k1, cop0::EntryLo0),
                MTC0(zero, cop0::EntryLo1), ADDIU(a3, a3, 1), 0x42000006, NOP, 0x42000018}, 0x000);
        t.cpu.gpr[t2] = 0x00030000;
        t.cpu.gpr[t4] = 0x00032000;
        t.cpu.gpr[s1] = 200;
        t.cpu.gpr[s2] = 0x00400800;
        t.cpu.cp0_write(cop0::Status, 2u << 3);  // user mode
        t.cpu.set_pc(0x00400000);
        t.cpu.run_until(30000);
        return capture(t, 0x30000, 0x3000);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK_EQ(reference.gpr[t1], 200u);
    CHECK_EQ(reference.gpr[t3], 200u);
    CHECK(reference.gpr[a3] >= 400u);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
}

// Delay loops (a register counted to a limit, nothing else) are run without
// executing each instruction: the result, the time, a trap on overflow and
// an interrupt arriving part way must all be as if they were.
TEST(cpu_delay_loops_run_exactly_as_instructions) {
    struct Case {
        std::vector<u32> loop;
        u64 v0, v1, t5;
        bool irq;
    };
    const std::vector<Case> cases = {
        {{BGTZ(t5, -1), ADDIU(t5, t5, -1)}, 0, 0, 5000, false},                 // count in the delay slot
        {{ADDI(v0, v0, -1), BNE(v0, zero, -2), NOP}, 3000, 0, 0, false},        // count, then test
        {{BGEZL(v1, -1), SUBU(v1, v1, v0)}, 3, 9998, 0, false},                 // by a register, branch-likely
        {{ADDI(v0, v0, 1), BNE(v0, v1, -2), NOP}, 0x7FFFF000, 0, 0, false},     // overflows: traps
        {{BGTZ(t5, -1), ADDIU(t5, t5, -1)}, 0, 0, 200000, true},                // the timer interrupts it
        {{NOP, ADDIU(v0, v0, 2), BNE(v0, v1, -3), NOP}, 0, 40000, 0, false},    // counts up to a register
    };
    for (const Case& c : cases) {
        auto run = [&](Engine engine) {
            Rig t;
            use_engine(t, engine);
            t.cpu.set_idle_skip(false);
            t.cpu.gpr[v0] = c.v0, t.cpu.gpr[v1] = c.v1, t.cpu.gpr[t5] = c.t5;
            std::vector<u32> prog = {ADDIU(t0, zero, 1)};  // 1000
            prog.insert(prog.end(), c.loop.begin(), c.loop.end());
            prog.insert(prog.end(), {ADDIU(t1, zero, 2), BEQ(zero, zero, -1), NOP});
            for (std::size_t i = 0; i < prog.size(); ++i) store_be<u32>(&t.ram[0x1000 + 4 * i], prog[i]);
            t.load({ADDIU(t2, zero, 3), BEQ(zero, zero, -1), NOP}, 0x180);
            if (c.irq) {
                t.cpu.cp0_write(cop0::Compare, 50000);  // Count == Compare at cycle 100000
                t.cpu.cp0_write(cop0::Status, sr::IE | (1u << 15));
            }
            t.cpu.run_until(600000);
            return capture(t, 0, 0);
        };
        const CpuState reference = run(Engine::Interpreter);
        CHECK(run(Engine::Blocks) == reference);
        CHECK(run(Engine::Jit) == reference);
    }
}

// Charged at least the delay charge, a calibrated delay keeps its length
// while other instructions are charged less.
TEST(cpu_delay_loops_keep_the_delay_charge) {
    for (Engine engine : {Engine::Blocks, Engine::Jit}) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.cpu.set_cycles_per_instruction(0.25);
        t.cpu.set_delay_cycles_per_instruction(0.5);
        t.cpu.gpr[t5] = 100000;
        t.load({BGTZ(t5, -1), ADDIU(t5, t5, -1), ADDIU(t1, zero, 2), BEQ(zero, zero, -1), NOP});
        // 200002 instructions: 50001 cycles at the ordinary charge, 100001 at the delay charge.
        t.cpu.run_until(90000);
        CHECK(t.cpu.gpr[t5] > 9000 && t.cpu.gpr[t5] < 11000);  // 90000 cycles: 90000 iterations
        const u64 ran = 2 * (100000 - t.cpu.gpr[t5]);  // still counted as instructions run
        CHECK(t.cpu.instructions() + 2 >= ran && t.cpu.instructions() <= ran + 2);
        t.cpu.run_until(100100);
        CHECK_EQ(t.cpu.gpr[t1], 2u);
    }
}

// Pages whose fetch translations share a soft-TLB slot: translated code
// jumping from one to the other must not take the slot's translation for
// its own.
TEST(cpu_jit_links_across_pages_only_through_their_own_translation) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        // VA 0x402000 -> PA 0x300000; its slot is that of kseg0 0x80002000.
        t.cpu.cp0_write(cop0::Index, 5);
        t.cpu.cp0_write(cop0::PageMask, 0);
        t.cpu.cp0_write(cop0::EntryHi, 0x00402000);
        t.cpu.cp0_write(cop0::EntryLo0, (0x300u << 6) | (3u << 3) | 4u | 2u);
        t.cpu.cp0_write(cop0::EntryLo1, 0);
        t.cpu.gpr[t8] = 0xFFFFFFFF80002000ull;
        t.cpu.gpr[t9] = 0x00402000;
        t.cpu.gpr[t4] = 10;  // the first loop runs ten times, so it is translated
        t.cpu.gpr[t3] = 40;
        t.load({TLBWI, JR(t8), NOP});
        t.load({
                   ADDIU(t1, t1, 1),      // 80002000
                   BNE(t1, t4, -2), NOP,  // -> 80002000 until t1 == t4
                   JR(t9), NOP,           // -> 402000
               },
               0x2000);
        t.load({
                   ADDIU(t2, t2, 1),      // 402000
                   ADDIU(t4, t1, 1),
                   BEQ(t2, t3, 3), NOP,   // -> 402018 when done
                   JR(t8), NOP,           // -> 80002000
                   BEQ(zero, zero, -1), NOP,
               },
               0x300000);
        t.cpu.run_until(5000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK_EQ(reference.gpr[t2], 40u);
    CHECK_EQ(reference.gpr[t1], 49u);
}

TEST(cpu_jit_links_follow_the_guest_translation_when_ram_is_not_host_page_aligned) {
    for (Engine engine : {Engine::Interpreter, Engine::Blocks, Engine::Jit}) {
        // Guest RAM 2 KiB off host page alignment.
        constexpr std::size_t kSize = 8u << 20;
        std::vector<u8> backing(kSize + 0x2000);
        u8* const base = backing.data() + ((0x1000 - reinterpret_cast<uintptr_t>(backing.data()) % 0x1000) % 0x1000) + 0x800;
        Bus bus;
        bus.map_ram(0, kSize, base);
        R4000 cpu(bus);
        cpu.cp0_write(cop0::Status, 0);
        cpu.set_block_cache(engine != Engine::Interpreter);
        cpu.set_jit(engine == Engine::Jit);
        cpu.set_idle_skip(false);
        auto w32 = [&](u64 paddr, u32 v) { store_be<u32>(base + paddr, v); };
        // VA 0x400000 -> PA 0x200000, VA 0x401000 -> PA 0x300000 (not the
        // physically following page, which holds different code).
        cpu.cp0_write(cop0::Index, 3);
        cpu.cp0_write(cop0::PageMask, 0);
        cpu.cp0_write(cop0::EntryHi, 0x00400000);
        cpu.cp0_write(cop0::EntryLo0, (0x200u << 6) | (3u << 3) | 4u | 2u);
        cpu.cp0_write(cop0::EntryLo1, (0x300u << 6) | (3u << 3) | 4u | 2u);
        // First make the physically following code hot (through kseg0, so
        // it has a translation), then clear t1 and enter the mapped pages.
        w32(0x1000, ADDIU(t4, zero, 10));
        w32(0x1004, LUI(t5, 0x8020));
        w32(0x1008, ORI(t5, t5, 0x1000));
        w32(0x100C, R(0x09, t5, 0, ra));  // jalr t5
        w32(0x1010, NOP);
        w32(0x1014, ADDIU(t4, t4, -1));
        w32(0x1018, BNE(t4, zero, -4));   // back to 0x100C
        w32(0x101C, NOP);
        w32(0x1020, ADDIU(t1, zero, 0));
        w32(0x1024, TLBWI);
        w32(0x1028, LUI(t9, 0x0040));
        w32(0x102C, ORI(t9, t9, 0x0FF8));
        w32(0x1030, JR(t9));
        w32(0x1034, ADDIU(t3, zero, 40));
        w32(0x201004, JR(ra));
        w32(0x201008, NOP);
        // Last two words of the first mapped page, then the second page.
        w32(0x200FF8, ADDIU(t0, t0, 1));
        w32(0x200FFC, ADDIU(t2, t2, 1));
        w32(0x201000, ADDIU(t1, t1, 100));  // physically next: must not run from VA 0x401000
        w32(0x300000, ADDIU(t1, t1, 1));
        w32(0x300004, BNE(t0, t3, -4));    // back to 0x400FF8
        w32(0x300008, NOP);
        w32(0x30000C, BEQ(zero, zero, -1));
        w32(0x300010, NOP);
        cpu.set_pc(kCode);
        cpu.run_until(3000);
        CHECK_EQ(cpu.gpr[t0], 40u);
        CHECK_EQ(cpu.gpr[t1], 40u);
    }
}

// What the TLB entry a refill wrote gives access to is entered in the soft
// TLB at once, for loads and stores and both its pages, but nothing that
// has to be looked at on every access, or that the entry does not allow.
TEST(cpu_refill_enters_only_what_may_be_accessed) {
    constexpr u32 kLoad = 0x8D090008, kStore = 0xAD0A0008;  // lw t1,8(t0) and sw t2,8(t0)
    auto entry = [](u64 paddr, u32 alg = 3) { return ((paddr >> 12) << 6) | (alg << 3) | 6; };
    // The access at kCode needs a refill; then t0 points into the entry's
    // other page and `next` follows.
    struct Refilled : Rig {
        Refilled(u32 access, u64 lo0, u64 lo1, u32 next, const R4000::Options& o = {}) : Rig(o) {
            use_engine(*this, Engine::Blocks);
            load({TLBWR, ERET}, 0);
            load({NOP, NOP}, 0x180);
            load({access, ORI(t0, t0, 0x1000), next, NOP});
            cpu.cp0_write(cop0::EntryLo0, lo0);
            cpu.cp0_write(cop0::EntryLo1, lo1);
            cpu.gpr[t0] = 0x00400000;
            cpu.gpr[t2] = 0x12345678;
            w32(0x200008, 1);
            w32(0x300008, 2);
        }
        void finish() { cpu.run_until(cpu.cycles() + 40); }  // (as blocks, unlike steps())
    };
    {  // nothing special: both pages, both ways
        Refilled t(kLoad, entry(0x200000), entry(0x300000), kStore);
        t.finish();
        CHECK_EQ(t.cpu.gpr[t1], 1u);
        CHECK_EQ(t.r32(0x300008), 0x12345678u);
    }
    for (const u32 next : {kLoad, kStore}) {  // a watched address in the other page
        Refilled t(kLoad, entry(0x200000), entry(0x300000), next);
        t.cpu.cp0_write(cop0::WatchLo, 0x300008 | 3);
        t.finish();
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::WATCH));
        CHECK_EQ(t.r32(0x300008), 2u);
    }
    {  // uncached stores are reported, each of them
        Refilled t(kStore, entry(0x200000, 2), entry(0x300000, 2), kStore);
        unsigned reported = 0;
        t.cpu.uncached_store_hook = [&](u64) { ++reported; };
        t.cpu.set_uncached_store_check(true);
        t.finish();
        CHECK_EQ(reported, 2u);
    }
    for (const u32 next : {kLoad, kStore}) {  // memory that refuses cached accesses
        R4000::Options o;
        o.uncached_only_base = 0x300000;
        o.uncached_only_end = 0x400000;
        Refilled t(kLoad, entry(0x200000), entry(0x300000), next, o);
        t.finish();
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::DBE));
        CHECK_EQ(t.r32(0x300008), 2u);
    }
    for (const u32 first : {kLoad, kStore}) {  // ROM
        Refilled t(first, entry(0x200000), entry(0x300000), kStore);
        t.bus.map_ram(0x200000, Bus::kPageSize, &t.ram[0x200000], false);
        t.bus.map_ram(0x300000, Bus::kPageSize, &t.ram[0x300000], false);
        t.finish();
        CHECK_EQ(t.r32(0x200008), 1u);
        CHECK_EQ(t.r32(0x300008), 2u);
    }
    {  // the handler wrote an entry for somewhere else
        Refilled t(kLoad, entry(0x200000), entry(0x300000), NOP);
        t.load({MTC0(t3, cop0::EntryHi), TLBWR, ERET}, 0);
        t.cpu.gpr[t3] = 0x00600000;
        t.finish();  // the load misses again and again
        CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode);
        CHECK_EQ(t.cpu.gpr[t1], 0u);
    }
    {  // it goes back to user mode, which has no access to a kernel page
        Refilled t(kLoad, entry(0x200000), entry(0x300000), NOP);
        t.cpu.cp0_write(cop0::Index, 0);
        t.cpu.cp0_write(cop0::Wired, 1);
        t.cpu.cp0_write(cop0::EntryHi, 0x00800000);
        t.load({TLBWI});  // user code: the load, at 0x800000
        const u64 lo0 = entry(0x200000);
        t.cpu.cp0_write(cop0::EntryLo0, entry(0x500000));
        t.steps(1);
        t.cpu.cp0_write(cop0::EntryLo0, lo0);
        t.load({kLoad, NOP});
        t.load({kLoad, NOP}, 0x500000);
        t.load({TLBWR, MTC0(t3, cop0::Status), MTC0(t4, cop0::EPC), ERET}, 0);
        t.cpu.set_pc(kCode);
        t.cpu.gpr[t0] = 0xFFFFFFFFC0000000ull;
        t.cpu.gpr[t3] = sr::EXL | (2u << 3);
        t.cpu.gpr[t4] = 0x00800000;
        t.finish();
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::AdEL));
        CHECK_EQ(t.cpu.gpr[t1], 0u);
    }
}

// The same virtual page mapped to different memory under two ASIDs: code
// switching between the address spaces must always see the current one's
// page, whichever engine runs it.
TEST(cpu_soft_tlb_keeps_address_spaces_apart_across_asid_switches) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.w32(0x200000, 11);  // ASID 5's page
        t.w32(0x300000, 22);  // ASID 6's page
        t.cpu.gpr[t4] = 200;
        t.load({
            ADDIU(t5, zero, 5), ADDIU(t6, zero, 6), LUI(t0, 0x0040), MTC0(zero, cop0::PageMask),
            MTC0(zero, cop0::EntryLo1),
            ADDIU(a0, zero, 3), MTC0(a0, cop0::Index), ORI(a1, t0, 5), MTC0(a1, cop0::EntryHi),
            ORI(a2, zero, (0x200u << 6) | 0x1E), MTC0(a2, cop0::EntryLo0), TLBWI,
            ADDIU(a0, zero, 4), MTC0(a0, cop0::Index), ORI(a1, t0, 6), MTC0(a1, cop0::EntryHi),
            ORI(a2, zero, (0x300u << 6) | 0x1E), MTC0(a2, cop0::EntryLo0), TLBWI,
            MTC0(t5, cop0::EntryHi),  // loop:
            LW(t1, 0, t0),
            ADDU(t2, t2, t1),
            MTC0(t6, cop0::EntryHi),
            LW(t1, 0, t0),
            ADDU(t3, t3, t1),
            ADDIU(t4, t4, -1),
            BNE(t4, zero, -8), NOP,  // -> loop
            BEQ(zero, zero, -1), NOP,
        });
        t.cpu.run_until(20000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK_EQ(reference.gpr[t2], 200u * 11);
    CHECK_EQ(reference.gpr[t3], 200u * 22);
}

// Status writes that leave a pending interrupt masked (IRIX's spl calls)
// let the code run on; the write that unmasks it takes the interrupt
// straight after it, whichever engine runs the code.
TEST(cpu_status_write_that_unmasks_a_pending_interrupt_takes_it_at_once) {
    auto run = [](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.load({
            ADDIU(t1, zero, 300),
            ORI(a1, zero, sr::IE),               // interrupts on, Int0 masked
            ORI(a2, zero, sr::IE | (0x04u << 8)), // and unmasked
            MTC0(a1, cop0::Status),              // loop
            ADDIU(t0, t0, 1),
            BNE(t0, t1, -3), NOP,
            MTC0(a2, cop0::Status),
            ADDIU(t2, zero, 7),  // not reached before the interrupt
            BEQ(zero, zero, -1), NOP,
        });
        t.load({MFC0(t3, cop0::EPC), BEQ(zero, zero, -1), NOP}, 0x180);
        t.cpu.cp0_write(cop0::Status, sr::IE);
        t.cpu.set_int_line(0, true);
        t.cpu.run_until(20000);
        return capture(t, 0, 0);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK_EQ(reference.gpr[t0], 300u);
    CHECK_EQ(reference.gpr[t2], 0u);
    CHECK_EQ(reference.gpr[t3], kCode + 8 * 4);
}

// FPU code under every engine: COP1 arithmetic, compares and conversions,
// MTC1, and the FPU loads and stores (pre-decoded handlers) must behave as
// in the interpreter, registers and memory alike.
TEST(cpu_fpu_code_matches_interpreter_in_every_engine) {
    auto fop = [](unsigned fmt, unsigned func, unsigned fd, unsigned fs, unsigned ft = 0) {
        return (0x11u << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | func;
    };
    constexpr unsigned S = 16, D = 17, W = 20;
    const u32 kMtc1 = (0x11u << 26) | (4u << 21);
    const u32 kBc1t = (0x11u << 26) | (8u << 21) | (1u << 16);
    auto run = [&](Engine engine) {
        Rig t;
        use_engine(t, engine);
        t.cpu.set_idle_skip(false);
        t.cpu.cp0_write(cop0::Status, sr::CU1);
        t.cpu.gpr[s0] = 0xFFFFFFFF80010000ull;
        t.cpu.gpr[t4] = 200;
        t.load({
            kMtc1 | (t0 << 16) | (0u << 11),   // loop: f0 = i (as an integer)
            fop(W, 0x21, 2, 0),                // cvt.d.w f2, f0
            I(0x35, s0, 4, 0),                 // ldc1 f4, 0(s0)
            fop(D, 0x00, 4, 4, 2),             // add.d f4, f4, f2
            fop(D, 0x02, 6, 2, 2),             // mul.d f6, f2, f2
            fop(D, 0x00, 4, 4, 6),             // add.d f4, f4, f6
            I(0x3D, s0, 4, 0),                 // sdc1 f4, 0(s0)
            I(0x31, s0, 8, 8),                 // lwc1 f8, 8(s0)
            fop(D, 0x20, 10, 2),               // cvt.s.d f10, f2
            fop(S, 0x00, 8, 8, 10),            // add.s f8, f8, f10
            I(0x39, s0, 8, 8),                 // swc1 f8, 8(s0)
            fop(D, 0x3C, 0, 2, 6),             // c.lt.d f2, f6
            kBc1t | 2,                         // bc1t +2
            NOP,
            ADDIU(t5, t5, 1),                  // counts i where !(i < i*i)
            ADDIU(t0, t0, 1),
            BNE(t0, t4, -17), NOP,             // -> loop
            BEQ(zero, zero, -1), NOP,
        });
        t.cpu.run_until(200000);
        return capture(t, 0x10000, 16);
    };
    const CpuState reference = run(Engine::Interpreter);
    CHECK(run(Engine::Blocks) == reference);
    CHECK(run(Engine::Jit) == reference);
    CHECK_EQ(reference.gpr[t0], 200u);
    CHECK_EQ(reference.gpr[t5], 2u);
    double acc;
    std::memcpy(&acc, &reference.data[0], 8);  // stored big-endian by the guest
    u64 bits = 0;
    for (int i = 0; i < 8; ++i) bits = (bits << 8) | reference.data[i];
    std::memcpy(&acc, &bits, 8);
    CHECK(acc == 199.0 * 200 / 2 + 199.0 * 200 * 399 / 6);
}

// Two hot loops 256 KiB apart share a block slot and keep evicting each
// other: each takes its translation back instead of being translated again,
// unless its instructions have changed in the meantime.
TEST(cpu_jit_takes_back_translations_of_evicted_blocks) {
    auto JAL = [](u32 target) { return (0x03u << 26) | ((target >> 2) & 0x03FFFFFFu); };
    Rig t;
    use_engine(t, Engine::Jit);
    t.cpu.set_idle_skip(false);
    // main loop at 0x1000 calls loop A at 0x2000 and loop B at 0x42000 in turn
    t.load({
        ADDIU(s0, zero, 40),
        JAL(0x80002000), NOP,  // loop: A
        JAL(0x80042000), NOP,  // B
        ADDIU(s0, s0, -1),
        BNE(s0, zero, -6), NOP,
        BEQ(zero, zero, -1), NOP,
    });
    t.load({ADDIU(t0, zero, 20), ADDIU(t1, t1, 1), ADDIU(t0, t0, -1), BNE(t0, zero, -3), NOP, JR(ra), NOP}, 0x2000);
    t.load({ADDIU(t0, zero, 20), ADDIU(t2, t2, 1), ADDIU(t0, t0, -1), BNE(t0, zero, -3), NOP, JR(ra), NOP}, 0x42000);
    t.cpu.run_until(60000);
    CHECK_EQ(t.cpu.gpr[s0], 0u);
    CHECK_EQ(t.cpu.gpr[t1], 800u);
    CHECK_EQ(t.cpu.gpr[t2], 800u);
    CHECK(t.cpu.jit_reuses() > 20);
    CHECK(t.cpu.jit_compiles() < 20);
}

// Watch: a store to the watched doubleword (W set) takes a Watch exception
// before it is done, EPC at the store; a load there with only W set does
// not; while EXL is set the access completes and the exception waits until
// EXL clears. The R5000 has no watch registers.
TEST(cpu_watch_exception_precise_and_delayed) {
    for (const bool r10k : {false, true}) {
        R4000::Options o;
        if (r10k) o.core = Core::R10000, o.prid = 0x0926, o.config = R4000::kR10000Config;
        Rig t(o);
        t.load({LUI(t1, 0x8000), ORI(t1, t1, 0x2008), ADDIU(t0, zero, 7), LW(t2, 4, t1), SW(t0, 4, t1), NOP, NOP});
        t.load({NOP, NOP}, 0x180);
        t.cpu.cp0_write(cop0::WatchHi, 0);
        t.cpu.cp0_write(cop0::WatchLo, 0x2008 | 1);  // stores to physical 0x2008-0x200F
        t.steps(4);  // the load passes
        CHECK_EQ(t.cpu.pc, kCode + 16);
        t.steps(1);
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::WATCH));
        CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode + 16);
        CHECK_EQ(t.r32(0x200C), 0u);  // not stored
        // Delayed: with EXL set the store completes; clearing EXL takes it.
        t.cpu.cp0_write(cop0::Status, sr::EXL);
        t.cpu.set_pc(kCode + 16);
        t.steps(1);
        CHECK_EQ(t.r32(0x200C), 7u);
        CHECK_EQ(t.cpu.pc, kCode + 20);
        t.cpu.cp0_write(cop0::Status, 0);
        t.steps(1);
        CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::WATCH));
        CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode + 20);
        // A write to WatchLo clears a delayed watch.
        t.cpu.cp0_write(cop0::Status, sr::EXL);
        t.cpu.set_pc(kCode + 16);
        t.steps(1);
        t.cpu.cp0_write(cop0::WatchLo, 0);
        t.cpu.cp0_write(cop0::Status, 0);
        t.steps(1);
        CHECK_EQ(t.cpu.pc, kCode + 24);
    }
    Rig r5(r5000_options());
    r5.load({LUI(t1, 0x8000), SW(t0, 0x2008, t1), NOP});
    r5.cpu.cp0_write(cop0::WatchLo, 0x2008 | 1);
    r5.steps(2);
    CHECK_EQ(r5.cpu.pc, kCode + 8);
}

// A watch armed after a store loop has been translated still catches the
// store: the watched page gets no soft-TLB entry, translated code or not.
TEST(cpu_watch_catches_translated_stores) {
    Rig t;
    // t1 = 0x80002008; loop: sw t0,0(t1); addiu t2,t2,1; bne t2,t3,loop; nop; then spin.
    t.load({LUI(t1, 0x8000), ORI(t1, t1, 0x2008), ADDIU(t3, zero, 1000), SW(t2, 0, t1), ADDIU(t2, t2, 1),
            BNE(t2, t3, -3), NOP, BEQ(zero, zero, -1), NOP});
    t.load({NOP, NOP}, 0x180);
    t.cpu.run_until(600);  // well into the loop
    CHECK(t.cpu.gpr[t2] > 50 && t.cpu.gpr[t2] < 1000);
    t.cpu.cp0_write(cop0::WatchLo, 0x2008 | 1);
    t.cpu.run_until(1200);
    CHECK_EQ(t.exc_code(), static_cast<unsigned>(Exc::WATCH));
    CHECK_EQ(t.cpu.cp0_read(cop0::EPC), kCode + 12);
}
