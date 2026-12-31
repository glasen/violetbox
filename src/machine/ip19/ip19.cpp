// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/ip19.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "core/log.h"

namespace vb::ip19 {

namespace {

constexpr u32 kLocal = 0x18000000, kLocalSize = 0x02010000;
constexpr u32 kGraphicsPort = 0x300000;  // in it: 64 KiB
constexpr u32 kSmallWindows = 0x10000000, kSmallWindowsSize = 0x08000000;
constexpr u32 kIoAlias = 0xE0000000;  // where our bus has the I/O of 0x10000000 to 0x1FFFFFFF for uncached accesses; there is no memory
constexpr u64 kHiddenMemory = 0xFF0000000ull;  // the memory at 0x10000000 to 0x1FFFFFFF, for uncached accesses
constexpr u64 kSmallWindowsHigh = 0x400000000ull, kLargeWindows = 0x440000000ull, kLargeWindowsSize = 0x1C0000000ull;

// CPU board registers (offsets from kLocal)
enum : u32 {
    kSpnum = 0x008, kKzReset = 0x010, kSendInt = 0x100, kSysConfig = 0x200, kGraphicsTo = 0x300, kGraphicsControl = 0x308, kUartStatus = 0x400, kUartData = 0x408,
    kIp0 = 0x800, kIp1 = 0x808, kHpil = 0x820, kCel = 0x828, kCipl0 = 0x830, kGroupMask = 0x838, kIle = 0x840,
    kCipl124 = 0x850, kErToIp = 0x900, kCErToIp = 0x908, kCompare = 0xA00,
};
// Interrupt enables and the CPU lines they reach
constexpr u32 kIleBus = 1, kIleCompare = 2, kIleUart = 4;

// The PROMs give up on a character after a fixed number of polls, which the
// model gets through faster than the hardware (its uncached reads take no
// time): the line runs at about 75000 baud instead of 9600.
constexpr u64 kCharCycles = 20000;

// What an uncached read of the processor board's own registers takes, 0.5 us;
// not measured on a real one. That it takes time matters: IRIX gives the other
// processors half a million delays of 1 us for each there is, in which they
// measure their clocks for a whole second.
constexpr u16 kLocalReadCycles = 75;

// EPC registers
enum : u32 {
    kEpcStatus = 0xA100, kEpcMaskSet = 0xA108, kEpcMaskClear = 0xA110, kEpcVector0 = 0xA118, kEpcVector12 = 0xA120,
    kEpcVectorEnet = 0xA128, kEpcVectorClock = 0xA130,
    kEpcReset = 0xA400, kEpcResetSet = 0xA408, kEpcResetClear = 0xA410, kEpcError = 0xA418, kEpcErrorClear = 0xA420,
};

// Integers of `size` bytes within a big-endian array.
u64 get_be(const std::vector<u8>& m, u64 at, unsigned size) {
    u64 v = 0;
    for (unsigned i = 0; i < size; ++i) v = v << 8 | (at + i < m.size() ? m[at + i] : 0xFF);
    return v;
}
void put_be(std::vector<u8>& m, u64 at, unsigned size, u64 v) {
    for (unsigned i = size; i-- > 0; v >>= 8)
        if (at + i < m.size()) m[at + i] = static_cast<u8>(v);
}

// In a loop that waits for another thread.
inline void pause_cpu() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}

mips::R4000::Options cpu_options(const Config& config, Board board) {
    mips::R4000::Options o;
    o.io_base = kSmallWindows, o.io_end = 0x20000000, o.io_alias = kIoAlias;
    o.shared_memory = config.processors > 1;
    o.scache_bytes = 1u << 20;
    if (board == Board::IP25) {
        // The R10000 takes its mode, which Config shows, from the PROM: the secondary cache's size and speed too.
        constexpr u32 kUsualMode = 0x11A885;  // 1 MB
        const u32 mode = config.cpu_prom.empty() ? kUsualMode : static_cast<u32>(get_be(config.cpu_prom, 0x400, 4));
        o.core = mips::Core::R10000;
        o.prid = 0x0926;
        o.config = (mips::R4000::kR10000Config & 0xFC000000) | (mode & 0x3FFFFF);
        o.scache_bytes = 512u << 10 << (mode >> 16 & 7);
    }
    return o;
}

}  // namespace

Machine::Machine(const Config& config)
    : config_(config), board_(config.cpu_prom.empty() ? config.board : board_of(config.cpu_prom)), hz_(cpu_hz(board_)), ram_(std::size_t{config.ram_mb} << 20), nvram_(config.nvram),
      local_(*this, "ip19-local", &Machine::local_read, &Machine::local_write),
      small_(*this, "io4-small-windows", &Machine::small_read, &Machine::small_write),
      large_(*this, "io4-large-windows", &Machine::large_read, &Machine::large_write),
      hidden_(*this, "memory-behind-io", &Machine::hidden_read, &Machine::hidden_write),
      // Until a boot master answers, the controller keeps asking for one,
      // each processor in turn: '@' is processor 0, 'A' processor 1.
      controller_timer_(scheduler_, [this] {
          if (master_known_) return;
          if (cpus_[asked_]->rx.empty()) to_cc_uart(std::string(1, static_cast<char>('@' + asked_)));
          asked_ = (asked_ + 1) % processors();
          controller_timer_.schedule_in(static_cast<u64>(hz_ / 10));
      }),
      // The port to the controller interrupts for each character that came or went; the kernel takes one at a time.
      uart_timer_(scheduler_, [this] {
          for (auto& p : cpus_) {
              if (!(p->enables & kIleUart) || (!p->sent && p->rx.empty())) continue;
              p->sent = false;
              p->uart_pending = true;
              lines_of(*p);
              run_uart();
          }
      }),
      serial_timer_(scheduler_, [this] {
          if (feed_serial(duarts_[kConsoleDuart], 1)) serial_timer_.schedule_in(static_cast<u64>(hz_ / 1000));
      }),
      // The kernel's fast clock (IRIX plays sound with it). Each tick is a
      // pulse: the kernel never acknowledges it at the chip.
      rtc_timer_(scheduler_, [this] {
          set_epc_source(8, true);
          set_epc_source(8, false);
          schedule_rtc();
      }),
      map_ram_(0x10000),
      duarts_{Z85230(scheduler_, kCharCycles, hz_ / 3.672e6), Z85230(scheduler_, kCharCycles, hz_ / 3.672e6),
              Z85230(scheduler_, kCharCycles, hz_ / 3.672e6)} {
    const bool builtin = config_.cpu_prom.empty();
    if (builtin) config_.cpu_prom.resize(kBuiltinPromSize);
    else if (config_.cpu_prom.size() != 0x20000) throw std::invalid_argument("the processor board's PROM must be 128 KiB");
    if (config_.processors != 1 && config_.processors != 2 && config_.processors != 4)
        throw std::invalid_argument("the Onyx has 1, 2 or 4 processors here");
    if (std::ranges::find(kRamSizes, config_.ram_mb) == kRamSizes.end()) throw std::invalid_argument("the Onyx has 128, 256, 512 or 1024 MiB here");
    for (unsigned i = 0; i < config_.processors; ++i) cpus_.push_back(std::make_unique<Cpu>(*this, i));
    nvram_.resize(4096);
    fix_large_window_code();
    skip_cache_fills();
    scheduler_.set_clock([this] { return now(); });
    // From 256 to 512 MiB, uncached accesses reach the I/O and cached ones the memory, where there is that much.
    for (const u32 alias : {0u, kIoAlias}) {
        bus_.map_ram(kProm + alias, config_.cpu_prom.size(), config_.cpu_prom.data(), false);
        bus_.map_device(kLocal + alias, kLocalSize, &local_);
        bus_.set_read_stall(kLocal + alias, kLocalSize, kLocalReadCycles / 2);  // (that is for a word, a doubleword takes twice as long)
        bus_.map_device(kSmallWindows + alias, kSmallWindowsSize, &small_);
    }
    bus_.map_ram(0, ram_.size(), ram_.data());
    bus_.map_high_device(kSmallWindowsHigh, kSmallWindowsSize, &small_);
    bus_.map_high_device(kHiddenMemory, 0x10000000, &hidden_);
    // Seven 1 GiB windows; the device's 32-bit offset wraps, so give each its own range.
    bus_.map_high_device(kLargeWindows, u64{3} << 30, &large_);  // windows 1-3 are all this machine can use
    (void)kLargeWindowsSize;
    bus_.set_error_handler([this](u64 paddr, unsigned size, bool w) {
        const auto lock = lock_devices();
        trace("bus error", paddr, size, 0, w);
    });

    for (const Config::Drive& d : config_.drives) {
        auto disk = std::make_unique<ScsiDisk>(d.kind, d.path);
        if (!disk->ok()) throw std::runtime_error("cannot open " + d.path);
        if (d.channel >= S1::kChannels) throw std::invalid_argument("no such SCSI channel");
        disks_.push_back(std::move(disk));
    }
    if (config_.cdrom_drive) fit_cdrom_drive(config_.cdroms);
    for (unsigned i = 0; i < 3; ++i) {
        duarts_[i].set_tx_sink([this, i](unsigned ch, u8 b) {
            if (i == kKeyboardDuart && ch == kKeyboardChannel) keyboard_->control(b);
            if (i == kConsoleDuart && serial_out_) serial_out_(ch ^ 1, b);
            if (on_serial) on_serial(i, ch, b);
        });
        duarts_[i].set_irq_callback([this, i](bool) {
            set_epc_source(i == 0 ? 1 : 2, i == 0 ? duarts_[0].irq() : duarts_[1].irq() || duarts_[2].irq());
        });
    }
    if (builtin) use_builtin_prom();
    reset();
    ready_ = true;
    for (auto& p : cpus_) p->cpu.set_jit(config_.jit);
}

// As at power-on, but for what is in memory.
void Machine::reset() {
    apply_nvram_settings();
    rtc_start_ = earliest();
    asked_ = 0;
    command_.clear();
    panel_ = {};
    in_command_ = master_known_ = false;
    std::fill(map_ram_.begin(), map_ram_.end(), u8{0});
    epc_regs_.clear();
    epc_status_ = epc_mask_ = epc_reset_ = 0;
    rtc_index_ = xram_page_ = 0;
    describe_boards();

    rtc_regs_[0x0B] &= 0x8F;  // no interrupts
    rtc_timer_.cancel();
    serial_timer_.cancel();  // run() starts it again while input is queued
    s1_.emplace(scheduler_, hz_ / 1e6, bus_, [this](u32 vector) { send_interrupt(vector); });
    for (std::size_t i = 0; i < disks_.size(); ++i) {
        disks_[i]->reset();
        s1_->attach(config_.drives[i].channel, config_.drives[i].id, disks_[i].get());
    }
    if (cdrom()) {
        cdrom()->reset();
        s1_->attach(0, 4, cdrom());
    }
    enet_.emplace(scheduler_, hz_, bus_, [this](bool level) { set_epc_source(4, level); });
    enet_->connect(config_.network);
    set_fast_io(fast_io_);
    venice_.emplace(scheduler_, hz_, bus_, map_ram_, [this](u32 vector) { send_interrupt(vector); });
    keyboard_.emplace(scheduler_, hz_, [this](u8 b) { return to_input_port(kKeyboardChannel, b); },
                      [this](u8 b) { return to_input_port(kMouseChannel, b); });
    if (std::string error; config_.graphics && config_.graphics_gpu && !venice_->use_gpu(error)) {
        const std::string text = "the RealityEngine2 needs a graphics card with Vulkan 1.2 (" + error + ")";
        if (!ready_) throw std::runtime_error(text);
        VB_LOG(Error, "venice", "%s: drawing on the processor from here on", text.c_str());  // (at a restart: IRIX goes on)
    }
    audio_.emplace(scheduler_, hz_, bus_);
    set_audio(audio_sink_, audio_source_);
    buttons_ = 0;
    if (on_trace_) set_trace(on_trace_);
    for (Z85230& d : duarts_) d.reset();
    if (!config_.board_rom.empty()) venice_->set_rom(config_.board_rom);
    if (config_.rm5) venice_->use_rm5();
    if (config_.graphics) venice_->power_on();

    for (auto& p : cpus_) p->reset();
    controller_timer_.schedule_in(static_cast<u64>(hz_ / 10));
    reset_pending_ = started_all_ = threads_next_ = false;
    if (firmware_) {
        firmware_->reset();
        leave_as_prom();
    }
}

void Machine::set_audio(ip22::Hpc3::AudioSink sink, ip22::Hpc3::AudioSource source) {
    audio_sink_ = std::move(sink), audio_source_ = std::move(source);
    audio_->hpc3().set_audio_sink(audio_sink_);  // (a reset makes the board anew)
    audio_->hpc3().set_audio_source(audio_source_);
}

// What the PROMs read about the boards: the configuration registers.
void Machine::describe_boards() {
    cfg_ = {};
    // Configuration EAROM of each processor: byte-wide, one byte per doubleword.
    std::array<u8, 0x800> earom{};
    const auto word = [&earom](unsigned at, u32 v) {
        for (unsigned i = 0; i < 4; ++i) earom[at + i] = static_cast<u8>(v >> (8 * i));
    };
    earom[0x00] = 0x0C;                   // big-endian
    word(0x20, kBusHz);
    earom[0x25] = 20;                     // log2 of the secondary cache size
    earom[0x26] = 0x02;                   // write and read triggers
    earom[0x27] = 0x01;
    word(0x28, static_cast<u32>(hz_ / 2));  // the PROM doubles it for an R4400
    word(0x2C, kBusHz);
    for (auto& p : cpus_) p->earom = earom;

    // Memory board: banks in each leaf, of 64 MiB (1) or 256 MiB (3), the others empty.
    auto& mem = cfg_[kMemSlot];
    mem[0x01] = 2;
    mem[0x02] = 1;  // the later revision: with an earlier one, the PROM asks on the serial console whether to test the memory
    for (unsigned leaf = 0; leaf < 2; ++leaf)
        for (unsigned bank = 0; bank < 4; ++bank) mem[0x10 + leaf * 0x40 + bank * 4] = bank < bank_pairs() ? (bank_mb() == 64 ? 1 : 3) : 7;
    // CPU board: a bit for each processor, and 0x40 registers of its own.
    cfg_[kCpuSlot][0x00] = (1u << processors()) - 1;
    cfg_[kCpuSlot][0x01] = 1;
    for (unsigned i = 0; i < processors(); ++i) cfg_[kCpuSlot][i * 0x40 + 0x19] = 0x1E;  // cache controller revision 2
    // The R10000 board's: revision F, the first the kernel needs no detours for. (It refuses those before D.)
    if (board_ == Board::IP25) for (unsigned i = 0; i < processors(); ++i) cfg_[kCpuSlot][i * 0x40 + kTriggers] = kControllerF;
    // IO4: the adapter types, one byte each.
    cfg_[kIo4Slot][0x05] = 0x0Eu << (8 * kEpcAdapter) | AudioBoard::kAdapterType << (8 * kAudioAdapter);
    cfg_[kIo4Slot][0x06] = 0x0Du << (8 * (kS1Adapter - 4));
    if (config_.graphics) {
        cfg_[kIo4Slot][0x05] |= 0x0Fu << (8 * kVmeAdapter);
        cfg_[kIo4Slot][0x06] |= 0x0Fu << (8 * (kGraphicsAdapter - 4));
    }
}

// The PROM's four functions for the large I/O windows form a 64-bit address
// with ADD on operands that are not sign-extended words. MIPS leaves that
// undefined; the R4400 must have given the 64-bit sum, but this CPU model
// gives 32 bits. Each function is dsll by 30, add, lui 0x9000, dsll by 16
// twice, add: there, ADD becomes DADD (in this copy of the PROM only).
void Machine::fix_large_window_code() {
    auto& prom = config_.cpu_prom;
    for (u32 at = 0; at + 24 <= prom.size(); at += 4) {
        if (get_be(prom, at, 4) == 0x000427B8 && get_be(prom, at + 4, 4) == 0x00852020 && get_be(prom, at + 8, 4) == 0x3C059000 &&
            get_be(prom, at + 20, 4) == 0x00852020) {
            put_be(prom, at + 4, 4, 0x0085202C);
            put_be(prom, at + 20, 4, 0x0085202C);
            ++prom_fixes;
        }
    }
}

// Three of the PROM's routines fill the caches through cached stores and then
// invalidate them, so that nothing reaches memory: clearing the secondary
// cache, testing it, and clearing the primary instruction cache. The CPU
// model keeps no cache contents, so here they would overwrite the first
// megabyte, where the PROM's configuration table is. They return at once,
// the test with 0 (passed). Known only for the one PROM version there is.
void Machine::skip_cache_fills() {
    auto& prom = config_.cpu_prom;
    struct Routine {
        u32 at, first;
    };
    constexpr Routine kRoutines[] = {{0x3D54, 0x03E09025}, {0x3DC4, 0x03E08825}, {0x4020, 0x03E08825}};  // move $18 or $17, $ra
    for (const Routine& r : kRoutines)
        if (get_be(prom, r.at, 4) != r.first) return;
    for (const Routine& r : kRoutines) {
        put_be(prom, r.at, 4, 0x03E00008);      // jr $ra
        put_be(prom, r.at + 4, 4, 0x00001025);  // move $2, $zero
    }
    prom_cache_fills_skipped = true;
}

bool Machine::to_input_port(unsigned channel, u8 b) {
    Z85230& d = duarts_[kKeyboardDuart];
    if (!d.rx_enabled(channel)) return false;
    d.receive(channel, b);
    return true;
}

// ---- Processors -----------------------------------------------------------

Machine::Cpu::Cpu(Machine& m, unsigned i)
    : cpu(m.bus_, cpu_options(m.config_, m.board_)), number(i), bus_tags(0x100000 / 8), compare_timer(m.scheduler_, [this, &m] {
          compare_pending = true;
          m.lines_of(*this);
          m.schedule_compare(*this);
      }) {
    for (u32 page = 0; page < graphics_ports.size(); ++page) {
        StorePort& port = graphics_ports[page];
        port.tail = &gathered_tail;
        port.header4 = page << 12, port.header8 = Venice::kPair | page << 12;
        for (u32 k = 0; k < port.not_queued.size(); ++k) port.not_queued[k] = ((page << 12 | k * 8) & 0x7FE0) == Venice::kFlush;
    }
}

void Machine::Cpu::reset() {
    compare_timer.cancel();
    pending = {};
    cel = group_mask = enables = 0;
    compare_pending = uart_pending = sent = false;
    regs.clear();
    rx.clear();
    close_gatherer();
    std::fill(bus_tags.begin(), bus_tags.end(), 0);
    cpu.reset();
    for (unsigned line = 0; line < 5; ++line) cpu.set_int_line(line, false);
}

unsigned Machine::Cpu::highest() const {
    return static_cast<unsigned>(pending[1] ? 127 - std::countl_zero(pending[1]) : pending[0] ? 63 - std::countl_zero(pending[0]) : 0);
}

void Machine::Cpu::update_lines() {
    const bool any = (pending[0] | pending[1]) != 0;
    cpu.set_int_line(0, (enables & kIleBus) && any && highest() >= cel);
    cpu.set_int_line(1, (enables & kIleCompare) && compare_pending);
    cpu.set_int_line(2, (enables & kIleUart) && uart_pending);
}

u64 Machine::earliest() const {
    u64 t = ~u64{0};
    for (const auto& p : cpus_) t = std::min(t, p->cpu.cycles());
    return t;
}

// Processors on one thread take turns: always the one furthest behind,
// until it is a turn's length ahead of the next, up to `end` or the next event.
// One that reads the bus clock stops there until the others have come as far
// (see clock_read()): so the clock never goes back from one processor to
// another, and programs that wait by it see what the others did in that time.
void Machine::run_turns(u64 end) {
    while (!reset_pending_) {
        u64 first = ~u64{0}, second = ~u64{0};
        for (unsigned i = 0; i < cpus_.size(); ++i) {
            const u64 t = cpus_[i]->cpu.cycles();
            if (t < first) second = first, first = t, current_ = i;
            else second = std::min(second, t);
        }
        if (first >= end || first >= scheduler_.next_event() || cpu().stop_requested()) break;
        others_ = second;
        const bool long_turns = started_all_ || (firmware_ && firmware_->pending());  // (while the PROM waits for the user, the others wait too)
        turn_end_ = std::min({end, scheduler_.next_event(), cpus_.size() == 1 ? end : second + (long_turns ? kLead : kStartTurn),
                              me().gathering() ? first + kGatherTurn : end});
        me().cpu.run_until(turn_end_, &turn_end_);
        end_turn();
    }
}

void Machine::clock_read() {
    const u64 t = me().cpu.cycles();
    ++me().clock_reads;
    if (parallel_ || t > others_) shorten_turn(t);
}

void Machine::check_event() {
    const u64 next = scheduler_.next_event();
    if (parallel_) {
        if (next < window_end_.load(std::memory_order_relaxed)) window_end_.store(next);  // (written with the devices locked)
    }
    shorten_turn(next);
}

void Machine::lines_of(Cpu& p) {
    if (parallel_ && p.number != current_) p.lines_changed.store(true, std::memory_order_release);
    else p.update_lines();
}

// ---- Each processor on its own thread

// Whether IRIX has started all processors: each takes interrupts. Until then
// they keep in step, taking short turns: one that is started has 2 us from a
// write to memory it waits for to its answer, and would miss it if it were
// further ahead. After that nothing is so particular.
bool Machine::all_started() const {
    return std::all_of(cpus_.begin(), cpus_.end(), [](const auto& p) {
        const u64 status = p->cpu.cp0_read(12);
        return (status & 1) && (status & 0xFF00);  // IE, IM
    });
}

// Whether threads pay: two or more had work in the last window.
bool Machine::several_busy() {
    unsigned busy = 0;
    for (std::size_t i = 0; i < cpus_.size(); ++i) {
        const u64 now = cpus_[i]->cpu.cycles(), idle = cpus_[i]->cpu.idle_skipped_cycles();
        const u64 cycles = now - window_cycles_[i], skipped = idle - window_idle_[i];
        if (skipped < cycles - cycles / 4) ++busy;
        window_cycles_[i] = now, window_idle_[i] = idle;
    }
    return busy >= 2;
}

// Waits until all others have come to `time`, or to the window's end.
void Machine::wait_for_others(const Cpu& p, u64 time) {
    for (const auto& o : cpus_) {
        if (o.get() == &p) continue;
        for (unsigned spins = 0; o->at.load(std::memory_order_acquire) < std::min(time, window_end_.load(std::memory_order_relaxed)); ++spins) {
            if (spins < 2000) pause_cpu();
            else std::this_thread::yield();
        }
    }
}

// Processor n up to the window's end. It stops now and then to let the others
// know how far it has come, and waits when it is too far ahead or has read the
// bus clock: the others then see no earlier time than it did. The one furthest
// behind never waits, so they all get there.
void Machine::run_beside_others(unsigned n) {
    current_ = n;
    Cpu& p = *cpus_[n];
    Bus::set_running(&p.cpu);
    unsigned clock_reads = p.clock_reads;
    for (;;) {
        if (p.lines_changed.exchange(false, std::memory_order_acquire)) {
            const auto lock = lock_devices();
            p.update_lines();
        }
        const u64 t = p.cpu.cycles();
        p.at.store(t, std::memory_order_release);
        const u64 end = window_end_.load();
        if (t >= end || reset_pending_ || p.cpu.stop_requested()) break;
        if (p.clock_reads != clock_reads) {
            clock_reads = p.clock_reads;
            wait_for_others(p, t);
        } else if (t >= kLead) {
            wait_for_others(p, t - kLead + 1);
        }
        p.turn_end = std::min(t + (p.gathering() ? kGatherTurn : kLead), end);
        p.cpu.run_until(p.turn_end, &p.turn_end);
        end_turn();
    }
    p.at.store(~u64{0}, std::memory_order_release);  // nobody has to wait for it any more
    Bus::set_running(nullptr);
    current_ = 0;
}

void Machine::worker(unsigned n) {
    for (unsigned seen = 0;;) {
        for (unsigned spins = 0; window_.load(std::memory_order_acquire) == seen; ++spins) {
            if (spins < 4000) pause_cpu();
            else window_.wait(seen, std::memory_order_acquire);
        }
        seen = window_.load(std::memory_order_acquire);
        if (quit_) return;
        run_beside_others(n);
        running_.fetch_sub(1, std::memory_order_release);
    }
}

void Machine::run_threads(u64 end) {
    if (workers_.empty())
        for (unsigned i = 1; i < cpus_.size(); ++i) workers_.emplace_back(&Machine::worker, this, i);
    for (auto& p : cpus_) {
        p->at.store(p->cpu.cycles(), std::memory_order_relaxed);
        p->lines_changed.store(false, std::memory_order_relaxed);
    }
    window_end_ = std::min(end, scheduler_.next_event());
    parallel_ = true;
    bus_.set_parallel(true);
    running_ = static_cast<unsigned>(workers_.size());
    window_.fetch_add(1, std::memory_order_release);
    window_.notify_all();
    run_beside_others(0);
    for (unsigned spins = 0; running_.load(std::memory_order_acquire); ++spins) {
        if (spins < 2000) pause_cpu();
        else std::this_thread::yield();
    }
    parallel_ = false;
    bus_.set_parallel(false);
    for (auto& p : cpus_)
        if (p->lines_changed.exchange(false)) p->update_lines();
}

Machine::~Machine() {
    quit_ = true;
    window_.fetch_add(1);
    window_.notify_all();
    for (std::thread& t : workers_) t.join();
}

void Machine::count_progress() {
    u64 most = 0, idle = 0;
    for (std::size_t i = 0; i < cpus_.size(); ++i) {
        const u64 instructions = cpus_[i]->cpu.instructions(), skipped = cpus_[i]->cpu.idle_skipped_cycles();
        if (const u64 ran = instructions - seen_instructions_[i]; i == 0 || ran > most) most = ran, idle = skipped - seen_idle_[i];
        seen_instructions_[i] = instructions, seen_idle_[i] = skipped;
    }
    pace_instructions_ += most;
    pace_idle_ += idle;
}

u64 Machine::run(u64 cycles) {
    const u64 start = earliest();
    const u64 end = cycles > ~u64{0} - start ? ~u64{0} : start + cycles;
    const auto clear_stop = [this] { for (auto& p : cpus_) p->cpu.clear_stop(); };
    clear_stop();
    while (earliest() < end) {
        change_disc_if_asked();
        if (serial_waiting() && !serial_timer_.active()) serial_timer_.schedule_in(1);
        if (cpus_.size() == 1) run_turns(end);
        else {
            const u64 window = std::min(end, earliest() + kWindow);
            if (threads_next_ || config_.threads == Config::Threads::Always) run_threads(window), ++thread_windows_;
            else run_turns(window), ++turn_windows_;
            current_ = 0;
            started_all_ = started_all_ || all_started();
            threads_next_ = started_all_ && config_.threads == Config::Threads::WhenBusy && std::thread::hardware_concurrency() > cpus_.size() && several_busy();
        }
        scheduler_.run_due(earliest());
        enet_->service();
        if (firmware_ && firmware_->pending()) {
            firmware_->service();
            if (powered_off_) break;
            clear_stop();
        }
        if (reset_pending_) {
            // IRIX tells the PROM why. A real Onyx shows the PROM's menu after a shutdown, until somebody turns the key; that is done here.
            u8& request = nvram_[kNvramRequest];
            VB_LOG(Info, "ip19", "system reset, request %u", request);
            if (request >= kHalt && request <= kRestart) {
                request = 0;  // as the PROM leaves it
                ++nvram_changes_;
                powered_off_ = true;
                break;
            }
            reset();
            clear_stop();
        } else if (cpu().stop_requested()) {
            break;
        }
    }
    count_progress();
    return earliest() - start;
}

// The PROMs and the kernel's start are full of loops that wait a fixed
// number of turns. Once the kernel has its clock interrupt, that is over.
bool Machine::timing_cpu() const { return !(cpus_[0]->enables & kIleCompare); }

bool Machine::load_elf(const std::string&, std::string& error) {
    error = "the Onyx cannot run a bare-metal program";
    return false;
}

void Machine::mouse_motion(int right, int up, unsigned buttons, int /*wheel*/) {
    if (right || up) keyboard_->move(right, up);
    static constexpr unsigned kWhich[3] = {0, 2, 1};  // left, right, middle to the serial mouse's order
    for (unsigned i = 0; i < 3; ++i)
        if ((buttons ^ buttons_) >> i & 1) keyboard_->button(kWhich[i], buttons >> i & 1);
    buttons_ = buttons;
}

vb::Machine::Activity Machine::activity() const {
    Activity a;
    for (const auto& d : disks_) a.disk += d->activity();
    a.cdrom = cdrom() ? cdrom()->activity() : 0;
    a.net_tx = enet_->frames_sent;
    a.net_rx = enet_->frames_received;
    a.cycles = earliest();
    for (const auto& p : cpus_) a.idle_cycles += p->cpu.idle_skipped_cycles(), a.instructions += p->cpu.instructions();
    a.idle_cycles /= cpus_.size();
    return a;
}

void Machine::load_nvram_image(const std::vector<u8>& image) {
    std::copy_n(image.begin(), std::min(image.size(), nvram_.size()), nvram_.begin());
}

// The IO4 PROM's check on its settings (from version 10 of their layout on):
// from 0xA5, each byte XORed in, but for two of them, then rotated left by one.
u8 Machine::nvram_checksum() const {
    u8 sum = 0xA5;
    for (unsigned i = 0; i < 0xFDA; ++i) {
        if (i != kNvramChecksum && i != kNvramRequest) sum ^= nvram_[i];
        sum = static_cast<u8>(sum << 1 | sum >> 7);
    }
    return sum;
}

// The checksums of both PROMs. The CPU PROM compares byte 0 with a sum of its
// own, over everything, byte 0 too. The IO4 PROM always writes A5 there, so
// one start in 256 would accept the settings and the saved list of the
// hardware. The last byte is in no other sum and used for nothing: it makes
// this one right.
void Machine::sum_nvram() {
    nvram_[kNvramChecksum] = nvram_checksum();
    u8 sum = 0xA5;
    for (std::size_t i = 0; i + 1 < nvram_.size(); ++i) sum = std::rotl(static_cast<u8>(sum ^ nvram_[i]), 1);
    nvram_.back() = sum ^ std::rotr(nvram_[0], 1);
}

// The console variable, in settings the PROM has already made. And `nonstop`:
// the IO4 PROM would stop at every start with hardware that differs from the
// list it has saved. Then the checksums.
void Machine::apply_nvram_settings() {
    const auto all = [this](u8 v) { return std::all_of(nvram_.begin(), nvram_.end(), [v](u8 b) { return b == v; }); };
    if (config_.console && (all(0) || all(0xFF))) {
        // A new one: the PROM would fill it with its defaults, but with the
        // console on the serial port and stop in its menu. These are the
        // same but for that and the address in the built-in network.
        static constexpr struct { u16 at; std::string_view text; } kDefaults[] = {
            {0x004, "dksc(0,1,8)"}, {0x010, "dksc(0,1,0)"}, {0x01C, "sash"}, {0x024, "unix"}, {0x034, "sash"}, {0x03C, "unix"},
            {0x046, "unix"}, {0x052, "PST8PDT"}, {0x05A, "d"}, {0x074, "9600"}, {0x079, "multi(0)serial(0)"}, {0x08D, "0"},
            {0x08E, "PST8PDT"}, {0x096, "dksc(0,1,0)"}, {0x0A2, "sash"}, {0x0AA, "unix"}, {0x0B6, "PST8PDT"}, {0x0BE, "d"},
            {0x0C6, "Ydks0d1s0"}, {0x0D7, "0"}, {0x0DD, {"\x0A\0\2\x0F", 4}}, {0x111, "y"}, {0x316, "19200"},
        };
        std::fill(nvram_.begin(), nvram_.end(), u8{0});
        nvram_[0] = 0xA5;
        nvram_[kNvramVersion] = 10;
        for (const auto& d : kDefaults) std::copy(d.text.begin(), d.text.end(), nvram_.begin() + d.at);
        nvram_[kNvramChecksum] = nvram_checksum();
    }
    if (nvram_[kNvramVersion] < 10 || nvram_[kNvramChecksum] != nvram_checksum()) return;
    if (config_.console) {
        nvram_[kNvramConsole] = static_cast<u8>(config_.console);
        nvram_[kNvramConsole + 1] = 0;
        nvram_[kNvramNonstop] = '1';
        nvram_[kNvramNonstop + 1] = 0;
    }
    sum_nvram();
}

void Machine::trace(const char* what, u64 where, unsigned size, u64 value, bool write) {
    if (!on_trace_) return;
    char s[160];
    std::snprintf(s, sizeof s, "%s: %s%u %09llx %llx pc %llx", what, write ? "write" : "read", size * 8,
                  static_cast<unsigned long long>(where), static_cast<unsigned long long>(value),
                  static_cast<unsigned long long>(cpus_[current_]->cpu.pc));
    on_trace_(s);
}

// ---- CPU board ------------------------------------------------------------

u64 Machine::rtc() const { return static_cast<u64>(static_cast<double>(now() - rtc_start_) * (kBusHz / hz_)); }

// Registers are doublewords. The PROM also stores words at a register's own
// address and expects the register to take the value.
bool Machine::local_read(u32 off, unsigned size, u64& v) {
    const u32 reg = off & ~7u;
    if (off < 0x8000) v = cc_read(reg);
    else if (off < 0x10000) v = config_read((reg - 0x8000) >> 11, (reg >> 3) & 0xFF);
    else if (off >= 0x20000 && off < 0x30000) {
        v = rtc();
        clock_read();
    }
    else if (off >= 0x1C0000 && off < 0x2C0000) v = me().bus_tags[(reg - 0x1C0000) >> 3];
    else if (off >= 0x1000000 && off < 0x1004000) v = me().earom[(reg >> 3) & 0x7FF];
    else if (off >= kGraphicsPort && off < kGraphicsPort + 0x10000) v = 0;  // write gatherer: empty
    else {
        v = 0;
        trace("local", kLocal + u64{off}, size, 0, false);
    }
    if (size < 8) v = v >> (8 * (8 - size - (off & 7))) & ((u64{1} << (8 * size)) - 1);
    return true;
}

void Machine::set_trace(const std::function<void(const std::string&)>& cb) {
    on_trace_ = cb;
    venice_->on_trace = cb;
    s1_->set_trace(cb);
}

const StorePort* Machine::graphics_port(u32 off) const {
    return config_.graphics && off >= kGraphicsPort && off < kGraphicsPort + 0x10000 ? &cpus_[current_]->graphics_ports[(off - kGraphicsPort) >> 12] : nullptr;
}

void Machine::send_gathered(Cpu& p) {
    const std::span<const u32> writes(p.gathered.data(), p.gathered_tail.at);
    p.gathered_tail.at = p.gathered.data();
    venice_->fifo_take(writes);
}

void Machine::open_gatherer() {
    me().gathered_tail.end = me().gathered.data() + me().gathered.size();
    shorten_turn(me().cpu.cycles() + kGatherTurn);
}

void Machine::end_turn() {
    if (me().gathered_tail.at == me().gathered.data()) return me().close_gatherer();
    const auto lock = lock_devices();
    empty_gatherer();
    check_event();
}

bool Machine::local_write(u32 off, unsigned size, u64 v) {
    const u32 reg = off & ~7u;
    if (off >= kGraphicsPort && off < kGraphicsPort + 0x10000 && config_.graphics) {
        // (Region::write() has emptied the write gatherer.)
        if (size == 8) venice_->fifo_write(off & 0xFFFF, static_cast<u32>(v >> 32));
        venice_->fifo_write(size == 8 ? 0 : off & 0xFFFF, static_cast<u32>(v));
        if (!me().gathering()) open_gatherer();
    }
    else if (off < 0x8000) cc_write(reg, v);
    else if (off < 0x10000) config_write((reg - 0x8000) >> 11, (reg >> 3) & 0xFF, v);
    else if (off >= 0x1C0000 && off < 0x2C0000) me().bus_tags[(reg - 0x1C0000) >> 3] = v;
    else if (off >= 0x1000000 && off < 0x1004000) me().earom[(reg >> 3) & 0x7FF] = static_cast<u8>(v);
    else if (off >= 0x1004000 && off < 0x1005000) {}  // LEDs
    else if (off == 0x2000100) {}                     // clock synchronisation: the processors have one clock
    else if (off >= 0x20000 && off < 0x30000) {}
    else trace("local", kLocal + u64{off}, size, v, true);
    return true;
}

u64 Machine::cc_read(u32 reg) {
    Cpu& p = me();
    switch (reg) {
        case kSpnum: return kCpuSlot << 2 | current_;
        case kSysConfig:
            return u64{1u << kMemSlot} << 32 | u64{1u << kCpuSlot} << 16 |
                   (1u << kCpuSlot | 1u << kMemSlot | 1u << kIo4Slot);
        case kUartStatus: return 0x05u | (p.rx.empty() ? 0 : 0x02);
        case kUartData: {
            if (p.rx.empty()) return 0;
            const u8 b = p.rx.front();
            p.rx.pop_front();
            return b;
        }
        case kIp0: return p.pending[0];
        case kIp1: return p.pending[1];
        case kHpil: return p.highest();
        case kCel: return p.cel;
        case kGroupMask: return p.group_mask;
        case kIle: return p.enables;
        case kErToIp: case kCErToIp: return 0;  // no errors ever happen
        case kCompare: return compare(p);
        default: {
            const auto it = p.regs.find(reg);
            if (it == p.regs.end()) trace("cc", kLocal + u64{reg}, 8, 0, false);
            return it == p.regs.end() ? 0 : it->second;
        }
    }
}

void Machine::cc_write(u32 reg, u64 v) {
    Cpu& p = me();
    switch (reg) {
        case kKzReset:
            trace("system reset requested", kLocal + u64{reg}, 8, v, true);
            reset_pending_ = true;
            p.cpu.request_stop();
            return;
        case kSendInt: send_interrupt(static_cast<u32>(v)); return;
        case kUartStatus: return;
        case kUartData:
            uart_to_controller(static_cast<u8>(v));
            p.sent = true;
            run_uart();
            return;
        case kIp0: p.pending[0] = v; break;
        case kIp1: p.pending[1] = v; break;
        case kCel: p.cel = v & 0x7F; break;
        case kCipl0: p.pending[(v >> 6) & 1] &= ~(u64{1} << (v & 63)); break;
        case kGroupMask: p.group_mask = v & 0xFFFF; return;
        case kIle:
            p.enables = v & 0x1F;
            if ((v & kIleUart) && !p.rx.empty()) run_uart();
            break;
        case kCipl124:
            if (v & kIleCompare) p.compare_pending = false;
            if (v & kIleUart) p.uart_pending = false;
            break;
        case kErToIp: case kCErToIp: return;
        default: p.regs[reg] = v; return;
    }
    lines_of(p);
}

void Machine::send_interrupt(u32 vector) {
    const unsigned level = vector >> 8 & 0x7F, dest = vector & 0x7F;
    for (auto& p : cpus_) {
        const bool to_it = dest == 0x7F || ((dest & 0x40) ? (p->group_mask >> (dest & 15) & 1) != 0 : dest == (kCpuSlot << 2 | p->number));
        if (!to_it) continue;
        p->pending[level >> 6] |= u64{1} << (level & 63);
        lines_of(*p);
    }
}

u32 Machine::compare(const Cpu& p) const {
    u32 v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= static_cast<u32>(cfg_[kCpuSlot][p.number * 0x40 + 0x10 + i] & 0xFF) << (8 * i);
    return v;
}

void Machine::schedule_compare(Cpu& p) {
    u32 ticks = compare(p) - static_cast<u32>(rtc());
    if (ticks == 0) ticks = ~0u;
    p.compare_timer.schedule_in(static_cast<u64>(ticks * (hz_ / kBusHz)) + 1);
}

u64 Machine::config_read(unsigned slot, unsigned reg) {
    if (slot == kIo4Slot && reg == 0x0A) return std::exchange(cfg_[slot][0x09], 0);  // EBUS error, clearing
    if (slot == kIo4Slot && reg == 0x01) return 0x13;  // type 3, revision 1 (written, it is the small window number)
    return cfg_[slot][reg];
}

void Machine::config_write(unsigned slot, unsigned reg, u64 v) {
    if (slot == kMemSlot && (reg == 0x01 || reg == 0x02)) return;
    // The banks' sizes are what is plugged in.
    if (slot == kMemSlot && (reg & 0x3F) >= 0x10 && (reg & 0x3F) < 0x20 && (reg & 3) == 0 && reg < 0x80) return;
    if (slot == kIo4Slot && (reg == 0x05 || reg == 0x06)) return;
    if (slot == kCpuSlot && (reg == 0x01 || reg == 0x02 || (reg & 0x3F) == 0x19)) return;
    // The memory self-test: both leaves finish at once (bits 0-1), no bank fails (bits 4-11).
    if (board_ == Board::IP25 && slot == kCpuSlot && (reg & 0x3F) == kTriggers) v = (v & 0x0FFFFFFF) | kControllerF;
    cfg_[slot][reg] = slot == kMemSlot && reg == 0x06 ? 0 : v;
    if (slot == kCpuSlot && (reg & 0x3F) >= 0x10 && (reg & 0x3F) <= 0x13 && reg >> 6 < cpus_.size()) schedule_compare(*cpus_[reg >> 6]);
}

// ---- System controller ----------------------------------------------------

void Machine::to_cc_uart(const std::string& s) {
    for (auto& p : cpus_) {  // all hear it; the kernel reads only one's
        p->rx.insert(p->rx.end(), s.begin(), s.end());
        if (p->rx.size() > 256 && p->number) p->rx.clear();
    }
    run_uart();
}

void Machine::run_uart() {
    if (!uart_timer_.active()) uart_timer_.schedule_in(static_cast<u64>(hz_ / 1000));  // (about 9600 baud)
}

void Machine::uart_to_controller(u8 b) {
    if (in_command_) {
        if (b == '\n') {
            in_command_ = false;
            controller_command();
        } else if (b) command_ += static_cast<char>(b);
    } else if (b == 0x18) {
        in_command_ = true;
        command_.clear();
    } else if (b == 'K' && !master_known_) {
        master_known_ = true;
        for (auto& p : cpus_) p->rx.clear();
    } else if (b == 0x12) {  // arbitrate again
        master_known_ = false;
        controller_timer_.schedule_in(static_cast<u64>(hz_ / 10));
    } else {
        if (serial_out_) serial_out_(1, b);
        if (on_cc_uart) on_cc_uart(b);
    }
}

// A command is G(et) or S(et), then what. Get's is preceded by a sequence
// character, which the answer repeats.
void Machine::controller_command() {
    if (command_.size() < 2) return;
    if (command_[0] == 'S') {
        const std::string text = command_.substr(2);
        switch (command_[1]) {
            case 'M': panel_.text = text; break;
            case 'P': panel_.processors = text, panel_.bars.clear(); break;
            case 'H':  // "16,3,1,0,...": 1 at least for each processor there is
                panel_.processors.clear();
                panel_.bars.clear();
                for (std::size_t at = 0; at < text.size() && panel_.bars.size() < 36; at = std::min(text.find(',', at), text.size() - 1) + 1)
                    panel_.bars.push_back(static_cast<u8>(std::clamp(std::atoi(text.c_str() + at), 0, int{PanelDisplay::kFullBar})));
                while (!panel_.bars.empty() && !panel_.bars.back()) panel_.bars.pop_back();
                break;
            default: return;
        }
        if (on_panel) on_panel(command_.substr(1));
        return;
    }
    if (command_[0] != 'G' || command_.size() < 3) return;
    std::string answer = "R" + command_.substr(1, 2);
    switch (command_[2]) {
        case 'C': answer += "N"; break;  // commands come without their lengths
        case 'D': {
            char s[8];
            std::snprintf(s, sizeof s, "%04X", config_.dip_switches);
            answer += s;
            break;
        }
        case 'E':
            // Six voltages, temperature, two fans (a deskside has one), fan control, firmware; since power-on
            // the highest and lowest temperature and fan speeds; then the firmware's own counters.
            answer += "48.0;12.0;5.0;1.6;-5.2;-12.0;25.0;1200;0;128;2.02;25.0;25.0;1200;1200;0;0;0;0;0;0;0;0;0;0;0";
            break;
        case 'L': break;  // no events
        case 'P': answer += "E"; break;  // the small panel
        case 'S': answer += "S00001"; break;
        default: trace("system controller: unknown request", static_cast<u8>(command_[2]), 1, 0, false); break;
    }
    to_cc_uart(answer + std::string(1, '\0'));
}

// ---- IO4 ------------------------------------------------------------------

// An access to an adapter that is not there: recorded in the EBUS error
// register (a second one before it is read sets the sticky bit), and reported
// with the IO4's own interrupt.
void Machine::bad_adapter() {
    u64& error = cfg_[kIo4Slot][0x09];
    error |= error ? 0x9 : 0x8;
    send_interrupt(static_cast<u32>(cfg_[kIo4Slot][0x03]));
}

// The VME bus beside the graphics board, which IRIX's driver takes for granted: the F chip and the VMECC, with an empty bus.
// Its large window is empty too.
bool Machine::vme_read(u32 off, u64& v) const {
    if (off >= 0x4000) return false;  // the bus: nobody answers
    v = off == 0x00 ? 2 : off == 0x08 ? 0x11 : 0;  // the F chip's version and what hangs on it; no errors, no interrupts
    return true;
}

bool Machine::small_read(u32 off, unsigned size, u64& v) {
    const unsigned window = off >> 19 & 0xFF, adapter = off >> 16 & 7;
    const bool io4 = window && window == (cfg_[kIo4Slot][0x01] & 0xFF);
    if (io4 && config_.graphics && adapter == kGraphicsAdapter) return venice_->read(off & 0xFFFF, size, v);
    if (io4 && adapter == kAudioAdapter) {
        v = audio_->read(off & 0xFFFF, size);
        return true;
    }
    if (io4 && config_.graphics && adapter == kVmeAdapter) return vme_read(off & 0xFFF8, v);
    const bool present = io4 && (adapter == kEpcAdapter || adapter == kS1Adapter);
    if (present && (adapter == kEpcAdapter ? epc_read(off & 0xFFF8, v) : s1_->read(off & 0xFFF8, v))) {
        if (size < 8) v = v >> (8 * (8 - size - (off & 7))) & ((u64{1} << (8 * size)) - 1);
        return true;
    }
    trace("window", kSmallWindows + u64{off}, size, 0, false);
    if (io4 && !present) bad_adapter();
    v = 0;
    return present;
}

bool Machine::small_write(u32 off, unsigned size, u64 v) {
    const unsigned window = off >> 19 & 0xFF, adapter = off >> 16 & 7;
    const bool io4 = window && window == (cfg_[kIo4Slot][0x01] & 0xFF);
    if (io4 && config_.graphics && adapter == kGraphicsAdapter) return venice_->write(off & 0xFFFF, size, v);
    if (io4 && adapter == kAudioAdapter) {
        audio_->write(off & 0xFFFF, size, v);
        return true;
    }
    if (io4 && config_.graphics && adapter == kVmeAdapter) return true;
    const bool present = io4 && (adapter == kEpcAdapter || adapter == kS1Adapter);
    if (present && (adapter == kEpcAdapter ? epc_write(off & 0xFFF8, v) : s1_->write(off & 0xFFF8, v))) return true;
    if (io4 && !present) bad_adapter();
    trace("window", kSmallWindows + u64{off}, size, v, true);
    return true;
}

bool Machine::hidden_read(u32 off, unsigned size, u64& v) {
    const u64 at = kSmallWindows + u64{off};
    if (at >= ram_.size()) return false;
    v = get_be(ram_, static_cast<u32>(at), size);
    return true;
}

bool Machine::hidden_write(u32 off, unsigned size, u64 v) {
    std::array<u8, 8> bytes;
    for (unsigned i = 0; i < size; ++i) bytes[i] = static_cast<u8>(v >> 8 * (size - 1 - i));
    const u64 at = kSmallWindows + u64{off};
    return at < ram_.size() && bus_.write_block(at, bytes.data(), size);
}

bool Machine::large_read(u32 off, unsigned size, u64& v) {
    const unsigned window = (off >> 30) + 1, adapter = off >> 27 & 7;
    const u32 at = off & 0x7FFFFFF;
    if (window == (cfg_[kIo4Slot][0x00] & 0x3FF)) {
        if (adapter == 0 && at < map_ram_.size()) {
            v = get_be(map_ram_, at, size);
            return true;
        }
        if (config_.graphics && adapter == kGraphicsAdapter && at < 0x1000000) return venice_->window_read(at, size, v);
        if (adapter == kAudioAdapter) {
            v = audio_->window_read(at, size);
            return true;
        }
        // The flash is two chips' worth of 512 KiB, 1 MiB apart.
        if (adapter == kEpcAdapter && at < 0x200000) {
            v = at & 0x80000 ? ~u64{0} >> (64 - 8 * size)
                             : get_be(config_.io4_flash, (at >> 20) * 0x80000 + (at & 0x7FFFF), size);
            return true;
        }
    }
    trace("large window", kLargeWindows + off, size, 0, false);
    return false;
}

bool Machine::large_write(u32 off, unsigned size, u64 v) {
    if ((off >> 30) + 1 == (cfg_[kIo4Slot][0x00] & 0x3FF) && (off >> 27 & 7) == 0 && (off & 0x7FFFFFF) < map_ram_.size()) {
        put_be(map_ram_, off & 0x7FFFFFF, size, v);
        return true;
    }
    if (config_.graphics && (off >> 30) + 1 == (cfg_[kIo4Slot][0x00] & 0x3FF) && (off >> 27 & 7) == kGraphicsAdapter &&
        (off & 0x7FFFFFF) < 0x1000000)
        return venice_->window_write(off & 0x7FFFFFF, size, v);
    if ((off >> 30) + 1 == (cfg_[kIo4Slot][0x00] & 0x3FF) && (off >> 27 & 7) == kAudioAdapter) {
        audio_->window_write(off & 0x7FFFFFF, size, v);
        return true;
    }
    trace("large window", kLargeWindows + off, size, v, true);
    return true;
}

// The periodic interrupt: 8192 Hz at rate 3, half as often with each step up.
void Machine::schedule_rtc() {
    const unsigned rate = rtc_regs_[0x0A] & 0xF;
    if (!(rtc_regs_[0x0B] & 0x40) || rate == 0) return rtc_timer_.cancel();
    rtc_timer_.schedule_in(static_cast<u64>(hz_ / 65536 * (1u << (rate < 3 ? rate + 7 : rate))));
}

// Starts at the host's time and then goes with the machine, whose speed differs: IRIX 5.3 compares the two clocks.
u8 Machine::rtc_read(unsigned reg) {
    const std::time_t now = started_ + static_cast<std::time_t>(this->now() / static_cast<u64>(hz_));
    const std::tm* t = std::gmtime(&now);
    int v = -1;
    switch (reg) {
        case 0: v = t->tm_sec; break;
        case 2: v = t->tm_min; break;
        case 4: v = t->tm_hour; break;
        case 6: v = t->tm_wday + 1; break;
        case 7: v = t->tm_mday; break;
        case 8: v = t->tm_mon + 1; break;
        case 9: v = (t->tm_year - 70) % 100; break;  // the PROM and IRIX count from 1970 (YRREF)
        case 0x0A: return rtc_regs_[reg] & 0x7F;  // no update in progress
        case 0x0D: return 0x80;                   // battery good
        default: return rtc_regs_[reg];
    }
    return static_cast<u8>((rtc_regs_[0x0B] & 0x04) ? v : v / 10 * 16 + v % 10);
}

// `off` is the doubleword; byte-wide devices sit on its last byte.
bool Machine::epc_read(u32 off, u64& v) {
    v = 0;
    switch (off >> 12) {
        case 0x2:  // Ethernet address PROM: every second doubleword, the first byte last
            v = off <= 0x2050 && !(off & 8) ? config_.mac[5 - (off >> 4 & 7)] : 0;
            return true;
        case 0x3:
            if (off == 0x3200) v = rtc_index_;
            else if (off == 0x3208) v = rtc_read(rtc_index_);
            else if (off == 0x3100) v = xram_page_;
            else if (off < 0x3100) v = nvram_[(xram_page_ & 0x7F) << 5 | (off >> 3 & 0x1F)];
            else return false;
            return true;
        case 0x4: case 0x5: case 0x6: {
            Z85230& d = duarts_[(off >> 12) - 4];
            const unsigned ch = off & 8 ? 0 : 1;
            if ((off & 0xFFF) >= 0x20) return false;
            v = off & 0x10 ? d.read_data(ch) : d.read_control(ch);
            return true;
        }
        default: break;
    }
    if (Enet::handles(off)) {
        v = enet_->read(off);
        return true;
    }
    switch (off) {
        case kEpcStatus: v = epc_status_; return true;
        case kEpcMaskSet: case kEpcMaskClear: v = epc_mask_; return true;
        case kEpcReset: case kEpcResetSet: case kEpcResetClear: v = epc_reset_; return true;
        case kEpcError: case kEpcErrorClear: return true;
        default: break;
    }
    const auto it = epc_regs_.find(off);
    if (it == epc_regs_.end()) return false;
    v = it->second;
    return true;
}

bool Machine::epc_write(u32 off, u64 v) {
    const u8 b = static_cast<u8>(v);
    switch (off >> 12) {
        case 0x3:
            if (off == 0x3200) rtc_index_ = b & 0x7F;
            else if (off == 0x3208) {
                rtc_regs_[rtc_index_] = b;
                if (rtc_index_ == 0x0A || rtc_index_ == 0x0B) schedule_rtc();
            }
            else if (off == 0x3100) xram_page_ = b;
            else if (off < 0x3100) {
                u8& cell = nvram_[(xram_page_ & 0x7F) << 5 | (off >> 3 & 0x1F)];
                nvram_changes_ += cell != b;
                cell = b;
            }
            else return false;
            return true;
        case 0x4: case 0x5: case 0x6: {
            Z85230& d = duarts_[(off >> 12) - 4];
            const unsigned ch = off & 8 ? 0 : 1;
            if ((off & 0xFFF) >= 0x20) return false;
            if (off & 0x10) d.write_data(ch, b);
            else d.write_control(ch, b);
            return true;
        }
        default: break;
    }
    if (Enet::handles(off)) {
        enet_->write(off, static_cast<u32>(v));
        return true;
    }
    const u32 before = epc_status_ & epc_mask_;
    switch (off) {
        case kEpcMaskSet: epc_mask_ |= static_cast<u32>(v); break;
        case kEpcMaskClear: epc_mask_ &= ~static_cast<u32>(v); break;
        case kEpcResetSet: epc_reset_ |= static_cast<u32>(v); enet_->reset_bits(static_cast<u32>(v), true, epc_reset_); return true;
        case kEpcResetClear: epc_reset_ &= ~static_cast<u32>(v); enet_->reset_bits(static_cast<u32>(v), false, epc_reset_); return true;
        default:
            if (off < 0x8000) return false;
            epc_regs_[off] = v;
            return true;
    }
    epc_changed(before);
    return true;
}

void Machine::set_epc_source(u32 bit, bool level) {
    const u32 before = epc_status_ & epc_mask_;
    epc_status_ = level ? epc_status_ | bit : epc_status_ & ~bit;
    epc_changed(before);
}

// A source that becomes active and enabled sends its vector over the bus.
void Machine::epc_changed(u32 before) {
    const u32 raised = epc_status_ & epc_mask_ & ~before;
    if (raised & 1) send_interrupt(static_cast<u32>(epc_regs_[kEpcVector0]));
    if (raised & 2) send_interrupt(static_cast<u32>(epc_regs_[kEpcVector12]));
    if (raised & 4) send_interrupt(static_cast<u32>(epc_regs_[kEpcVectorEnet]));
    if (raised & 8) send_interrupt(static_cast<u32>(epc_regs_[kEpcVectorClock]));
}

}  // namespace vb::ip19
