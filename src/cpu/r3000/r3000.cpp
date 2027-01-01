// SPDX-License-Identifier: GPL-2.0-or-later
// MIPS R3000A interpreter (see r3000.h).
#include "cpu/r3000/r3000.h"

#include <algorithm>
#include <climits>

#include "core/endian.h"
#include "core/scheduler.h"
#include "mem/bus.h"

namespace vb::mips {

namespace {

constexpr u32 kPage = 0xFFFFF000u;
constexpr u32 kAsid = 0x00000FC0u;
constexpr u32 kEntryLoMask = 0xFFFFFF00u;
constexpr u32 kIndexMask = 0x00003F00u, kProbeFailed = 0x80000000u;
constexpr u32 kPteBase = 0xFFE00000u;
constexpr u32 kStatusWriteMask = 0xF247FF3Fu;  // CU, RE, BEV, PZ, SwC, IsC, IM, the KU and IE bits
constexpr u32 kSoftwareInterrupts = 0x00000300u;
constexpr u32 kCauseBD = 0x80000000u;
constexpr u32 kUtlbVector = 0;

unsigned f_rs(u32 i) { return (i >> 21) & 31; }
unsigned f_rt(u32 i) { return (i >> 16) & 31; }
unsigned f_rd(u32 i) { return (i >> 11) & 31; }
unsigned f_sa(u32 i) { return (i >> 6) & 31; }
u32 f_simm(u32 i) { return static_cast<u32>(sext16(i & 0xFFFF)); }

}  // namespace

R3000::R3000(Bus& bus, const Options& options) : bus_(bus), opts_(options) {
    // (It keeps no decoded code, so writes to code do not matter.)
    bus_.add_processor(this, [](const u8*) {}, [this] { flush_fast(); });
    reset();
}

R3000::~R3000() { bus_.remove_processor(this); }

void R3000::reset() {
    gpr.fill(0);
    fpr.fill(0);
    hi = lo = fcr31 = 0;
    cause_ = epc_ = badvaddr_ = context_ = 0;
    index_ = entrylo_ = entryhi_ = 0;
    asid_tag_ = 1;
    status_ = kBEV;
    tlb_.fill(TlbEntry{});
    icache_.lines.assign(opts_.icache_bytes / 4, {});
    dcache_.lines.assign(opts_.dcache_bytes / 4, {});
    flush_fast();
    // (The cycle counter is the machine's master clock and runs on.)
    in_delay_ = false;
    set_pc(kResetVector);
}

void R3000::set_cycles_per_instruction(double cpi) {
    weight_ = std::max<u64>(1, static_cast<u64>(cpi * (1u << kCycleFracBits) + 0.5));
}

void R3000::set_int_line(unsigned line, bool asserted) {
    if (line > 5) return;
    const u32 bit = 1u << (10 + line);
    cause_ = asserted ? (cause_ | bit) : (cause_ & ~bit);
}

// ---------------------------------------------------------------------------
// Main loop
// ---------------------------------------------------------------------------

void R3000::step() {
    time_fp_ += weight_;
    ++instructions_;
    cur_pc_ = pc;
    in_delay_ = next_delay_;
    next_delay_ = false;

    if (VB_UNLIKELY(pc & 3)) return memory_fault(Fault::Address, pc, kFetch);
    const FastEntry* const e = find(pc, kFetch);
    if (VB_UNLIKELY(!e)) return;
    // After the page: IRIX's interrupt code reads the interrupted instruction and cannot bear a TLB miss there.
    if (VB_UNLIKELY(interrupt_pending())) return raise(Exc::Int);
    u32 inst;
    if (VB_LIKELY(e->host != nullptr)) inst = load_be<u32>(e->host + (pc & 0xFFF));
    else if (!bus_.read<u32>(e->page | (pc & 0xFFF), inst)) return raise(Exc::IBE);

    pc = npc_;
    npc_ += 4;
    execute(inst);
    gpr[0] = 0;
}

void R3000::run_until(u64 cycle, const u64* deadline) {
    const u64 never = Scheduler::kNever;
    const u64& limit = deadline ? *deadline : never;
    while (cycles() < cycle && cycles() < limit && !stop_requested()) step();
}

// ---------------------------------------------------------------------------
// Exceptions
// ---------------------------------------------------------------------------

void R3000::raise(Exc code, u32 vector, unsigned coprocessor) {
    if (exception_hook) exception_hook(code, cur_pc_, status_);
    epc_ = in_delay_ ? cur_pc_ - 4 : cur_pc_;
    cause_ = (cause_ & kIntMask) | static_cast<u32>(code) << 2 | coprocessor << 28 | (in_delay_ ? kCauseBD : 0);
    // Previous becomes old, current previous; now in the kernel with interrupts off.
    status_ = (status_ & ~0x3Fu) | (status_ & 0xFu) << 2;
    set_pc(((status_ & kBEV) ? 0xBFC00100u : 0x80000000u) + vector);
}

void R3000::memory_fault(Fault fault, u32 vaddr, Access access) {
    badvaddr_ = vaddr;
    if (fault == Fault::Address) return raise(access == kStore ? Exc::AdES : Exc::AdEL);
    context_ = (context_ & kPteBase) | (vaddr >> 12 & 0x7FFFF) << 2;
    entryhi_ = (vaddr & kPage) | (entryhi_ & kAsid);
    if (fault == Fault::Modified) return raise(Exc::Mod);
    // Only user addresses have the quick way in, and only if no entry matches.
    const bool quick = fault == Fault::Refill && vaddr < 0x80000000u;
    raise(access == kStore ? Exc::TLBS : Exc::TLBL, quick ? kUtlbVector : 0x80);
}

// ---------------------------------------------------------------------------
// Addresses
// ---------------------------------------------------------------------------

R3000::Fault R3000::translate(u32 vaddr, Access access, bool user, u32& paddr, bool& cached) const {
    if (vaddr >= 0x80000000u) {
        if (user) return Fault::Address;
        if (vaddr < 0xC0000000u) {  // KSEG0, KSEG1
            paddr = vaddr & 0x1FFFFFFFu;
            cached = vaddr < 0xA0000000u;
            return Fault::None;
        }
    }
    for (const TlbEntry& e : tlb_) {
        if ((e.hi ^ vaddr) & kPage) continue;
        if (!(e.lo & kGlobal) && ((e.hi ^ entryhi_) & kAsid)) continue;
        if (!(e.lo & kValid)) return Fault::Invalid;
        if (access == kStore && !(e.lo & kDirty)) return Fault::Modified;
        paddr = (e.lo & kPage) | (vaddr & ~kPage);
        cached = !(e.lo & kUncached);
        return Fault::None;
    }
    return Fault::Refill;
}

VB_FORCEINLINE R3000::FastEntry* R3000::find(u32 vaddr, Access access) {
    FastEntry& e = fast_[(status_ & kKUc) != 0][access][fast_index(vaddr)];
    if (VB_LIKELY(e.tag == ((vaddr & kPage) | asid_tag_))) return &e;
    return fill(vaddr, access, e);
}

VB_NOINLINE R3000::FastEntry* R3000::fill(u32 vaddr, Access access, FastEntry& e) {
    u32 paddr = 0;
    bool cached = false;
    if (const Fault fault = translate(vaddr, access, (status_ & kKUc) != 0, paddr, cached); fault != Fault::None) {
        memory_fault(fault, vaddr, access);
        return nullptr;
    }
    e.tag = (vaddr & kPage) | asid_tag_;
    e.page = paddr & kPage;
    e.line = cached ? dcache_.tag(e.page) : 0;
    e.host = access == kStore ? bus_.host_write_ptr(e.page) : bus_.host_read_ptr(e.page);
    return &e;
}

void R3000::flush_fast() {
    for (auto& mode : fast_)
        for (auto& table : mode) table.fill(FastEntry{});
}

void R3000::drop_fast(u32 vaddr) {
    for (auto& mode : fast_)
        for (auto& table : mode) table[fast_index(vaddr)].tag = 0;
}

void R3000::tlb_write(unsigned index) {
    TlbEntry& e = tlb_[index];
    drop_fast(e.hi);
    e = {entryhi_, entrylo_};
    drop_fast(e.hi);
}

void R3000::tlb_probe() {
    index_ = kProbeFailed;
    for (unsigned i = 0; i < kTlbEntries; ++i) {
        const TlbEntry& e = tlb_[i];
        if (((e.hi ^ entryhi_) & kPage) || (!(e.lo & kGlobal) && ((e.hi ^ entryhi_) & kAsid))) continue;
        index_ = i << 8;
        return;
    }
}

bool R3000::debug_read32(u64 vaddr, u32& value) const {
    u32 paddr = 0;
    bool cached;
    if (translate(static_cast<u32>(vaddr) & ~3u, kLoad, (status_ & kKUc) != 0, paddr, cached) != Fault::None) return false;
    const u8* const host = bus_.host_read_ptr(paddr);
    if (host) value = load_be<u32>(host);
    return host != nullptr;
}

// ---------------------------------------------------------------------------
// Loads and stores
// ---------------------------------------------------------------------------

// Status.CM tells whether the last load from the isolated cache missed.
u32 R3000::isolated_load(u32 paddr) {
    Cache& c = isolated_cache();
    const Cache::Line& line = c.at(paddr);
    status_ = line.tag == c.tag(paddr) ? (status_ & ~kCM) : (status_ | kCM);
    return line.data;
}

template <typename T>
VB_FORCEINLINE bool R3000::load(u32 vaddr, T& out) {
    if (VB_UNLIKELY(vaddr & (sizeof(T) - 1))) return memory_fault(Fault::Address, vaddr, kLoad), false;
    const FastEntry* const e = find(vaddr, kLoad);
    if (VB_UNLIKELY(!e)) return false;
    const u32 in_page = vaddr & 0xFFF;
    if (VB_UNLIKELY(status_ & kIsC)) {
        out = static_cast<T>(isolated_load(e->page | in_page) >> (8 * (4 - sizeof(T) - (vaddr & 3))));
        return true;
    }
    if (VB_LIKELY(e->host != nullptr)) {
        if (!e->line) {
            out = load_be<T>(e->host + in_page);
            return true;
        }
        Cache::Line& line = dcache_.at(e->page | in_page);
        if (line.tag != e->line) line = {e->line, load_be<u32>(e->host + (in_page & ~3u))};
        out = static_cast<T>(line.data >> (8 * (4 - sizeof(T) - (vaddr & 3))));
        return true;
    }
    if (!bus_.read<T>(e->page | in_page, out)) return raise(Exc::DBE), false;
    if (bus_.read_stall) {  // across a slower bus: the pipeline waits
        time_fp_ += u64{bus_.read_stall} << kCycleFracBits;
        bus_.read_stall = 0;
    }
    return true;
}

template <typename T>
VB_FORCEINLINE bool R3000::store(u32 vaddr, T value) {
    if (VB_UNLIKELY(vaddr & (sizeof(T) - 1))) return memory_fault(Fault::Address, vaddr, kStore), false;
    const FastEntry* const e = find(vaddr, kStore);
    if (VB_UNLIKELY(!e)) return false;
    const u32 in_page = vaddr & 0xFFF;
    if (VB_UNLIKELY(status_ & kIsC)) {  // a word fills its line, less than a word makes it invalid
        Cache& c = isolated_cache();
        Cache::Line& line = c.at(e->page | in_page);
        if (sizeof(T) == 4) line = {c.tag(e->page | in_page), value};
        else line.tag = 0;
        return true;
    }
    if (e->line) {
        Cache::Line& line = dcache_.at(e->page | in_page);
        if (sizeof(T) == 4) line = {e->line, value};
        else if (line.tag == e->line) {
            const unsigned shift = 8 * (4 - sizeof(T) - (vaddr & 3));
            line.data = (line.data & ~(u32{static_cast<T>(~T{0})} << shift)) | u32{value} << shift;
        }
    }
    if (VB_LIKELY(e->host != nullptr)) store_be<T>(e->host + in_page, value);
    else bus_.write<T>(e->page | in_page, value);  // (errors are the machine's to report)
    return true;
}

// LWL, LWR: the whole word that holds the address (which a fault reports as given).
bool R3000::load_containing(u32 vaddr, u32& out) { return find(vaddr, kLoad) && load<u32>(vaddr & ~3u, out); }

bool R3000::store_part(u32 vaddr, u32 value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i)
        if (!store<u8>(vaddr + i, static_cast<u8>(value >> (24 - 8 * i)))) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Instructions
// ---------------------------------------------------------------------------

void R3000::jump(u32 target) {
    npc_ = target;
    next_delay_ = true;
}

void R3000::branch(bool taken, u32 inst) {
    if (taken) npc_ = cur_pc_ + 4 + (f_simm(inst) << 2);
    next_delay_ = true;
}

bool R3000::coprocessor_usable(unsigned n) {
    if (status_ & (kCU0 << n)) return true;
    if (n == 0 && !(status_ & kKUc)) return true;  // the kernel always has coprocessor 0
    raise(Exc::CpU, 0x80, n);
    return false;
}

void R3000::execute(u32 inst) {
    const u32 rs = gpr[f_rs(inst)];
    u32& rt = gpr[f_rt(inst)];
    const u32 simm = f_simm(inst), zimm = inst & 0xFFFF;
    const u32 vaddr = rs + simm;
    switch (inst >> 26) {
        case 0x00: return execute_special(inst);
        case 0x01: {  // BLTZ, BGEZ, BLTZAL, BGEZAL
            // The R3000 has no reserved codes here: it looks at the lowest bit only, and links when the others
            // are exactly 1000. IRIX's libraries tell it from later processors by how it takes BGEZL.
            const unsigned kind = f_rt(inst);
            const bool negative = (rs >> 31) != 0;
            if ((kind & 0x1E) == 0x10) gpr[31] = cur_pc_ + 8;
            return branch(negative != ((kind & 1) != 0), inst);
        }
        case 0x03: gpr[31] = cur_pc_ + 8; [[fallthrough]];                                  // JAL
        case 0x02: return jump(((cur_pc_ + 4) & 0xF0000000u) | (inst & 0x03FFFFFFu) << 2);  // J
        case 0x04: return branch(rs == rt, inst);                                           // BEQ
        case 0x05: return branch(rs != rt, inst);                                           // BNE
        case 0x06: return branch(static_cast<s32>(rs) <= 0, inst);                          // BLEZ
        case 0x07: return branch(static_cast<s32>(rs) > 0, inst);                           // BGTZ
        case 0x08: {                                                                        // ADDI
            const u32 sum = rs + simm;
            if (((rs ^ sum) & (simm ^ sum)) >> 31) return raise(Exc::Ov);
            rt = sum;
            return;
        }
        case 0x09: rt = rs + simm; return;                                             // ADDIU
        case 0x0A: rt = static_cast<s32>(rs) < static_cast<s32>(simm) ? 1 : 0; return;  // SLTI
        case 0x0B: rt = rs < simm ? 1 : 0; return;                                     // SLTIU
        case 0x0C: rt = rs & zimm; return;                                             // ANDI
        case 0x0D: rt = rs | zimm; return;                                             // ORI
        case 0x0E: rt = rs ^ zimm; return;                                             // XORI
        case 0x0F: rt = zimm << 16; return;                                            // LUI
        case 0x10: return execute_cop0(inst);
        case 0x11: return execute_cop1(inst);
        case 0x12:  // COP2, COP3: there is none
        case 0x13: coprocessor_usable((inst >> 26) & 3); return;

        case 0x20: if (u8 v; load(vaddr, v)) rt = static_cast<u32>(sext8(v)); return;    // LB
        case 0x21: if (u16 v; load(vaddr, v)) rt = static_cast<u32>(sext16(v)); return;  // LH
        case 0x23: if (u32 v; load(vaddr, v)) rt = v; return;                            // LW
        case 0x24: if (u8 v; load(vaddr, v)) rt = v; return;                             // LBU
        case 0x25: if (u16 v; load(vaddr, v)) rt = v; return;                            // LHU
        case 0x22: {  // LWL: from the address to the end of its word, into the upper bytes
            u32 v;
            if (!load_containing(vaddr, v)) return;
            const unsigned shift = 8 * (vaddr & 3);
            rt = (v << shift) | (rt & ((1u << shift) - 1));
            return;
        }
        case 0x26: {  // LWR: from the start of the word to the address, into the lower bytes
            u32 v;
            if (!load_containing(vaddr, v)) return;
            const unsigned shift = 8 * (3 - (vaddr & 3));
            rt = (v >> shift) | (rt & ~(0xFFFFFFFFu >> shift));
            return;
        }
        case 0x28: store<u8>(vaddr, static_cast<u8>(rt)); return;    // SB
        case 0x29: store<u16>(vaddr, static_cast<u16>(rt)); return;  // SH
        case 0x2B: store<u32>(vaddr, rt); return;                    // SW
        case 0x2A: store_part(vaddr, rt, 4 - (vaddr & 3)); return;   // SWL
        case 0x2E: store_part(vaddr & ~3u, rt << (8 * (3 - (vaddr & 3))), (vaddr & 3) + 1); return;  // SWR

        case 0x31:  // LWC1
            if (coprocessor_usable(1)) load<u32>(vaddr, fpr[f_rt(inst)]);
            return;
        case 0x39:  // SWC1
            if (coprocessor_usable(1)) store<u32>(vaddr, fpr[f_rt(inst)]);
            return;
        case 0x32: case 0x33: case 0x3A: case 0x3B:  // LWC2, LWC3, SWC2, SWC3
            coprocessor_usable((inst >> 26) & 3);
            return;
        default: return raise(Exc::RI);
    }
}

void R3000::execute_special(u32 inst) {
    const u32 rs = gpr[f_rs(inst)], rt = gpr[f_rt(inst)];
    u32& rd = gpr[f_rd(inst)];
    const unsigned sa = f_sa(inst);
    switch (inst & 63) {
        case 0x00: rd = rt << sa; return;                                             // SLL
        case 0x02: rd = rt >> sa; return;                                             // SRL
        case 0x03: rd = static_cast<u32>(static_cast<s32>(rt) >> sa); return;         // SRA
        case 0x04: rd = rt << (rs & 31); return;                                      // SLLV
        case 0x06: rd = rt >> (rs & 31); return;                                      // SRLV
        case 0x07: rd = static_cast<u32>(static_cast<s32>(rt) >> (rs & 31)); return;  // SRAV
        case 0x09: rd = cur_pc_ + 8; [[fallthrough]];                                 // JALR
        case 0x08: return jump(rs);                                                   // JR
        case 0x0C: return raise(Exc::Sys);
        case 0x0D: return raise(Exc::Bp);
        case 0x10: rd = hi; return;  // MFHI
        case 0x11: hi = rs; return;  // MTHI
        case 0x12: rd = lo; return;  // MFLO
        case 0x13: lo = rs; return;  // MTLO
        case 0x18: {                 // MULT
            const u64 product = static_cast<u64>(s64{static_cast<s32>(rs)} * static_cast<s32>(rt));
            lo = static_cast<u32>(product), hi = static_cast<u32>(product >> 32);
            return;
        }
        case 0x19: {  // MULTU
            const u64 product = u64{rs} * rt;
            lo = static_cast<u32>(product), hi = static_cast<u32>(product >> 32);
            return;
        }
        case 0x1A: {  // DIV (by zero: undefined; what the chips are known to leave)
            const s32 n = static_cast<s32>(rs), d = static_cast<s32>(rt);
            if (d == 0) lo = n >= 0 ? ~0u : 1u, hi = rs;
            else if (n == INT_MIN && d == -1) lo = rs, hi = 0;
            else lo = static_cast<u32>(n / d), hi = static_cast<u32>(n % d);
            return;
        }
        case 0x1B:  // DIVU
            if (rt == 0) lo = ~0u, hi = rs;
            else lo = rs / rt, hi = rs % rt;
            return;
        case 0x20: {  // ADD
            const u32 sum = rs + rt;
            if (((rs ^ sum) & (rt ^ sum)) >> 31) return raise(Exc::Ov);
            rd = sum;
            return;
        }
        case 0x21: rd = rs + rt; return;  // ADDU
        case 0x22: {                      // SUB
            const u32 difference = rs - rt;
            if (((rs ^ rt) & (rs ^ difference)) >> 31) return raise(Exc::Ov);
            rd = difference;
            return;
        }
        case 0x23: rd = rs - rt; return;                                                 // SUBU
        case 0x24: rd = rs & rt; return;                                                 // AND
        case 0x25: rd = rs | rt; return;                                                 // OR
        case 0x26: rd = rs ^ rt; return;                                                 // XOR
        case 0x27: rd = ~(rs | rt); return;                                              // NOR
        case 0x2A: rd = static_cast<s32>(rs) < static_cast<s32>(rt) ? 1 : 0; return;     // SLT
        case 0x2B: rd = rs < rt ? 1 : 0; return;                                         // SLTU
        default: return raise(Exc::RI);
    }
}

// ---------------------------------------------------------------------------
// Coprocessor 0
// ---------------------------------------------------------------------------

void R3000::execute_cop0(u32 inst) {
    if (!coprocessor_usable(0)) return;
    switch (f_rs(inst)) {
        case 0x00: gpr[f_rt(inst)] = static_cast<u32>(cp0_read(f_rd(inst))); return;  // MFC0
        case 0x04: return cp0_write(f_rd(inst), gpr[f_rt(inst)]);                     // MTC0
        default: break;
    }
    if (!(inst & 1u << 25)) return raise(Exc::RI);
    switch (inst & 63) {
        case 0x01: {  // TLBR
            const TlbEntry& e = tlb_[(index_ >> 8) & 63];
            cp0_write(kEntryHi, e.hi);
            entrylo_ = e.lo;
            return;
        }
        case 0x02: return tlb_write((index_ >> 8) & 63);  // TLBWI
        case 0x06: return tlb_write(random());            // TLBWR
        case 0x08: return tlb_probe();                    // TLBP
        case 0x10:                                        // RFE: back one step in the stack (the old pair stays)
            status_ = (status_ & ~0xFu) | (status_ >> 2 & 0xFu);
            return;
        default: return raise(Exc::RI);
    }
}

u64 R3000::cp0_read(unsigned reg) const {
    switch (reg) {
        case kIndex: return sext32(index_);
        case kRandom: return random() << 8;
        case kEntryLo: return sext32(entrylo_);
        case kContext: return sext32(context_);
        case kBadVAddr: return sext32(badvaddr_);
        case kEntryHi: return sext32(entryhi_);
        case kStatus: return sext32(status_);
        case kCause: return sext32(cause_);
        case kEpc: return sext32(epc_);
        case kPrid: return opts_.prid;
        default: return 0;
    }
}

void R3000::cp0_write(unsigned reg, u64 wide) {
    const u32 value = static_cast<u32>(wide);
    switch (reg) {
        case kIndex: index_ = (index_ & kProbeFailed) | (value & kIndexMask); return;
        case kEntryLo: entrylo_ = value & kEntryLoMask; return;
        case kContext: context_ = (value & kPteBase) | (context_ & ~kPteBase); return;
        case kEntryHi:
            entryhi_ = value & (kPage | kAsid);
            asid_tag_ = (entryhi_ & kAsid) | 1;
            return;
        case kStatus: status_ = (value & kStatusWriteMask) | (status_ & ~kStatusWriteMask); return;
        case kCause: cause_ = (cause_ & ~kSoftwareInterrupts) | (value & kSoftwareInterrupts); return;
        default: return;  // the others are read-only
    }
}

}  // namespace vb::mips
