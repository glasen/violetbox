// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// R4000 dynamic recompiler, x86-64 back end.
//
// A hot decoded block is translated into one host function that runs the
// block from its first instruction, exactly as run_block() would when no
// time check is due and no interrupt check is pending (the caller makes
// sure of both). Register operations, RAM loads and stores, and branches
// are emitted inline; everything else calls its pre-decoded handler with
// the usual bookkeeping and leaves the function on the same conditions that
// end a straight-line run in run_block(). At its end a block may jump
// straight into the translation of the next one. The function returns how
// many instructions it completed in the block it finished in; run_block()
// carries on from there.
//
// The guest registers a block uses most are kept in host registers while it
// runs. They are loaded on first use and written back before anything that
// reads the copies in memory (handlers, the idle-loop bookkeeping) and when
// the function leaves or moves on to another block.
#include "cpu/r4000/r4000.h"

#if defined(__x86_64__) || defined(_M_X64)

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "jit/exec_buffer.h"
#include "jit/x64_emitter.h"

namespace vb::mips {

namespace {

using namespace vb::jit::x64;

// Registers live across the whole function (callee-saved). The mode at
// entry is kept at [rsp].
constexpr Reg kCpu = rbx;   // the middle of the R4000's guest registers, for short offsets to them all
constexpr Reg kTime = r12;  // the instructions that may still start, from the current block's first
constexpr Reg kPc = r14;    // pc at entry (blocks are shared by aliases)
constexpr Reg kTlb = rbp;   // this mode's soft-TLB load table (fetch before it, store after it)
// Host registers that hold guest registers; rax, rcx and rdx are scratch.
constexpr Reg kCacheRegs[] = {rsi, rdi, r8, r9, r10, r11, r13, r15};
// xmm registers that hold FPU registers; the ones below are scratch.
// (Windows keeps xmm6-xmm15 for the caller, which leaves too few for exact
// products without FMA: there the host's exception flags are used.)
#if defined(_WIN32)
constexpr unsigned kFpCacheRegs[] = {5};
constexpr bool kDekker = false;
#else
constexpr unsigned kFpCacheRegs[] = {9, 10, 11, 12, 13, 14, 15};
constexpr bool kDekker = true;
#endif

// FMA3, for exact rounding errors of products, quotients and roots.
bool host_has_fma() {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_cpu_init();
    return __builtin_cpu_supports("fma");
#else
    return false;
#endif
}

// Calling convention. Windows (x64): arguments in rcx, rdx, r8; rsi and rdi
// are callee-saved; every call needs 32 bytes of shadow space above the
// return address, which the callee may use. System V: rdi, rsi, rdx.
#if defined(_WIN32)
constexpr Reg kArg0 = rcx, kArg1 = rdx, kArg2 = r8, kArg3 = r9;
constexpr s32 kShadow = 32;
constexpr bool kSaveSiDi = true;
#else
constexpr Reg kArg0 = rdi, kArg1 = rsi, kArg2 = rdx, kArg3 = rcx;
constexpr s32 kShadow = 0;
constexpr bool kSaveSiDi = false;
#endif

inline unsigned f_rs(u32 i) { return (i >> 21) & 31; }
inline unsigned f_rt(u32 i) { return (i >> 16) & 31; }
inline unsigned f_rd(u32 i) { return (i >> 11) & 31; }
inline unsigned f_sa(u32 i) { return (i >> 6) & 31; }

}  // namespace

// From kCpu to a member.
template <typename T>
static s32 offset_of(const R4000* cpu, const T* member) {
    return static_cast<s32>(reinterpret_cast<const u8*>(member) - reinterpret_cast<const u8*>(&cpu->gpr[16]));
}

bool R4000::jit_compile_supported() { return true; }

bool R4000::jit_fma_ = host_has_fma();
void R4000::set_jit_fma(bool enabled) { jit_fma_ = enabled && host_has_fma(); }

bool R4000::jit_compile(Block& b) {
    Emitter e;
    auto gpr_at = [&](unsigned r) { return Mem{kCpu, offset_of(this, &gpr[r])}; };
    const Mem m_time{kCpu, offset_of(this, &time_fp_)};
    const Mem m_pc{kCpu, offset_of(this, &pc)};
    const Mem m_npc{kCpu, offset_of(this, &npc_)};
    const Mem m_cur_pc{kCpu, offset_of(this, &cur_pc_)};
    const Mem m_in_delay{kCpu, offset_of(this, &in_delay_)};
    const Mem m_next_delay{kCpu, offset_of(this, &next_delay_)};
    const Mem m_io{kCpu, offset_of(this, &io_)};
    const Mem m_invalidated{kCpu, offset_of(this, &block_invalidated_)};
    const Mem m_idle_ready{kCpu, offset_of(this, &idle_ready_)};
    const Mem m_hi{kCpu, offset_of(this, &hi)};
    const Mem m_mode{kCpu, offset_of(this, &mode_)};
    const Mem m_time0{kCpu, offset_of(this, &jit_time0_)}, m_budget0{kCpu, offset_of(this, &jit_budget0_)};
    const Mem m_lo{kCpu, offset_of(this, &lo)};
    const Mem m_weight{kCpu, offset_of(this, &weight_)};
    const Mem m_asid_tag{kCpu, offset_of(this, &asid_tag_)};
    const Mem m_entry_mode{rsp, kShadow};  // above the callees' shadow space

    const Mem m_cpu{kCpu, offset_of(this, reinterpret_cast<const u8*>(this))};  // the R4000 itself
    static_assert(sizeof(FastEntry) == 32);
    constexpr s32 kTableBytes = kFastEntries * sizeof(FastEntry);
    // The start of a translation: it is entered with the pc in rax and the
    // budget in rdx, by another one or the entry stub below, and goes back to
    // r11 if the block does not fit in the budget. (run_block() sees to it
    // that it does.)
    const std::size_t too_long = e.size();
    e.jmp(r11);
    const std::size_t top = e.size();
    if (jit_link_offset_ == 0) jit_link_offset_ = top;
    if (top != jit_link_offset_) return false;
    e.alu_imm(Alu::Cmp, rdx, static_cast<s32>(b.count));
    e.jcc_to(Cond::L, too_long);
    e.mov(kTime, rdx);
    e.mov(kPc, rax);
    // Code the translations share, once per buffer of code: finds the block
    // at pc rax as run_block() would, through the fetch soft-TLB, and goes
    // on into its translation, or back to r11 if there is none, with rax,
    // rdx and r11 as they were.
    constexpr s32 link_key = offsetof(JitLink, key), link_entry = offsetof(JitLink, entry);
    static_assert(sizeof(JitLink) == 16);
    if (jit_stub_generation_ != jit_generation_) {
        Emitter s;
        std::vector<std::size_t> miss;
        std::size_t lookup_at[2];
        for (unsigned a = 0; a < 2; ++a) {
            lookup_at[a] = s.size();
            s.mov(rcx, rax);
            s.mov32(rsi, rax);
            s.shift_imm(Shift::Shr, rcx, 12, true);  // tag
            s.shift_imm(Shift::Shr, rsi, 7, false);
            s.alu(Alu::Or, rcx, m_asid_tag);
            s.alu_imm(Alu::And, rsi, (kFastEntries - 1) << 5, false);
            // The entry in the fetch table, which precedes the loads'.
            s.alu(Alu::Cmp, rcx, Mem{kTlb, static_cast<s32>(offsetof(FastEntry, tag)) - kTableBytes, rsi});
            miss.push_back(s.jcc(Cond::Ne));
            // The key: no block's if there is no host page or the pc is misaligned.
            s.mov(rsi, Mem{kTlb, static_cast<s32>(offsetof(FastEntry, to_host)) - kTableBytes, rsi});
            s.alu(Alu::Add, rsi, rax);
            s.mov32(rcx, rsi);
            s.shift_imm(Shift::Shl, rcx, 2, false);
            s.alu_imm(Alu::And, rcx, static_cast<s32>(block_mask_ << 4), false);  // block_index() * sizeof(JitLink)
            s.mov_imm64(rdi, reinterpret_cast<u64>(jit_links_[a].data()));
            s.alu(Alu::Cmp, rsi, Mem{rdi, link_key, rcx});
            miss.push_back(s.jcc(Cond::Ne));
            s.jmp(Mem{rdi, link_entry, rcx});
        }
        // The same when a handler has changed the mode (an exception, ERET):
        // the soft TLB's tables and the mode to compare with follow it.
        const std::size_t relink_at = s.size();
        s.cmp8_imm(Mem{kCpu, offset_of(this, &perf_active_)}, 0);  // events may have moved closer
        miss.push_back(s.jcc(Cond::Ne));
        s.cmp8_imm(m_next_delay, 0);
        miss.push_back(s.jcc(Cond::Ne));
        s.mov(rcx, m_mode, false);
        s.mov(m_entry_mode, rcx, false);
        s.imul_imm(kTlb, rcx, 3 * kTableBytes);
        s.alu(Alu::Add, kTlb, kCpu);
        s.alu_imm(Alu::Add, kTlb, offset_of(this, &fast_[0][static_cast<unsigned>(Access::Load)][0]));
        s.cmp8_imm(Mem{kCpu, offset_of(this, &addr64_)}, 0);
        const std::size_t wide = s.jcc(Cond::Ne);
        s.jmp_to(lookup_at[0]);
        s.bind(wide);
        s.jmp_to(lookup_at[1]);
        for (std::size_t site : miss) s.bind(site);
        s.jmp(r11);
        // The way in from run_block() (see JitEnterFn), to `code`: saves the
        // callee-saved registers used, then makes room for the entry-mode
        // slot and any shadow space, keeping calls 16-byte aligned (six or
        // eight pushes plus the return address, then 8 or 40 bytes).
        const std::size_t enter_at = s.size();
        s.push(rbx), s.push(rbp), s.push(r12), s.push(r13), s.push(r14), s.push(r15);
        if (kSaveSiDi) s.push(rsi), s.push(rdi);
        s.sub_rsp(8 + kShadow);
        s.lea(kCpu, Mem{kArg0, -m_cpu.disp});
        s.mov(r11, kArg3);
        s.mov(r10, kArg1);
        if (kArg2 != rdx) s.mov(rdx, kArg2);
        s.mov(rax, m_mode, false);
        s.mov(m_entry_mode, rax, false);
        s.imul_imm(kTlb, rax, 3 * kTableBytes);
        s.alu(Alu::Add, kTlb, kCpu);
        s.alu_imm(Alu::Add, kTlb, offset_of(this, &fast_[0][static_cast<unsigned>(Access::Load)][0]));
        s.mov(rax, r10);
        s.alu_imm(Alu::Add, r11, static_cast<s32>(jit_link_offset_));
        s.jmp(r11);
        // And the way out, with the count in rax.
        const std::size_t leave_at = s.size();
        s.mov(Mem{kCpu, offset_of(this, &jit_entry_pc_)}, kPc);
        s.add_rsp(8 + kShadow);
        if (kSaveSiDi) s.pop(rdi), s.pop(rsi);
        s.pop(r15), s.pop(r14), s.pop(r13), s.pop(r12), s.pop(rbp), s.pop(rbx);
        s.ret();
        // time_fp_ = the block's start time + rax + n instructions (see
        // set_time() below); only rcx changes.
        auto stub_time = [&](s32 n) {
            s.mov(rcx, m_budget0);
            s.alu(Alu::Sub, rcx, kTime);
            s.lea(rcx, Mem{rcx, n, rax});
            s.imul(rcx, m_weight);
            s.alu(Alu::Add, rcx, m_time0);
            s.mov(m_time, rcx);
        };
        // The bookkeeping of run_block(), then a handler: called with four
        // times the operation's number in rax and the operation in kArg1,
        // and memory holding every guest register (the host's are lost).
        // Afterwards ZF is set if
        // run_block() would go straight on: no device or CP0 access, the
        // block's memory not written, no idle loop confirmed and (not after
        // a delay slot) no jump, for which CF is set.
        std::size_t handler_at[2];
        for (unsigned slot = 0; slot < 2; ++slot) {
            handler_at[slot] = s.size();
            constexpr Reg saved = r15;  // callee-saved; the guest register it holds is in memory too
            s.sub_rsp(8 + kShadow);
            s.mov(saved, rax);
            s.shift_imm(Shift::Shr, rax, 2, false);
            stub_time(1);
            s.lea(rax, Mem{saved, 0, kPc});
            s.mov(m_cur_pc, rax);
            s.mov_store_imm8(m_in_delay, slot);
            if (slot) {
                s.mov_store_imm8(m_next_delay, 0);
                s.mov(rax, m_npc);
            } else {  // next_delay_ is already clear
                s.alu_imm(Alu::Add, rax, 4);
            }
            s.mov(m_pc, rax);
            s.alu_imm(Alu::Add, rax, 4);
            s.mov(m_npc, rax);
            s.mov_store_imm8(m_io, 0);
            s.lea(kArg0, m_cpu);
            s.mov(rax, Mem{kArg1, static_cast<s32>(offsetof(Op, fn))});
            s.call(rax);
            s.mov_store_imm(Mem{kCpu, offset_of(this, &gpr[0])}, 0);
            s.add_rsp(8 + kShadow);
            s.movzx8(rax, m_io);
            s.alu8(Alu::Or, rax, m_invalidated);
            s.alu8(Alu::Or, rax, m_idle_ready);  // CF clear
            if (!slot) {
                const std::size_t leave = s.jcc(Cond::Ne);
                s.lea(rax, Mem{saved, 4, kPc});
                s.alu(Alu::Cmp, rax, m_pc);
                const std::size_t on = s.jcc(Cond::E);
                s.alu(Alu::Xor, rax, rax, false);
                s.alu_imm(Alu::Cmp, rax, 1, false);  // CF, not ZF
                s.bind(leave);
                s.bind(on);
            }
            s.ret();
        }
        // The time after the rax instructions of a completed block. rax stays.
        const std::size_t time_at = s.size();
        stub_time(0);
        s.ret();
        const u8* at = static_cast<const u8*>(jit_buf_->add(s.code(), s.size()));
        if (!at) return false;
        for (unsigned slot = 0; slot < 2; ++slot) jit_handler_stub_[slot] = at + handler_at[slot];
        jit_time_stub_ = at + time_at;
        jit_enter_ = reinterpret_cast<JitEnterFn>(const_cast<u8*>(at + enter_at));
        jit_leave_stub_ = at + leave_at;
        for (unsigned a = 0; a < 2; ++a) jit_lookup_stub_[a] = at + lookup_at[a];
        jit_relink_stub_ = at + relink_at;
        jit_stub_generation_ = jit_generation_;
    }
    const u8* const base = jit_buf_->next();  // where this translation will go
    // Effective addresses follow the addressing mode the block is compiled
    // for; run_block() only calls it in that mode.
    const bool addr64 = addr64_;
    b.jit_addr64 = addr64;

    // Guest register cache. The registers a block uses at least twice
    // (inline) are given host registers, most used first. `loaded`: the host
    // register holds the value; `dirty`: it may differ from memory.
    // The region: this block and those of its page it can reach directly,
    // translated together with one register plan.
    std::vector<Block> members;
    std::vector<const Block*> rb;
    jit_region(b, members, rb);
    const JitPlan plan = jit_plan(rb);
    Reg host_of[32] = {};
    for (unsigned g = 1; g < 32; ++g)
        if (plan.slot[g] >= 0) host_of[g] = kCacheRegs[plan.slot[g]];
    // FPU register cache: the FPU registers the block's inline operations
    // use at least twice, each always in the same width (storage that is
    // seen both as a single and as a double stays in memory), held in xmm
    // registers. Status.FR as at translation fixes where each register
    // lives (the code checks it before every FPU operation). In the masks
    // below their bits follow the 32 guest registers'.
    const bool fr = (status_ & sr::FR) != 0;
    const s32 fpr_base = offset_of(this, &fpr[0]);
    auto fp_storage = [&](unsigned n, bool dbl) -> s32 {  // byte offset of the register within fpr
        if (fr) return static_cast<s32>(8 * n);
        return static_cast<s32>(8 * (n & ~1u) + (dbl ? 0 : 4 * (n & 1)));  // little-endian host
    };
    struct FpKey {
        s32 off;
        unsigned width;
        unsigned uses;
        bool written;
    };
    std::vector<FpKey> fp_keys;
    {
        std::vector<FpKey> all;  // every inline FPU access
        for (const Block* rbk : rb)
            for (u32 i = 0; i < rbk->count; ++i) {
                if (i > 0 && is_branch_word(rbk->ops[i - 1].inst) && is_branch_word(rbk->ops[i].inst)) continue;
                jit_fp_uses(rbk->ops[i].inst, [&](unsigned n, bool dbl, bool write_access) {
                    all.push_back({fp_storage(n, dbl), dbl ? 8u : 4u, 1, write_access});
                });
            }
        for (const FpKey& a : all) {
            bool clash = false, seen = false;
            for (const FpKey& o : all)
                if (o.off < a.off + static_cast<s32>(a.width) && a.off < o.off + static_cast<s32>(o.width) &&
                    (o.off != a.off || o.width != a.width))
                    clash = true;
            if (clash) continue;
            for (FpKey& k : fp_keys)
                if (k.off == a.off) {
                    ++k.uses;
                    k.written |= a.written;
                    seen = true;
                }
            if (!seen) fp_keys.push_back(a);
        }
        std::stable_sort(fp_keys.begin(), fp_keys.end(), [](const FpKey& x, const FpKey& y) { return x.uses > y.uses; });
        while (!fp_keys.empty() && fp_keys.back().uses < 2) fp_keys.pop_back();
        if (fp_keys.size() > std::size(kFpCacheRegs)) fp_keys.resize(std::size(kFpCacheRegs));
    }
    auto fp_bit = [](std::size_t k) { return u64{1} << (32 + k); };
    u64 alloc = plan.alloc, written = plan.written;
    for (std::size_t k = 0; k < fp_keys.size(); ++k) {
        alloc |= fp_bit(k);
        if (fp_keys[k].written) written |= fp_bit(k);
    }
    // With more than one block, or a block that branches to itself, the
    // registers are held across the moves between them: every block starts
    // with all of them loaded.
    bool region_mode = rb.size() > 1;
    {
        std::vector<u32> next;
        jit_successors(b, next);
        for (u32 off : next) region_mode |= off == b.offset;
    }
    u64 loaded = 0, dirty = 0;
    auto cached = [&](unsigned g) { return ((alloc >> g) & 1) != 0; };
    auto ensure = [&](unsigned g) {  // load a cached register on first use
        if (cached(g) && !((loaded >> g) & 1)) {
            e.mov(host_of[g], gpr_at(g));
            loaded |= u64{1} << g;
        }
    };
    auto read = [&](Reg dst, unsigned g, bool w64 = true) {  // 32-bit reads zero-extend
        if (g == 0) return e.mov_imm32(dst, 0);
        if (!cached(g)) return e.mov(dst, gpr_at(g), w64);
        ensure(g);
        if (w64) e.mov(dst, host_of[g]);
        else e.mov32(dst, host_of[g]);
    };
    auto alu_g = [&](Alu op, Reg dst, unsigned g, bool w64 = true) {
        if (g == 0) return e.alu_imm(op, dst, 0, w64);
        if (!cached(g)) return e.alu(op, dst, gpr_at(g), w64);
        ensure(g);
        e.alu(op, dst, host_of[g], w64);
    };
    auto movsxd_g = [&](Reg dst, unsigned g) {
        if (!cached(g)) return e.movsxd(dst, gpr_at(g));
        ensure(g);
        e.movsxd(dst, host_of[g]);
    };
    auto write = [&](unsigned g, Reg src) {
        if (!cached(g)) return e.mov(gpr_at(g), src);
        e.mov(host_of[g], src);
        loaded |= u64{1} << g;
        dirty |= u64{1} << g;
    };
    auto write_imm = [&](unsigned g, s32 v) {  // sign-extended
        if (!cached(g)) return e.mov_store_imm(gpr_at(g), v);
        e.mov_imm64(host_of[g], static_cast<u64>(static_cast<s64>(v)));
        loaded |= u64{1} << g;
        dirty |= u64{1} << g;
    };
    auto sext32_to = [&](unsigned g) {  // sext32(eax) to guest register g (not r0)
        if (!cached(g)) {
            e.movsxd(rax, rax);
            return e.mov(gpr_at(g), rax);
        }
        e.movsxd(host_of[g], rax);
        loaded |= u64{1} << g;
        dirty |= u64{1} << g;
    };
    // Guest register g plus an immediate into dst; the flags may be lost.
    auto add_imm = [&](Reg dst, unsigned g, s32 imm, bool w64) {
        if (g && cached(g) && imm) {
            ensure(g);
            return e.lea(dst, Mem{host_of[g], imm}, w64);
        }
        read(dst, g, w64);
        if (imm) e.alu_imm(Alu::Add, dst, imm, w64);
    };
    // The register to work out guest register g's new value in, for set().
    auto target = [&](unsigned g) { return cached(g) ? host_of[g] : rax; };
    auto set = [&](unsigned g, Reg r) {  // r = target(g)
        if (!cached(g)) return e.mov(gpr_at(g), r);
        loaded |= u64{1} << g;
        dirty |= u64{1} << g;
    };
    // cmp a, b for guest registers a and b, setting the flags only.
    auto compare = [&](unsigned a, unsigned b_g) {
        ensure(a), ensure(b_g);
        Reg h = rcx;
        if (a && cached(a)) h = host_of[a];
        else read(rcx, a);
        if (b_g == 0) e.test(h, h);  // (as cmp h, 0: carry and overflow are clear)
        else alu_g(Alu::Cmp, h, b_g);
    };
    // A 64-bit shift of guest register a into d, in d's cache register where
    // it has one; by cl when `by_cl`.
    auto shift64 = [&](Shift op, unsigned d, unsigned a, bool by_cl, u8 n) {
        Reg h = rax;
        if (cached(d)) {
            h = host_of[d];
            if (a != d) read(h, a);
            else ensure(d);
        } else {
            read(rax, a);
        }
        if (by_cl) e.shift_cl(op, h, true);
        else e.shift_imm(op, h, n, true);
        if (h == rax) return e.mov(gpr_at(d), rax);
        loaded |= u64{1} << d;
        dirty |= u64{1} << d;
    };
    // The R10000 with FR set clears a register's upper half on every
    // 32-bit write (MTC1, LWC1, single and word results). A cached single
    // then keeps all 64 bits: a region writes back what any path through it
    // may have written, and on one that did not, the register can hold a
    // double.
    const bool clear_hi = r10k_ && fr;
    auto fp_store_key = [&](std::size_t k) {
        const Mem m{kCpu, fpr_base + fp_keys[k].off};
        if (fp_keys[k].width == 8 || clear_hi) e.movq_store(m, kFpCacheRegs[k]);
        else e.movd_store(m, kFpCacheRegs[k]);
    };
    auto fp_load_key = [&](std::size_t k) {
        const Mem m{kCpu, fpr_base + fp_keys[k].off};
        if (fp_keys[k].width == 8 || clear_hi) e.movq_load(kFpCacheRegs[k], m);
        else e.movd_load(kFpCacheRegs[k], m);
    };
    auto flush = [&](u64 mask) {  // write back
        for (unsigned g = 1; g < 32; ++g)
            if ((mask >> g) & 1) e.mov(gpr_at(g), host_of[g]);
        for (std::size_t k = 0; k < fp_keys.size(); ++k)
            if (mask & fp_bit(k)) fp_store_key(k);
    };
    auto restore = [&](u64 mask) {  // reload after a call
        for (unsigned g = 1; g < 32; ++g)
            if ((mask >> g) & 1) e.mov(host_of[g], gpr_at(g));
        for (std::size_t k = 0; k < fp_keys.size(); ++k)
            if (mask & fp_bit(k)) fp_load_key(k);
    };
    // FPU register n as a single or a double: its cache slot, or -1 (then
    // any cached register sharing its storage is written back and dropped,
    // which the planning above should make unnecessary).
    auto fp_slot = [&](unsigned n, bool dbl) -> int {
        const s32 off = fp_storage(n, dbl);
        const unsigned width = dbl ? 8 : 4;
        for (std::size_t k = 0; k < fp_keys.size(); ++k) {
            const FpKey& key = fp_keys[k];
            if (key.off == off && key.width == width) {
                if (!(loaded & fp_bit(k))) {
                    fp_load_key(k);
                    loaded |= fp_bit(k);
                }
                return static_cast<int>(k);
            }
            if (key.off < off + static_cast<s32>(width) && off < key.off + static_cast<s32>(key.width)) {
                if (dirty & fp_bit(k)) fp_store_key(k);
                loaded &= ~fp_bit(k);
                dirty &= ~fp_bit(k);
            }
        }
        return -1;
    };
    auto fp_mem = [&](unsigned n, bool dbl) { return Mem{kCpu, fpr_base + fp_storage(n, dbl)}; };
    auto fp_read_gpr = [&](Reg r, unsigned n, bool dbl) {  // the bits, zero-extended
        const int k = fp_slot(n, dbl);
        if (k >= 0) e.movq_from_xmm(r, kFpCacheRegs[k], dbl);
        else e.mov(r, fp_mem(n, dbl), dbl);
    };
    auto fp_write_gpr = [&](unsigned n, bool dbl, Reg r) {
        const int k = fp_slot(n, dbl);
        if (k < 0) {
            e.mov(fp_mem(n, dbl), r, dbl);
            if (clear_hi && !dbl) e.mov_store_imm32(Mem{kCpu, fpr_base + fp_storage(n, dbl) + 4}, 0);
            return;
        }
        e.movq_to_xmm(kFpCacheRegs[k], r, dbl);
        loaded |= fp_bit(k);
        dirty |= fp_bit(k);
    };
    // An xmm register holding FPU register n: its cache register, or
    // `scratch` loaded from memory.
    auto fp_src = [&](unsigned n, bool dbl, unsigned scratch) -> unsigned {
        const int k = fp_slot(n, dbl);
        if (k >= 0) return kFpCacheRegs[k];
        if (dbl) e.movq_load(scratch, fp_mem(n, dbl));
        else e.movd_load(scratch, fp_mem(n, dbl));
        return scratch;
    };
    auto fp_write_xmm = [&](unsigned n, bool dbl, unsigned x) {
        const int k = fp_slot(n, dbl);
        if (k < 0) {
            if (dbl) {
                e.movq_store(fp_mem(n, dbl), x);
            } else {
                e.movd_store(fp_mem(n, dbl), x);
                if (clear_hi) e.mov_store_imm32(Mem{kCpu, fpr_base + fp_storage(n, dbl) + 4}, 0);
            }
            return;
        }
        e.movapd(kFpCacheRegs[k], x);
        if (clear_hi && !dbl) e.clear_above_single(kFpCacheRegs[k]);
        loaded |= fp_bit(k);
        dirty |= fp_bit(k);
    };
    if (region_mode) {
        restore(alloc);
        loaded = alloc;
        dirty = written;
    }
    const std::size_t body = e.size();

    auto set_time = [&](unsigned n) {  // time_fp_ = the block's start time + n instructions
        e.mov(rax, m_budget0);
        e.alu(Alu::Sub, rax, kTime);  // instructions run before the block
        if (n) e.alu_imm(Alu::Add, rax, static_cast<s32>(n));
        e.imul(rax, m_weight);
        e.alu(Alu::Add, rax, m_time0);
        e.mov(m_time, rax);
    };
    auto pc_plus = [&](Reg dst, s64 bytes) {  // dst = entry pc + bytes
        if (bytes) e.lea(dst, Mem{kPc, static_cast<s32>(bytes)});
        else e.mov(dst, kPc);
    };
    auto call_handler = [&](const Op& op) {
        e.lea(kArg0, m_cpu);
        e.mov_imm64(kArg1, reinterpret_cast<u64>(jit_op(b, op)));
        e.mov_imm64(rax, reinterpret_cast<u64>(op.fn));
        e.call(rax);
    };

    // Instructions that can raise an exception, inline when they do not: the
    // operation itself where it cannot fault, and a jump to the handler
    // (`slow`) where it might. Loads and stores of RAM do the soft-TLB lookup
    // and the host access, exactly what load()/store() do on a hit with a
    // host page; a miss, an unaligned address, MMIO or a page holding
    // translated code goes to the handler. Returns false for instructions
    // with no inline form.
    const Mem m_change_epoch{kCpu, offset_of(this, &change_epoch_)};
    const Mem m_scratch{kCpu, offset_of(this, &jit_scratch_)};
    auto write_nz = [&](unsigned g, Reg src) {  // r0 stays zero
        if (g) write(g, src);
    };
    // 64-bit operations are reserved instructions in user and supervisor
    // mode with 32-bit addressing (ops64_enabled()).
    // What the operations before this one in the block have checked or done
    // already: nothing that runs in between, short of leaving the block, can
    // change it. (A handler can, and CTC1 for `trap_off`. An operation that
    // goes to its handler for one of the FPU's checks may still complete:
    // see `colds`.)
    struct Known {
        bool ops64 = false, mips4 = false, fpu = false, trap_off = false, touched = false, kernel = false;
        // What jit_pages_[] hold: pages last accessed through these base
        // registers. `align`: base + offset is a multiple of it.
        struct Page {
            unsigned base = 0;  // 0: nothing
            bool store = false;  // looked up for a store, which allows loads too
            unsigned align = 1;
            s32 offset = 0;
        };
        std::array<Page, kJitPages> pages{};
        unsigned next_page = 0;
        // What jit_groups_[] hold: the host address of `first`, for accesses
        // at offsets from `lo` to `hi` (exclusive) of the base register as it
        // was when the group began; it has moved on by `moved` since.
        // Those a multiple of their size away from `first` are aligned, up
        // to size `align`.
        struct Group {
            unsigned base = 0;  // 0: none
            bool store = false;
            unsigned align = 1;
            s32 first = 0, lo = 0, hi = 0, moved = 0;
            u32 last = 0;  // the last operation it was made for
        };
        std::array<Group, kJitGroups> groups{};
        unsigned next_group = 0;
        // FPU registers, read as singles [0] and as doubles [1], that hold a
        // zero or a normal number: what the arithmetic can take unchecked.
        std::array<u32, 2> ordinary{};
    } known;
    // Whether `w` only adds a constant to base register `reg`, as far as
    // addresses go.
    auto moves_base = [&](u32 w, unsigned reg) {
        const unsigned opc = w >> 26;
        return (opc == 0x19 || (opc == 0x09 && !addr64)) && f_rs(w) == reg && f_rt(w) == reg;
    };
    // After an inline operation: base registers it changed.
    auto note_writes = [&](u32 w) {
        const u32 writes = jit_writes(w);
        for (Known::Page& p : known.pages) {
            if (!p.base || !((writes >> p.base) & 1)) continue;
            const unsigned opc = w >> 26;
            if ((opc == 0x09 || opc == 0x19) && f_rs(w) == p.base) p.offset -= static_cast<s16>(w & 0xFFFF);  // moved on a little
            else p.base = 0;
        }
        for (Known::Group& g : known.groups) {
            if (!g.base || !((writes >> g.base) & 1)) continue;
            if (moves_base(w, g.base)) g.moved += static_cast<s16>(w & 0xFFFF);
            else g.base = 0;
        }
    };
    auto need64 = [&](std::vector<std::size_t>& slow) {
        if (addr64 || known.ops64) return;
        known.ops64 = true;
        e.mov(rax, m_entry_mode, false);
        e.alu_imm(Alu::Sub, rax, kSupervisor, false);
        e.alu_imm(Alu::Cmp, rax, kUser - kSupervisor, false);
        slow.push_back(e.jcc(Cond::Be));
    };
    // MIPS IV instructions (R5000 only): reserved in user and supervisor
    // mode without Status.XX (mips4_enabled()).
    const Mem m_status_top{kCpu, offset_of(this, &status_) + 3};
    auto need_mips4 = [&](std::vector<std::size_t>& slow) {
        if (known.mips4) return;
        known.mips4 = true;
        e.mov(rax, m_entry_mode, false);
        e.alu_imm(Alu::Sub, rax, kSupervisor, false);
        e.alu_imm(Alu::Cmp, rax, kUser - kSupervisor, false);
        const std::size_t kernel = e.jcc(Cond::A);
        e.test8_imm(m_status_top, static_cast<u8>(sr::XX >> 24));
        slow.push_back(e.jcc(Cond::E));
        e.bind(kernel);
    };
    // An FPU condition code's FCR31 bit, as a byte offset and a mask.
    auto fcc_byte = [&](unsigned cc) {
        const unsigned bit = cc ? 24 + cc : 23;
        return std::pair<Mem, u8>{Mem{kCpu, offset_of(this, &fcr31) + static_cast<s32>(bit / 8)},
                                  static_cast<u8>(1u << (bit % 8))};
    };
    auto emit_alu = [&](u32 w, std::vector<std::size_t>& slow) -> bool {
        const unsigned opc = w >> 26, rs = f_rs(w), rt = f_rt(w), rd = f_rd(w), sa = f_sa(w);
        const s32 simm = static_cast<s16>(w & 0xFFFF);
        if (opc == 0x08 || opc == 0x18 || opc == 0x19) {  // ADDI, DADDI, DADDIU
            const bool w64 = opc != 0x08;
            if (w64) need64(slow);
            ensure(rs);
            read(rax, rs, w64);
            e.alu_imm(Alu::Add, rax, simm, w64);
            if (opc != 0x19) slow.push_back(e.jcc(Cond::O));
            if (!rt) return true;
            if (w64) write(rt, rax);
            else sext32_to(rt);
            return true;
        }
        if (opc == 0x01 && rt >= 0x08 && rt <= 0x0E && rt != 0x0D) {  // TGEI, TGEIU, TLTI, TLTIU, TEQI, TNEI
            static constexpr Cond kTrap[] = {Cond::Ge, Cond::Ae, Cond::L, Cond::B, Cond::E, Cond::E, Cond::Ne};
            ensure(rs);
            read(rcx, rs);
            e.alu_imm(Alu::Cmp, rcx, simm);
            slow.push_back(e.jcc(kTrap[rt - 0x08]));  // the trap: the handler raises it
            return true;
        }
        if (opc == 0x33 && mips4_) {  // PREF: a hint
            need_mips4(slow);
            return true;
        }
        if (opc != 0x00) return false;
        const unsigned funct = w & 63;
        if ((funct == 0x0A || funct == 0x0B) && mips4_) {  // MOVZ, MOVN
            need_mips4(slow);
            if (!rd) return true;
            ensure(rs), ensure(rt), ensure(rd);
            read(rcx, rt);
            e.test(rcx, rcx);
            read(rax, rd);
            read(rdx, rs);
            e.cmov(funct == 0x0A ? Cond::E : Cond::Ne, rax, rdx);
            write(rd, rax);
            return true;
        }
        switch (funct) {
            case 0x30:  // TGE
            case 0x31:  // TGEU
            case 0x32:  // TLT
            case 0x33:  // TLTU
            case 0x34:  // TEQ
            case 0x36: {  // TNE
                static constexpr Cond kTrap[] = {Cond::Ge, Cond::Ae, Cond::L, Cond::B, Cond::E, Cond::E, Cond::Ne};
                ensure(rs), ensure(rt);
                read(rcx, rs);
                alu_g(Alu::Cmp, rcx, rt);
                slow.push_back(e.jcc(kTrap[funct - 0x30]));  // the trap: the handler raises it
                return true;
            }
            case 0x14:  // DSLLV
            case 0x16:  // DSRLV
            case 0x17:  // DSRAV (x86 masks 64-bit shift counts to 6 bits, as MIPS does)
                need64(slow);
                ensure(rs), ensure(rt);
                read(rcx, rs);
                if (rd) shift64(funct == 0x14 ? Shift::Shl : funct == 0x16 ? Shift::Shr : Shift::Sar, rd, rt, true, 0);
                return true;
            case 0x38: case 0x3A: case 0x3B:  // DSLL, DSRL, DSRA
            case 0x3C: case 0x3E: case 0x3F:  // DSLL32, DSRL32, DSRA32
                need64(slow);
                ensure(rt);
                if (rd)
                    shift64((funct & 3) == 0 ? Shift::Shl : (funct & 3) == 2 ? Shift::Shr : Shift::Sar, rd, rt, false,
                            static_cast<u8>(sa + (funct >= 0x3C ? 32 : 0)));
                return true;
            case 0x20:  // ADD
            case 0x22:  // SUB
            case 0x2C:  // DADD
            case 0x2D:  // DADDU
            case 0x2E:  // DSUB
            case 0x2F: {  // DSUBU
                const bool w64 = funct >= 0x2C;
                if (w64) need64(slow);
                ensure(rs), ensure(rt);
                read(rax, rs, w64);
                alu_g((funct & 2) ? Alu::Sub : Alu::Add, rax, rt, w64);
                if (!(funct & 1)) slow.push_back(e.jcc(Cond::O));  // overflow: the handler raises it
                if (!rd) return true;
                if (w64) write(rd, rax);
                else sext32_to(rd);
                return true;
            }
            case 0x1C:  // DMULT
            case 0x1D:  // DMULTU
                need64(slow);
                ensure(rs), ensure(rt);
                read(rax, rs);
                read(rcx, rt);
                if (funct == 0x1C) e.imul1(rcx, true);
                else e.mul(rcx, true);
                e.mov(m_lo, rax);
                e.mov(m_hi, rdx);
                return true;
            case 0x1E:  // DDIV
            case 0x1F: {  // DDIVU: a zero divisor (and DDIV's one overflow) goes to the handler
                need64(slow);
                ensure(rs), ensure(rt);
                read(rcx, rt);
                e.test(rcx, rcx);
                slow.push_back(e.jcc(Cond::E));
                read(rax, rs);
                if (funct == 0x1E) {
                    e.alu_imm(Alu::Cmp, rcx, -1);
                    const std::size_t ok = e.jcc(Cond::Ne);
                    e.mov_imm64(rdx, u64{1} << 63);
                    e.alu(Alu::Cmp, rax, rdx);
                    slow.push_back(e.jcc(Cond::E));
                    e.bind(ok);
                    e.cdq(true);
                    e.idiv(rcx, true);
                } else {
                    e.alu(Alu::Xor, rdx, rdx, false);
                    e.div(rcx, true);
                }
                e.mov(m_lo, rax);
                e.mov(m_hi, rdx);
                return true;
            }
            default: return false;
        }
    };
    // COP1, inline for the common case: the coprocessor usable, Status.FR as
    // at translation, the inexact trap off, and operands the FPU handles in
    // hardware. Rounding to nearest is worked out in line; other modes, out
    // of line, by the host's flags under the same rounding. Any flag but
    // inexact, or a denormal result, leaves the result to the handler, which
    // works it out again exactly.
    jit_fp_control_ = host_fp_control();
    // Another way through an operation, out of line: from the sites in
    // `from`, `body` (which may add ways to the handler), then on at `join`.
    using AltBody = std::function<void(std::vector<std::size_t>& slow)>;
    struct AltPath {
        std::vector<std::size_t> from;
        AltBody body;
        std::size_t join = 0;
    };
    std::vector<AltPath> alt_paths;  // of the operation being emitted
    const Mem m_status{kCpu, offset_of(this, &status_)};
    const Mem m_fcr31{kCpu, offset_of(this, &fcr31)};
    const Mem m_fp_control{kCpu, offset_of(this, &jit_fp_control_)};
    // (A new Cause also drops a pending Cause.I: kFcrLazyI.)
    constexpr u32 kCauseMask = 0x0003F000u | kFcrLazyI, kCauseInexact = 0x1000u, kFlagInexact = 0x4u;
    const Mem m_lazy_a{kCpu, offset_of(this, &fp_lazy_a_)}, m_lazy_b{kCpu, offset_of(this, &fp_lazy_b_)},
        m_lazy_c{kCpu, offset_of(this, &fp_lazy_c_)}, m_lazy_w{kCpu, offset_of(this, &fp_lazy_w_)};
    auto test_usable = [&] {  // ZF: it is
        e.mov(rax, m_status, false);
        e.alu_imm(Alu::And, rax, static_cast<s32>(sr::CU1 | sr::FR), false);
        e.alu_imm(Alu::Cmp, rax, static_cast<s32>(sr::CU1 | (fr ? sr::FR : 0)), false);
    };
    auto fp_usable = [&](std::vector<std::size_t>& slow) {
        if (known.fpu) return;
        known.fpu = true;
        test_usable();
        slow.push_back(e.jcc(Cond::Ne));
    };
    auto touch_ = [&] {  // (only whether anything did between two visits to a loop's branch matters)
        if (!known.touched) e.alu_imm(Alu::Add, m_change_epoch, 1);
        known.touched = true;
    };
    // Cond::Ae unless the number in `r` has an exponent field of at least
    // `min` and below the maximum; rcx is clobbered.
    auto fp_range = [&](Reg r, bool dbl, s32 min) {
        if (dbl) {
            e.lea(rcx, Mem{r, 0, r});
            e.shift_imm(Shift::Shr, rcx, 53, true);
            e.alu_imm(Alu::Sub, rcx, min, false);
            e.alu_imm(Alu::Cmp, rcx, 0x7FF - min, false);
        } else {  // in place, at the top of the word: the fraction below it changes nothing
            e.lea(rcx, Mem{r, -(min << 24), r}, false);
            e.alu_imm(Alu::Cmp, rcx, static_cast<s32>(static_cast<u32>(0xFF - min) << 24), false);
        }
    };
    // `r` holds a zero or a normal number (else slow); rcx is clobbered.
    // Zeros are told apart out of line, or here for code that is itself so.
    auto fp_ordinary = [&](Reg r, bool dbl, std::vector<std::size_t>& slow, bool here = false) {
        fp_range(r, dbl, 1);
        auto zero = [=, &e](std::vector<std::size_t>& s) {
            e.mov(rcx, r);
            e.shift_imm(Shift::Shl, rcx, 1, dbl);
            s.push_back(e.jcc(Cond::Ne));
        };
        if (here) {
            const std::size_t normal = e.jcc(Cond::B);
            zero(slow);
            e.bind(normal);
        } else {
            const std::size_t site = e.jcc(Cond::Ae);
            alt_paths.push_back({{site}, zero, e.size()});
        }
    };
    // FPU register n (zero or normal) as an xmm register, and with `bits` in rax.
    auto fp_operand = [&](unsigned n, bool dbl, unsigned scratch, std::vector<std::size_t>& slow, bool bits = false) -> unsigned {
        const unsigned x = fp_src(n, dbl, scratch);
        const bool check = !((known.ordinary[dbl] >> n) & 1);
        if (check || bits) e.movq_from_xmm(rax, x, dbl);
        if (check) fp_ordinary(rax, dbl, slow);
        known.ordinary[dbl] |= 1u << n;
        return x;
    };
    auto fp_not_denormal = [&](Reg r, bool dbl, std::vector<std::size_t>& slow) {  // rcx is clobbered
        e.mov(rcx, r);
        e.shift_imm(Shift::Shl, rcx, 1, dbl);
        const std::size_t zero = e.jcc(Cond::E);
        e.shift_imm(Shift::Shr, rcx, dbl ? 53 : 24, dbl);
        slow.push_back(e.jcc(Cond::E));
        e.bind(zero);
    };
    // fp_commit() of an inexact or exact result: Cause, and the sticky flag.
    auto fp_commit_inexact = [&] {
        e.mov(rdx, m_fcr31, false);
        e.alu_imm(Alu::And, rdx, static_cast<s32>(~kCauseMask), false);
        e.test8_imm(m_scratch, 0x20);
        const std::size_t exact = e.jcc(Cond::E);
        e.alu_imm(Alu::Or, rdx, static_cast<s32>(kCauseInexact | kFlagInexact), false);
        e.bind(exact);
        e.mov(m_fcr31, rdx, false);
    };
    auto fp_commit_exact = [&] { e.alu_imm(Alu::And, m_fcr31, static_cast<s32>(~kCauseMask), false); };
    auto fp_trap_off = [&](std::vector<std::size_t>& slow) {  // the inexact trap off (any rounding)
        if (known.trap_off) return;
        known.trap_off = true;
        e.test8_imm(m_fcr31, 0x80);
        slow.push_back(e.jcc(Cond::Ne));
    };
    // Rounding other than to nearest: MXCSR set to a MIPS rounding mode (RM
    // 0-3: nearest, toward zero, up, down; MXCSR RC 0, 3, 2, 1), FCR31.RM's
    // or a fixed one, through the scratch slot; rax and rcx are clobbered.
    constexpr int kGuestRounding = -1;
    auto set_rounding = [&](int rm) {
        if (rm == kGuestRounding) {
            e.mov(rcx, m_fcr31, false);
            e.mov_imm32(rax, 4);
            e.alu(Alu::Sub, rax, rcx, false);
            e.alu_imm(Alu::And, rax, 3, false);
            e.shift_imm(Shift::Shl, rax, 13, false);
            e.alu_imm(Alu::Or, rax, static_cast<s32>(jit_fp_control_), false);
        } else {
            e.mov_imm32(rax, jit_fp_control_ | ((4u - static_cast<unsigned>(rm)) & 3) << 13);
        }
        e.mov(m_scratch, rax, false);
        e.ldmxcsr(m_scratch);
    };
    // Runs SSE operations under rounding `rm` from clean flags, MXCSR clean
    // again afterwards; any flag but inexact goes to the handler. The flags
    // stay in the scratch slot.
    auto fp_host_rounded = [&](int rm, auto&& op, std::vector<std::size_t>& slow) {
        set_rounding(rm);
        op();
        e.stmxcsr(m_scratch);
        e.ldmxcsr(m_fp_control);
        e.test8_imm(m_scratch, 0x1F);  // invalid, denormal, divide by zero, overflow, underflow
        slow.push_back(e.jcc(Cond::Ne));
    };
    // Rounding to nearest goes on in line; any other mode takes `path` (out
    // of line, after the region's code), which rejoins where fp_join() is
    // called. The body sees the machine state at the split, so it must not
    // use the register cache: only the xmm registers it was given.
    std::size_t directed_path = 0;  // in alt_paths
    auto fp_if_directed = [&](AltBody path) {
        e.test8_imm(m_fcr31, 3);
        directed_path = alt_paths.size();
        alt_paths.push_back({{e.jcc(Cond::Ne)}, std::move(path), 0});
    };
    auto fp_join = [&] { alt_paths[directed_path].join = e.size(); };
    // The operation being emitted leaves a zero or a normal number in FPU
    // register n, unless its handler works it out.
    std::optional<std::pair<unsigned, bool>> fp_result;
    auto gives_ordinary = [&](unsigned n, bool dbl) { fp_result = {n, dbl}; };
    auto emit_fpu = [&](u32 w, std::vector<std::size_t>& slow) -> bool {
        const unsigned opc = w >> 26;
        if (opc == 0x00 && (w & 63) == 0x01 && mips4_) {  // MOVF, MOVT
            const unsigned rs = f_rs(w), rd = f_rd(w);
            need_mips4(slow);
            e.test8_imm(m_status_top, static_cast<u8>(sr::CU1 >> 24));
            slow.push_back(e.jcc(Cond::E));
            touch_();
            if (!rd) return true;
            ensure(rs), ensure(rd);
            const auto [m, mask] = fcc_byte((w >> 18) & 7);
            read(rax, rd);
            read(rdx, rs);
            e.test8_imm(m, mask);
            e.cmov((w >> 16) & 1 ? Cond::Ne : Cond::E, rax, rdx);
            write(rd, rax);
            return true;
        }
        // COP1X multiply-add: fr in the rs field, the format in the function's low bit.
        const bool madd = opc == 0x13 && (w & 0x06) == 0 && (w & 63) >= 0x20;
        if (opc != 0x11 && !madd) return false;
        if (madd && !mips4_) return false;
        const unsigned fmt = madd ? 0x10 + (w & 1) : f_rs(w), ft = f_rt(w), fs = f_rd(w), fd = f_sa(w), fr_reg = f_rs(w);
        unsigned func = w & 63;
        switch (madd ? 0x10u : fmt) {
            case 0x00:  // MFC1
            case 0x01:  // DMFC1
                if (fmt == 0x01) need64(slow);
                fp_usable(slow);
                fp_read_gpr(rax, fs, fmt == 0x01);
                if (fmt == 0x00) e.movsxd(rax, rax);
                write_nz(ft, rax);
                touch_();
                return true;
            case 0x04:  // MTC1
            case 0x05:  // DMTC1
                if (fmt == 0x05) need64(slow);
                fp_usable(slow);
                ensure(ft);
                read(rax, ft, fmt == 0x05);
                fp_write_gpr(fs, fmt == 0x05, rax);
                touch_();
                return true;
            case 0x02:  // CFC1
                fp_usable(slow);
                if (fs == 31) {
                    e.mov(rax, m_fcr31, false);
                    e.test_imm(rax, kFcrLazyI);
                    slow.push_back(e.jcc(Cond::Ne));  // Cause.I to be worked out first
                    e.movsxd(rax, rax);
                } else {
                    e.mov_imm64(rax, fs == 0 ? sext32(fir_) : 0);
                }
                write_nz(ft, rax);
                touch_();
                return true;
            case 0x06:  // CTC1: FCR31 written, unless that raises an exception
                fp_usable(slow);
                known.trap_off = false;
                if (fs == 31) {
                    ensure(ft);
                    read(rax, ft, false);
                    e.alu_imm(Alu::And, rax, static_cast<s32>(mips4_ ? kFcrWriteMask | kFcrCondMips4 : kFcrWriteMask), false);
                    e.mov(rcx, rax);
                    e.shift_imm(Shift::Shr, rcx, 12, false);
                    e.alu_imm(Alu::And, rcx, 0x3F, false);  // Cause
                    e.mov(rdx, rax);
                    e.shift_imm(Shift::Shr, rdx, 7, false);
                    e.alu_imm(Alu::And, rdx, 0x1F, false);
                    e.alu_imm(Alu::Or, rdx, 0x20, false);  // the enables, and E (always enabled)
                    e.test(rcx, rdx);
                    slow.push_back(e.jcc(Cond::Ne));
                    e.mov(m_fcr31, rax, false);
                }
                touch_();
                return true;
            case 0x10:
            case 0x11:
            case 0x14:
            case 0x15:
                break;
            default: return false;
        }
        const bool dbl = fmt == 0x11;
        if (fmt == 0x14 || fmt == 0x15) {  // CVT.S.W, CVT.D.W, CVT.S.L, CVT.D.L
            if (func != 0x20 && func != 0x21) return false;
            const bool to_d = func == 0x21, from_l = fmt == 0x15;
            if (from_l) need64(slow);
            fp_usable(slow);
            fp_read_gpr(rdx, fs, from_l);
            if (to_d && !from_l) {  // exact
                e.cvt_from_int(true, 0, rdx);
                fp_commit_exact();
            } else if (from_l) {  // the host's flags, any rounding
                fp_trap_off(slow);
                fp_host_rounded(kGuestRounding, [&] { e.cvt_from_int(to_d, 0, rdx, true); }, slow);
                fp_commit_inexact();
            } else {  // inexact if the single differs from the integer
                fp_trap_off(slow);
                fp_if_directed([=, &e](std::vector<std::size_t>& s) {
                    fp_host_rounded(kGuestRounding, [&] { e.cvt_from_int(false, 0, rdx); }, s);
                    fp_commit_inexact();
                });
                e.cvt_from_int(false, 0, rdx);
                e.sse(Emitter::Sse::Cvt, false, 1, 0);
                e.cvt_from_int(true, 2, rdx);
                e.ucomis(true, 1, 2);
                e.setcc(Cond::Ne, rcx);
                e.movzx8(rcx, rcx);
                e.mov(rdx, m_fcr31, false);
                e.alu_imm(Alu::And, rdx, static_cast<s32>(~kCauseMask), false);
                e.imul_imm(rcx, rcx, static_cast<s32>(kCauseInexact | kFlagInexact));
                e.alu(Alu::Or, rdx, rcx, false);
                e.mov(m_fcr31, rdx, false);
                fp_join();
            }
            fp_write_xmm(fd, to_d, 0);
            gives_ordinary(fd, to_d);
            touch_();
            return true;
        }
        // Exponent field of the value in `r` into rcx.
        auto exponent = [&](Reg r) {
            e.mov(rcx, r);
            e.shift_imm(Shift::Shl, rcx, 1, dbl);
            e.shift_imm(Shift::Shr, rcx, dbl ? 53 : 24, dbl);
        };
        // A zero result passes only if one of `zeros` is zero; a nonzero
        // one needs an exponent of at least `min_exp` and below the maximum.
        auto result_check = [&](std::vector<unsigned> zeros, s32 min_exp) {
            fp_range(rax, dbl, min_exp);
            const std::size_t site = e.jcc(Cond::Ae);
            alt_paths.push_back({{site},
                                 [=, &e](std::vector<std::size_t>& s) {
                                     e.mov(rcx, rax);
                                     e.shift_imm(Shift::Shl, rcx, 1, dbl);
                                     s.push_back(e.jcc(Cond::Ne));
                                     std::vector<std::size_t> exact;
                                     for (unsigned x : zeros) {
                                         e.movq_from_xmm(rcx, x, dbl);
                                         e.shift_imm(Shift::Shl, rcx, 1, dbl);
                                         exact.push_back(e.jcc(Cond::E));
                                     }
                                     s.push_back(e.jmp());
                                     for (std::size_t to : exact) e.bind(to);
                                 },
                                 e.size()});
        };
        // rcx = 1 if the error term in xmm `x` is nonzero.
        // (These go into code emitted later: they keep copies.)
        auto nonzero = [=, &e](unsigned x) {
            e.movq_from_xmm(rcx, x, dbl);
            e.shift_imm(Shift::Shl, rcx, 1, dbl);
            e.setcc(Cond::Ne, rcx);
            e.movzx8(rcx, rcx);
        };
        // fp_commit() with rcx = 1 for an inexact result.
        auto commit_inexact_rcx = [=, &e] {
            e.mov(rdx, m_fcr31, false);
            e.alu_imm(Alu::And, rdx, static_cast<s32>(~kCauseMask), false);
            e.imul_imm(rcx, rcx, static_cast<s32>(kCauseInexact | kFlagInexact));
            e.alu(Alu::Or, rdx, rcx, false);
            e.mov(m_fcr31, rdx, false);
        };
        // Exact results and rounding errors leave nothing in doubt at these
        // exponents (far from overflow, and from underflow of the error).
        const s32 min_result = dbl ? 64 : 32, min_dividend = dbl ? 128 : 64;
        // Without FMA, the exact error of a product comes from splitting each
        // factor in two halves (Dekker): x1 = x * y - p, with xmm2, xmm5-7. The
        // product of the upper halves must not overflow either: p is checked.
        const Mem m_split{kCpu, dbl ? offset_of(this, &jit_split_d_) : offset_of(this, &jit_split_s_)};
        auto split_ok = [=, &e](unsigned x, std::vector<std::size_t>& s) {  // splitting x cannot overflow
            e.movq_from_xmm(rcx, x, dbl);
            e.shift_imm(Shift::Shl, rcx, 1, dbl);
            e.shift_imm(Shift::Shr, rcx, dbl ? 53 : 24, dbl);
            e.alu_imm(Alu::Cmp, rcx, dbl ? 1995 : 240, false);
            s.push_back(e.jcc(Cond::A));
        };
        auto two_product = [=, &e](unsigned x, unsigned y, unsigned p, std::vector<std::size_t>& s) {
            split_ok(p, s);
            using S = Emitter::Sse;
            auto half = [&](unsigned v, unsigned vh, unsigned vl) {  // v = vh + vl
                if (dbl) e.movq_load(vh, m_split);
                else e.movd_load(vh, m_split);
                e.sse(S::Mul, dbl, vh, v);
                e.movapd(vl, vh), e.sse(S::Sub, dbl, vl, v);
                e.sse(S::Sub, dbl, vh, vl);
                e.movapd(vl, v), e.sse(S::Sub, dbl, vl, vh);
            };
            half(x, 5, 6);
            half(y, 7, 2);
            e.movapd(1, 5), e.sse(S::Mul, dbl, 1, 7), e.sse(S::Sub, dbl, 1, p);  // xh * yh - p
            e.sse(S::Mul, dbl, 5, 2), e.sse(S::Add, dbl, 1, 5);                   // + xh * yl
            e.sse(S::Mul, dbl, 7, 6), e.sse(S::Add, dbl, 1, 7);                   // + xl * yh
            e.sse(S::Mul, dbl, 6, 2), e.sse(S::Add, dbl, 1, 6);                   // + xl * yl
        };
        // Once the sticky Inexact flag is set, Cause.I is all an exact
        // check would add: it is left to be worked out from the operands if
        // anything reads it (kFcrLazyI). `lazy` jumps to that way when the
        // flag is set; `store_operand` keeps an operand for it.
        auto if_flag_set = [&] {
            e.test8_imm(m_fcr31, kFlagInexact);
            return e.jcc(Cond::Ne);
        };
        auto store_operand = [=, &e](Mem m, unsigned x) {
            if (dbl) e.movq_store(m, x);
            else e.movd_store(m, x);
        };
        auto pend_inexact = [=, &e] {  // Cause cleared, Cause.I pending
            e.mov_store_imm32(m_lazy_w, w);
            e.mov(rdx, m_fcr31, false);
            e.alu_imm(Alu::And, rdx, static_cast<s32>(~kCauseMask), false);
            e.alu_imm(Alu::Or, rdx, static_cast<s32>(kFcrLazyI), false);
            e.mov(m_fcr31, rdx, false);
        };
        if (madd) {  // MADD, MSUB, NMADD, NMSUB: p = fs * ft rounded, then p +- fr rounded
            if (!(jit_fma_ || kDekker)) return false;
            const bool subtract = (func & 0x08) != 0, negate = (func & 0x10) != 0;
            need_mips4(slow);
            fp_usable(slow);
            fp_trap_off(slow);
            const unsigned a = fp_operand(fs, dbl, 4, slow), m = fp_operand(ft, dbl, 3, slow);
            // Other rounding: the product and the sum under it, by the host's
            // flags; fr from its cache register (brought in now) or memory.
            const int kc = fp_slot(fr_reg, dbl);
            const Mem m_fr = fp_mem(fr_reg, dbl);
            fp_if_directed([=, &e](std::vector<std::size_t>& s) {
                unsigned xc = 2;
                if (kc >= 0) xc = kFpCacheRegs[kc];
                else if (dbl) e.movq_load(2, m_fr);
                else e.movd_load(2, m_fr);
                e.movq_from_xmm(rax, xc, dbl);
                fp_ordinary(rax, dbl, s, true);
                fp_host_rounded(
                    kGuestRounding,
                    [&] {
                        e.movapd(0, a);
                        e.sse(Emitter::Sse::Mul, dbl, 0, m);
                        e.movapd(1, 0);
                        e.sse(subtract ? Emitter::Sse::Sub : Emitter::Sse::Add, dbl, 0, xc);
                    },
                    s);
                e.movq_from_xmm(rax, 1, dbl);
                fp_not_denormal(rax, dbl, s);  // a tiny product: the handler
                e.movq_from_xmm(rax, 0, dbl);
                fp_not_denormal(rax, dbl, s);
                fp_commit_inexact();
            });
            e.movapd(0, a);
            e.sse(Emitter::Sse::Mul, dbl, 0, m);
            e.movq_from_xmm(rax, 0, dbl);
            result_check({a, m}, min_result);  // the product: neither tiny nor overflowing
            const std::size_t lazy_product = if_flag_set();
            if (jit_fma_) {
                e.movapd(1, 0);
                e.fmsub231(dbl, 1, a, m);  // a * m - p
            } else {
                split_ok(a, slow), split_ok(m, slow);
                two_product(a, m, 0, slow);
            }
            nonzero(1);
            e.mov(m_scratch, rcx);  // the product was inexact
            const std::size_t product_done = e.jmp();
            e.bind(lazy_product);
            store_operand(m_lazy_a, a);
            store_operand(m_lazy_b, m);
            e.bind(product_done);
            e.movapd(4, 0);  // p
            const unsigned c = fp_operand(fr_reg, dbl, 2, slow);
            e.movapd(0, 4);
            e.sse(subtract ? Emitter::Sse::Sub : Emitter::Sse::Add, dbl, 0, c);
            e.movq_from_xmm(rax, 0, dbl);
            result_check({0}, 1);  // a zero sum is exact
            const std::size_t lazy_sum = if_flag_set();
            e.movapd(1, 0), e.sse(Emitter::Sse::Sub, dbl, 1, 4);  // TwoSum / TwoDiff with p in xmm4
            e.movapd(2, c), e.sse(subtract ? Emitter::Sse::Add : Emitter::Sse::Sub, dbl, 2, 1);
            e.movapd(3, 0), e.sse(Emitter::Sse::Sub, dbl, 3, 1);
            e.movapd(1, 4), e.sse(Emitter::Sse::Sub, dbl, 1, 3);
            e.sse(subtract ? Emitter::Sse::Sub : Emitter::Sse::Add, dbl, 1, 2);
            nonzero(1);
            e.alu(Alu::Or, rcx, m_scratch);
            commit_inexact_rcx();
            const std::size_t sum_done = e.jmp();
            e.bind(lazy_sum);
            store_operand(m_lazy_c, c);
            pend_inexact();
            e.bind(sum_done);
            fp_join();
            if (negate) {
                e.movq_from_xmm(rax, 0, dbl);
                if (dbl) e.mov_imm64(rcx, u64{1} << 63);
                else e.mov_imm32(rcx, 0x80000000u);
                e.alu(Alu::Xor, rax, rcx, dbl);
                fp_write_gpr(fd, dbl, rax);
            } else {
                fp_write_xmm(fd, dbl, 0);
            }
            gives_ordinary(fd, dbl);
            touch_();
            return true;
        }
        if (func >= 0x11 && func <= 0x13 && mips4_) {  // MOVF/MOVT.fmt, MOVZ.fmt, MOVN.fmt: Cause untouched
            need_mips4(slow);
            fp_usable(slow);
            touch_();
            // Both registers are brought into the cache before the condition
            // splits the way, so either way leaves the same state.
            const unsigned x = fp_src(fs, dbl, 0);
            fp_slot(fd, dbl);
            std::size_t skip;
            if (func == 0x11) {
                const auto [m, mask] = fcc_byte(ft >> 2);
                e.test8_imm(m, mask);
                skip = e.jcc((ft & 1) ? Cond::E : Cond::Ne);
            } else {
                ensure(ft);
                read(rcx, ft);
                e.test(rcx, rcx);
                skip = e.jcc(func == 0x12 ? Cond::Ne : Cond::E);
            }
            fp_write_xmm(fd, dbl, x);
            e.bind(skip);
            if (clear_hi && !dbl) fp_write_xmm(fd, false, fp_src(fd, false, 1));  // upper half cleared either way
            return true;
        }
        const bool recip = func == 0x15 && mips4_;
        // Other rounding for the operations below: by the host's flags.
        auto directed = [=, &e](unsigned op, unsigned a, unsigned c, std::vector<std::size_t>& s) {
            static constexpr Emitter::Sse kOps[] = {Emitter::Sse::Add, Emitter::Sse::Sub, Emitter::Sse::Mul,
                                                    Emitter::Sse::Div, Emitter::Sse::Sqrt};
            fp_host_rounded(
                kGuestRounding,
                [&] {
                    e.movapd(0, a);
                    e.sse(kOps[op], dbl, 0, op == 0x04 ? a : c);
                },
                s);
            e.movq_from_xmm(rax, 0, dbl);
            fp_not_denormal(rax, dbl, s);
            fp_commit_inexact();
        };
        if (func <= 0x01 || ((func <= 0x04 || recip) && (jit_fma_ || kDekker))) {  // ADD, SUB; MUL, DIV, SQRT, RECIP exactly
            if (recip) need_mips4(slow);
            fp_usable(slow);
            fp_trap_off(slow);
            unsigned a = 4, c = 4;
            if (recip) {
                if (dbl) e.mov_imm64(rax, 0x3FF0000000000000ull);
                else e.mov_imm32(rax, 0x3F800000u);
                e.movq_to_xmm(4, rax, dbl);
            } else {
                a = fp_operand(fs, dbl, 4, slow, func == 0x04);
            }
            if (recip) func = 0x03;  // RECIP: 1 / fs, as DIV
            // The exact error of the result into xmm1 (zero if exact), and the
            // operands to keep for a pending Cause.I.
            AltBody residual;
            if (func == 0x04) {  // SQRT: a zero or a positive number not too small
                e.test(rax, rax);
                if (!dbl) e.test_imm(rax, 0x80000000u);
                const std::size_t positive = e.jcc(dbl ? Cond::Ge : Cond::E);
                e.mov(rcx, rax);
                e.shift_imm(Shift::Shl, rcx, 1, dbl);
                slow.push_back(e.jcc(Cond::Ne));  // the root of a negative number is invalid
                e.bind(positive);
                e.mov(rcx, rax);
                e.shift_imm(Shift::Shl, rcx, 1, dbl);
                const std::size_t zero = e.jcc(Cond::E);
                exponent(rax);
                e.alu_imm(Alu::Cmp, rcx, min_dividend, false);
                slow.push_back(e.jcc(Cond::B));
                e.bind(zero);
                e.movapd(0, a);
                e.sse(Emitter::Sse::Sqrt, dbl, 0, 0);
                c = a;
                residual = [=, this, &e](std::vector<std::size_t>& s) {
                    if (jit_fma_) {
                        e.movapd(1, a);
                        e.fnmadd231(dbl, 1, 0, 0);  // a - r * r
                    } else {  // (a - p) - (r * r - p), p = r * r rounded
                        e.movapd(8, 0), e.sse(Emitter::Sse::Mul, dbl, 8, 0);
                        two_product(0, 0, 8, s);
                        e.movapd(2, a), e.sse(Emitter::Sse::Sub, dbl, 2, 8);
                        e.sse(Emitter::Sse::Sub, dbl, 2, 1);
                        e.movapd(1, 2);
                    }
                };
            } else {
                c = fp_operand(recip ? fs : ft, dbl, 3, slow, func == 0x03);
                if (func == 0x03) {  // DIV: a nonzero divisor, a dividend zero or not too small
                    e.mov(rcx, rax);
                    e.shift_imm(Shift::Shl, rcx, 1, dbl);
                    slow.push_back(e.jcc(Cond::E));
                    e.movq_from_xmm(rax, a, dbl);
                    e.mov(rcx, rax);
                    e.shift_imm(Shift::Shl, rcx, 1, dbl);
                    const std::size_t zero = e.jcc(Cond::E);
                    exponent(rax);
                    e.alu_imm(Alu::Cmp, rcx, min_dividend, false);
                    slow.push_back(e.jcc(Cond::B));
                    e.bind(zero);
                }
                static constexpr Emitter::Sse kOps[] = {Emitter::Sse::Add, Emitter::Sse::Sub, Emitter::Sse::Mul,
                                                        Emitter::Sse::Div};
                e.movapd(0, a);
                e.sse(kOps[func], dbl, 0, c);
                residual = [=, this, &e](std::vector<std::size_t>& s) {
                    if (func == 0x00) {  // TwoSum: (a - (s - (s - a))) + (b - (s - a))
                        e.movapd(1, 0), e.sse(Emitter::Sse::Sub, dbl, 1, a);
                        e.movapd(2, c), e.sse(Emitter::Sse::Sub, dbl, 2, 1);
                        e.movapd(3, 0), e.sse(Emitter::Sse::Sub, dbl, 3, 1);
                        e.movapd(1, a), e.sse(Emitter::Sse::Sub, dbl, 1, 3);
                        e.sse(Emitter::Sse::Add, dbl, 1, 2);
                    } else if (func == 0x01) {  // (a - (s - (s - a))) - (b + (s - a))
                        e.movapd(1, 0), e.sse(Emitter::Sse::Sub, dbl, 1, a);
                        e.movapd(2, c), e.sse(Emitter::Sse::Add, dbl, 2, 1);
                        e.movapd(3, 0), e.sse(Emitter::Sse::Sub, dbl, 3, 1);
                        e.movapd(1, a), e.sse(Emitter::Sse::Sub, dbl, 1, 3);
                        e.sse(Emitter::Sse::Sub, dbl, 1, 2);
                    } else if (func == 0x02) {
                        if (jit_fma_) {
                            e.movapd(1, 0);
                            e.fmsub231(dbl, 1, a, c);  // a * b - p
                        } else {
                            split_ok(a, s), split_ok(c, s);
                            two_product(a, c, 0, s);
                        }
                    } else if (jit_fma_) {
                        e.movapd(1, a);
                        e.fnmadd231(dbl, 1, 0, c);  // a - q * b
                    } else {  // (a - p) - (q * b - p), p = q * b rounded
                        split_ok(0, s), split_ok(c, s);
                        e.movapd(8, 0), e.sse(Emitter::Sse::Mul, dbl, 8, c);
                        two_product(0, c, 8, s);
                        e.movapd(2, a), e.sse(Emitter::Sse::Sub, dbl, 2, 8);
                        e.sse(Emitter::Sse::Sub, dbl, 2, 1);
                        e.movapd(1, 2);
                    }
                };
            }
            e.movq_from_xmm(rax, 0, dbl);
            if (func <= 0x01) result_check({0}, 1);  // a zero sum is exact
            else if (func == 0x02) result_check({a, fp_src(ft, dbl, 3)}, min_result);
            else if (func == 0x03) result_check({a}, min_result);
            // Mostly the rounding is to nearest, the sticky flag set and
            // Cause.I pending already, for an operation before: then FCR31
            // stays as it is, and only what is pending changes.
            const bool two = func != 0x04;
            auto operands = [=, &e] {
                store_operand(m_lazy_a, a);
                if (two) store_operand(m_lazy_b, c);
            };
            e.mov(rdx, m_fcr31, false);
            e.alu_imm(Alu::And, rdx, static_cast<s32>(kCauseMask | kFlagInexact | 3), false);
            e.alu_imm(Alu::Cmp, rdx, static_cast<s32>(kFcrLazyI | kFlagInexact), false);
            const std::size_t other = e.jcc(Cond::Ne);
            operands();
            e.mov_store_imm32(m_lazy_w, w);
            alt_paths.push_back({{other},
                                 [=, &e](std::vector<std::size_t>& s) {
                                     e.test8_imm(m_fcr31, 3);
                                     const std::size_t nearest = e.jcc(Cond::E);
                                     directed(func, a, c, s);
                                     const std::size_t rounded = e.jmp();
                                     e.bind(nearest);
                                     e.test8_imm(m_fcr31, kFlagInexact);
                                     const std::size_t lazy = e.jcc(Cond::Ne);
                                     residual(s);
                                     nonzero(1);
                                     commit_inexact_rcx();
                                     const std::size_t done = e.jmp();
                                     e.bind(lazy);
                                     operands();
                                     pend_inexact();
                                     e.bind(done);
                                     e.bind(rounded);
                                 },
                                 e.size()});
            gives_ordinary(fd, dbl);
            fp_write_xmm(fd, dbl, 0);
            touch_();
            return true;
        }
        if (func <= 0x04) {  // MUL, DIV, SQRT without FMA: the host's flags
            fp_usable(slow);
            fp_trap_off(slow);
            const unsigned a = fp_operand(fs, dbl, 4, slow);
            const unsigned c = func == 0x04 ? a : fp_operand(ft, dbl, 3, slow);
            e.movapd(0, a);
            static constexpr Emitter::Sse kOps[] = {Emitter::Sse::Add, Emitter::Sse::Sub, Emitter::Sse::Mul,
                                                    Emitter::Sse::Div, Emitter::Sse::Sqrt};
            fp_host_rounded(kGuestRounding, [&] { e.sse(kOps[func], dbl, 0, func == 0x04 ? 0 : c); }, slow);
            e.movq_from_xmm(rax, 0, dbl);
            fp_not_denormal(rax, dbl, slow);
            fp_commit_inexact();
            fp_write_xmm(fd, dbl, 0);
            gives_ordinary(fd, dbl);
            touch_();
            return true;
        }
        switch (func) {
            case 0x06:  // MOV: a plain copy, Cause untouched
                fp_usable(slow);
                fp_write_xmm(fd, dbl, fp_src(fs, dbl, 0));
                if ((known.ordinary[dbl] >> fs) & 1) gives_ordinary(fd, dbl);
                touch_();
                return true;
            case 0x05:  // ABS
            case 0x07: {  // NEG
                fp_usable(slow);
                fp_operand(fs, dbl, 0, slow, true);
                if (dbl) e.mov_imm64(rcx, u64{1} << 63);
                else e.mov_imm32(rcx, 0x80000000u);
                if (func == 0x05) {
                    e.not_(rcx);
                    e.alu(Alu::And, rax, rcx, dbl);
                } else {
                    e.alu(Alu::Xor, rax, rcx, dbl);
                }
                fp_commit_exact();
                fp_write_gpr(fd, dbl, rax);
                gives_ordinary(fd, dbl);
                touch_();
                return true;
            }
            case 0x20:  // CVT.S.D
            case 0x21: {  // CVT.D.S (exact)
                if ((func == 0x20) != dbl) return false;  // CVT.S.S and CVT.D.D are unimplemented
                fp_usable(slow);
                if (dbl) fp_trap_off(slow);
                const unsigned x = fp_operand(fs, dbl, 4, slow);
                if (dbl) {  // a zero, or a normal single, inexact if it differs from the double
                    fp_if_directed([=, &e](std::vector<std::size_t>& s) {
                        fp_host_rounded(kGuestRounding, [&] { e.sse(Emitter::Sse::Cvt, true, 0, x); }, s);
                        e.movq_from_xmm(rax, 0, false);
                        fp_not_denormal(rax, false, s);
                        fp_commit_inexact();
                    });
                    e.sse(Emitter::Sse::Cvt, true, 0, x);
                    e.movq_from_xmm(rax, 0, false);
                    e.mov(rcx, rax);
                    e.shift_imm(Shift::Shl, rcx, 1, false);
                    const std::size_t zero = e.jcc(Cond::E);
                    e.shift_imm(Shift::Shr, rcx, 24, false);
                    e.alu_imm(Alu::Cmp, rcx, 1, false);
                    slow.push_back(e.jcc(Cond::Be));  // (the smallest normal number: perhaps rounded up from a tiny one)
                    e.alu_imm(Alu::Cmp, rcx, 0xFF, false);
                    slow.push_back(e.jcc(Cond::E));
                    const std::size_t ok = e.jmp();
                    e.bind(zero);
                    e.movq_from_xmm(rcx, x, true);
                    e.shift_imm(Shift::Shl, rcx, 1, true);
                    slow.push_back(e.jcc(Cond::Ne));  // underflow
                    e.bind(ok);
                    e.sse(Emitter::Sse::Cvt, false, 1, 0);
                    e.ucomis(true, 1, x);
                    e.setcc(Cond::Ne, rcx);
                    e.movzx8(rcx, rcx);
                    commit_inexact_rcx();
                    fp_join();
                } else {
                    e.sse(Emitter::Sse::Cvt, false, 0, x);
                    fp_commit_exact();
                }
                fp_write_xmm(fd, !dbl, 0);
                gives_ordinary(fd, !dbl);
                touch_();
                return true;
            }
            case 0x08: case 0x09: case 0x0A: case 0x0B:  // ROUND/TRUNC/CEIL/FLOOR.L
            case 0x0C: case 0x0D: case 0x0E: case 0x0F:  // ROUND/TRUNC/CEIL/FLOOR.W
            case 0x24:                                   // CVT.W (FCR31.RM)
            case 0x25: {                                 // CVT.L
                const bool to_long = func == 0x25 || func < 0x0C;
                if (to_long && r10k_) return false;  // the R10000's 51-bit limit: the interpreter's
                if (to_long) need64(slow);
                fp_usable(slow);
                fp_trap_off(slow);
                const unsigned x = fp_operand(fs, dbl, 4, slow);
                // The direction in the function's low bits, in FCR31.RM's order.
                auto convert = [=, &e](int rm) {
                    if (rm == 0 || rm == 1) return e.cvt_to_int(dbl, rm == 1, rax, x, to_long);
                    set_rounding(rm);
                    e.cvt_to_int(dbl, false, rax, x, to_long);
                    e.ldmxcsr(m_fp_control);
                };
                if (func >= 0x24) {
                    fp_if_directed([=, &e](std::vector<std::size_t>&) {
                        set_rounding(kGuestRounding);
                        e.cvt_to_int(dbl, false, rax, x, to_long);
                        e.ldmxcsr(m_fp_control);
                    });
                    convert(0);
                    fp_join();
                } else {
                    convert(static_cast<int>(func & 3));
                }
                // Out of range (or exactly the most negative integer: the handler sorts it out).
                if (to_long) {
                    e.mov_imm64(rcx, u64{1} << 63);
                    e.alu(Alu::Cmp, rax, rcx);
                } else {
                    e.alu_imm(Alu::Cmp, rax, static_cast<s32>(0x80000000u), false);
                }
                slow.push_back(e.jcc(Cond::E));
                e.cvt_from_int(true, 1, rax, to_long);  // inexact if the integer differs from the operand
                if (dbl) {
                    e.ucomis(true, 1, x);
                } else {
                    e.sse(Emitter::Sse::Cvt, false, 2, x);
                    e.ucomis(true, 1, 2);
                }
                e.setcc(Cond::Ne, rcx);
                e.movzx8(rcx, rcx);
                commit_inexact_rcx();
                fp_write_gpr(fd, to_long, rax);
                touch_();
                return true;
            }
            case 0x16: {  // RSQRT (MIPS IV): the square root rounded, then its reciprocal, by the host's flags
                if (!mips4_) break;
                need_mips4(slow);
                fp_usable(slow);
                fp_trap_off(slow);
                const unsigned a = fp_operand(fs, dbl, 4, slow);
                fp_host_rounded(
                    kGuestRounding,
                    [&] {
                        e.sse(Emitter::Sse::Sqrt, dbl, 0, a);
                        if (dbl) e.mov_imm64(rcx, 0x3FF0000000000000ull);
                        else e.mov_imm32(rcx, 0x3F800000u);
                        e.movq_to_xmm(1, rcx, dbl);
                        e.sse(Emitter::Sse::Div, dbl, 1, 0);
                        e.movapd(0, 1);
                    },
                    slow);
                e.movq_from_xmm(rax, 0, dbl);
                fp_not_denormal(rax, dbl, slow);
                fp_commit_inexact();
                fp_write_xmm(fd, dbl, 0);
                touch_();
                return true;
            }
            default:
                break;
        }
        if (func >= 0x30 && ((fd >> 2) == 0 || mips4_)) {  // C.cond: no NaN operand, so ordered
            const unsigned cond = func & 6;  // less (4), equal (2)
            const unsigned cc = fd >> 2, bit = cc ? 24 + cc : 23;
            if (cc) need_mips4(slow);
            fp_usable(slow);
            auto not_nan = [&](unsigned n, unsigned scratch) {
                const unsigned x = fp_src(n, dbl, scratch);
                if ((known.ordinary[dbl] >> n) & 1) return x;
                e.movq_from_xmm(rcx, x, dbl);
                e.shift_imm(Shift::Shl, rcx, 1, dbl);
                if (dbl) e.mov_imm64(rdx, 0xFFE0000000000000ull);
                else e.mov_imm32(rdx, 0xFF000000u);
                e.alu(Alu::Cmp, rcx, rdx, dbl);
                slow.push_back(e.jcc(Cond::A));
                return x;
            };
            const unsigned xa = not_nan(fs, 0), xb = not_nan(ft, 1);
            e.alu(Alu::Xor, rax, rax, false);
            if (cond) {
                e.ucomis(dbl, xa, xb);
                e.setcc(cond == 6 ? Cond::Be : cond == 4 ? Cond::B : Cond::E, rax);
                e.movzx8(rax, rax);
                e.shift_imm(Shift::Shl, rax, static_cast<u8>(bit), false);
            }
            e.mov(rdx, m_fcr31, false);
            e.alu_imm(Alu::And, rdx, static_cast<s32>(~(kCauseMask | (1u << bit))), false);
            e.alu(Alu::Or, rdx, rax, false);
            e.mov(m_fcr31, rdx, false);
            touch_();
            return true;
        }
        return false;
    };
    auto test_kernel = [&] {  // Cond::Be: supervisor or user mode
        e.mov(rax, m_entry_mode, false);
        e.alu_imm(Alu::Sub, rax, kSupervisor, false);
        e.alu_imm(Alu::Cmp, rax, kUser - kSupervisor, false);
    };
    // Moves to and from the CP0 registers a TLB refill, an interrupt or a
    // system call goes through, where they do nothing the run loops would
    // have to look at (see execute_cop0()). In kernel mode only.
    auto emit_cop0 = [&](u32 w, std::vector<std::size_t>& slow) -> bool {
        if ((w >> 26) != 0x10) return false;
        const unsigned rs = f_rs(w), rt = f_rt(w), reg = f_rd(w);
        auto kernel = [&] {
            if (known.kernel) return;
            known.kernel = true;
            test_kernel();
            slow.push_back(e.jcc(Cond::Be));
        };
        if (rs <= 0x01) {  // MFC0, DMFC0
            const u32* r32 = nullptr;
            const u64* r64 = nullptr;
            switch (reg) {
                case cop0::Index: r32 = &index_; break;
                case cop0::EntryLo0: r64 = &entrylo0_; break;
                case cop0::EntryLo1: r64 = &entrylo1_; break;
                case cop0::Context: r64 = &context_; break;
                case cop0::PageMask: r32 = &pagemask_; break;
                case cop0::BadVAddr: r64 = &badvaddr_; break;
                case cop0::EntryHi: r64 = &entryhi_; break;
                case cop0::Status: r32 = &status_; break;
                case cop0::Cause: r32 = &cause_; break;
                case cop0::EPC: r64 = &epc_; break;
                case cop0::PRId: r32 = &prid_; break;
                case cop0::Config: r32 = &config_; break;
                case cop0::XContext: r64 = &xcontext_; break;
                case cop0::ErrorEPC: r64 = &errorepc_; break;
                default: return false;
            }
            kernel();
            const Mem m{kCpu, r32 ? offset_of(this, r32) : offset_of(this, r64)};
            if (rs == 0x00) e.movsxd(rax, m);
            else e.mov(rax, m, r64 != nullptr);
            write_nz(rt, rax);
            return true;
        }
        if (rs != 0x04 && rs != 0x05) return false;  // MTC0, DMTC0
        auto value = [&] {  // into rax
            kernel();
            ensure(rt);
            if (rs == 0x04) movsxd_g(rax, rt);
            else read(rax, rt);
        };
        switch (reg) {
            case cop0::EntryLo0:
            case cop0::EntryLo1:
                value();
                e.alu(Alu::And, rax, Mem{kCpu, offset_of(this, &entrylo_mask_)});
                e.mov(Mem{kCpu, offset_of(this, reg == cop0::EntryLo0 ? &entrylo0_ : &entrylo1_)}, rax);
                break;
            case cop0::EPC:
                value();
                e.mov(Mem{kCpu, offset_of(this, &epc_)}, rax);
                break;
            case cop0::Index: {
                const Mem m{kCpu, offset_of(this, &index_)};
                value();
                e.alu_imm(Alu::And, rax, 0x3F, false);
                e.mov(rcx, m, false);
                e.alu_imm(Alu::And, rcx, static_cast<s32>(0x80000000u), false);
                e.alu(Alu::Or, rax, rcx, false);
                e.mov(m, rax, false);
                break;
            }
            case cop0::EntryHi: {  // the same address space: translations stay as they are
                const Mem m{kCpu, offset_of(this, &entryhi_)};
                value();
                e.alu(Alu::And, rax, Mem{kCpu, offset_of(this, &entryhi_mask_)});
                e.mov(rcx, rax);
                e.alu(Alu::Xor, rcx, m);
                e.test_imm(rcx, 0xFF);
                slow.push_back(e.jcc(Cond::Ne));
                e.mov(m, rax);
                break;
            }
            case cop0::Status: {  // only interrupt enables change, and none is pending with the new ones
                if (r10k_) return false;  // its performance counters look at every write
                value();
                e.mov(rcx, m_status, false);
                e.alu(Alu::Xor, rcx, rax, false);
                e.test_imm(rcx, ~(sr::IE | sr::IM_MASK));
                slow.push_back(e.jcc(Cond::Ne));
                e.mov(rcx, rax);
                e.alu_imm(Alu::And, rcx, static_cast<s32>(sr::IE | sr::EXL | sr::ERL), false);
                e.alu_imm(Alu::Cmp, rcx, static_cast<s32>(sr::IE), false);
                const std::size_t off = e.jcc(Cond::Ne);
                e.mov(rcx, rax);
                e.alu(Alu::And, rcx, Mem{kCpu, offset_of(this, &cause_)}, false);
                e.test_imm(rcx, sr::IM_MASK);
                slow.push_back(e.jcc(Cond::Ne));
                e.bind(off);
                e.mov(m_status, rax, false);
                known.fpu = known.mips4 = false;  // the handler goes on whatever becomes of FR, CU1 and XX
                break;
            }
            default: return false;
        }
        touch_();
        return true;
    };
    // The end of a load from host address p, and of a store to the one in rcx.
    auto finish_load = [&](u32 w, unsigned size, bool fp, unsigned freg, Mem p) {
        const unsigned opc = w >> 26, rt = f_rt(w);
        if (fp) {
            e.mov(rax, p, size == 8);
            if (size == 8) e.bswap64(rax);
            else e.bswap32(rax);
            fp_write_gpr(freg, size == 8, rax);
            touch_();
            return true;
        }
        if (rt == 0) return true;  // the access still happens, for its exceptions
        const Reg d_reg = target(rt);
        switch (opc) {
            case 0x20: e.movsx8(d_reg, p); return set(rt, d_reg), true;
            case 0x24: e.movzx8(d_reg, p); return set(rt, d_reg), true;
            case 0x21:
            case 0x25:
                e.movzx16(rax, p);
                e.rol16_8(rax);
                if (opc == 0x21) e.movsx16(rax, rax);
                else e.movzx16(rax, rax);
                break;
            case 0x37:
                e.mov(d_reg, p);
                e.bswap64(d_reg);
                return set(rt, d_reg), true;
            default:
                e.mov(rax, p, false);
                e.bswap32(rax);
                if (opc == 0x23 || opc == 0x30) {
                    sext32_to(rt);
                    return true;
                }
                break;  // LWU leaves it zero-extended
        }
        write(rt, rax);
        return true;
    };
    auto finish_store = [&](u32 w, unsigned size, bool fp, unsigned freg) {
        const unsigned opc = w >> 26, rt = f_rt(w);
        // log_store(), while stores are logged: seldom, so out of line.
        e.cmp8_imm(Mem{kCpu, offset_of(this, &log_stores_)}, 0);
        alt_paths.push_back({{e.jcc(Cond::Ne)},
                             [this, &e, size](std::vector<std::size_t>&) {
                                 const Mem count{kCpu, offset_of(this, &store_count_)};
                                 e.mov(rdx, count, false);
                                 e.alu_imm(Alu::Add, count, 1);
                                 e.alu_imm(Alu::And, rdx, (1u << kStoreLogBits) - 1, false);
                                 e.imul_imm(rdx, rdx, static_cast<s32>(sizeof(StoreRec)));
                                 e.mov(Mem{kCpu, offset_of(this, &store_log_[0].host), rdx}, rcx);
                                 e.mov_store_imm32(Mem{kCpu, offset_of(this, &store_log_[0].size), rdx}, size);
                             },
                             e.size()});
        if (fp) fp_read_gpr(rax, freg, size == 8);
        else read(rax, rt, size == 8);
        switch (size) {
            case 1: e.mov8(Mem{rcx, 0}, rax); break;
            case 2:
                e.rol16_8(rax);
                e.mov16(Mem{rcx, 0}, rax);
                break;
            case 8:
                e.bswap64(rax);
                e.mov(Mem{rcx, 0}, rax);
                break;
            default:
                e.bswap32(rax);
                e.mov(Mem{rcx, 0}, rax, false);
                break;
        }
        if (opc == 0x38 && rt) write_imm(rt, 1);
        if (fp) touch_();
        return true;
    };
    // Whether another access through base register `reg`, for which a page
    // looked up for a load (or a `store`) will do, follows ops[i].
    auto page_wanted = [&](const Block& blk, u32 i, unsigned reg, bool store) {
        for (u32 j = i + 1; j < blk.count; ++j) {
            const u32 w = blk.ops[j].inst;
            const unsigned opc = w >> 26;
            const bool st = opc == 0x28 || opc == 0x29 || opc == 0x2B || opc == 0x3F || opc == 0x39 || opc == 0x3D;
            const bool ld = opc == 0x20 || opc == 0x21 || (opc >= 0x23 && opc <= 0x25) || opc == 0x27 || opc == 0x37 ||
                            opc == 0x31 || opc == 0x35;
            if ((ld || (st && store)) && f_rs(w) == reg) return true;
            if (((jit_writes(w) >> reg) & 1) && !((opc == 0x09 || opc == 0x19) && f_rs(w) == reg)) return false;
        }
        return false;
    };
    // The size of a plain load or store (0: another instruction).
    auto access_size = [](u32 w, bool& store) -> unsigned {
        store = false;
        switch (w >> 26) {
            case 0x20: case 0x24: return 1;
            case 0x21: case 0x25: return 2;
            case 0x23: case 0x27: case 0x31: return 4;
            case 0x37: case 0x35: return 8;
            case 0x28: store = true; return 1;
            case 0x29: store = true; return 2;
            case 0x2B: case 0x39: store = true; return 4;
            case 0x3F: case 0x3D: store = true; return 8;
            default: return 0;
        }
    };
    // The accesses that can go with ops[i], the first of a group; none if
    // there are too few of them. (A store's page will do for loads too.)
    auto plan_group = [&](const Block& blk, u32 i) {
        constexpr s32 kMaxSpan = 1024;
        constexpr unsigned kFewest = 3;
        Known::Group g;
        const u32 w0 = blk.ops[i].inst;
        const unsigned size0 = access_size(w0, g.store), reg = f_rs(w0);
        if (b.no_groups || !size0 || !reg || (i > 0 && is_branch_word(blk.ops[i - 1].inst))) return Known::Group{};
        g.first = static_cast<s16>(w0 & 0xFFFF);
        g.lo = g.first, g.hi = g.first + static_cast<s32>(size0), g.align = size0;
        unsigned n = 1;
        s32 moved = 0;
        for (u32 j = i; j < blk.count; ++j) {
            const u32 w = blk.ops[j].inst;
            bool store = false;
            const unsigned size = access_size(w, store);
            if (j > i && size && f_rs(w) == reg && (g.store || !store)) {
                const s32 at = static_cast<s16>(w & 0xFFFF) + moved, from = std::min(g.lo, at),
                          to = std::max(g.hi, at + static_cast<s32>(size));
                if (to - from <= kMaxSpan && ((at - g.first) & static_cast<s32>(size - 1)) == 0) {
                    g.lo = from, g.hi = to, g.align = std::max(g.align, size), g.last = j;
                    ++n;
                }
            }
            if ((jit_writes(w) >> reg) & 1) {
                if (!moves_base(w, reg)) break;
                moved += static_cast<s16>(w & 0xFFFF);
            }
        }
        if (n < kFewest) return Known::Group{};
        g.base = reg;
        return g;
    };
    auto group_mem = [&](std::size_t k) { return Mem{kCpu, offset_of(this, &jit_groups_[k])}; };
    // With the address of a group's first access in rax: looks its page up
    // (`slow`: not to be had) and leaves the access's host address in rcx
    // and jit_groups_[k]; `fail`: the group is not in one page, or not
    // aligned.
    auto group_lookup = [&](const Known::Group& g, std::size_t k, std::vector<std::size_t>& slow, std::vector<std::size_t>& fail) {
        const s32 table = g.store ? kTableBytes : 0;
        auto entry = [&](std::size_t field) { return Mem{kTlb, table + static_cast<s32>(field), rdx}; };
        e.mov(rcx, rax);
        e.mov32(rdx, rax);
        e.shift_imm(Shift::Shr, rcx, 12, true);
        e.shift_imm(Shift::Shr, rdx, 7, false);
        e.alu(Alu::Or, rcx, m_asid_tag);
        e.alu_imm(Alu::And, rdx, (kFastEntries - 1) << 5, false);
        e.alu(Alu::Cmp, rcx, entry(offsetof(FastEntry, tag)));
        slow.push_back(e.jcc(Cond::Ne));
        e.mov(rcx, entry(offsetof(FastEntry, host)));
        if (g.store) {
            e.mov(rdx, entry(offsetof(FastEntry, code)));
            e.cmp8_imm(Mem{rdx, 0}, 0);
            slow.push_back(e.jcc(Cond::Ne));
        }
        e.alu_imm(Alu::And, rax, 0xFFF, false);
        e.alu(Alu::Add, rcx, rax);
        const s32 before = g.first - g.lo;
        if (before) e.alu_imm(Alu::Sub, rax, before, false);
        e.alu_imm(Alu::Cmp, rax, 0x1000 - (g.hi - g.lo), false);
        fail.push_back(e.jcc(Cond::A));
        e.mov(group_mem(k), rcx);
    };
    std::size_t cur_k = 0;
    // Where a group failed: the rest of its block is interpreted, from ops[i].
    struct GroupFail {
        std::vector<std::size_t> sites;
        u32 i = 0;
        u64 dirty = 0;
        std::size_t k = 0;
    };
    std::vector<GroupFail> group_fails;
    auto note_group_fail = [&] {
        e.mov_imm64(rax, reinterpret_cast<u64>(&blocks_[block_index(b.host)]));
        e.mov(Mem{kCpu, offset_of(this, &jit_group_fail_)}, rax);
    };
    auto emit_memory = [&](u32 w, const Block& blk, u32 i, std::vector<std::size_t>& slow) -> bool {
        const unsigned opc = w >> 26, rs = f_rs(w), rt = f_rt(w);
        unsigned size;
        bool is_store = false, merge = false, w64 = false, fp = false;
        // COP1X (R5000): the address is base (rs) + index (rt); the FPU
        // register is fd for loads, fs for stores.
        const bool indexed = opc == 0x13 && mips4_;
        unsigned freg = rt;
        if (indexed) {
            switch (w & 63) {
                case 0x00: size = 4, freg = f_sa(w); break;                    // LWXC1
                case 0x01: size = 8, freg = f_sa(w); break;                    // LDXC1
                case 0x08: size = 4, freg = f_rd(w), is_store = true; break;   // SWXC1
                case 0x09: size = 8, freg = f_rd(w), is_store = true; break;   // SDXC1
                case 0x0F:  // PREFX: a hint
                    need_mips4(slow);
                    fp_usable(slow);
                    touch_();
                    return true;
                default: return false;
            }
            fp = true;
        } else switch (opc) {
            case 0x31: size = 4, fp = true; break;                   // LWC1
            case 0x35: size = 8, fp = true; break;                   // LDC1
            case 0x39: size = 4, fp = true, is_store = true; break;  // SWC1
            case 0x3D: size = 8, fp = true, is_store = true; break;  // SDC1
            case 0x20:
            case 0x24: size = 1; break;  // LB, LBU
            case 0x21:
            case 0x25: size = 2; break;  // LH, LHU
            case 0x23: size = 4; break;  // LW
            case 0x30: size = 4; break;  // LL
            case 0x38: size = 4, is_store = true; break;  // SC
            case 0x27: size = 4, w64 = true; break;  // LWU
            case 0x37: size = 8, w64 = true; break;  // LD
            case 0x28: size = 1, is_store = true; break;  // SB
            case 0x29: size = 2, is_store = true; break;  // SH
            case 0x2B: size = 4, is_store = true; break;  // SW
            case 0x3F: size = 8, is_store = true, w64 = true; break;  // SD
            case 0x22: case 0x26: size = 4, merge = true; break;  // LWL, LWR
            case 0x2A: case 0x2E: size = 4, merge = true, is_store = true; break;  // SWL, SWR
            case 0x1A: case 0x1B: size = 8, merge = true, w64 = true; break;  // LDL, LDR
            case 0x2C: case 0x2D: size = 8, merge = true, is_store = true, w64 = true; break;  // SDL, SDR
            default: return false;
        }
        // With other processors these take more care: the handler's work.
        if (opts_.shared_memory && (opc == 0x30 || opc == 0x38 || (merge && is_store))) return false;
        const bool right = opc == 0x26 || opc == 0x2E || opc == 0x1B || opc == 0x2D;
        if (w64) need64(slow);
        if (indexed) need_mips4(slow);
        if (fp) fp_usable(slow);
        const Mem m_llbit{kCpu, offset_of(this, &llbit_)};
        if (opc == 0x38) {  // the link gone: the handler
            e.cmp8_imm(m_llbit, 0);
            slow.push_back(e.jcc(Cond::E));
        }
        // A word or doubleword for a device that queues it: added to the
        // queue here, as the device's write() would (see StorePort). `from`:
        // no host page, with the address in rax, the tag wanted in rcx and
        // the entry's place in rdx.
        struct PortWay {
            std::vector<std::size_t> from;
            Known::Page* unset = nullptr;  // looked up for those that follow
            int fp_reg = -1;               // where the FPU register to store is held
            std::size_t path = 0;          // in alt_paths
        };
        std::shared_ptr<PortWay> port;
        if (is_store && !merge && size >= 4 && opc != 0x38) {
            port = std::make_shared<PortWay>();
            if (fp) port->fp_reg = fp_slot(freg, size == 8);  // (loaded here, before the ways part)
        }
        auto port_way = [&] {
            if (!port) return;
            port->path = alt_paths.size();
            const s32 unset = port->unset ? static_cast<s32>(port->unset - known.pages.data()) : -1;
            alt_paths.push_back({{},
                                 [this, &e, &cached, &host_of, &gpr_at, &fp_mem, port, fp, freg, rt, size, unset, m_change_epoch](std::vector<std::size_t>& s) {
                                     for (std::size_t site : port->from) e.bind(site);
                                     auto entry = [&](std::size_t field) { return Mem{kTlb, kTableBytes + static_cast<s32>(field), rdx}; };
                                     e.alu(Alu::Xor, rcx, entry(offsetof(FastEntry, tag)));
                                     static_assert(kFastNoHost == u64{1} << 63);
                                     e.shift_imm(Shift::Shl, rcx, 1, true);
                                     s.push_back(e.jcc(Cond::Ne));  // no such entry
                                     e.mov(rdx, entry(offsetof(FastEntry, port)));
                                     e.test(rdx, rdx);
                                     s.push_back(e.jcc(Cond::E));
                                     e.alu_imm(Alu::And, rax, 0xFFF, false);
                                     e.mov32(rcx, rax);
                                     e.shift_imm(Shift::Shr, rcx, 3, false);
                                     e.cmp8_imm(Mem{rdx, static_cast<s32>(offsetof(StorePort, not_queued)), rcx}, 0);
                                     s.push_back(e.jcc(Cond::Ne));
                                     const Mem at{rdx, static_cast<s32>(offsetof(QueueTail, at))};
                                     auto claim = [&](s32 bytes) {
                                         e.mov(rdx, Mem{rdx, static_cast<s32>(offsetof(StorePort, tail))});
                                         e.mov(rcx, at);
                                         e.alu_imm(Alu::Add, rcx, bytes);
                                         e.alu(Alu::Cmp, rcx, Mem{rdx, static_cast<s32>(offsetof(QueueTail, end))});
                                         s.push_back(e.jcc(Cond::Ae));
                                         e.mov(at, rcx);
                                     };
                                     e.cmp8_imm(Mem{rdx, static_cast<s32>(offsetof(StorePort, bare))}, 0);
                                     const std::size_t bare = e.jcc(Cond::Ne);
                                     e.alu(Alu::Add, rax, Mem{rdx, static_cast<s32>(size == 8 ? offsetof(StorePort, header8) : offsetof(StorePort, header4))}, false);
                                     claim(4 + static_cast<s32>(size));
                                     e.mov(Mem{rcx, -4 - static_cast<s32>(size)}, rax, false);
                                     const std::size_t value = e.jmp();
                                     e.bind(bare);
                                     claim(static_cast<s32>(size));
                                     e.bind(value);
                                     // (Not read() and the like: they go by what is loaded now.)
                                     if (!fp && rt == 0) e.mov_imm32(rax, 0);
                                     else if (!fp && cached(rt)) e.mov(rax, host_of[rt]);
                                     else if (!fp) e.mov(rax, gpr_at(rt), size == 8);
                                     else if (port->fp_reg >= 0) e.movq_from_xmm(rax, kFpCacheRegs[port->fp_reg], size == 8);
                                     else e.mov(rax, fp_mem(freg, size == 8), size == 8);
                                     e.mov(Mem{rcx, -4}, rax, false);
                                     if (size == 8) {
                                         e.shift_imm(Shift::Shr, rax, 32, true);
                                         e.mov(Mem{rcx, -8}, rax, false);
                                     }
                                     e.alu_imm(Alu::Add, m_change_epoch, 1);  // touch()
                                     if (unset >= 0) e.mov_store_imm(Mem{kCpu, offset_of(this, &jit_pages_[static_cast<std::size_t>(unset)].page)}, JitPage::kNone);
                                 },
                                 0});
        };
        auto end_port_way = [&] {
            if (port) alt_paths[port->path].join = e.size();
            return true;
        };
        // Operands are loaded before the paths split, so both agree.
        // In a group whose page is known: at the host address of its first.
        if (bool store; access_size(w, store) && rs != 0) {
            const s32 off = static_cast<s16>(w & 0xFFFF), n = static_cast<s32>(size);
            for (std::size_t k = 0; k < kJitGroups; ++k) {
                const Known::Group& g = known.groups[k];
                const s32 at = off + g.moved;
                if (g.base != rs || (is_store && !g.store) || at < g.lo || at + n > g.hi || size > g.align ||
                    ((at - g.first) & (n - 1)) != 0)
                    continue;
                if (is_store && !fp) ensure(rt);
                if (is_store) {
                    e.mov(rcx, group_mem(k));
                    if (at != g.first) e.alu_imm(Alu::Add, rcx, at - g.first);
                    return finish_store(w, size, fp, freg);
                }
                e.mov(rax, group_mem(k));
                return finish_load(w, size, fp, freg, Mem{rax, at - g.first});
            }
        }
        ensure(rs);
        if (((is_store || merge) && !fp) || indexed) ensure(rt);
        const s32 table = is_store ? kTableBytes : 0;
        if (indexed) read(rax, rs), alu_g(Alu::Add, rax, rt);
        else add_imm(rax, rs, static_cast<s16>(w & 0xFFFF), addr64);
        if (!addr64) e.movsxd(rax, rax);
        // The first of a group.
        if (const Known::Group g = plan_group(blk, i); g.base) {
            const std::size_t k = known.next_group++ % kJitGroups;
            GroupFail failed;
            failed.i = i, failed.dirty = dirty, failed.k = cur_k;
            if (size > 1) {
                e.test_imm(rax, size - 1);
                slow.push_back(e.jcc(Cond::Ne));
            }
            if (g.align > size) {
                e.test_imm(rax, g.align - 1);
                failed.sites.push_back(e.jcc(Cond::Ne));
            }
            group_lookup(g, k, slow, failed.sites);
            group_fails.push_back(std::move(failed));
            known.groups[k] = g;
            if (is_store) return finish_store(w, size, fp, freg);
            return finish_load(w, size, fp, freg, Mem{rcx, 0});
        }
        // An access like those before it: their page's lookup may do.
        const bool simple = !merge && !indexed && opc != 0x30 && opc != 0x38 && rs != 0;
        const s32 offset = static_cast<s16>(w & 0xFFFF);
        Known::Page* near = nullptr;
        if (simple)
            for (Known::Page& p : known.pages)
                if (p.base == rs) near = &p;
        const bool aligned = near && near->align >= size && ((offset - near->offset) & static_cast<s32>(size - 1)) == 0;
        if (size > 1 && !merge && !aligned) {
            e.test_imm(rax, size - 1);
            slow.push_back(e.jcc(Cond::Ne));
        }
        auto page_mem = [&](const Known::Page* p) {
            const std::size_t k = static_cast<std::size_t>(p - known.pages.data());
            return std::pair<Mem, Mem>{Mem{kCpu, offset_of(this, &jit_pages_[k].page)}, Mem{kCpu, offset_of(this, &jit_pages_[k].to_host)}};
        };
        if (near && (near->store || !is_store)) {
            const auto [m_page, m_to_host] = page_mem(near);
            e.mov(rcx, rax);
            e.alu_imm(Alu::And, rcx, -0x1000);
            e.alu(Alu::Cmp, rcx, m_page);
            // Another page after all: the whole lookup, out of line, which
            // leaves the host address in rax too.
            alt_paths.push_back({{e.jcc(Cond::Ne)},
                                 [this, &e, table, is_store, port, m_asid_tag](std::vector<std::size_t>& s) {
                                     e.mov(rcx, rax);
                                     e.mov32(rdx, rax);
                                     e.shift_imm(Shift::Shr, rcx, 12, true);
                                     e.shift_imm(Shift::Shr, rdx, 7, false);
                                     e.alu(Alu::Or, rcx, m_asid_tag);
                                     e.alu_imm(Alu::And, rdx, (kFastEntries - 1) << 5, false);
                                     auto entry = [&](std::size_t field) { return Mem{kTlb, table + static_cast<s32>(field), rdx}; };
                                     e.alu(Alu::Cmp, rcx, entry(offsetof(FastEntry, tag)));
                                     (port ? port->from : s).push_back(e.jcc(Cond::Ne));
                                     if (!is_store) {
                                         e.alu(Alu::Add, rax, entry(offsetof(FastEntry, to_host)));
                                         return;
                                     }
                                     e.alu_imm(Alu::And, rax, 0xFFF, false);
                                     e.mov(rcx, entry(offsetof(FastEntry, host)));
                                     e.mov(rdx, entry(offsetof(FastEntry, code)));
                                     e.cmp8_imm(Mem{rdx, 0}, 0);
                                     s.push_back(e.jcc(Cond::Ne));
                                     e.alu(Alu::Add, rax, rcx);
                                 },
                                 0});
            e.alu(Alu::Add, rax, m_to_host);
            alt_paths.back().join = e.size();
            if (!aligned && size > near->align) near->align = size, near->offset = offset;
            if (is_store) {
                port_way();
                e.mov(rcx, rax);
                finish_store(w, size, fp, freg);
                return end_port_way();
            }
            return finish_load(w, size, fp, freg, Mem{rax, 0});
        }
        // A lookup worth keeping?
        Known::Page* keep = nullptr;
        if (simple && page_wanted(blk, i, rs, is_store)) {
            keep = near ? near : &known.pages[known.next_page++ % kJitPages];
            if (!near || !aligned) *keep = Known::Page{rs, is_store, size, offset};
            keep->store = is_store;
        }
        e.mov(rcx, rax);
        e.mov32(rdx, rax);
        e.shift_imm(Shift::Shr, rcx, 12, true);  // tag
        e.shift_imm(Shift::Shr, rdx, 7, false);
        e.alu(Alu::Or, rcx, m_asid_tag);
        static_assert(sizeof(FastEntry) == 1 << 5);
        e.alu_imm(Alu::And, rdx, (kFastEntries - 1) << 5, false);
        auto entry = [&](std::size_t field) { return Mem{kTlb, table + static_cast<s32>(field), rdx}; };
        e.alu(Alu::Cmp, rcx, entry(offsetof(FastEntry, tag)));
        (port ? port->from : slow).push_back(e.jcc(Cond::Ne));
        if (port) port->unset = keep;
        port_way();
        if (keep) {
            const auto [m_page, m_to_host] = page_mem(keep);
            const Reg h = is_store ? rcx : rdx;
            if (is_store) {
                e.mov(rcx, entry(offsetof(FastEntry, host)));
                e.mov(rdx, entry(offsetof(FastEntry, code)));
                e.cmp8_imm(Mem{rdx, 0}, 0);
                slow.push_back(e.jcc(Cond::Ne));
                e.mov(rdx, rax);
                e.alu_imm(Alu::And, rdx, -0x1000);
                e.mov(m_page, rdx);
                e.alu(Alu::Sub, rcx, rdx);
            } else {
                e.mov(rdx, entry(offsetof(FastEntry, to_host)));
                e.mov(rcx, rax);
                e.alu_imm(Alu::And, rcx, -0x1000);
                e.mov(m_page, rcx);
            }
            e.mov(m_to_host, h);
            if (!is_store) return finish_load(w, size, fp, freg, Mem{rdx, 0, rax});
            e.alu(Alu::Add, rcx, rax);
            finish_store(w, size, fp, freg);
            return end_port_way();
        }
        if (!is_store && !merge && opc != 0x30) {
            e.mov(rdx, entry(offsetof(FastEntry, to_host)));
            return finish_load(w, size, fp, freg, Mem{rdx, 0, rax});
        }
        if (opc == 0x30) {  // LL: the address and the physical page, for the link
            e.mov(m_scratch, rax);
            e.mov(rcx, entry(offsetof(FastEntry, ppage)));
        }
        e.alu_imm(Alu::And, rax, 0xFFF, false);
        // Merges: rcx = the shift, 8 * the byte index (counted from the other
        // end for the right-hand forms); rax = offset of the containing unit.
        auto merge_shift = [&] {
            e.mov(rcx, rax);
            e.alu_imm(Alu::And, rcx, size - 1, false);
            if (right) e.alu_imm(Alu::Xor, rcx, size - 1, false);
            e.shift_imm(Shift::Shl, rcx, 3, false);
            e.alu_imm(Alu::And, rax, static_cast<s32>(0xFFF & ~(size - 1)), false);
        };
        if (!is_store) {
            e.mov(rdx, entry(offsetof(FastEntry, host)));
            if (opc == 0x30) {
                e.alu(Alu::Add, rcx, rax);
                e.shift_imm(Shift::Shr, rcx, 4, true);
                e.mov(Mem{kCpu, offset_of(this, &lladdr_)}, rcx, false);
                e.mov(rcx, m_scratch);
                e.mov(Mem{kCpu, offset_of(this, &llvaddr_)}, rcx);
                e.mov_store_imm8(m_llbit, 1);
            }
            if (merge) merge_shift(), e.alu(Alu::Add, rdx, rax);
            const Mem p = merge ? Mem{rdx, 0} : Mem{rdx, 0, rax};
            if (!merge) return finish_load(w, size, fp, freg, p);
            if (rt == 0) return true;  // the access still happens, for its exceptions
            if (merge) {
                const bool d = size == 8;
                e.mov(rax, p, d);
                if (d) e.bswap64(rax);
                else e.bswap32(rax);
                if (!right) {  // (m << sh) | (rt & ((1 << sh) - 1))
                    e.shift_cl(Shift::Shl, rax, d);
                    e.mov_imm32(rdx, 1);
                    e.shift_cl(Shift::Shl, rdx, true);
                    e.alu_imm(Alu::Sub, rdx, 1);
                    alu_g(Alu::And, rdx, rt, d);
                    e.alu(Alu::Or, rax, rdx, d);
                    if (!d) e.movsxd(rax, rax);
                } else if (d) {  // (m >> sh) | (rt & ~(~0 >> sh))
                    e.shift_cl(Shift::Shr, rax, true);
                    e.mov_imm64(rdx, ~u64{0});
                    e.shift_cl(Shift::Shr, rdx, true);
                    e.not_(rdx);
                    alu_g(Alu::And, rdx, rt);
                    e.alu(Alu::Or, rax, rdx);
                } else {  // LWR: the word merged; a full word sign-extends, a part keeps bits 63:32
                    e.shift_cl(Shift::Shr, rax, false);
                    e.mov_imm32(rdx, 0xFFFFFFFFu);
                    e.shift_cl(Shift::Shr, rdx, false);
                    e.alu_imm(Alu::Xor, rdx, -1, false);
                    alu_g(Alu::And, rdx, rt, false);
                    e.alu(Alu::Or, rax, rdx, false);
                    e.test(rcx, rcx);
                    const std::size_t part = e.jcc(Cond::Ne);
                    e.movsxd(rax, rax);
                    const std::size_t done = e.jmp();
                    e.bind(part);
                    read(rdx, rt);
                    e.shift_imm(Shift::Shr, rdx, 32, true);
                    e.shift_imm(Shift::Shl, rdx, 32, true);
                    e.alu(Alu::Or, rax, rdx);
                    e.bind(done);
                }
                write(rt, rax);
                return true;
            }
        }
        e.mov(rcx, entry(offsetof(FastEntry, host)));
        e.mov(rdx, entry(offsetof(FastEntry, code)));
        e.cmp8_imm(Mem{rdx, 0}, 0);
        slow.push_back(e.jcc(Cond::Ne));  // translated code lives in this page
        if (merge) {  // merge_store(): (m & keep) | value, in memory byte order
            const bool d = size == 8;
            e.mov(rdx, rax);
            e.alu_imm(Alu::And, rdx, static_cast<s32>(0xFFF & ~(size - 1)), false);
            e.alu(Alu::Add, rdx, rcx);
            e.mov(m_scratch, rdx);  // the containing unit
            e.mov(rcx, rax);
            e.alu_imm(Alu::And, rcx, size - 1, false);
            if (right) e.alu_imm(Alu::Xor, rcx, size - 1, false);
            e.shift_imm(Shift::Shl, rcx, 3, false);
            // Left forms: value rt >> sh, keep ~(~0 >> sh); right forms:
            // value rt << sh, keep ~(~0 << sh).
            const Shift dir = right ? Shift::Shl : Shift::Shr;
            read(rax, rt, d);
            e.shift_cl(dir, rax, d);
            if (d) e.mov_imm64(rdx, ~u64{0});
            else e.mov_imm32(rdx, 0xFFFFFFFFu);
            e.shift_cl(dir, rdx, d);
            e.alu_imm(Alu::Xor, rdx, -1, d);
            e.mov(rcx, m_scratch);
            if (d) e.bswap64(rax), e.bswap64(rdx);
            else e.bswap32(rax), e.bswap32(rdx);
            e.alu(Alu::And, rdx, Mem{rcx, 0}, d);
            e.alu(Alu::Or, rax, rdx, d);
            e.mov(Mem{rcx, 0}, rax, d);
            e.alu_imm(Alu::Add, m_change_epoch, 1);  // touch()
            return true;
        }
        e.alu(Alu::Add, rcx, rax);  // the host address
        finish_store(w, size, fp, freg);
        return end_port_way();
    };

    // Register operations, inline; others of the kind call their handler
    // (they observe nothing, so they need no bookkeeping).
    auto emit_plain = [&](const Op& op) {
        const u32 w = op.inst;
        // Inline register operations; dest 0 was decoded to a no-op.
        const unsigned rs = f_rs(w), rt = f_rt(w), rd = f_rd(w), sa = f_sa(w);
        const s32 simm = static_cast<s16>(w & 0xFFFF);
        const s32 zimm = static_cast<s32>(w & 0xFFFF);
        const unsigned opc = w >> 26, funct = w & 63;
        auto alu32_store = [&](unsigned dest) { sext32_to(dest); };
        // A 64-bit operation of a and b into dest, straight in dest's cache
        // register where it has one (b is a register, or an immediate when
        // b_reg is false).
        auto alu64 = [&](Alu aop, unsigned d, unsigned a, unsigned b_g, bool b_reg, s32 imm, bool commutes) {
            if (!cached(d)) {
                read(rax, a);
                if (b_reg) alu_g(aop, rax, b_g);
                else e.alu_imm(aop, rax, imm);
                return write(d, rax), rax;
            }
            const Reg h = host_of[d];
            if (b_reg && commutes && b_g == d && a != d) std::swap(a, b_g);
            if (a != d) {
                if (b_reg && b_g == d) {  // d = a op d, not commutative
                    read(rax, a);
                    alu_g(aop, rax, b_g);
                    e.mov(h, rax);
                } else {
                    read(h, a);
                    if (b_reg) alu_g(aop, h, b_g);
                    else e.alu_imm(aop, h, imm);
                }
            } else {
                ensure(d);
                if (b_reg) alu_g(aop, h, b_g);
                else e.alu_imm(aop, h, imm);
            }
            loaded |= u64{1} << d;
            dirty |= u64{1} << d;
            return h;
        };
        auto set_flag = [&](Cond c, unsigned dest) {
            e.setcc(c, rax);  // (eax is zero)
            write(dest, rax);
        };
        // MTHI, MTLO, MULT(U) and DIV(U) write HI/LO rather than rd.
        const bool is_mult = opc == 0x00 && (funct == 0x11 || funct == 0x13 || (funct >= 0x18 && funct <= 0x1B));
        const unsigned dest = opc == 0x00 ? rd : rt;
        bool done = true;
        if (dest == 0 && !is_mult) {  // writes r0: decoded as a no-op
        } else if (opc == 0x00) {
            switch (funct) {
                case 0x00:  // SLL
                case 0x02:  // SRL
                case 0x03:  // SRA
                    read(rax, rt, false);
                    e.shift_imm(funct == 0x00 ? Shift::Shl : funct == 0x02 ? Shift::Shr : Shift::Sar, rax,
                                static_cast<u8>(sa), false);
                    alu32_store(rd);
                    break;
                case 0x04:  // SLLV
                case 0x06:  // SRLV
                case 0x07:  // SRAV (x86 masks 32-bit shift counts to 5 bits, as MIPS does)
                    read(rcx, rs, false);
                    read(rax, rt, false);
                    e.shift_cl(funct == 0x04 ? Shift::Shl : funct == 0x06 ? Shift::Shr : Shift::Sar, rax, false);
                    alu32_store(rd);
                    break;
                case 0x10: e.mov(rax, m_hi), write(rd, rax); break;  // MFHI
                case 0x12: e.mov(rax, m_lo), write(rd, rax); break;  // MFLO
                case 0x11:                                           // MTHI
                case 0x13:                                           // MTLO
                    read(rax, rs);
                    e.mov(funct == 0x11 ? m_hi : m_lo, rax);
                    break;
                case 0x1A:  // DIV
                case 0x1B: {  // DIVU: a zero divisor (and DIV's one overflow) through the handler
                    std::vector<std::size_t> rare;
                    ensure(rs), ensure(rt);
                    read(rcx, rt, false);
                    e.test(rcx, rcx);
                    rare.push_back(e.jcc(Cond::E));
                    read(rax, rs, false);
                    if (funct == 0x1A) {
                        e.alu_imm(Alu::Cmp, rcx, -1, false);
                        const std::size_t ok = e.jcc(Cond::Ne);
                        e.alu_imm(Alu::Cmp, rax, static_cast<s32>(0x80000000u), false);
                        rare.push_back(e.jcc(Cond::E));
                        e.bind(ok);
                        e.cdq(false);
                        e.idiv(rcx, false);
                    } else {
                        e.alu(Alu::Xor, rdx, rdx, false);
                        e.div(rcx, false);
                    }
                    e.movsxd(rax, rax);
                    e.mov(m_lo, rax);
                    e.movsxd(rdx, rdx);
                    e.mov(m_hi, rdx);
                    const std::size_t to_end = e.jmp();
                    for (std::size_t site : rare) e.bind(site);
                    flush(dirty);
                    call_handler(op);
                    restore(loaded);
                    e.bind(to_end);
                    break;
                }
                case 0x18:                                           // MULT
                    movsxd_g(rax, rs);
                    movsxd_g(rcx, rt);
                    e.imul(rax, rcx);
                    e.movsxd(rcx, rax);
                    e.mov(m_lo, rcx);
                    e.shift_imm(Shift::Sar, rax, 32, true);
                    e.mov(m_hi, rax);
                    break;
                case 0x19:  // MULTU
                    read(rax, rs, false);
                    read(rcx, rt, false);
                    e.imul(rax, rcx);
                    e.movsxd(rcx, rax);
                    e.mov(m_lo, rcx);
                    e.shift_imm(Shift::Shr, rax, 32, true);
                    e.movsxd(rax, rax);
                    e.mov(m_hi, rax);
                    break;
                case 0x21:  // ADDU
                case 0x23:  // SUBU
                    if (rt == 0 && rs) {  // a move
                        if (!cached(rd)) {
                            movsxd_g(rax, rs);
                            write(rd, rax);
                        } else {
                            movsxd_g(host_of[rd], rs);
                            set(rd, host_of[rd]);
                        }
                        break;
                    }
                    if (funct == 0x21 && rs && rt && cached(rs) && cached(rt)) {
                        ensure(rs), ensure(rt);
                        e.lea(rax, Mem{host_of[rs], 0, host_of[rt]}, false);
                        alu32_store(rd);
                        break;
                    }
                    read(rax, rs, false);
                    alu_g(funct == 0x21 ? Alu::Add : Alu::Sub, rax, rt, false);
                    alu32_store(rd);
                    break;
                case 0x24:  // AND
                case 0x25:  // OR
                case 0x26:  // XOR
                case 0x27: {  // NOR
                    if (funct == 0x25 && rt == 0) {  // a move
                        read(target(rd), rs);
                        set(rd, target(rd));
                        break;
                    }
                    const Reg r = alu64(funct == 0x24 ? Alu::And : funct == 0x26 ? Alu::Xor : Alu::Or, rd, rs, rt,
                                        true, 0, true);
                    if (funct == 0x27) {
                        if (r == rax) {  // written already: complement in memory
                            e.not_(rax);
                            write(rd, rax);
                        } else {
                            e.not_(r);
                        }
                    }
                    break;
                }
                case 0x2A:  // SLT
                case 0x2B:  // SLTU
                    e.alu(Alu::Xor, rax, rax, false);
                    compare(rs, rt);
                    set_flag(funct == 0x2A ? Cond::L : Cond::B, rd);
                    break;
                default: done = false; break;
            }
        } else {
            switch (opc) {
                case 0x09:  // ADDIU
                    if (rs == 0) {
                        write_imm(rt, simm);
                        break;
                    }
                    add_imm(rax, rs, simm, false);
                    alu32_store(rt);
                    break;
                case 0x0A:  // SLTI
                case 0x0B:  // SLTIU (the immediate is sign-extended, then compared unsigned)
                    read(rcx, rs);
                    e.alu(Alu::Xor, rax, rax, false);
                    e.alu_imm(Alu::Cmp, rcx, simm);
                    set_flag(opc == 0x0A ? Cond::L : Cond::B, rt);
                    break;
                case 0x0C:  // ANDI
                case 0x0D:  // ORI
                case 0x0E:  // XORI
                    if (opc != 0x0C && rs == 0) {
                        write_imm(rt, zimm);
                        break;
                    }
                    alu64(opc == 0x0C ? Alu::And : opc == 0x0D ? Alu::Or : Alu::Xor, rt, rs, 0, false, zimm, false);
                    break;
                case 0x0F: write_imm(rt, static_cast<s32>(static_cast<u32>(zimm) << 16)); break;  // LUI
                default: done = false; break;
            }
        }
        if (!done) {
            flush(dirty);
            call_handler(op);
            loaded = dirty = 0;
        }
    };

    // The block of the region being emitted.
    const Block* cur = &b;
    struct Exit {
        std::size_t site;
        u32 completed;
        u64 flush;  // cached registers to write back
        std::size_t k;  // in rb[k]
        bool relink = false;  // control went elsewhere, with nothing to check first
        bool either = false;  // that if CF is set
    };
    std::vector<Exit> exits;
    auto exit_if = [&](Cond c, u32 completed, u64 mask) { exits.push_back({e.jcc(c), completed, mask, cur_k}); };
    // Leave when run_block() would after ops[i]: a device or CP0 access, the
    // block's memory written, a confirmed idle loop, or control leaving the
    // straight line (an exception, or a taken branch after its delay slot).
    // It follows a handler call, whose stub has looked, and memory holds
    // every guest register.
    auto exit_checks = [&](u32 i) {
        exit_if(Cond::Ne, i + 1, 0);
        exits.back().either = true;
    };
    // The same after the handler of a delay slot that ends its block. The
    // branch has chosen where to go on: a way there written for one target
    // needs that one (`to`, a pc delta), anything else means an exception.
    // The block's end takes any pc, an exception vector too, in this mode.
    auto slot_exit_checks = [&](u32 completed, std::optional<s64> to) {
        exit_if(Cond::Ne, completed, 0);
        if (to) {
            pc_plus(rax, *to);
            e.alu(Alu::Cmp, rax, m_pc);
        } else {
            e.mov(rax, m_entry_mode, false);
            e.alu(Alu::Cmp, rax, m_mode, false);
        }
        exit_if(Cond::Ne, completed, 0);
        exits.back().relink = true;
    };
    // The delay slot ran without bookkeeping: move on to the branch's choice.
    // (A branch emitted inline leaves next_delay_ clear; one run by its
    // handler sets it.)
    // It stays in rax: the block's end, which follows, stores it only if it
    // leaves translated code (see `pc_in_rax`).
    auto leave_delay_slot = [&](bool by_handler) {
        e.mov(rax, m_npc);
        if (by_handler) e.mov_store_imm8(m_next_delay, 0);
    };

    // Guest RAM need not be page-aligned in host memory: page positions come
    // from the guest address.
    u32 page_offset = b.offset;  // of the block being emitted
    const u8* const page_host = b.host - page_offset;
    // Successor blocks this one can jump straight into: pc deltas from the
    // block's entry, within the same page.
    std::vector<s64> successors;
    auto add_successor = [&](s64 delta) {
        const s64 off = static_cast<s64>(page_offset) + delta;
        if (off >= 0 && off < 0x1000) successors.push_back(delta);
    };

    bool synced = true;  // pc and npc_ are up to date after the last op

    // Branches and jumps, inline: the same state as branch()/jump() (pc at
    // the delay slot, npc_ at the next instruction after it, next_delay_),
    // and for a taken branch backwards the idle-loop bookkeeping of
    // backward_branch(): its cheap cooldown case inline, the rest by a call.
    // A conditional branch whose delay slot is in its block:
    // the delay slot is emitted on each path, and each goes straight on to
    // its successor (see the op loop). Set by emit_branch() on the taken
    // path, which it leaves open; `not_taken` jumps to the other.
    struct Direct {
        bool active = false;
        std::size_t not_taken = 0;
        s64 taken = 0;  // the target's pc delta
        bool likely = false;
        u32 i = 0;      // the branch
        u64 loaded = 0, dirty = 0;
    } direct;
    // The region block a pc delta from the current block's entry leads to,
    // or rb.size().
    auto member = [&](s64 delta) {
        for (std::size_t j = 0; j < rb.size(); ++j)
            if (static_cast<s64>(rb[j]->offset) == static_cast<s64>(page_offset) + delta) return j;
        return rb.size();
    };
    auto emit_branch = [&](const Op& op, u32 i) -> bool {
        const u32 w = op.inst;
        const unsigned opc = w >> 26, rs = f_rs(w), rt = f_rt(w);
        const s64 simm = static_cast<s16>(w & 0xFFFF);
        enum Kind { kCompare, kSign, kFpCond, kJump, kJumpReg } kind;
        Cond not_taken = Cond::E;
        bool likely = false;
        switch (opc) {
            case 0x04: case 0x14: kind = kCompare, not_taken = Cond::Ne; break;  // BEQ(L)
            case 0x05: case 0x15: kind = kCompare, not_taken = Cond::E; break;   // BNE(L)
            case 0x06: case 0x16: kind = kSign, not_taken = Cond::G; break;      // BLEZ(L)
            case 0x07: case 0x17: kind = kSign, not_taken = Cond::Le; break;     // BGTZ(L)
            case 0x01:
                switch (rt) {
                    case 0x00: case 0x02: kind = kSign, not_taken = Cond::Ge; break;  // BLTZ(L)
                    case 0x01: case 0x03: kind = kSign, not_taken = Cond::L; break;   // BGEZ(L)
                    case 0x10: case 0x12: kind = kSign, not_taken = Cond::Ge; break;  // BLTZAL(L)
                    case 0x11: case 0x13: kind = kSign, not_taken = Cond::L; break;   // BGEZAL(L)
                    default: return false;
                }
                likely = (rt & 2) != 0;
                break;
            case 0x11:  // BC1F, BC1T, BC1FL, BC1TL
                if (rs != 0x08 || ((rt >> 2) != 0 && !mips4_)) return false;  // condition codes 1-7: R5000
                kind = kFpCond, not_taken = (rt & 1) ? Cond::E : Cond::Ne, likely = (rt & 2) != 0;
                break;
            case 0x02: case 0x03: kind = kJump; break;  // J, JAL
            case 0x00:
                if ((w & 63) != 0x08 && (w & 63) != 0x09) return false;
                kind = kJumpReg;  // JR, JALR
                break;
            default: return false;
        }
        if (opc >= 0x14 && opc <= 0x17) likely = true;

        if (kind == kFpCond) {  // the FPU unusable (or MIPS IV for codes 1-7): leave, for the handler
            std::vector<std::size_t> leave;
            if (rt >> 2) need_mips4(leave);
            e.test8_imm(Mem{kCpu, offset_of(this, &status_) + 3}, static_cast<u8>(sr::CU1 >> 24));
            const std::size_t usable = e.jcc(Cond::Ne);
            for (std::size_t site : leave) e.bind(site);
            pc_plus(rax, 4 * i);
            e.mov(m_pc, rax);
            set_time(i);
            exits.push_back({e.jmp(), i, dirty, cur_k});
            e.bind(usable);
            e.alu_imm(Alu::Add, Mem{kCpu, offset_of(this, &change_epoch_)}, 1);  // touch()
        }
        // With its delay slot in the block, the branch leaves pc and
        // next_delay_ alone: nothing reads them before the delay slot is
        // done, except the loop bookkeeping below, which sets them itself.
        // Only npc_ (where the delay slot goes on to) is needed.
        const bool slot_here = i + 2 == cur->count;
        if (!slot_here) {
            pc_plus(rax, 4 * i + 4);
            e.mov(m_pc, rax);
        }
        std::size_t to_not_taken = 0;
        if (kind == kFpCond) {
            const auto [m, mask] = fcc_byte(rt >> 2);  // the condition: FCR31 bit 23, or 25-31
            e.test8_imm(m, mask);
            to_not_taken = e.jcc(not_taken);
        } else if (kind == kCompare) {
            compare(rs, rt);
            to_not_taken = e.jcc(not_taken);
        } else if (kind == kSign) {
            if (opc == 0x01 && (rt & 0x10)) {  // the link, taken or not
                read(rcx, rs);
                pc_plus(rax, 4 * i + 8);
                write(31, rax);
                e.test(rcx, rcx);
            } else {
                compare(rs, 0);
            }
            to_not_taken = e.jcc(not_taken);
        }

        // Taken: the target in rcx.
        const s64 delta = 4 * static_cast<s64>(i) + 4 + 4 * simm;
        // A delay slot that needs no handler does not look at npc_ either,
        // where both ways on are known (see Direct).
        bool npc_needed = true;
        if (to_not_taken && slot_here) {
            bool plain;
            decode(cur->ops[i + 1].inst, plain);
            npc_needed = !plain;
        }
        if (kind == kCompare || kind == kSign || kind == kFpCond) {
            if (npc_needed) pc_plus(rcx, delta);
            add_successor(delta);
        } else if (kind == kJump) {
            pc_plus(rcx, 4 * i + 4);
            e.alu_imm(Alu::And, rcx, static_cast<s32>(0xF0000000u));
            e.alu_imm(Alu::Or, rcx, static_cast<s32>((w & 0x03FFFFFF) << 2));
            add_successor(static_cast<s64>((w << 2) & 0xFFF) - static_cast<s64>(page_offset));  // if in this page
            if (opc == 0x03) {
                pc_plus(rax, 4 * i + 8);
                write(31, rax);
            }
        } else {
            read(rcx, rs);
            const unsigned rd = f_rd(w);
            if ((w & 63) == 0x09 && rd != 0) {
                pc_plus(rax, 4 * i + 8);
                write(rd, rax);
            }
            std::vector<u32> seen;  // where it went while interpreted
            jr_targets(*cur, seen);
            for (u32 off : seen) add_successor(static_cast<s64>(off) - static_cast<s64>(page_offset));
        }
        if (npc_needed) e.mov(m_npc, rcx);
        if (!slot_here) e.mov_store_imm8(m_next_delay, 1);
        const bool maybe_backward = ((kind == kCompare || kind == kSign || kind == kFpCond) && simm < 0) || opc == 0x02;
        if (maybe_backward) {
            const unsigned idx = ((page_offset + 4 * i) >> 2) & ((1u << kLoopTableBits) - 1);
            const Mem m_loop_pc{kCpu, offset_of(this, &loops_[idx].branch_pc)};
            const Mem m_cooldown{kCpu, offset_of(this, &loops_[idx].cooldown)};
            std::vector<std::size_t> done;
            pc_plus(rax, 4 * i);  // cur_pc_
            if (opc == 0x02) {
                e.alu(Alu::Cmp, rcx, rax);
                done.push_back(e.jcc(Cond::A));  // forwards
            }
            e.alu(Alu::Cmp, rax, m_loop_pc);
            const std::size_t visit1 = e.jcc(Cond::Ne);
            e.mov(rdx, m_cooldown, false);
            e.test(rdx, rdx);
            const std::size_t visit2 = e.jcc(Cond::E);
            e.alu_imm(Alu::Sub, rdx, 1, false);
            e.mov(m_cooldown, rdx, false);
            done.push_back(e.jmp());
            e.bind(visit1);
            e.bind(visit2);
            e.mov(m_cur_pc, rax);
            if (!npc_needed) {
                pc_plus(rcx, delta);
                e.mov(m_npc, rcx);
            }
            if (slot_here) {  // as run_block() would leave them, should this be an idle loop
                e.alu_imm(Alu::Add, rax, 4);
                e.mov(m_pc, rax);
                e.mov_store_imm8(m_next_delay, 1);
            }
            set_time(i + 1);
            flush(dirty);  // the loop bookkeeping compares registers
            e.mov(kArg1, rcx);  // the target (before rcx may become the first argument)
            e.lea(kArg0, m_cpu);
            e.mov_imm64(rax, reinterpret_cast<u64>(&R4000::jit_backward_branch));
            e.call(rax);
            e.movzx8(rax, m_idle_ready);
            e.test(rax, rax);
            exit_if(Cond::Ne, i + 1, 0);
            if (slot_here) e.mov_store_imm8(m_next_delay, 0);
            restore(loaded);
            for (std::size_t site : done) e.bind(site);
        }

        if (to_not_taken && slot_here) {
            direct = {true, to_not_taken, delta, likely, i, loaded, dirty};
            return true;
        }
        if (to_not_taken) {
            const std::size_t to_done = e.jmp();
            e.bind(to_not_taken);
            if (likely) {  // no delay slot in the block: leave, as run_block() does
                pc_plus(rax, 4 * i + 8);
                e.mov(m_pc, rax);
                e.alu_imm(Alu::Add, rax, 4);
                e.mov(m_npc, rax);
                set_time(i + 1);
                exits.push_back({e.jmp(), i + 1, dirty, cur_k});
            } else {
                pc_plus(rax, 4 * i + 8);
                e.mov(m_npc, rax);
                if (!slot_here) e.mov_store_imm8(m_next_delay, 1);
            }
            e.bind(to_done);
        }
        return true;
    };
    // On to the block at m_pc in whatever mode, with the budget in rdx, or
    // to the site returned if there is no translation to enter.
    auto emit_relink = [&] {
        e.mov(rax, m_pc);
        const std::size_t back = e.lea_rip(r11);
        e.jmp_abs(jit_relink_stub_, base);
        return back;
    };
    // The bookkeeping of run_block(), then the handler, for ops[i]; `mask`:
    // the cached registers to write back first.
    auto emit_handler = [&](u32 i, bool delay_slot, const Op& op, u64 mask) {
        flush(mask);
        e.mov_imm32(rax, 4 * i);
        e.mov_imm64(kArg1, reinterpret_cast<u64>(jit_op(b, op)));
        e.call_abs(jit_handler_stub_[delay_slot], base);
        // The last op is checked by the block's end. (A branch continues
        // into its delay slot; a branch-likely not taken does not.)
        if (i + 1 < cur->count) exit_checks(i);
    };
    // An inline operation's way to its handler, emitted after the block.
    struct Cold {
        std::vector<std::size_t> slow;
        u32 i = 0;
        bool delay_slot = false;
        const Op* op = nullptr;
        u64 dirty_before = 0, loaded_after = 0;
        std::size_t resume = 0;
        std::size_t k = 0;  // in rb[k]
        std::optional<s64> to;  // a delay slot on the way to this pc delta only
        std::vector<AltPath> alts;
        bool fpu = false, trap_off = false, kernel = false;  // checked by this operation for those after it
        unsigned pages = 0;                  // bit per jit_pages_[] entry those after it may use
        std::array<Known::Group, kJitGroups> groups{};  // likewise
        std::vector<std::pair<unsigned, bool>> ordinary;  // FPU registers (and whether as doubles) those after it take unchecked
    };
    std::vector<Cold> colds;
    // Each block of the region in turn: its code, then the way out of it,
    // to another block of the region or the code that links or returns.
    std::vector<std::size_t> label(rb.size(), 0);
    std::vector<std::vector<std::size_t>> to_label(rb.size()), to_tail(rb.size());
    std::vector<std::function<void()>> block_ends;  // the parts that seldom run, emitted after the region
    for (std::size_t k = 0; k < rb.size(); ++k) {
        cur = rb[k], cur_k = k, page_offset = cur->offset;
        const Block& blk = *cur;
        label[k] = k == 0 ? body : e.size();
        for (std::size_t site : to_label[k]) e.bind(site);
        if (k > 0) loaded = alloc, dirty = written;  // as every way in leaves them
        known = Known{};
        successors.clear();
        synced = true;
        bool last_handler = false;  // the last op ran its handler in the straight line
        // Ways to the block's end with every register written back and pc
        // and npc_ in memory, and ways to finish (as to_finish below).
        std::vector<std::size_t> to_common;
        bool all_linked = false;  // every way out has its own link: nothing gets to the block's end
        // Ways on to a block that no longer fits in the budget (or, outside
        // the region, has no translation):
        // seldom taken, so with the block's end, out of the straight line.
        struct ShortBudget {
            std::vector<std::size_t> sites;
            s64 delta;     // where to go on
            u32 executed;  // of this block
            u64 dirty;
        };
        std::vector<ShortBudget> short_budgets;
        bool branch_by_handler = false;  // the last branch ran its handler
        // At the block's end: where to go on is in rax, and pc and npc_ are
        // still to be stored.
        bool pc_in_rax = false;
        // A non-branch op: plain, inline (with its way to the handler out of
        // line) or by its handler. After a delay slot, move on to the
        // branch's choice, or to `to`, the pc delta of the only target this
        // way has. Returns whether its handler ran inline.
        auto emit_op = [&](u32 i, bool delay_slot, std::optional<s64> to) {
            const bool leave = !to;
            const Op& op = blk.ops[i];
            const u32 w = op.inst;
            bool plain;
            decode(w, plain);
            if (plain) {
                emit_plain(op);
                note_writes(w);
                if (delay_slot && leave) leave_delay_slot(branch_by_handler), pc_in_rax = true;
                synced = delay_slot;
                return false;
            }
            // The inline form first, if there is one; its way to the handler
            // is placed after the region's code, out of the straight line.
            Cold cold;
            cold.dirty_before = dirty;
            const Known before = known;
            alt_paths.clear();
            fp_result.reset();
            const bool fast = emit_alu(w, cold.slow) || emit_fpu(w, cold.slow) || emit_cop0(w, cold.slow) ||
                              emit_memory(w, blk, i, cold.slow);
            cold.alts = std::move(alt_paths);
            if (fast) {
                if (delay_slot && leave) leave_delay_slot(branch_by_handler), pc_in_rax = true;
                cold.i = i, cold.delay_slot = delay_slot, cold.op = &op, cold.loaded_after = loaded, cold.k = k, cold.to = to;
                cold.resume = e.size();
                note_writes(w);
                for (unsigned p = 0; p < kJitPages; ++p) cold.pages |= known.pages[p].base ? 1u << p : 0;
                cold.fpu = known.fpu && !before.fpu, cold.trap_off = known.trap_off && !before.trap_off;
                cold.kernel = known.kernel && !before.kernel;
                cold.groups = known.groups;
                jit_fp_uses(w, [&](unsigned n, bool dbl, bool written_to) {  // a register written may overlap a double, or two singles
                    if (!written_to) return;
                    known.ordinary[0] &= ~(dbl && !fr ? 3u << (n & ~1u) : 1u << n);
                    known.ordinary[1] &= ~((fr ? 1u : 3u) << (fr ? n : n & ~1u));
                });
                if (fp_result) known.ordinary[fp_result->second] |= 1u << fp_result->first;
                jit_fp_uses(w, [&](unsigned n, bool dbl, bool written_to) {
                    if (((known.ordinary[dbl] >> n) & 1) && (written_to || !((before.ordinary[dbl] >> n) & 1)))
                        cold.ordinary.push_back({n, dbl});
                });
                colds.push_back(std::move(cold));
                synced = delay_slot;
                return false;
            }
            emit_handler(i, delay_slot, op, dirty);
            loaded = dirty = 0;
            known = Known{};
            synced = true;
            return true;
        };
        // Into the translation of the block at `host`, in this page, with the
        // pc in rax and the budget in rdx; returns the jump taken if there is
        // none.
        auto link_to = [&](const u8* host) {
            e.mov_imm64(rcx, reinterpret_cast<u64>(host));
            e.mov_imm64(rsi, reinterpret_cast<u64>(&jit_links_[addr64][block_index(host)]));
            e.alu(Alu::Cmp, rcx, Mem{rsi, link_key});
            const std::size_t none = e.jcc(Cond::Ne);
            e.jmp(Mem{rsi, link_entry});
            return none;
        };
        // After a direct path's delay slot: on to the block `delta` leads to,
        // `executed` instructions of this one having run. A handler that
        // ran (and may have raised an exception) leaves the choice to the
        // block's end.
        auto link_direct = [&](s64 delta, u32 executed, bool handler_ran) {
            if (handler_ran) {
                if (executed != blk.count) e.alu_imm(Alu::Add, kTime, static_cast<s32>(blk.count - executed));
                to_common.push_back(e.jmp());
                return;
            }
            const std::size_t to = member(delta);
            e.mov(rdx, kTime);
            e.alu_imm(Alu::Sub, rdx, static_cast<s32>(executed));  // the next block's budget
            if (to == rb.size()) {
                flush(dirty);
                pc_plus(rax, delta);
                std::vector<std::size_t> sites{e.lea_rip(r11)};
                const s64 off = static_cast<s64>(page_offset) + delta;
                if (off >= 0 && off < 0x1000) sites.push_back(link_to(page_host + off));
                else e.jmp_abs(jit_lookup_stub_[addr64], base);
                short_budgets.push_back({std::move(sites), delta, executed, 0});
                return;
            }
            e.alu_imm(Alu::Cmp, rdx, static_cast<s32>(rb[to]->count));
            const std::size_t short_budget = e.jcc(Cond::L);
            restore(alloc & ~loaded);
            e.mov(kTime, rdx);
            if (delta) e.alu_imm(Alu::Add, kPc, static_cast<s32>(delta));
            if (to <= k) e.jmp_to(label[to]);
            else to_label[to].push_back(e.jmp());
            short_budgets.push_back({{short_budget}, delta, executed, dirty});
        };
        for (u32 i = 0; i < blk.count; ++i) {
            const Op& op = blk.ops[i];
            const bool delay_slot = i > 0 && is_branch_word(blk.ops[i - 1].inst);
            last_handler = false;
            if (direct.active) {
                // The delay slot on each path, then straight on.
                direct.active = false;
                const Known at_branch = known;
                const u64 fall = 4 * static_cast<u64>(blk.count);
                last_handler = emit_op(i, true, direct.taken);
                link_direct(direct.taken, blk.count, last_handler);
                e.bind(direct.not_taken);
                loaded = direct.loaded, dirty = direct.dirty;
                known = at_branch;
                if (direct.likely) {
                    link_direct(static_cast<s64>(fall), blk.count - 1, false);
                } else {
                    bool plain;
                    decode(op.inst, plain);
                    if (!plain) {  // its handler goes on to npc_
                        pc_plus(rax, static_cast<s64>(fall));
                        e.mov(m_npc, rax);
                    }
                    last_handler = emit_op(i, true, static_cast<s64>(fall));
                    link_direct(static_cast<s64>(fall), blk.count, last_handler);
                }
                for (std::size_t site : to_common) e.bind(site);
                all_linked = to_common.empty();
                loaded = dirty = 0;
                last_handler = true;  // the flags may need a look
                synced = true;
                break;
            }
            if (!delay_slot && is_branch_word(op.inst) && emit_branch(op, i)) {
                synced = true;
                branch_by_handler = false;
                known.touched = false;  // a loop's visit may lie between
                note_writes(op.inst);
                continue;
            }
            // A branch run by its handler sets next_delay_, which its delay
            // slot then clears; one emitted inline leaves it clear.
            if (!delay_slot) branch_by_handler = is_branch_word(op.inst);
            last_handler = emit_op(i, delay_slot, std::nullopt);
        }
        if (!synced) {  // plain operations or inline accesses ran last: straight on
            link_direct(4 * static_cast<s64>(blk.count), blk.count, false);
            all_linked = true;
            dirty = 0;
        }
        if (!is_branch_word(blk.ops[blk.count - 1].inst)) add_successor(4 * static_cast<s64>(blk.count));
        std::sort(successors.begin(), successors.end());
        successors.erase(std::unique(successors.begin(), successors.end()), successors.end());

        // Block linking: run the next block's code straight away when
        // run_block() would run it next with nothing checked in between. The
        // block must fit in the budget (kTime: what run_block() allowed,
        // less what ran), no access may have happened that needs the checks,
        // and the mode must be unchanged. Within the region the registers
        // stay as they are and only the budget needs checking, unless a handler
        // ran last (an inline operation's handler checks after itself).
        // Elsewhere in the page the translation is known to be the same;
        // beyond, the fetch soft-TLB must map the pc as run_block() would
        // find it.
        std::vector<std::size_t> to_finish_dirty, to_finish, to_relink;
        auto flag_checks = [&] {
            e.movzx8(rax, m_io);
            e.alu8(Alu::Or, rax, m_invalidated);
            e.alu8(Alu::Or, rax, m_idle_ready);
            e.alu8(Alu::Or, rax, m_next_delay);
            to_finish_dirty.push_back(e.jcc(Cond::Ne));
            e.mov(rax, m_entry_mode, false);
            e.alu(Alu::Cmp, rax, m_mode, false);
            to_relink.push_back(e.jcc(Cond::Ne));
        };
        u64 dirty_end = 0;
        std::size_t same_page = 0;
        auto emit_end = [&] {
            if (last_handler) flag_checks();
            e.mov(rdx, kTime);
            e.alu_imm(Alu::Sub, rdx, static_cast<s32>(blk.count));  // the next block's budget
            if (!pc_in_rax) e.mov(rax, m_pc);
            std::vector<s64> outside;  // successors not in the region
            for (s64 delta : successors) {
                std::size_t to = rb.size();
                for (std::size_t j = 0; j < rb.size(); ++j)
                    if (static_cast<s64>(rb[j]->offset) == static_cast<s64>(page_offset) + delta) to = j;
                if (to == rb.size() || !region_mode) {
                    outside.push_back(delta);
                    continue;
                }
                // The next block of the region: carry on with the registers held.
                pc_plus(rcx, delta);
                e.alu(Alu::Cmp, rax, rcx);
                const std::size_t other = e.jcc(Cond::Ne);
                e.alu_imm(Alu::Cmp, rdx, static_cast<s32>(rb[to]->count));
                to_finish_dirty.push_back(e.jcc(Cond::L));
                restore(alloc & ~loaded);
                e.mov(kTime, rdx);
                if (delta) e.alu_imm(Alu::Add, kPc, static_cast<s32>(delta));
                if (to <= k) e.jmp_to(label[to]);
                else to_label[to].push_back(e.jmp());
                e.bind(other);
            }
            // (With no handler last the flags are clear, as each handler's checks
            // left them, unless the block ended at a branch.)
            if (!last_handler && is_branch_word(blk.ops[blk.count - 1].inst)) {
                flag_checks();
                e.mov(rax, m_pc);
            }
            dirty_end = dirty;
            flush(dirty_end);
            // On to the shared stubs (above), which come back to to_finish
            // through r11 if they can't enter the next translation.
            to_finish.push_back(e.lea_rip(r11));
            for (s64 delta : outside) {
                pc_plus(rcx, delta);
                e.alu(Alu::Cmp, rax, rcx);
                const std::size_t next = e.jcc(Cond::Ne);
                const u8* const host = page_host + static_cast<u32>(static_cast<s64>(page_offset) + delta);
                to_finish.push_back(link_to(host));
                e.bind(next);
            }
            // A jump through a register to a place in the page with no link:
            // learn it (see jit_jr_miss()).
            const bool ends_jr = blk.count >= 2 && (blk.ops[blk.count - 2].inst >> 26) == 0 &&
                                 ((blk.ops[blk.count - 2].inst & 63) == 0x08 || (blk.ops[blk.count - 2].inst & 63) == 0x09);
            if (ends_jr) {
                e.mov(rcx, rax);
                e.alu(Alu::Xor, rcx, kPc);
                e.shift_imm(Shift::Shr, rcx, 12, true);
                same_page = e.jcc(Cond::E);
            }
            // Anywhere else (another page, or a jump through a register): look up
            // the fetch translation and the block as run_block() would.
            e.jmp_abs(jit_lookup_stub_[addr64], base);
        };
        if (!all_linked) emit_end();

        block_ends.push_back([&, k, same_page, pc_in_rax, dirty_end, to_finish_dirty = std::move(to_finish_dirty),
                              to_finish = std::move(to_finish), to_relink = std::move(to_relink),
                              short_budgets = std::move(short_budgets)]() mutable {
            const Block& ended = *rb[k];
            std::vector<std::size_t> to_finish_direct;
            for (const ShortBudget& x : short_budgets) {
                for (std::size_t site : x.sites) e.bind(site);
                pc_plus(rax, x.delta);
                e.mov(m_pc, rax);
                e.alu_imm(Alu::Add, rax, 4);
                e.mov(m_npc, rax);
                flush(x.dirty);
                if (x.executed != ended.count) e.alu_imm(Alu::Add, kTime, static_cast<s32>(ended.count - x.executed));
                to_finish_direct.push_back(e.jmp());
            }
            auto store_pc = [&] {
                e.mov(m_pc, rax);
                e.lea(rcx, Mem{rax, 4});
                e.mov(m_npc, rcx);
            };
            if (same_page) {
                e.bind(same_page);
                if (pc_in_rax) store_pc();
                e.lea(kArg0, m_cpu);
                e.mov_imm64(kArg1, reinterpret_cast<u64>(&blocks_[block_index(ended.host)]));
                e.mov_imm64(kArg2, reinterpret_cast<u64>(&blocks_[block_index(b.host)]));
                e.mov_imm64(rax, reinterpret_cast<u64>(&R4000::jit_jr_miss));
                e.call(rax);
                e.mov(rdx, kTime);
                e.alu_imm(Alu::Sub, rdx, static_cast<s32>(ended.count));
                e.mov(rax, m_pc);
                to_finish.push_back(e.lea_rip(r11));  // the call may have changed it
                e.jmp_abs(jit_lookup_stub_[addr64], base);
            }

            // In another mode: the same, with that mode's tables.
            if (!to_relink.empty()) {
                for (std::size_t site : to_relink) e.bind(site);
                flush(dirty_end);
                e.mov(rdx, kTime);
                e.alu_imm(Alu::Sub, rdx, static_cast<s32>(ended.count));
                to_finish.push_back(emit_relink());
            }

            // Completed the block.
            for (std::size_t site : to_finish_dirty) e.bind(site);
            flush(dirty_end);
            for (std::size_t site : to_finish) e.bind(site);
            if (pc_in_rax) store_pc();
            for (std::size_t site : to_finish_direct) e.bind(site);
            e.mov_imm32(rax, ended.count);
            e.call_abs(jit_time_stub_, base);
            to_tail[k].push_back(e.jmp());
        });
    }

    // What follows seldom runs and goes to the buffer's other area.
    const u8* const cold_base = jit_buf_->next(jit::ExecBuffer::kCold);
    e.split(cold_base - (base + e.size()));
    for (auto& emit_end : block_ends) emit_end();

    // Groups that did not hold, before the access that began them.
    for (const GroupFail& g : group_fails) {
        for (std::size_t site : g.sites) e.bind(site);
        flush(g.dirty);
        note_group_fail();
        pc_plus(rax, 4 * g.i);
        e.mov(m_pc, rax);
        set_time(g.i);
        exits.push_back({e.jmp(), g.i, 0, g.k});
    }
    // Inline operations that need their handler after all: it runs, then
    // the checks after it, then back to where the inline form ends.
    for (const Cold& c : colds) {
        cur = rb[c.k], cur_k = c.k, page_offset = cur->offset;
        std::vector<std::size_t> slow = c.slow;
        for (const AltPath& a : c.alts) {
            for (std::size_t site : a.from) e.bind(site);
            a.body(slow);
            e.jmp_to(a.join);
        }
        for (std::size_t site : slow) e.bind(site);
        emit_handler(c.i, c.delay_slot, *c.op, c.dirty_before);
        if (c.i + 1 == cur->count) {
            if (c.delay_slot) slot_exit_checks(c.i + 1, c.to);
            else exit_checks(c.i);
        } else {  // the operations after it rely on its checks: leave if they fail
            for (unsigned p = 0; p < kJitPages; ++p)  // translations may have gone
                if ((c.pages >> p) & 1) e.mov_store_imm(Mem{kCpu, offset_of(this, &jit_pages_[p].page)}, JitPage::kNone);
            if (c.fpu) test_usable(), exit_if(Cond::Ne, c.i + 1, 0);
            if (c.kernel) test_kernel(), exit_if(Cond::Be, c.i + 1, 0);
            if (c.trap_off) e.test8_imm(m_fcr31, 0x80), exit_if(Cond::Ne, c.i + 1, 0);
            // What the handler took or gave may be anything.
            std::vector<std::size_t> special;
            for (const auto& [n, dbl] : c.ordinary) {
                e.mov(rax, fp_mem(n, dbl), dbl);
                fp_ordinary(rax, dbl, special, true);
            }
            for (std::size_t site : special) exits.push_back({site, c.i + 1, 0, cur_k});
            // Groups: look their pages up again.
            std::vector<std::size_t> gone;
            for (std::size_t k = 0; k < kJitGroups; ++k) {
                const Known::Group& g = c.groups[k];
                if (!g.base || g.last <= c.i) continue;
                e.mov(rax, gpr_at(g.base));
                if (g.first != g.moved) e.alu_imm(Alu::Add, rax, g.first - g.moved);
                if (!addr64) e.movsxd(rax, rax);
                if (g.align > 1) {
                    e.test_imm(rax, g.align - 1);
                    gone.push_back(e.jcc(Cond::Ne));
                }
                group_lookup(g, k, gone, gone);
            }
            if (!gone.empty()) {
                const std::size_t held = e.jmp();
                for (std::size_t site : gone) e.bind(site);
                note_group_fail();
                exits.push_back({e.jmp(), c.i + 1, 0, cur_k});
                e.bind(held);
            }
        }
        restore(c.loaded_after);  // as the inline path leaves them
        if (c.delay_slot && !c.to) e.mov(rax, m_pc);  // likewise (leave_delay_slot())
        e.jmp_to(c.resume);
    }

    std::vector<std::vector<std::size_t>> to_elsewhere(rb.size()), to_either(rb.size());
    for (const Exit& x : exits) {
        e.bind(x.site);
        flush(x.flush);
        e.mov_imm32(rax, x.completed);
        (x.either ? to_either : x.relink ? to_elsewhere : to_tail)[x.k].push_back(e.jmp());
    }
    // Tell run_block() which block (its slot, and the block that belongs
    // there) and entry pc the count belongs to.
    for (std::size_t k = 0; k < rb.size(); ++k) {
        if (!to_either[k].empty()) {
            for (std::size_t site : to_either[k]) e.bind(site);
            to_tail[k].push_back(e.jcc(Cond::Ae));  // on into the next if CF
        }
        if (to_tail[k].empty() && to_elsewhere[k].empty()) continue;
        if (!to_elsewhere[k].empty() || !to_either[k].empty()) {  // on to where a handler went, or out with the count after all
            for (std::size_t site : to_elsewhere[k]) e.bind(site);
            e.mov(m_scratch, rax);
            e.mov(rdx, kTime);
            e.alu(Alu::Sub, rdx, rax);
            const std::size_t back = emit_relink();
            e.bind(back);
            e.mov(rax, m_scratch);
        }
        for (std::size_t site : to_tail[k]) e.bind(site);
        e.mov_imm64(rcx, reinterpret_cast<u64>(&blocks_[block_index(rb[k]->host)]));
        e.mov(Mem{kCpu, offset_of(this, &jit_block_)}, rcx);
        e.mov_imm64(rcx, reinterpret_cast<u64>(rb[k]->host));
        e.mov(Mem{kCpu, offset_of(this, &jit_block_host_)}, rcx);
        e.jmp_abs(jit_leave_stub_, base);
    }

    const std::size_t hot = e.split_at();
    if (jit_buf_->add(e.code() + hot, e.size() - hot, jit::ExecBuffer::kCold) != cold_base) return false;  // full
    const void* fn = jit_buf_->add(e.code(), hot);
    if (fn != base) return false;
    b.code = reinterpret_cast<JitFn>(const_cast<void*>(fn));
    b.jit_region = rb.size() > 1;
    b.region = JitRegion{};
    for (std::size_t k = 1; k < rb.size(); ++k) {
        b.region.offset[b.region.n] = static_cast<u16>(rb[k]->offset);
        b.region.count[b.region.n++] = static_cast<u8>(rb[k]->count);
    }
    b.region.hash = jit_region_hash(page_host, b.region);
    return true;
}

}  // namespace vb::mips

#elif !defined(__aarch64__)  // no back end for this host (AArch64: jit_a64.cpp)

namespace vb::mips {
bool R4000::jit_compile_supported() { return false; }
bool R4000::jit_compile(Block&) { return false; }
}  // namespace vb::mips

#endif
