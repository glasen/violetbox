// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include "cpu/r4000/disasm.h"
#include "cpu/r4000/r4000.h"
#include "mem/bus.h"
#include "mips_asm.h"
#include "test.h"

using namespace sg;
using namespace sg::test::as;

namespace {
class RecordingDevice final : public Device {
public:
    const char* name() const override { return "rec"; }
    bool read(u32 offset, unsigned size, u64& value) override {
        value = 0x1000 + offset + size;
        return true;
    }
    bool write(u32 offset, unsigned size, u64 value) override {
        last_offset = offset;
        last_size = size;
        last_value = value;
        return true;
    }
    u32 last_offset = 0;
    unsigned last_size = 0;
    u64 last_value = 0;
};
}  // namespace

TEST(bus_ram_device_rom_dispatch) {
    Bus bus;
    std::vector<u8> ram(0x10000), rom(0x10000, 0xAB);
    RecordingDevice dev;
    bus.map_ram(0x00000000, ram.size(), ram.data());
    bus.map_ram(0x1FC00000, rom.size(), rom.data(), false);
    bus.map_device(0x1FA00000, 0x10000, &dev);

    CHECK(bus.write<u32>(0x10, 0x11223344u));
    CHECK_EQ(ram[0x10], 0x11);  // big-endian in host memory
    u16 h = 0;
    CHECK(bus.read<u16>(0x12, h));
    CHECK_EQ(h, 0x3344);

    CHECK(bus.write<u32>(0x1FC00000, 0));  // ROM write is ignored
    CHECK_EQ(rom[0], 0xAB);

    u32 v = 0;
    CHECK(bus.read<u32>(0x1FA00010, v));
    CHECK_EQ(v, 0x1000u + 0x10 + 4);
    CHECK(bus.write<u64>(0x1FA00008, 0x55));
    CHECK_EQ(dev.last_offset, 8u);
    CHECK_EQ(dev.last_size, 8u);

    CHECK(!bus.read<u32>(0x30000000, v));          // unmapped read: bus error
    CHECK(!bus.read<u32>(0x100000000ull, v));      // beyond 32-bit physical space
}

TEST(disasm_common_forms) {
    using sg::mips::disassemble;
    CHECK(disassemble(NOP, 0) == "nop");
    CHECK(disassemble(ADDIU(sp, sp, -32), 0) == "addiu sp, sp, -32");
    CHECK(disassemble(LW(t0, 16, sp), 0) == "lw t0, 16(sp)");
    CHECK(disassemble(MTC0(t0, mips::cop0::Status), 0) == "mtc0 t0, Status");
    CHECK(disassemble(LUI(at, 0x1fc0), 0) == "lui at, 0x1fc0");
    CHECK(disassemble(BNE(a0, a1, -1), 0xFFFFFFFFBFC00010ull) == "bne a0, a1, 0xbfc00010");
    CHECK(disassemble(ERET, 0) == "eret");
}

#include "core/command_queue.h"
#include "core/pacer.h"
#include "core/scheduler.h"

TEST(scheduler_orders_and_reschedules) {
    u64 now = 0;
    Scheduler s;
    s.set_clock([&] { return now; });
    std::vector<int> fired;
    Timer a(s, [&] { fired.push_back(1); });
    Timer b(s, [&] { fired.push_back(2); });
    Timer periodic(s, [&] {
        fired.push_back(3);
        periodic.schedule_in(100);
    });
    a.schedule_at(50);
    b.schedule_at(20);
    periodic.schedule_at(30);
    CHECK_EQ(s.next_event(), 20ull);
    now = 60;
    s.run_due(now);
    CHECK(fired == (std::vector<int>{2, 3, 1}));
    CHECK_EQ(s.next_event(), 160ull);  // periodic rescheduled relative to the clock
    periodic.cancel();
    CHECK_EQ(s.next_event(), Scheduler::kNever);
}

namespace {
struct FakeHost {
    u64 now = 1000000000;
    u64 slept = 0;
    Pacer::HostClock clock() {
        return {[this] { return now; }, [this](u64 ns) { now += ns; slept += ns; }};
    }
};
}  // namespace

TEST(pacer_cycle_mode_waits_when_ahead) {
    FakeHost host;
    Pacer p(Pacer::Mode::Cycle, 100e6, host.clock());
    p.update(0, 0);
    host.now += 2000000;               // 2 ms of host time ran 5 ms of guest time (idle skipping)
    CHECK_EQ(p.update(500000, 1000), 1.0);
    CHECK_EQ(host.slept, 3000000u);    // waits for the wall clock to catch up
    host.now += 10000000;              // a slow stretch: the guest falls behind and is not waited for
    p.update(1000000, 2000);
    CHECK_EQ(host.slept, 3000000u);
}

TEST(pacer_realtime_locks_guest_time_to_the_wall_clock) {
    FakeHost host;
    const double hz = 175e6;
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    u64 cycles = 0, instructions = 0;
    double cpi = p.update(0, 0);
    const double host_ips = 350e6;  // the host runs twice as many instructions as a real R4400 would cycles
    double guest_cycles = 0;
    for (int slice = 0; slice < 2000; ++slice) {  // 1 ms slices of host time, fully busy
        const u64 n = static_cast<u64>(host_ips / 1000);
        instructions += n;
        guest_cycles += static_cast<double>(n) * cpi;
        cycles = static_cast<u64>(guest_cycles);
        host.now += 1000000;
        cpi = p.update(cycles, instructions);
    }
    CHECK(cpi > 0.49 && cpi < 0.51);  // each instruction worth half a cycle: a CPU twice as fast
    const double wall = 2.0, guest = static_cast<double>(cycles) / hz;
    CHECK(guest > wall - 0.01 && guest < wall + 0.01);
}

TEST(pacer_realtime_recovers_from_a_stall) {
    FakeHost host;
    const double hz = 175e6, host_ips = 350e6;
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    p.update(0, 0);
    // 1 ms of guest time took 200 ms of host time (the host was busy
    // elsewhere): the charge per instruction goes to its maximum.
    u64 cycles = 175000, instructions = 175000;
    host.now += 200000000;
    double cpi = p.update(cycles, instructions);
    CHECK(cpi > 15);
    // Back to full speed, in 1 ms slices of guest time, each now holding
    // fewer instructions than one measurement needs.
    for (int slice = 0; slice < 3000; ++slice) {
        const u64 n = static_cast<u64>(175000 / cpi);
        instructions += n;
        cycles += 175000;
        host.now += static_cast<u64>(static_cast<double>(n) / host_ips * 1e9);
        cpi = p.update(cycles, instructions);
    }
    CHECK(cpi > 0.45 && cpi < 0.55);
}

// A stall of seconds (the window's event loop blocked, a slow start) is made
// up for afterwards rather than lost.
TEST(pacer_realtime_catches_up_after_a_long_stall) {
    FakeHost host;
    const double hz = 175e6, host_ips = 700e6;  // room to run the guest CPU 4x as fast
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0;
    auto run = [&](int slices) {
        for (int slice = 0; slice < slices; ++slice) {  // 1 ms slices of host time, fully busy
            const u64 n = static_cast<u64>(host_ips / 1000);
            instructions += n;
            cycles += static_cast<u64>(static_cast<double>(n) * cpi);
            host.now += 1000000;
            cpi = p.update(cycles, instructions);
        }
    };
    run(500);
    host.now += 3000000000ull;  // 3 s with nothing run
    run(10000);
    const double wall = static_cast<double>(host.now - 1000000000) * 1e-9, guest = static_cast<double>(cycles) / hz;
    CHECK(guest > wall - 0.01 && guest < wall + 0.01);
}

// While the guest times the CPU, it runs at the real CPU's speed even on a
// host too slow to keep up.
TEST(pacer_realtime_runs_at_the_real_speed_while_the_guest_times_the_cpu) {
    FakeHost host;
    const double hz = 175e6, host_ips = 100e6;  // slower than the real CPU
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0;
    for (int slice = 0; slice < 3000; ++slice) {
        const u64 n = static_cast<u64>(host_ips / 1000);
        instructions += n;
        cycles += static_cast<u64>(static_cast<double>(n) * cpi);
        host.now += 1000000;
        const bool timing = slice >= 1000 && slice < 1100;
        cpi = p.update(cycles, instructions, timing);
        if (slice >= 1000 && slice < 1099) CHECK_EQ(cpi, 1.0);
    }
    CHECK(cpi > 1.7);  // adapting again: the host covers 0.57 of real speed
    CHECK_EQ(p.delay_cycles_per_instruction(), 1.0);  // delay loops: the real CPU's speed
}

// Delay loops run at the real CPU's speed, so that the guest times enough of
// one for its timer's resolution.
TEST(pacer_charges_delay_loops_the_real_cpu_speed) {
    FakeHost host;
    CHECK_EQ(Pacer(Pacer::Mode::Realtime, 150e6, host.clock()).delay_cycles_per_instruction(), 1.0);
    CHECK_EQ(Pacer(Pacer::Mode::Max, 150e6, host.clock()).delay_cycles_per_instruction(), 1.0);
    CHECK_EQ(Pacer(Pacer::Mode::Free, 150e6, host.clock()).delay_cycles_per_instruction(), 0.0);
    CHECK_EQ(Pacer(Pacer::Mode::Cycle, 150e6, host.clock()).delay_cycles_per_instruction(), 0.0);
}

// Outside the guest's timing the CPU runs as fast as the host allows, while
// guest time still follows the wall clock.
TEST(pacer_realtime_runs_uncapped_after_the_guest_times_the_cpu) {
    FakeHost host;
    const double hz = 175e6, host_ips = 1000e6;  // could run the guest CPU 5.7x as fast
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0;
    for (int slice = 0; slice < 3000; ++slice) {  // 1 ms slices of host time, fully busy
        const u64 n = static_cast<u64>(host_ips / 1000);
        instructions += n;
        cycles += static_cast<u64>(static_cast<double>(n) * cpi);
        host.now += 1000000;
        const bool timing = slice >= 1000 && slice < 1100;
        cpi = p.update(cycles, instructions, timing);
        if (slice >= 1000 && slice < 1099) CHECK_EQ(cpi, 1.0);  // the real CPU's speed
    }
    CHECK(cpi > 0.17 && cpi < 0.18);
    CHECK_EQ(p.delay_cycles_per_instruction(), 1.0);
    const double wall = static_cast<double>(host.now - 1000000000) * 1e-9, guest = static_cast<double>(cycles) / hz;
    CHECK(guest > wall - 0.01 && guest < wall + 0.01);
}

// An idle guest runs few instructions for the host time its devices take,
// and wakes for short bursts of slow code (interrupts, code just woken up);
// neither says how fast the host runs the CPU when it is busy.
TEST(pacer_realtime_shows_a_steady_cpu_speed_while_the_guest_is_idle) {
    FakeHost host;
    const double hz = 175e6, host_ips = 1000e6;
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0, idle = 0;
    for (int slice = 0; slice < 63000; ++slice) {  // 3 s busy, then a minute idle
        const bool idling = slice >= 3000;
        // Once a second, 20000 instructions at a tenth of the speed (an idle
        // IRIX desktop runs about 22000 a second).
        const bool burst = idling && slice % 1000 == 0;
        const u64 n = !idling ? static_cast<u64>(host_ips / 1000) : burst ? 20000 : 200;
        instructions += n;
        const u64 ran = static_cast<u64>(static_cast<double>(n) * cpi);
        const u64 skipped = idling && !burst ? static_cast<u64>(hz / 1000) - ran : 0;  // the rest of 1 ms skipped
        cycles += ran + skipped;
        idle += skipped;
        host.now += !idling ? 1000000 : burst ? 200000 : 20000;
        cpi = p.update(cycles, instructions, false, idle);
    }
    CHECK(p.cpu_speed() > 5.6 && p.cpu_speed() < 5.8);
}

// A real change of work (code the host runs at a fifth of the speed) is
// followed, both in pacing and in the speed shown, and the guest falls no
// more than a little behind.
TEST(pacer_realtime_follows_a_change_of_work) {
    FakeHost host;
    const double hz = 175e6;
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0;
    double most_behind = 0;
    for (int slice = 0; slice < 8000; ++slice) {
        const double host_ips = slice < 2000 ? 1000e6 : 200e6;
        const u64 n = static_cast<u64>(host_ips / 1000);
        instructions += n;
        cycles += static_cast<u64>(static_cast<double>(n) * cpi);
        host.now += 1000000;
        cpi = p.update(cycles, instructions);
        most_behind = std::max(most_behind, p.lag());
    }
    CHECK(cpi > 0.85 && cpi < 0.9);
    CHECK(p.cpu_speed() > 1.1 && p.cpu_speed() < 1.2);  // 200 MIPS on a 175 MHz CPU
    CHECK(most_behind < 0.5);
    CHECK(p.lag() < 0.01);
}

// Lag: how far guest time is behind the wall clock.
TEST(pacer_reports_how_far_the_guest_is_behind) {
    FakeHost host;
    Pacer p(Pacer::Mode::Realtime, 100e6, host.clock());
    p.update(0, 0);
    host.now += 3000000000ull;
    p.update(100000000, 1000000);  // 1 s of guest time in 3 s
    CHECK(std::abs(p.lag() - 2.0) < 1e-6);
    host.now += 1000000;
    p.update(310000000, 2000000);  // caught up and ahead
    CHECK_EQ(p.lag(), 0.0);
}

TEST(pacer_free_mode_never_waits) {
    FakeHost host;
    Pacer p(Pacer::Mode::Free, 100e6, host.clock());
    p.update(0, 0);
    host.now += 1000;
    CHECK_EQ(p.update(100000000, 1000), 1.0);
    CHECK_EQ(host.slept, 0u);
}

// Max: as Realtime, with guest time following the wall clock and the real
// CPU's speed while the guest times the CPU.
// Turbo: Realtime switched to Max while running and back; guest time
// carries on following the wall clock across both switches.
TEST(pacer_switches_mode_while_running) {
    FakeHost host;
    const double hz = 175e6, host_ips = 1000e6;  // could run 5.7x as fast
    Pacer p(Pacer::Mode::Realtime, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0;
    auto run = [&](int slices) {
        for (int slice = 0; slice < slices; ++slice) {
            const u64 n = static_cast<u64>(host_ips / 1000);
            instructions += n;
            cycles += static_cast<u64>(static_cast<double>(n) * cpi);
            host.now += 1000000;
            cpi = p.update(cycles, instructions);
        }
    };
    run(1000);
    CHECK(cpi > 0.17 && cpi < 0.18);  // as fast as the host allows
    p.set_mode(Pacer::Mode::Max);
    run(1000);
    CHECK(cpi > 0.17 && cpi < 0.18);
    p.set_mode(Pacer::Mode::Realtime);
    run(1000);
    CHECK(cpi > 0.17 && cpi < 0.18);
    const double wall = static_cast<double>(host.now - 1000000000) * 1e-9, guest = static_cast<double>(cycles) / hz;
    CHECK(guest > wall - 0.05 && guest < wall + 0.05);
}

TEST(pacer_max_mode_follows_the_wall_clock_and_is_never_capped) {
    FakeHost host;
    const double hz = 175e6, host_ips = 1000e6;
    Pacer p(Pacer::Mode::Max, hz, host.clock());
    double cpi = p.update(0, 0);
    u64 cycles = 0, instructions = 0;
    for (int slice = 0; slice < 3000; ++slice) {
        const u64 n = static_cast<u64>(host_ips / 1000);
        instructions += n;
        cycles += static_cast<u64>(static_cast<double>(n) * cpi);
        host.now += 1000000;
        cpi = p.update(cycles, instructions, slice >= 1000 && slice < 1100);
        if (slice >= 1000 && slice < 1099) CHECK_EQ(cpi, 1.0);  // the real CPU's speed
    }
    CHECK(cpi > 0.17 && cpi < 0.18);
    CHECK_EQ(p.delay_cycles_per_instruction(), 1.0);
    const double wall = static_cast<double>(host.now - 1000000000) * 1e-9, guest = static_cast<double>(cycles) / hz;
    CHECK(guest > wall - 0.01 && guest < wall + 0.01);
    host.now += 1000000;  // a guest that idles ahead of the wall clock waits
    const u64 slept = host.slept;
    p.update(cycles + static_cast<u64>(hz / 10), instructions + 1000);
    CHECK(host.slept - slept >= 98000000 && host.slept - slept <= 100000000);
}

#include <atomic>

#include "core/worker_pool.h"

// Every index of a job is handed out exactly once, whatever the pool's size,
// and run() returns only when all of it is done.
TEST(worker_pool_covers_the_range_once) {
    for (unsigned threads : {0u, 1u, 3u}) {
        WorkerPool pool(threads);
        for (unsigned count : {0u, 1u, 7u, 1024u}) {
            std::vector<std::atomic<unsigned>> seen(count);
            for (auto& s : seen) s = 0;
            pool.run(count, [&](unsigned begin, unsigned end) {
                CHECK(begin < end && end <= count);
                for (unsigned i = begin; i < end; ++i) ++seen[i];
            });
            for (auto& s : seen) CHECK_EQ(s.load(), 1u);
        }
    }
}

// Two threads with work for the same helpers (a picture being drawn in the
// background while a frame is turned into pixels): each job is done whole,
// every part once.
TEST(worker_pool_does_every_job_whole_for_several_callers) {
    WorkerPool pool(3);
    std::atomic<unsigned> wrong{0};
    auto caller = [&] {
        std::vector<std::atomic<unsigned>> done(64);
        for (unsigned n = 1; n <= 20000; ++n) {
            pool.run(64, [&](unsigned begin, unsigned end) {
                for (unsigned i = begin; i < end; ++i) ++done[i];
            });
            for (auto& d : done) wrong += d != n;
        }
    };
    std::thread other(caller);
    caller();
    other.join();
    CHECK_EQ(wrong.load(), 0u);
}

// A write a device refuses reaches it once, and is reported once.
TEST(bus_refused_device_write_happens_once) {
    struct Refusing final : Device {
        unsigned writes = 0;
        u64 last = 0;
        const char* name() const override { return "refusing"; }
        bool read(u32, unsigned, u64&) override { return false; }
        bool write(u32 offset, unsigned size, u64 value) override {
            ++writes, last = value;
            return offset >= 0x100 && size == 8;
        }
    } device;
    Bus bus;
    bus.map_device(0x1F000000, 0x10000, &device);
    unsigned errors = 0;
    bus.set_error_handler([&](u64 paddr, unsigned size, bool write) { errors += paddr == 0x1F000008 && size == 4 && write; });
    CHECK(bus.write<u32>(0x1F000008, 0x1234));  // (a write's bus error is an interrupt, not an exception)
    CHECK_EQ(device.writes, 1u);
    CHECK_EQ(device.last, 0x1234u);
    CHECK_EQ(errors, 1u);
    CHECK(bus.write<u64>(0x1F000100, 5));
    CHECK_EQ(device.writes, 2u);
    CHECK_EQ(errors, 1u);
}

TEST(command_queue_keeps_the_order_and_drains) {
    // Commands of 1 to 80 words: their length, then words counted on.
    for (const bool threaded : {false, true}) {
        u32 expected = 0, commands = 0;
        bool right = true;
        CommandQueue q([&](const u32* w, unsigned n) {
            for (const u32* const end = w + n; w < end; ++commands) {
                const u32 words = *w++;
                right &= words >= 1 && words <= CommandQueue::kMaxCommand;
                for (u32 k = 1; k < words; ++k) right &= *w++ == expected++;
            }
        }, threaded);
        u32 next = 0, added = 0, random = 1;
        const auto add = [&] {
            random = random * 1103515245u + 12345u;
            const u32 words = (random >> 16) % 5 ? 1 + (random >> 20) % 9 : 1 + (random >> 20) % CommandQueue::kMaxCommand;
            u32* to = q.claim();
            to[0] = words;
            for (u32 k = 1; k < words; ++k) to[k] = next++;
            q.add(words);
            ++added;
        };
        // From one command at a time to several times what the queue holds.
        for (u32 burst = 1, i = 0; i < 300; ++i, burst = burst * 3 % 50021) {
            for (u32 k = 0; k < burst; ++k) add();
            q.drain();
            CHECK_EQ(expected, next);
            CHECK_EQ(commands, added);
        }
        // Without the thread for a while, some still waiting at the change.
        for (u32 i = 0; i < 40; ++i) {
            q.set_threaded(i % 2);
            for (u32 k = 0; k < i * 97; ++k) {
                add();
                if (i % 2 == 0) CHECK_EQ(commands, added);
            }
        }
        q.drain();
        CHECK_EQ(commands, added);
        CHECK(right);
        for (u32 k = 0; k < 1000; ++k) add();  // and may end with some waiting
    }
}
