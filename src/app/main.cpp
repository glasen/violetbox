// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// SiliconGhost front end. Started with no arguments it opens the window with
// the machine powered off and the saved settings; with arguments it powers on
// at once. With --headless (or without SDL3) both serial ports are connected
// to this terminal.
#include <atomic>
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "app/detach.h"
#include "app/options.h"
#include "app/proms.h"
#include "app/session.h"
#include "app/settings.h"
#include "core/log.h"
#include "cpu/r4000/disasm.h"

#if defined(SG_HAVE_SDL3)
#include "app/display_sdl.h"
#if defined(SG_HAVE_QT)
#include "app/qt/run_gui_qt.h"
#endif
#endif

#if !defined(_WIN32)
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

volatile std::sig_atomic_t g_interrupted = 0;
volatile std::sig_atomic_t g_next_disc = 0;

void on_stop_signal(int) { g_interrupted = 1; }

#if defined(SIGUSR1)
void on_disc_signal(int) { g_next_disc = 1; }
#endif

void dump_state(sg::mips::R4000& cpu) {
    using namespace sg::mips;
    std::fprintf(stderr, "pc=%016llx  cycles=%llu\n", static_cast<unsigned long long>(cpu.pc),
                 static_cast<unsigned long long>(cpu.cycles()));
    for (unsigned i = 0; i < 32; ++i) {
        std::fprintf(stderr, "%4s=%016llx%s", gpr_name(i), static_cast<unsigned long long>(cpu.gpr[i]),
                     (i % 4 == 3) ? "\n" : "  ");
    }
    for (unsigned reg : {cop0::Status, cop0::Cause, cop0::EPC, cop0::BadVAddr, cop0::ErrorEPC}) {
        std::fprintf(stderr, "%s=%016llx  ", cp0_name(reg), static_cast<unsigned long long>(cpu.cp0_read(reg)));
    }
    std::fprintf(stderr, "\n");
}

// Puts the terminal into character-at-a-time mode for the serial console and
// restores it on destruction. Ctrl-C keeps working.
class RawTerminal {
public:
    RawTerminal() {
#if !defined(_WIN32)
        if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &saved_) != 0) return;
        termios raw = saved_;
        raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
        raw.c_iflag &= ~static_cast<tcflag_t>(ICRNL | IXON);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        active_ = tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0;
#endif
    }
    ~RawTerminal() {
#if !defined(_WIN32)
        if (active_) tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
#endif
    }
    RawTerminal(const RawTerminal&) = delete;
    RawTerminal& operator=(const RawTerminal&) = delete;

private:
#if !defined(_WIN32)
    termios saved_{};
#endif
    bool active_ = false;
};

// Feeds terminal input to both serial ports. On POSIX the reader polls, so
// it can be stopped and joined before the machine goes away (a thread left
// blocked reading stdin would also hold up the C library's cleanup at exit).
class TerminalInput {
public:
    explicit TerminalInput(sg::ip22::Indy& machine)
        : thread_([this, &machine] {
#if !defined(_WIN32)
              while (!stop_.load(std::memory_order_relaxed)) {
                  pollfd p{STDIN_FILENO, POLLIN, 0};
                  if (poll(&p, 1, 100) <= 0) continue;
                  sg::u8 buf[256];
                  const ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
                  if (n <= 0) break;  // end of input
                  for (ssize_t i = 0; i < n; ++i) {
                      machine.serial_input(0, buf[i]);
                      machine.serial_input(1, buf[i]);
                  }
              }
#else
              int c;
              while ((c = std::getchar()) != EOF) {  // detached: must not touch *this
                  machine.serial_input(0, static_cast<sg::u8>(c));
                  machine.serial_input(1, static_cast<sg::u8>(c));
              }
#endif
          }) {
    }
    ~TerminalInput() {
        stop_.store(true, std::memory_order_relaxed);
#if !defined(_WIN32)
        thread_.join();
#else
        thread_.detach();  // a blocked console read cannot be interrupted portably
#endif
    }
    TerminalInput(const TerminalInput&) = delete;
    TerminalInput& operator=(const TerminalInput&) = delete;

private:
    std::atomic<bool> stop_{false};
    std::thread thread_;
};


// Runs in 1 ms slices of guest time. Both serial ports use the terminal.
void run_headless(sg::app::Session& session, unsigned long long max_cycles) {
    auto* machine = session.machine();
    auto& cpu = machine->cpu();
    const sg::u64 slice = static_cast<sg::u64>(machine->cycles_per_second() / 1000);
    const sg::u64 start = cpu.cycles();
    auto next_periodic = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!g_interrupted && !machine->powered_off()) {
        const sg::u64 done = cpu.cycles() - start;
        if (done >= max_cycles) break;
        if (g_next_disc) {
            g_next_disc = 0;
            machine->request_next_disc();
        }
        session.run(std::min<sg::u64>(slice, max_cycles - done));
        if (const auto now = std::chrono::steady_clock::now(); now >= next_periodic) {
            next_periodic = now + std::chrono::seconds(1);
            session.periodic();
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    sg::log::set_level(sg::log::Level::Warn);
#if defined(SIGPIPE)
    // A write to a connection the far end has closed (a forwarded port's
    // client going away) is an error to handle, not the end of the machine.
    std::signal(SIGPIPE, SIG_IGN);
#endif

    sg::app::Options options;
    std::string error;
    if (!sg::app::parse_options({argv + 1, argv + argc}, options, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    if (!options.print.empty()) {
        std::fputs(options.print.c_str(), stdout);
        return 0;
    }
    const sg::app::Settings& settings = options.settings;
    // A machine described here needs its PROM: say so before anything starts.
    if (sg::app::PromImage prom;
        options.machine_given && settings.load_elf.empty() && !sg::app::select_prom(settings, prom, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    sg::app::apply_log_level(settings.log);

#if defined(SG_HAVE_SDL3)
    // The window runs in the background, leaving the terminal free, unless
    // its messages were asked for (--log).
    std::string log_file;
    if (!options.headless && !options.foreground) {
        log_file = sg::app::user_file("siliconghost.log");
        if (sg::app::detach_from_terminal(argc, argv, log_file) == sg::app::Detach::Parent) return 0;
    }
#endif

    std::signal(SIGINT, on_stop_signal);
    std::signal(SIGTERM, on_stop_signal);  // stop cleanly (NVRAM is saved) when asked to terminate
#if defined(SIGUSR1)
    std::signal(SIGUSR1, on_disc_signal);  // next CD-ROM disc
#endif

#if defined(SG_HAVE_SDL3)
    if (!options.headless) {
        sg::app::GuiOptions gui;
        gui.settings_file = options.settings_file;
        gui.power_on = options.machine_given;  // started with a machine described: power it on
        gui.screenshot = options.screenshot;
        gui.log_file = log_file;
#if defined(SG_HAVE_QT)
        const int rc = options.imgui ? sg::app::run_gui(settings, gui, g_interrupted, g_next_disc)
                             : sg::app::run_gui_qt(settings, gui, g_interrupted, g_next_disc);
#else
        const int rc = sg::app::run_gui(settings, gui, g_interrupted, g_next_disc);
#endif
        if (rc >= 0) return rc;
        std::fprintf(stderr, "note: no window could be opened; using the serial console\n");
    }
#else
    if (!options.headless)
        std::fprintf(stderr, "note: this build has no window or sound (SDL3 was not found when it was built); "
                             "using the serial console\n");
#endif

    sg::app::Session session(settings);
    session.set_serial_output([](unsigned, sg::u8 byte) {
        std::fputc(byte, stdout);
        std::fflush(stdout);
    });
    if (!session.power_on(error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    {
        auto& machine = *session.machine();
        RawTerminal terminal;
        TerminalInput input(machine);
#if defined(SG_HAVE_SDL3)
        const bool sound = (settings.audio || settings.audio_in) && options.max_cycles == ~0ull;
        const auto audio = sound ? sg::app::start_audio(machine, {settings.audio, settings.audio_in}) : nullptr;
#endif
        if (options.trace) {
            auto& cpu = machine.cpu();
            for (unsigned long long n = 0; n < options.max_cycles && !g_interrupted && !machine.powered_off(); ++n) {
                sg::u32 inst = 0;
                const bool ok = cpu.debug_read32(cpu.pc, inst);
                std::fprintf(stderr, "%016llx: %s\n", static_cast<unsigned long long>(cpu.pc),
                             ok ? sg::mips::disassemble(inst, cpu.pc).c_str() : "<unreadable>");
                machine.run(1);
            }
        } else {
            run_headless(session, options.max_cycles);
        }
        if (machine.powered_off()) std::fprintf(stderr, "\n[powered off]\n");
        if (options.dump_state) dump_state(machine.cpu());
        if (!options.screenshot.empty() && !session.save_screenshot(options.screenshot))
            std::fprintf(stderr, "screenshot: no video signal\n");
    }
    const int exit_code = session.machine()->exit_code();
    session.power_off();
    return exit_code >= 0 ? exit_code : 0;
}
