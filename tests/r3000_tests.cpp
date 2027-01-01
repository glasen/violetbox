// SPDX-License-Identifier: GPL-2.0-or-later
// R3000A and R3010A: hand-assembled programs, run from KSEG0 in kernel mode
// unless they say otherwise.
#include <bit>
#include <initializer_list>
#include <utility>
#include <vector>

#include "core/endian.h"
#include "cpu/r3000/r3000.h"
#include "mem/bus.h"
#include "mips_asm.h"
#include "test.h"

using namespace vb;
using namespace vb::test::as;
using vb::mips::R3000;
using Exc = vb::mips::R3000::Exc;

namespace {

constexpr u32 kCode = 0x80001000u;
constexpr u32 kGeneral = 0x80000080u, kUtlb = 0x80000000u;

constexpr u32 TLBR = 0x42000001, RFE = 0x42000010;
constexpr u32 SUB(unsigned rd, unsigned rs, unsigned rt) { return R(0x22, rs, rt, rd); }
constexpr u32 SRA(unsigned rd, unsigned rt, unsigned sa) { return R(0x03, 0, rt, rd, sa); }
constexpr u32 SRL(unsigned rd, unsigned rt, unsigned sa) { return R(0x02, 0, rt, rd, sa); }
constexpr u32 NOR(unsigned rd, unsigned rs, unsigned rt) { return R(0x27, rs, rt, rd); }
constexpr u32 SLT(unsigned rd, unsigned rs, unsigned rt) { return R(0x2A, rs, rt, rd); }
constexpr u32 SLTU(unsigned rd, unsigned rs, unsigned rt) { return R(0x2B, rs, rt, rd); }
constexpr u32 JALR(unsigned rd, unsigned rs) { return R(0x09, rs, 0, rd); }
constexpr u32 MULTU(unsigned rs, unsigned rt) { return R(0x19, rs, rt, 0); }
constexpr u32 DIVU(unsigned rs, unsigned rt) { return R(0x1B, rs, rt, 0); }
constexpr u32 JAL(u32 target) { return 0x03u << 26 | (target >> 2 & 0x03FFFFFF); }
constexpr u32 BLTZAL(unsigned rs, s32 off) { return I(0x01, rs, 0x10, off); }
constexpr u32 LB(unsigned rt, s32 off, unsigned base) { return I(0x20, base, rt, off); }
constexpr u32 LBU(unsigned rt, s32 off, unsigned base) { return I(0x24, base, rt, off); }
constexpr u32 LH(unsigned rt, s32 off, unsigned base) { return I(0x21, base, rt, off); }
constexpr u32 SB(unsigned rt, s32 off, unsigned base) { return I(0x28, base, rt, off); }
constexpr u32 SH(unsigned rt, s32 off, unsigned base) { return I(0x29, base, rt, off); }
constexpr u32 LWC1(unsigned ft, s32 off, unsigned base) { return I(0x31, base, ft, off); }
constexpr u32 SWC1(unsigned ft, s32 off, unsigned base) { return I(0x39, base, ft, off); }
constexpr u32 COP1(unsigned fmt, unsigned ft, unsigned fs, unsigned fd, unsigned func) {
    return 0x11u << 26 | fmt << 21 | ft << 16 | fs << 11 | fd << 6 | func;
}
constexpr unsigned kS = 16, kD = 17, kW = 20;
constexpr u32 MTC1(unsigned rt, unsigned fs) { return COP1(4, rt, fs, 0, 0); }
constexpr u32 CFC1(unsigned rt, unsigned fs) { return COP1(2, rt, fs, 0, 0); }
constexpr u32 CTC1(unsigned rt, unsigned fs) { return COP1(6, rt, fs, 0, 0); }
constexpr u32 BC1T(s32 off) { return 0x11u << 26 | 8u << 21 | 1u << 16 | (static_cast<u32>(off) & 0xFFFF); }

struct Rig {
    static constexpr u32 kRamSize = 1u << 20;
    std::vector<u8> ram = std::vector<u8>(kRamSize);
    Bus bus;
    R3000 cpu{bus};

    Rig() {
        bus.map_ram(0, kRamSize, ram.data());
        cpu.cp0_write(R3000::kStatus, 0);  // kernel mode, BEV off, interrupts off
        cpu.set_pc(kCode);
    }
    void load(std::initializer_list<u32> program, u32 paddr = 0x1000) {
        for (u32 w : program) w32(paddr, w), paddr += 4;
    }
    void steps(int n) {
        for (int i = 0; i < n; ++i) cpu.step();
    }
    u32 r32(u32 paddr) const { return load_be<u32>(&ram[paddr]); }
    void w32(u32 paddr, u32 v) { store_be<u32>(&ram[paddr], v); }
    u32 cp0(R3000::Cp0 reg) const { return static_cast<u32>(cpu.cp0_read(reg)); }
    void set(R3000::Cp0 reg, u32 v) { cpu.cp0_write(reg, v); }
    unsigned code() const { return (cp0(R3000::kCause) >> 2) & 31; }
    bool in_delay_slot() const { return cp0(R3000::kCause) >> 31; }
    // Writes a TLB entry (in kernel mode).
    void map(unsigned index, u32 hi, u32 lo) {
        const u32 back = cpu.pc;
        w32(0x800, TLBWI);
        set(R3000::kIndex, index << 8), set(R3000::kEntryHi, hi), set(R3000::kEntryLo, lo);
        cpu.set_pc(0x80000800u);
        cpu.step();
        cpu.set_pc(back);
    }
    void set_double(unsigned reg, double v) {
        const u64 bits = std::bit_cast<u64>(v);
        cpu.fpr[reg] = static_cast<u32>(bits), cpu.fpr[reg + 1] = static_cast<u32>(bits >> 32);
    }
    double get_double(unsigned reg) const { return std::bit_cast<double>(u64{cpu.fpr[reg + 1]} << 32 | cpu.fpr[reg]); }
};

constexpr u32 bits(float v) { return std::bit_cast<u32>(v); }

}  // namespace

TEST(r3000_integer_operations) {
    Rig t;
    t.load({LUI(t0, 0x8123), ORI(t0, t0, 0x4567), SRA(t1, t0, 8), SRL(t2, t0, 8), NOR(t3, t0, zero),
            SLT(t4, t0, zero), SLTU(t5, t0, zero), ADDIU(zero, zero, 5)});
    t.steps(8);
    CHECK_EQ(t.cpu.gpr[t0], 0x81234567u);
    CHECK_EQ(t.cpu.gpr[t1], 0xFF812345u);
    CHECK_EQ(t.cpu.gpr[t2], 0x00812345u);
    CHECK_EQ(t.cpu.gpr[t3], 0x7EDCBA98u);
    CHECK_EQ(t.cpu.gpr[t4], 1u);
    CHECK_EQ(t.cpu.gpr[t5], 0u);
    CHECK_EQ(t.cpu.gpr[zero], 0u);
    // What a front end sees has the R4000's form.
    const mips::Processor& p = t.cpu;
    CHECK_EQ(p.general_register(t0), 0xFFFFFFFF81234567ull);
    CHECK_EQ(p.program_counter(), 0xFFFFFFFF80001020ull);
    CHECK_EQ(p.instructions(), 8ull);
}

TEST(r3000_multiply_and_divide) {
    Rig t;
    t.cpu.gpr[t0] = static_cast<u32>(-7), t.cpu.gpr[t1] = 2;
    t.load({MULT(t0, t1), MFHI(s0), MFLO(s1), MULTU(t0, t1), MFHI(s2), DIV(t0, t1), MFHI(s3), MFLO(s4),
            DIVU(t0, t1), MFLO(s5), DIV(t0, zero)});
    t.steps(11);
    CHECK_EQ(t.cpu.gpr[s0], ~0u);
    CHECK_EQ(t.cpu.gpr[s1], static_cast<u32>(-14));
    CHECK_EQ(t.cpu.gpr[s2], 1u);
    CHECK_EQ(t.cpu.gpr[s3], static_cast<u32>(-1));
    CHECK_EQ(t.cpu.gpr[s4], static_cast<u32>(-3));
    CHECK_EQ(t.cpu.gpr[s5], 0x7FFFFFFCu);
    Rig most;
    most.cpu.gpr[t0] = 0x80000000u, most.cpu.gpr[t1] = ~0u;
    most.load({DIV(t0, t1)});
    most.steps(1);
    CHECK_EQ(most.cpu.lo, 0x80000000u);
    CHECK_EQ(most.cpu.hi, 0u);
}

TEST(r3000_overflow_traps_without_writing) {
    for (const u32 inst : {ADD(t2, t0, t1), SUB(t2, t3, t1), ADDI(t2, t0, 1)}) {
        Rig t;
        t.cpu.gpr[t0] = 0x7FFFFFFF, t.cpu.gpr[t1] = 1, t.cpu.gpr[t2] = 0x55, t.cpu.gpr[t3] = 0x80000000u;
        t.load({inst});
        t.steps(1);
        CHECK_EQ(t.cpu.pc, kGeneral);
        CHECK_EQ(t.code(), 12u);
        CHECK_EQ(t.cpu.gpr[t2], 0x55u);
        CHECK_EQ(t.cp0(R3000::kEpc), kCode);
    }
}

TEST(r3000_branches_and_links) {
    Rig t;
    t.cpu.gpr[t0] = ~0u;
    t.load({BLTZAL(t0, 3), ADDIU(t1, zero, 1), ADDIU(t2, zero, 1), NOP, JAL(0x1100), ADDIU(t3, zero, 1)});
    t.load({JALR(t4, ra), ADDIU(t5, zero, 1)}, 0x1100);
    t.steps(2);
    CHECK_EQ(t.cpu.gpr[ra], kCode + 8);
    CHECK_EQ(t.cpu.pc, kCode + 16);
    CHECK_EQ(t.cpu.gpr[t1], 1u);  // the delay slot
    t.steps(2);
    CHECK_EQ(t.cpu.pc, 0x80001100u);
    CHECK_EQ(t.cpu.gpr[ra], kCode + 24);
    t.steps(2);
    CHECK_EQ(t.cpu.pc, kCode + 24);
    CHECK_EQ(t.cpu.gpr[t4], 0x80001108u);
    CHECK_EQ(t.cpu.gpr[t2], 0u);
    // BLTZAL links without branching too
    Rig n;
    n.load({BLTZAL(zero, 3), NOP});
    n.steps(2);
    CHECK_EQ(n.cpu.pc, kCode + 8);
    CHECK_EQ(n.cpu.gpr[ra], kCode + 8);
}

// What came with MIPS II and III is left to the system.
TEST(r3000_takes_bgezl_for_bgez) {
    // IRIX's own test of the processor: -2 is negative, so no branch, and both additions count (later ones skip the first).
    Rig t;
    t.load({ADDIU(t0, zero, -2), BGEZL(t0, 2), ADDIU(t0, t0, 1), ADDIU(t0, t0, 1)});
    t.steps(4);
    CHECK_EQ(t.cpu.gpr[t0], 0u);
}

TEST(r3000_later_instructions_are_reserved) {
    for (const u32 inst : {BEQL(zero, zero, 1), LD(t0, 0, zero), SD(t0, 0, zero), DADDIU(t0, zero, 1),
                           DADDU(t0, zero, zero), ERET, I(0x30, 0, 8, 0) /* LL */, I(0x2F, 0, 0, 0) /* CACHE */}) {
        Rig t;
        t.load({inst});
        t.steps(1);
        CHECK_EQ(t.cpu.pc, kGeneral);
        CHECK_EQ(t.code(), 10u);
    }
}

TEST(r3000_exceptions_push_the_status_stack) {
    Rig t;
    t.map(0, 0, 0x1000 | R3000::kValid | R3000::kGlobal);
    t.set(R3000::kStatus, 0x3);  // user mode, interrupts on
    t.cpu.set_pc(0);
    t.load({BEQ(zero, zero, 4), SYSCALL});
    t.load({RFE, NOP}, 0x80);
    t.steps(2);
    CHECK_EQ(t.cpu.pc, kGeneral);
    CHECK_EQ(t.code(), 8u);
    CHECK(t.in_delay_slot());
    CHECK_EQ(t.cp0(R3000::kEpc), 0u);  // the branch
    CHECK_EQ(t.cp0(R3000::kStatus), 0xCu);
    t.steps(1);
    CHECK_EQ(t.cp0(R3000::kStatus), 0x3u);
    // The old pair goes up as well and stays.
    Rig o;
    o.set(R3000::kStatus, 0x3C);
    o.load({RFE});
    o.steps(1);
    CHECK_EQ(o.cp0(R3000::kStatus), 0x3Fu);
}

TEST(r3000_reset_and_boot_vectors) {
    Rig t;
    std::vector<u8> rom(0x10000);
    t.bus.map_ram(0x1FC00000, rom.size(), rom.data(), false);
    store_be<u32>(rom.data(), SYSCALL);
    store_be<u32>(&rom[0x180], LW(t0, 0x4000, zero));
    t.cpu.reset();
    CHECK_EQ(t.cpu.pc, 0xBFC00000u);
    t.steps(1);
    CHECK_EQ(t.cpu.pc, 0xBFC00180u);
    t.steps(1);
    CHECK_EQ(t.cpu.pc, 0xBFC00100u);  // no TLB entry for a user address
}

TEST(r3000_tlb_translation_and_faults) {
    constexpr u32 kV = R3000::kValid, kDy = R3000::kDirty, kG = R3000::kGlobal;
    Rig t;
    t.w32(0x5010, 0xCAFE0001);
    t.map(10, 0x00403000 | 5 << 6, 0x5000 | kV | kDy);  // address space 5
    t.map(11, 0x00404000, 0x6000 | kV | kG);            // any, read only
    t.map(12, 0x00405000 | 5 << 6, 0x7000);             // not valid
    t.set(R3000::kEntryHi, 5 << 6);
    const auto access = [&](u32 inst, u32 address) {
        t.cpu.gpr[a0] = address;
        t.load({inst});
        t.cpu.set_pc(kCode);
        t.steps(1);
        return t.cpu.pc;
    };
    CHECK_EQ(access(LW(t0, 0, a0), 0x00403010), kCode + 4);
    CHECK_EQ(t.cpu.gpr[t0], 0xCAFE0001u);
    CHECK_EQ(access(SW(t0, 4, a0), 0x00403010), kCode + 4);
    CHECK_EQ(t.r32(0x5014), 0xCAFE0001u);

    // Read only
    CHECK_EQ(access(LW(t0, 0, a0), 0x00404010), kCode + 4);
    CHECK_EQ(access(SW(t0, 0, a0), 0x00404010), kGeneral);
    CHECK_EQ(t.code(), 1u);
    CHECK_EQ(t.cp0(R3000::kBadVAddr), 0x00404010u);
    // An entry that is not valid: the general vector
    CHECK_EQ(access(LW(t0, 0, a0), 0x00405010), kGeneral);
    CHECK_EQ(t.code(), 2u);
    // None at all: the quick one, with what the handler needs
    t.set(R3000::kContext, 0xC0200000);
    CHECK_EQ(access(SW(t0, 0, a0), 0x12345678), kUtlb);
    CHECK_EQ(t.code(), 3u);
    CHECK_EQ(t.cp0(R3000::kBadVAddr), 0x12345678u);
    CHECK_EQ(t.cp0(R3000::kContext), 0xC0200000u | 0x12345 << 2);
    CHECK_EQ(t.cp0(R3000::kEntryHi), 0x12345000u | 5 << 6);
    // The kernel's mapped segment never has the quick one.
    CHECK_EQ(access(LW(t0, 0, a0), 0xC0001000), kGeneral);
    CHECK_EQ(t.code(), 2u);

    // Another address space, then back
    t.set(R3000::kEntryHi, 6 << 6);
    CHECK_EQ(access(LW(t0, 0, a0), 0x00403010), kUtlb);
    t.set(R3000::kEntryHi, 6 << 6);
    CHECK_EQ(access(LW(t0, 0, a0), 0x00404010), kCode + 4);  // global
    t.set(R3000::kEntryHi, 5 << 6);
    CHECK_EQ(access(LW(t0, 0, a0), 0x00403010), kCode + 4);

    // A translation goes with the entry it came from.
    t.map(10, 0x00500000 | 5 << 6, 0x5000 | kV);
    CHECK_EQ(access(LW(t0, 0, a0), 0x00403010), kUtlb);
}

TEST(r3000_tlb_instructions) {
    Rig t;
    t.map(20, 0x00403000 | 5 << 6, 0x5000 | R3000::kValid);
    t.load({TLBP, TLBR, TLBP});
    t.set(R3000::kIndex, 0);
    t.set(R3000::kEntryHi, 0x00403000 | 5 << 6);
    t.steps(1);
    CHECK_EQ(t.cp0(R3000::kIndex), 20u << 8);
    t.set(R3000::kEntryHi, 0), t.set(R3000::kEntryLo, 0);
    t.steps(1);
    CHECK_EQ(t.cp0(R3000::kEntryHi), 0x00403000u | 5 << 6);
    CHECK_EQ(t.cp0(R3000::kEntryLo), 0x5000u | R3000::kValid);
    t.set(R3000::kEntryHi, 0x00403000 | 6 << 6);
    t.steps(1);
    CHECK_EQ(t.cp0(R3000::kIndex) >> 31, 1u);

    // TLBWR goes through all entries but the first eight.
    Rig r;
    u64 written = 0;
    for (u32 i = 0; i < 400; ++i) {
        r.load({TLBWR, NOP, NOP});
        const u32 page = 0x01000000 + i * 0x1000;
        r.set(R3000::kEntryHi, page), r.set(R3000::kEntryLo, R3000::kValid);
        r.cpu.set_pc(kCode);
        r.steps(1 + i % 3);
        r.load({TLBP});
        r.cpu.set_pc(kCode);
        r.steps(1);
        CHECK_EQ(r.cp0(R3000::kIndex) >> 31, 0u);
        written |= u64{1} << (r.cp0(R3000::kIndex) >> 8 & 63);
    }
    CHECK_EQ(written, ~u64{0xFF});
}

TEST(r3000_user_mode_limits) {
    const auto user = [](u32 inst) {
        Rig t;
        t.map(0, 0, 0x1000 | R3000::kValid | R3000::kGlobal);
        t.set(R3000::kStatus, 0x2);
        t.cpu.gpr[a0] = 0x80001000u;
        t.load({inst});
        t.cpu.set_pc(0);
        t.steps(1);
        CHECK_EQ(t.cpu.pc, kGeneral);
        return t.cp0(R3000::kCause) & 0x3000007Cu;
    };
    CHECK_EQ(user(LW(t0, 0, a0)), 4u << 2);
    CHECK_EQ(user(SW(t0, 0, a0)), 5u << 2);
    CHECK_EQ(user(MFC0(t0, R3000::kStatus)), 11u << 2);
    CHECK_EQ(user(MTC1(t0, 0)), 11u << 2 | 1u << 28);
    CHECK_EQ(user(0x12u << 26), 11u << 2 | 2u << 28);
}

TEST(r3000_loads_and_stores_of_every_size) {
    Rig t;
    t.cpu.gpr[a0] = 0x80002000u, t.cpu.gpr[t9] = 0x8182F384u;
    t.load({SW(t9, 0, a0), LB(t0, 1, a0), LBU(t1, 1, a0), LH(t2, 2, a0), SB(t9, 5, a0), SH(t9, 6, a0), LH(t3, 1, a0)});
    t.steps(6);
    CHECK_EQ(t.cpu.gpr[t0], 0xFFFFFF82u);
    CHECK_EQ(t.cpu.gpr[t1], 0x82u);
    CHECK_EQ(t.cpu.gpr[t2], 0xFFFFF384u);
    CHECK_EQ(t.r32(0x2004), 0x0084F384u);
    t.steps(1);  // not aligned
    CHECK_EQ(t.code(), 4u);
    CHECK_EQ(t.cp0(R3000::kBadVAddr), 0x80002001u);
}

TEST(r3000_unaligned_words) {
    for (unsigned at = 0; at < 4; ++at) {
        Rig t;
        const u32 address = 0x80002000u + at;
        for (unsigned i = 0; i < 16; ++i) t.ram[0x2000 + i] = static_cast<u8>(0x10 + i);
        t.cpu.gpr[a0] = address, t.cpu.gpr[t9] = 0xA1B2C3D4u;
        t.load({LWL(t0, 0, a0), LWR(t0, 3, a0), SWL(t9, 8, a0), SWR(t9, 11, a0)});
        t.steps(4);
        CHECK_EQ(t.cpu.gpr[t0], load_be<u32>(&t.ram[0x2000 + at]));
        CHECK_EQ(load_be<u32>(&t.ram[0x2008 + at]), 0xA1B2C3D4u);
        for (unsigned i = 8; i < 16; ++i)
            if (i < 8 + at || i >= 12 + at) CHECK_EQ(t.ram[0x2000 + i], 0x10 + i);
    }
    // Only the bytes named are changed in the register.
    Rig t;
    t.w32(0x2000, 0x01020304);
    t.cpu.gpr[a0] = 0x80002000u, t.cpu.gpr[t0] = t.cpu.gpr[t1] = 0xAABBCCDDu;
    t.load({LWL(t0, 1, a0), LWR(t1, 1, a0)});
    t.steps(2);
    CHECK_EQ(t.cpu.gpr[t0], 0x020304DDu);
    CHECK_EQ(t.cpu.gpr[t1], 0xAABB0102u);
}

// As a kernel measures its data cache: marks at every power of two, until one shows through at the start.
// The data cache is written through, keeps what it has when the memory is
// changed past it, and is emptied by storing bytes while it is isolated.
TEST(r3000_data_cache_keeps_old_data) {
    Rig t;
    t.cpu.gpr[a0] = 0x80002000u, t.cpu.gpr[a1] = 0xA0002000u, t.cpu.gpr[t8] = R3000::kIsC;
    t.cpu.gpr[t0] = 0x11223344u, t.cpu.gpr[t1] = 0x55667788u;
    t.load({SW(t0, 0, a0), LW(t2, 0, a1), SW(t1, 0, a1), LW(t3, 0, a0), SB(t0, 1, a0), LW(t4, 0, a0), LW(t5, 0, a1),
            MTC0(t8, 12), SB(zero, 0, a0), MTC0(zero, 12), LW(t6, 0, a0), LBU(t7, 2, a0)});
    t.steps(12);
    CHECK_EQ(t.cpu.gpr[t2], 0x11223344u);
    CHECK_EQ(t.cpu.gpr[t3], 0x11223344u);
    CHECK_EQ(t.cpu.gpr[t4], 0x11443344u);
    CHECK_EQ(t.cpu.gpr[t5], 0x55447788u);
    CHECK_EQ(t.cpu.gpr[t6], 0x55447788u);
    CHECK_EQ(t.cpu.gpr[t7], 0x77u);
}

TEST(r3000_isolated_cache) {
    Rig t;
    t.w32(0x2000, 0x11111111);
    t.cpu.gpr[a0] = 0x80002000u, t.cpu.gpr[a1] = 0x80002000u + 0x4000, t.cpu.gpr[a2] = 0x80002000u + 0x8000;
    t.cpu.gpr[t8] = R3000::kIsC, t.cpu.gpr[t9] = 0x22222222u;
    t.load({LW(t0, 0, a0), MTC0(t8, R3000::kStatus), SW(t9, 0, a0), LW(t1, 0, a0), MFC0(s0, R3000::kStatus),
            SW(zero, 0, a1), LW(t2, 0, a2), MFC0(s1, R3000::kStatus), SB(zero, 0, a0), LW(t3, 0, a0),
            MFC0(s2, R3000::kStatus), MTC0(zero, R3000::kStatus), LW(t4, 0, a0)});
    t.steps(13);
    CHECK_EQ(t.cpu.gpr[t1], 0x22222222u);
    CHECK_EQ(t.cpu.gpr[s0] & R3000::kCM, 0u);
    CHECK_EQ(t.cpu.gpr[t2], 0x22222222u);  // 32 KiB on is the same line, 16 KiB on is not
    CHECK_EQ(t.cpu.gpr[s1] & R3000::kCM, R3000::kCM);
    CHECK_EQ(t.cpu.gpr[s2] & R3000::kCM, R3000::kCM);  // a byte makes the line invalid
    CHECK_EQ(t.cpu.gpr[t4], 0x11111111u);  // memory never changed
    CHECK_EQ(t.r32(0x2000), 0x11111111u);

    // Swapped, it is the other cache.
    Rig s;
    s.cpu.gpr[a0] = 0x80002000u, s.cpu.gpr[t8] = R3000::kIsC, s.cpu.gpr[t7] = R3000::kIsC | R3000::kSwC;
    s.cpu.gpr[t9] = 7;
    s.load({MTC0(t8, R3000::kStatus), SW(t9, 0, a0), MTC0(t7, R3000::kStatus), LW(t0, 0, a0),
            MTC0(t8, R3000::kStatus), LW(t1, 0, a0)});
    s.steps(6);
    CHECK_EQ(s.cpu.gpr[t0], 0u);
    CHECK_EQ(s.cpu.gpr[t1], 7u);
}

TEST(r3000_interrupts) {
    Rig t;
    t.load({NOP, NOP, NOP, NOP});
    t.cpu.set_int_line(3, true);  // Cause.IP5
    t.steps(1);
    t.set(R3000::kStatus, 1u << 13);  // allowed, but not enabled
    t.steps(1);
    t.set(R3000::kStatus, 1u << 12 | 1);  // enabled, but another one
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kCode + 12);
    t.set(R3000::kStatus, 1u << 13 | 1);
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kGeneral);
    CHECK_EQ(t.code(), 0u);
    CHECK_EQ(t.cp0(R3000::kCause), 1u << 13);
    CHECK_EQ(t.cp0(R3000::kEpc), kCode + 12);
    CHECK_EQ(t.cp0(R3000::kStatus), 1u << 13 | 4);
    t.cpu.set_int_line(3, false);
    CHECK_EQ(t.cp0(R3000::kCause), 0u);
    t.set(R3000::kCause, ~0u);  // software can only ask for its own two
    CHECK_EQ(t.cp0(R3000::kCause), 0x300u);
}

TEST(r3000_missing_page_comes_before_an_interrupt) {
    Rig t;
    t.set(R3000::kStatus, R3000::kIEc | 0x400);
    t.cpu.set_int_line(0, true);
    t.cpu.set_pc(0x00400000);
    t.steps(1);
    CHECK_EQ(t.code(), 2u);  // TLBL
    CHECK_EQ(t.cpu.pc, 0x80000000u);
}

TEST(r3000_bus_errors) {
    Rig t;
    int writes = 0;
    t.bus.set_error_handler([&](u64, unsigned, bool is_write) { writes += is_write; });
    t.cpu.gpr[a0] = 0xB0000000u;
    t.load({SW(zero, 0, a0), LW(t0, 0, a0)});
    t.steps(1);
    CHECK_EQ(t.cpu.pc, kCode + 4);
    CHECK_EQ(writes, 1);
    t.steps(1);
    CHECK_EQ(t.code(), 7u);
    CHECK_EQ(t.cp0(R3000::kEpc), kCode + 4);
    t.cpu.set_pc(0xB0000000u);
    t.steps(1);
    CHECK_EQ(t.code(), 6u);
    t.cpu.set_pc(kCode + 2);
    t.steps(1);
    CHECK_EQ(t.code(), 4u);
    CHECK_EQ(t.cp0(R3000::kEpc), kCode + 2);
}

// Memory that the machine maps anew, as when a PROM measures it, is seen at once
// (past the data cache, which keeps what it has).
TEST(r3000_changed_mappings) {
    Rig t;
    std::vector<u8> other(0x10000);
    store_be<u32>(other.data(), 2);
    t.w32(0x20000, 1);
    t.cpu.gpr[a0] = 0xA0020000u;
    t.load({LW(t0, 0, a0), LW(t1, 0, a0)});
    t.steps(1);
    t.bus.map_ram(0x20000, other.size(), other.data());
    t.steps(1);
    CHECK_EQ(t.cpu.gpr[t0], 1u);
    CHECK_EQ(t.cpu.gpr[t1], 2u);
}

TEST(r3000_time) {
    Rig t;
    t.load({BEQ(zero, zero, -1), NOP});
    t.cpu.run_until(1000);
    CHECK_EQ(t.cpu.cycles(), 1000ull);
    CHECK_EQ(t.cpu.instructions(), 1000ull);
    t.cpu.set_cycles_per_instruction(2.5);
    const u64 deadline = 1500;
    t.cpu.run_until(5000, &deadline);
    CHECK_EQ(t.cpu.cycles(), 1500ull);
    CHECK_EQ(t.cpu.instructions(), 1200ull);
    t.cpu.request_stop();
    t.cpu.run_until(5000);
    CHECK_EQ(t.cpu.cycles(), 1500ull);
    t.cpu.clear_stop();
    t.cpu.reset();  // the machine's clock runs on
    CHECK_EQ(t.cpu.cycles(), 1500ull);
}

TEST(r3010_arithmetic) {
    Rig t;
    t.set(R3000::kStatus, R3000::kCU1);
    t.set_double(2, 1.5), t.set_double(4, -0.25);
    t.cpu.fpr[10] = bits(3.0f), t.cpu.fpr[11] = bits(2.0f), t.cpu.fpr[12] = static_cast<u32>(-5);
    t.load({COP1(kD, 4, 2, 6, 0x00), COP1(kD, 4, 2, 8, 0x02), COP1(kS, 11, 10, 13, 0x03), COP1(kW, 0, 12, 14, 0x21),
            COP1(kS, 0, 13, 16, 0x24), COP1(kD, 0, 4, 18, 0x05), COP1(kS, 0, 10, 20, 0x07), COP1(kS, 0, 13, 22, 0x21),
            COP1(kD, 0, 22, 24, 0x20), COP1(kS, 10, 11, 0, 0x3C) /* C.LT.S */, BC1T(1), NOP, CFC1(t1, 0)});
    t.steps(10);
    CHECK_EQ(t.get_double(6), 1.25);
    CHECK_EQ(t.get_double(8), -0.375);
    CHECK_EQ(t.cpu.fpr[13], bits(1.5f));
    CHECK_EQ(t.get_double(14), -5.0);
    CHECK_EQ(t.cpu.fpr[16], 2u);  // to even
    CHECK_EQ(t.get_double(18), 0.25);
    CHECK_EQ(t.cpu.fpr[20], bits(-3.0f));
    CHECK_EQ(t.get_double(22), 1.5);
    CHECK_EQ(t.cpu.fpr[24], bits(1.5f));
    CHECK_EQ(t.cpu.fcr31, 1u << 23 | 1u << 2);  // the condition, and Inexact from the rounding
    t.steps(3);
    CHECK_EQ(t.cpu.pc, kCode + 4 * 13);
    CHECK_EQ(t.cpu.gpr[t1], 0x0340u);
}

TEST(r3010_rounding_and_transfers) {
    for (const auto& [mode, expected] : {std::pair{0u, 2u}, {1u, 1u}, {2u, 2u}, {3u, 1u}}) {
        Rig t;
        t.set(R3000::kStatus, R3000::kCU1);
        t.cpu.gpr[t0] = mode, t.cpu.gpr[a0] = 0x80002000u;
        t.w32(0x2000, bits(1.75f));
        t.load({CTC1(t0, 31), LWC1(2, 0, a0), COP1(kS, 0, 2, 4, 0x24), SWC1(4, 4, a0)});
        t.steps(4);
        CHECK_EQ(t.r32(0x2004), expected);
    }
}

// An exception is an interrupt, taken at the instruction that caused it.
TEST(r3010_exceptions_interrupt) {
    constexpr u32 kEnableZ = 1u << 10, kCauseZ = 1u << 15, kFlagZ = 1u << 5;
    const u32 divide = COP1(kS, 1, 0, 2, 0x03);
    Rig t;
    t.set(R3000::kStatus, R3000::kCU1 | 1u << 10 | 1);
    t.cpu.fpr[0] = bits(1.0f), t.cpu.fpr[1] = 0, t.cpu.fpr[2] = 0x1234;
    t.cpu.gpr[t0] = kEnableZ;
    t.load({CTC1(t0, 31), BEQ(zero, zero, 4), divide});
    t.load({CTC1(zero, 31)}, 0x80);
    t.steps(3);
    CHECK_EQ(t.cpu.pc, kGeneral);
    CHECK_EQ(t.code(), 0u);
    CHECK(t.in_delay_slot());
    CHECK_EQ(t.cp0(R3000::kEpc), kCode + 4);
    CHECK_EQ(t.cp0(R3000::kCause) & R3000::kIntMask, 1u << 10);
    CHECK_EQ(t.cpu.fcr31, kEnableZ | kCauseZ);
    CHECK_EQ(t.cpu.fpr[2], 0x1234u);
    t.steps(1);  // the handler clears the cause, and with it the interrupt
    CHECK_EQ(t.cp0(R3000::kCause) & R3000::kIntMask, 0u);

    // Without the trap: the default result and the flag
    Rig n;
    n.set(R3000::kStatus, R3000::kCU1 | 1u << 10 | 1);
    n.cpu.fpr[0] = bits(1.0f);
    n.load({divide});
    n.steps(1);
    CHECK_EQ(n.cpu.fpr[2], 0x7F800000u);
    CHECK_EQ(n.cpu.fcr31, kCauseZ | kFlagZ);

    // With interrupts off it waits.
    Rig w;
    w.set(R3000::kStatus, R3000::kCU1);
    w.cpu.fpr[0] = bits(1.0f), w.cpu.gpr[t0] = kEnableZ;
    w.load({CTC1(t0, 31), divide, NOP});
    w.steps(2);
    CHECK_EQ(w.cpu.pc, kCode + 8);
    w.set(R3000::kStatus, R3000::kCU1 | 1u << 10 | 1);
    w.steps(1);
    CHECK_EQ(w.cpu.pc, kGeneral);
}

TEST(r3010_leaves_hard_cases_to_software) {
    constexpr u32 kCauseE = 1u << 17;
    const auto run = [](u32 inst, u32 a, u32 b) {
        Rig t;
        t.set(R3000::kStatus, R3000::kCU1);
        t.cpu.fpr[0] = a, t.cpu.fpr[1] = b, t.cpu.fpr[2] = 0x1234;
        t.load({inst});
        t.steps(1);
        CHECK_EQ(t.cpu.fpr[2], 0x1234u);
        return t.cpu.fcr31;
    };
    CHECK_EQ(run(COP1(kS, 1, 0, 2, 0x00), 1, bits(1.0f)), kCauseE);            // a denormal
    CHECK_EQ(run(COP1(kS, 1, 0, 2, 0x02), 0x00800000, bits(0.5f)), kCauseE);   // a tiny result
    CHECK_EQ(run(COP1(kS, 1, 0, 2, 0x00), 0x7FBFFFFF, bits(1.0f)), kCauseE);   // a quiet NaN
    CHECK_EQ(run(COP1(kS, 0, 0, 2, 0x24), bits(3e9f), 0), kCauseE);            // too large an integer
    CHECK_EQ(run(COP1(kS, 1, 0, 0, 0x34), bits(1.0f), 1), kCauseE);            // comparing with a denormal
    CHECK_EQ(run(COP1(kS, 0, 0, 2, 0x04), bits(4.0f), 0), kCauseE);            // SQRT came with the R4000
    // An integer out of range is only an invalid operation if that is to trap.
    Rig t;
    t.set(R3000::kStatus, R3000::kCU1);
    t.cpu.fpr[0] = bits(3e9f), t.cpu.fcr31 = 1u << 11;
    t.load({COP1(kS, 0, 0, 2, 0x24)});
    t.steps(1);
    CHECK_EQ(t.cpu.fcr31, 1u << 16 | 1u << 11);
}
