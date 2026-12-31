// SPDX-License-Identifier: GPL-2.0-or-later
// Minimal Everest machine: one IP19 board with up to four R4400s, one MC3 memory
// board and one IO4 board with its EPC (serial ports, clock, NVRAM, flash,
// Ethernet), S1 (SCSI) and the audio option.
// Serial console, SCSI disks and network; optionally RealityEngine2 with keyboard and mouse.
#pragma once

#include <atomic>
#include <mutex>
#include <thread>
#include <array>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "core/store_port.h"
#include "cpu/r4000/r4000.h"
#include "devices/scsi_disk.h"
#include "devices/z85230.h"
#include "firmware/arcs.h"
#include "machine/ip19/audio_board.h"
#include "machine/ip19/enet.h"
#include "machine/ip19/keyboard.h"
#include "machine/ip19/roms.h"
#include "machine/ip19/s1.h"
#include "machine/ip19/venice.h"
#include "machine/machine.h"
#include "mem/bus.h"

namespace vb::ip19 {

inline constexpr std::array<unsigned, 4> kRamSizes = {128, 256, 512, 1024};

struct Config {
    std::vector<u8> cpu_prom;   // 128 KiB, at 0x1FC00000; it decides which processor board this is. Empty: the built-in PROM
    Board board = Board::IP19;  // with that one
    std::vector<u8> io4_flash;  // the IO4 board's flash, as the CPU PROM reads it
    std::vector<u8> nvram;      // 4 KiB; empty: blank
    // The system controller's virtual DIP switches, for tests: 0x10 skips the CPU PROM's self-tests.
    u16 dip_switches = 0;
    unsigned processors = 1;  // 1, 2 or 4, all on one board
    unsigned ram_mb = 128;    // one of kRamSizes
    // Several processors: each on its own thread of the host, always or while
    // two or more have work. Otherwise they take turns on one, which is
    // cheaper for idle ones and repeats exactly.
    enum class Threads { Never, WhenBusy, Always } threads = Threads::WhenBusy;
    bool jit = true;
    struct Drive {
        unsigned channel, id;
        ScsiDisk::Kind kind;
        std::string path;
    };
    std::vector<Drive> drives;
    // A CD-ROM drive as well (channel 0, ID 4), with a set of discs: the first is in it.
    bool cdrom_drive = false;
    std::vector<std::string> cdroms;
    bool graphics = false;      // a RealityEngine2 on the IO4
    bool rm5 = false;           // its raster boards: RM5 with 16 MB of texture memory; or RM4, 4 MB
    bool graphics_gpu = false;  // drawn by the host's graphics card, without which it does not start; or here (tests)
    std::vector<u8> board_rom;  // its ROM; empty: a plain one
    net::NetBackend* network = nullptr;  // null: no cable
    std::array<u8, 6> mac = {0x08, 0x00, 0x69, 0x06, 0x19, 0x01};
    // The PROM's console variable, written to a valid NVRAM at power-on: 'g' (graphics) or 'd' (serial port); 0 leaves it.
    // A new NVRAM gets a whole set of values with it.
    char console = 0;
    // For the built-in PROM: names to show, and a folder with IRIX to install, as from the network
    std::string machine_name = "SGI Onyx", cpu_name, graphics_name, install_folder;
};

class Machine final : public vb::Machine {
public:
    static constexpr double kCpuHz = cpu_hz(Board::IP19);
    static constexpr u32 kBusHz = 47619048;  // Everest bus and real-time counter
    static constexpr unsigned kMaxProcessors = 4;
    // How many cycles a processor runs at a time, and so how far it gets ahead
    // of the others (100 us), whether they take turns on one thread or have
    // threads of their own. An idle one needs some of it to be seen as idle.
    static constexpr u64 kLead = 15000;
    // The same (0.5 us) until IRIX has started them all.
    static constexpr u64 kStartTurn = 75;  // (Threads::Always ignores this, so IRIX does not start with it)
    // And while it writes to the graphics board (20 us).
    static constexpr u64 kGatherTurn = 3000;
    // After how long it is decided anew how to run them (1 ms).
    static constexpr u64 kWindow = 150000;

    explicit Machine(const Config& config);
    ~Machine() override;

    void reset() override;
    bool load_elf(const std::string& path, std::string& error) override;
    u64 run(u64 cycles) override;
    bool powered_off() const override { return powered_off_; }
    bool timing_cpu() const override;
    mips::R4000& cpu() override { return cpus_[0]->cpu; }
    unsigned processors() const override { return static_cast<unsigned>(cpus_.size()); }
    mips::R4000& processor(unsigned i) override { return cpus_[i]->cpu; }
    Progress progress() override { return {earliest(), pace_instructions_, pace_idle_}; }
    double cycles_per_second() const override { return hz_; }
    // The board's picture, or the built-in PROM's before a system has started the board.
    Display* graphics() override {
        Display* const prom = firmware_ && config_.graphics ? firmware_->picture() : nullptr;
        return prom ? prom : config_.graphics ? &venice_->raster() : nullptr;
    }
    void mouse_motion(int right, int up, unsigned buttons, int wheel = 0) override;
    void set_audio(ip22::Hpc3::AudioSink sink, ip22::Hpc3::AudioSource source) override;
    void set_network(net::NetBackend* backend) override { enet_->connect(config_.network = backend); }
    void set_fast_io(bool fast) override {
        fast_io_ = fast;
        s1_->set_fast_transfers(fast);
        enet_->set_fast(fast);
    }
    std::size_t nvram_size() const override { return nvram_.size(); }
    std::vector<u8> nvram_image() override { return nvram_; }
    void load_nvram_image(const std::vector<u8>& image) override;
    u64 nvram_changes() const override { return nvram_changes_; }
    Activity activity() const override;
    const std::vector<u8>& nvram() const { return nvram_; }
    std::span<const u8> ram() const { return ram_; }
    u32 ram_word(u32 at) const { return u32{ram_[at]} << 24 | u32{ram_[at + 1]} << 16 | u32{ram_[at + 2]} << 8 | ram_[at + 3]; }

    Keyboard& keyboard() { return *keyboard_; }
    const VeniceRaster& raster() const { return venice_->raster(); }

    // Of the windows with several processors: those run on several threads, and on one.
    std::pair<u64, u64> windows() const { return {thread_windows_, turn_windows_}; }

    unsigned prom_fixes = 0;  // functions changed in the PROM's copy, see fix_large_window_code()
    bool prom_cache_fills_skipped = false;  // see skip_cache_fills()

    // Characters the machine prints: on the IO4's console port (duart 2, channel
    // A), and on the CPU board's own port, which leads to the system controller.
    std::function<void(unsigned duart, unsigned channel, u8)> on_serial;
    std::function<void(u8)> on_cc_uart;
    std::function<void(const std::string&)> on_panel;  // a command for the front panel's display, see controller_command()
    const PanelDisplay* panel_display() const override { return &panel_; }
    // Reports accesses that nothing implements, and what the devices do. Only set it when needed: it takes time.
    void set_trace(const std::function<void(const std::string&)>& cb);

private:
    std::function<void(const std::string&)> on_trace_;
    static constexpr unsigned kNvramVersion = 1, kNvramConsole = 2, kNvramNonstop = 0x113, kNvramRequest = 0x31B, kNvramChecksum = 0x368;
    enum Request : u8 { kHalt = 1, kPowerDown, kRestart, kReboot };  // (kRestart: to the PROM's menu, what `init 0` asks for)
    // The memory board's banks, one or two in each of its halves.
    unsigned bank_mb() const { return config_.ram_mb > 256 ? 256 : 64; }
    unsigned bank_pairs() const { return config_.ram_mb / (2 * bank_mb()); }
    static constexpr u32 kProm = 0x1FC00000, kBuiltinPromSize = 512u << 10;
    static constexpr unsigned kCpuSlot = 1, kMemSlot = 2, kIo4Slot = 3;
    // Of the R10000 board, for each processor: when the cache controller answers and writes back, and its revision above that.
    static constexpr unsigned kTriggers = 0x20;
    static constexpr u32 kControllerF = 0x50000000;
    // (IRIX's graphics driver looks for a video board on VME bus 3 with the graphics as 6, on 2 with them as 5.)
    static constexpr unsigned kEpcAdapter = 1, kAudioAdapter = 2, kVmeAdapter = 3, kS1Adapter = 4, kGraphicsAdapter = 6;
    static constexpr unsigned kConsoleDuart = 2, kConsoleChannel = 0;
    static constexpr unsigned kKeyboardDuart = 0, kKeyboardChannel = 0, kMouseChannel = 1;

    struct Region final : Device {
        using Read = bool (Machine::*)(u32, unsigned, u64&);
        using Write = bool (Machine::*)(u32, unsigned, u64);
        Region(Machine& m, const char* n, Read r, Write w) : machine(m), label(n), rd(r), wr(w) {}
        const StorePort* store_port(u32 o) const override { return this == &machine.local_ ? machine.graphics_port(o) : nullptr; }
        const char* name() const override { return label; }
        bool read(u32 o, unsigned s, u64& v) override {
            const auto lock = machine.lock_devices();
            machine.empty_gatherer();
            const bool ok = (machine.*rd)(o, s, v);
            machine.check_event();
            return ok;
        }
        bool write(u32 o, unsigned s, u64 v) override {
            const auto lock = machine.lock_devices();
            machine.empty_gatherer();
            const bool ok = (machine.*wr)(o, s, v);
            machine.check_event();
            return ok;
        }
        Machine& machine;
        const char* label;
        Read rd;
        Write wr;
    };

    bool local_read(u32 off, unsigned size, u64& v);
    bool local_write(u32 off, unsigned size, u64 v);
    bool small_read(u32 off, unsigned size, u64& v);
    bool small_write(u32 off, unsigned size, u64 v);
    bool large_read(u32 off, unsigned size, u64& v);
    bool hidden_read(u32 off, unsigned size, u64& v);
    bool vme_read(u32 off, u64& v) const;
    bool large_write(u32 off, unsigned size, u64 v);
    bool hidden_write(u32 off, unsigned size, u64 v);

    // A processor with what the board has for each: the cache controller's
    // registers, the interrupts, the EAROM and the port to the system controller.
    struct Cpu {
        Cpu(Machine& m, unsigned i);
        mips::R4000 cpu;
        const unsigned number;
        std::array<u64, 2> pending{};  // interrupt levels 0-63, 64-127
        u32 cel = 0, group_mask = 0, enables = 0;
        bool compare_pending = false, uart_pending = false;
        bool sent = false;  // a character to the system controller, and no interrupt for it yet
        std::map<u32, u64> regs;  // registers that only hold a value
        std::array<u8, 0x800> earom{};
        std::vector<u64> bus_tags;
        std::deque<u8> rx;  // from the system controller
        // The write gatherer: writes to the graphics board that translated code has left here (see StorePort), in the form of
        // Venice::fifo_take(). They go on when it writes the address that empties it, uses another device, or ends its turn.
        // Closed (no room) until it writes to the board; while it is open, turns are short (kGatherTurn): the R10000's programs
        // do not say when they are done, but wait for answers. Closed again after a turn that left nothing here.
        std::array<u32, 4096> gathered;
        QueueTail gathered_tail{gathered.data(), gathered.data()};
        bool gathering() const { return gathered_tail.end != gathered.data(); }
        void close_gatherer() { gathered_tail.at = gathered_tail.end = gathered.data(); }
        std::array<StorePort, 16> graphics_ports{};  // the pages of the board's command port
        Timer compare_timer;
        // While each runs on its own thread:
        alignas(64) std::atomic<u64> at{0};      // how far it has come, for the others
        alignas(64) std::atomic<bool> lines_changed{false};  // by another one
        u64 turn_end = 0;                         // it stops here; device accesses may move it closer
        unsigned clock_reads = 0;
        void reset();
        unsigned highest() const;  // pending level
        void update_lines();
    };
    const StorePort* graphics_port(u32 off) const;
    void empty_gatherer() {  // of the processor whose turn it is, with the devices locked
        if (Cpu& p = me(); p.gathered_tail.at != p.gathered.data()) send_gathered(p);
    }
    void send_gathered(Cpu& p);
    void open_gatherer();
    void shorten_turn(u64 end) { u64& t = parallel_ ? me().turn_end : turn_end_; t = std::min(t, end); }
    void end_turn();
    Cpu& me() { return *cpus_[current_]; }  // whose access this is
    u64 now() const { return cpus_[current_]->cpu.cycles(); }  // of the processor whose turn it is
    u64 earliest() const;
    void run_turns(u64 end);
    void clock_read();
    bool all_started() const;
    // A device access may have made an event due sooner.
    void check_event();
    std::unique_lock<std::mutex> lock_devices() {
        return parallel_ ? std::unique_lock(devices_lock_) : std::unique_lock<std::mutex>();
    }
    void lines_of(Cpu& p);  // brings its interrupt lines up to date, or has it do so
    bool several_busy();
    void run_threads(u64 end);
    void run_beside_others(unsigned n);
    void wait_for_others(const Cpu& p, u64 time);
    void worker(unsigned n);
    void count_progress();

    u64 cc_read(u32 reg);
    void cc_write(u32 reg, u64 v);
    u64 config_read(unsigned slot, unsigned reg);
    void config_write(unsigned slot, unsigned reg, u64 v);
    bool epc_read(u32 off, u64& v);
    bool epc_write(u32 off, u64 v);
    u8 rtc_read(unsigned reg);
    void schedule_rtc();
    void bad_adapter();
    bool to_input_port(unsigned channel, u8 b);
    void describe_boards();
    void apply_nvram_settings();
    u8 nvram_checksum() const;
    void sum_nvram();
    // With the built-in PROM (builtin_prom.cpp):
    void use_builtin_prom();
    void leave_as_prom();  // at a reset: the machine as its PROMs leave it
    void write_tables();
    std::optional<std::pair<u8, bool>> prom_input();
    void fix_large_window_code();
    void skip_cache_fills();

    u64 rtc() const;
    void send_interrupt(u32 vector);
    void schedule_compare(Cpu& p);
    u32 compare(const Cpu& p) const;
    void set_epc_source(u32 bit, bool level);
    void epc_changed(u32 before);
    void uart_to_controller(u8 byte);
    void run_uart();
    void controller_command();
    PanelDisplay panel_;
    void to_cc_uart(const std::string& s);
    void trace(const char* what, u64 where, unsigned size, u64 value, bool write);

    Config config_;
    const Board board_;
    const double hz_;
    ip22::Hpc3::AudioSink audio_sink_;
    ip22::Hpc3::AudioSource audio_source_;
    std::vector<u8> ram_, nvram_;
    Bus bus_;
    Scheduler scheduler_;
    std::vector<std::unique_ptr<Cpu>> cpus_;
    static inline thread_local unsigned current_ = 0;  // the processor this thread runs
    std::mutex devices_lock_;
    std::vector<std::thread> workers_;  // for all but processor 0
    std::atomic<unsigned> window_{0}, running_{0};  // counts the windows; the workers still in this one
    std::atomic<u64> window_end_{0};
    std::atomic<bool> quit_{false};
    bool parallel_ = false;
    std::array<u64, kMaxProcessors> window_cycles_{}, window_idle_{};
    bool threads_next_ = false, started_all_ = false;  // (until a reset)
    u64 thread_windows_ = 0, turn_windows_ = 0;
    u64 turn_end_ = 0, others_ = ~u64{0};  // of this turn: its end, and the time of the next furthest behind
    std::array<u64, kMaxProcessors> seen_instructions_{}, seen_idle_{};
    u64 pace_instructions_ = 0, pace_idle_ = 0;
    Region local_, small_, large_, hidden_;
    bool ready_ = false;  // the constructor is done

    // CPU board
    u64 rtc_start_ = 0;  // the bus clock counter starts at a reset; the PROM checks that
    std::array<std::array<u64, 256>, 16> cfg_{};
    Timer controller_timer_, uart_timer_, serial_timer_, rtc_timer_;

    // System controller, at the other end of the processors' ports
    unsigned asked_ = 0;  // the processor last asked to be the boot master
    std::string command_;
    bool in_command_ = false, master_known_ = false;

    // IO4
    std::vector<u8> map_ram_;
    std::array<Z85230, 3> duarts_;
    bool fast_io_ = false;
    std::optional<S1> s1_;  // these five are made anew at a reset
    std::optional<Enet> enet_;
    std::optional<Venice> venice_;
    std::optional<Keyboard> keyboard_;
    std::optional<AudioBoard> audio_;
    std::vector<std::unique_ptr<ScsiDisk>> disks_;
    std::map<u32, u64> epc_regs_;
    u32 epc_status_ = 0, epc_mask_ = 0, epc_reset_ = 0;
    unsigned rtc_index_ = 0, xram_page_ = 0;
    std::array<u8, 128> rtc_regs_{};
    std::time_t started_ = std::time(nullptr);
    u64 nvram_changes_ = 0;
    unsigned buttons_ = 0;  // held, as mouse_motion() has them
    std::unique_ptr<firmware::Arcs> firmware_;  // the built-in PROM, else null
    std::deque<std::pair<u8, bool>> prom_input_;  // for it, see prom_input()
    std::vector<u8> prom_mouse_;
    std::atomic<bool> reset_pending_{false};
    bool powered_off_ = false;
};

}  // namespace vb::ip19
