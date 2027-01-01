// SPDX-License-Identifier: GPL-2.0-or-later
// MIPS R3000A processor with its R3010A floating-point unit: an interpreter.
//
// It is a class of its own because what differs from the R4000 is what that
// class is mostly about: exceptions push a stack of three kernel/user and
// interrupt-enable bits instead of setting EXL, a TLB entry maps one 4 KiB
// page, there is no timer and nothing of 64 bits. At 33 MHz it needs neither
// decoded blocks nor a recompiler.
//
// The data cache holds data: it is written through, and software has to empty
// it where something else has changed the memory, as on the real chip (SGI's
// PROM tests just that). A line is one word. Instructions always come from
// memory; the instruction cache only answers while software has isolated it
// (Status.IsC and SwC) to measure or empty it.
//
// Not modelled: load delay slots (a loaded value can be used at once, which
// no correct program notices), the time of multiplications, divisions, cache
// misses and FPU operations, and little-endian user mode (Status.RE).
//
// References: Kane and Heinrich, MIPS RISC Architecture; IDT R30xx Family
// Software Reference Manual.
#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <vector>

#include "core/types.h"
#include "cpu/processor.h"

namespace vb {
class Bus;
}

namespace vb::mips {

class R3000 final : public Processor {
public:
    static constexpr unsigned kTlbEntries = 64;
    static constexpr unsigned kWired = 8;  // entries that TLBWR leaves alone
    static constexpr u32 kResetVector = 0xBFC00000u;

    enum Cp0 : unsigned {
        kIndex = 0, kRandom = 1, kEntryLo = 2, kContext = 4, kBadVAddr = 8, kEntryHi = 10,
        kStatus = 12, kCause = 13, kEpc = 14, kPrid = 15,
    };
    // Status
    static constexpr u32 kIEc = 1u << 0, kKUc = 1u << 1;  // now; the next two pairs: previous and old
    static constexpr u32 kIntMask = 0xFFu << 8;
    static constexpr u32 kIsC = 1u << 16, kSwC = 1u << 17, kCM = 1u << 19;
    static constexpr u32 kBEV = 1u << 22;
    static constexpr u32 kCU0 = 1u << 28, kCU1 = 1u << 29;
    // EntryLo
    static constexpr u32 kGlobal = 1u << 8, kValid = 1u << 9, kDirty = 1u << 10, kUncached = 1u << 11;

    enum class Exc : u32 {
        Int = 0, Mod = 1, TLBL = 2, TLBS = 3, AdEL = 4, AdES = 5, IBE = 6, DBE = 7,
        Sys = 8, Bp = 9, RI = 10, CpU = 11, Ov = 12,
    };

    struct Options {
        u32 prid = 0x0230;           // R3000A
        u32 fpu_revision = 0x0340;   // R3010A
        u32 icache_bytes = 32u << 10, dcache_bytes = 32u << 10;  // powers of two
    };

    explicit R3000(Bus& bus) : R3000(bus, Options{}) {}
    R3000(Bus& bus, const Options& options);
    ~R3000() override;

    void reset();
    void step();
    // Executes until the cycle counter reaches `cycle` (or `*deadline`, which
    // may move earlier while running) or a stop is requested.
    void run_until(u64 cycle, const u64* deadline = nullptr);
    void request_stop() override { stop_.store(true, std::memory_order_relaxed); }
    bool stop_requested() const { return stop_.load(std::memory_order_relaxed); }
    void clear_stop() { stop_.store(false, std::memory_order_relaxed); }

    // External interrupt lines Int0..Int5 drive Cause.IP2..IP7. Int0 is the
    // FPU's, as SGI wired it; the machine has the others.
    static constexpr unsigned kFpuLine = 0;
    void set_int_line(unsigned line, bool asserted);

    u64 cycles() const override { return time_fp_ >> kCycleFracBits; }
    u64 instructions() const override { return instructions_; }
    void set_cycles_per_instruction(double cpi) override;

    void set_pc(u64 address) override {
        pc = static_cast<u32>(address);
        npc_ = pc + 4;
        next_delay_ = false;
    }
    u64 program_counter() const override { return sext32(pc); }
    u64 general_register(unsigned n) const override { return sext32(gpr[n]); }
    void set_general_register(unsigned n, u64 value) override { gpr[n] = static_cast<u32>(value); }
    u64 cp0_read(unsigned reg) const override;
    void cp0_write(unsigned reg, u64 value) override;
    bool debug_read32(u64 vaddr, u32& value) const override;

    // Debugger hook, called as each exception is taken: its code, the
    // instruction's address, Status before the exception.
    std::function<void(Exc code, u32 pc, u32 status)> exception_hook;

    // Architectural state, public for the debugger and unit tests.
    std::array<u32, 32> gpr{};
    u32 hi = 0, lo = 0;
    u32 pc = 0;  // address of the next instruction to execute
    std::array<u32, 32> fpr{};  // a double lies in an even register (its low half) and the next
    u32 fcr31 = 0;

private:
    enum Access : unsigned { kFetch, kLoad, kStore };
    enum class Fault { None, Address, Refill, Invalid, Modified };
    struct TlbEntry {
        u32 hi = 0, lo = 0;
    };

    // Recent translations of 4 KiB pages, for each mode and kind of access.
    // The tag holds the address space number, so that switching processes
    // does not empty the table.
    struct FastEntry {
        u32 tag = 0;         // virtual page | ASID | 1; 0: unused
        u32 page = 0;        // physical
        u32 line = 0;        // the tag of its lines in the data cache; 0: not cached
        u8* host = nullptr;  // the page in host memory; null: a device, or ROM for a store
    };
    static constexpr unsigned kFastEntries = 1024;
    static unsigned fast_index(u32 vaddr) { return (vaddr >> 12) & (kFastEntries - 1); }

    struct Cache {
        struct Line {
            u32 tag = 0, data = 0;  // the tag is the address' upper part | 1; 0: invalid
        };
        std::vector<Line> lines;
        Line& at(u32 paddr) { return lines[(paddr >> 2) & (lines.size() - 1)]; }
        u32 tag(u32 paddr) const { return (paddr & ~static_cast<u32>(lines.size() * 4 - 1)) | 1; }
    };

    Fault translate(u32 vaddr, Access access, bool user, u32& paddr, bool& cached) const;
    FastEntry* find(u32 vaddr, Access access);  // null: an exception was raised
    FastEntry* fill(u32 vaddr, Access access, FastEntry& e);
    void flush_fast();
    void drop_fast(u32 vaddr);
    void tlb_write(unsigned index);
    void tlb_probe();
    unsigned random() const { return kTlbEntries - 1 - static_cast<unsigned>(instructions_ % (kTlbEntries - kWired)); }

    template <typename T> bool load(u32 vaddr, T& out);
    template <typename T> bool store(u32 vaddr, T value);
    bool load_containing(u32 vaddr, u32& out);
    bool store_part(u32 vaddr, u32 value, unsigned bytes);  // SWL, SWR: the upper `bytes` of `value`
    Cache& isolated_cache() { return (status_ & kSwC) ? icache_ : dcache_; }
    u32 isolated_load(u32 paddr);

    bool interrupt_pending() const { return (status_ & kIEc) && (cause_ & status_ & kIntMask); }
    void raise(Exc code, u32 vector = 0x80, unsigned coprocessor = 0);
    void memory_fault(Fault fault, u32 vaddr, Access access);

    void execute(u32 inst);
    void execute_special(u32 inst);
    void execute_cop0(u32 inst);
    void branch(bool taken, u32 inst);
    void jump(u32 target);
    bool coprocessor_usable(unsigned n);  // false: the exception was raised

    // FPU (r3010.cpp)
    void execute_cop1(u32 inst);
    template <typename F> void fp_compute(unsigned func, unsigned ft, unsigned fs, unsigned fd);
    void fp_convert_from_int(unsigned func, unsigned fs, unsigned fd);
    bool fp_commit(u32 cause);
    void fp_unimplemented();
    bool fp_update_line();
    u64 fpr_read64(unsigned n) const { return u64{fpr[n | 1]} << 32 | fpr[n & ~1u]; }
    void fpr_write64(unsigned n, u64 v) {
        fpr[n & ~1u] = static_cast<u32>(v);
        fpr[n | 1] = static_cast<u32>(v >> 32);
    }

    Bus& bus_;
    Options opts_;

    static constexpr unsigned kCycleFracBits = 10;
    u64 time_fp_ = 0;                        // cycle counter, kCycleFracBits fractional bits
    u64 weight_ = u64{1} << kCycleFracBits;  // charged per instruction
    u64 instructions_ = 0;
    std::atomic<bool> stop_{false};

    u32 npc_ = 0;             // what follows the next instruction
    u32 cur_pc_ = 0;          // the instruction being executed
    bool next_delay_ = false;  // the next one is in a delay slot
    bool in_delay_ = false;

    u32 status_ = 0, cause_ = 0, epc_ = 0, badvaddr_ = 0, context_ = 0;
    u32 index_ = 0, entrylo_ = 0, entryhi_ = 0;
    u32 asid_tag_ = 1;  // the ASID as the fast tables' tags have it
    std::array<TlbEntry, kTlbEntries> tlb_{};
    std::array<std::array<std::array<FastEntry, kFastEntries>, 3>, 2> fast_{};  // [user][access]
    Cache icache_, dcache_;
};

}  // namespace vb::mips
