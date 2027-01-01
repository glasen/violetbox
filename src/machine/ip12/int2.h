// SPDX-License-Identifier: GPL-2.0-or-later
// INT2, the Indigo's interrupt controller: two groups of eight interrupts
// ("local 0" and "local 1"), each with a status and a mask, a third group
// that is mapped into them, and an 8254 whose counters 0 and 1 interrupt the
// processor by lines of their own.
//
// (The later chip of the Indy and the Indigo2, which has the serial ports and
// more besides, is ip22::Ioc2.)
#pragma once

#include <array>
#include <functional>

#include "core/scheduler.h"
#include "core/types.h"
#include "devices/pit8254.h"

namespace vb::ip12 {

class Int2 {
public:
    enum Local0 : unsigned {
        kFifo = 0, kParallel = 1, kScsi = 2, kEthernet = 3, kGraphicsDma = 4, kSerial = 5, kGraphics = 6, kMapped0 = 7,
    };
    enum Local1 : unsigned {
        kLightGraphics = 1,  // not an interrupt: set while there is no Express graphics board (LG1, or none)
        kMapped1 = 3, kDsp = 4, kAcFail = 5, kVideo = 6, kRetrace = 7,
    };
    enum Mapped : unsigned { kVerticalStatus = 0 };  // high while the screen is blanked
    // Registers, in steps of 4 bytes
    enum Reg : unsigned {
        kStatus0, kMask0, kStatus1, kMask1, kMapStatus, kMapMask0, kMapMask1, kConfig, kTimerClear, kError,
        kPit = 12,
        kRegisters = 16,
    };
    enum Line : unsigned { kLocal0, kLocal1, kTimer0, kTimer1, kLines };
    using LineCallback = std::function<void(Line line, bool level)>;

    Int2(Scheduler& scheduler, double cpu_hz);

    void reset();
    u8 read(unsigned reg);
    void write(unsigned reg, u8 value);

    void set_local0(Local0 source, bool level) { set(status_[0], source, level); }
    void set_local1(Local1 source, bool level) { set(status_[1], source, level); }
    void set_mapped(Mapped source, bool level) { set(map_status_, source, level); }
    // The retrace interrupt is held until the system clears it.
    void latch_retrace() { set(status_[1], kRetrace, true); }
    void set_line_callback(LineCallback cb) { on_line_ = std::move(cb); }
    Pit8254& pit() { return pit_; }

private:
    void set(u8& status, unsigned bit, bool level);
    void update();

    Pit8254 pit_;
    std::array<u8, 2> status_{}, mask_{}, map_mask_{};
    u8 map_status_ = 0, config_ = 0;
    std::array<bool, 2> timer_{};    // interrupts of counters 0 and 1, held until cleared
    bool programming_pit_ = false;   // its outputs change, but by no count
    std::array<bool, kLines> lines_{};
    LineCallback on_line_;
};

}  // namespace vb::ip12
