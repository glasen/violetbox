// SPDX-License-Identifier: GPL-2.0-or-later
// National DP8572A real-time clock, the Indigo's: 32 byte registers in two
// pages, the second one plain memory. In the first the bit RS of the main
// status register chooses what lies at 1 to 4.
//
// The time comes from a source (the host's clock plus guest time) and an
// offset that setting the clock changes. Software stops the clock, writes the
// counters and starts it again; while it is stopped they keep what was
// written. To read a time that does not move meanwhile, software has it copied
// to the time save registers.
//
// Not modelled: interrupts (IRIX uses none of them), the 12-hour mode and the
// two timers' counting.
#pragma once

#include <array>
#include <functional>

#include "core/types.h"

namespace vb {

class Dp8572 {
public:
    enum Reg : unsigned {
        kMainStatus = 0x00,
        kRealTimeMode = 0x01, kOutputMode = 0x02, kIntControl0 = 0x03, kIntControl1 = 0x04,  // RS = 1
        kTimeSaveControl = 0x04,                                                             // RS = 0
        kHundredths = 0x05, kSeconds, kMinutes, kHours, kDay, kMonth, kYear,
        kDayOfYear = 0x0C, kDayOfYearHundreds = 0x0D, kWeekday = 0x0E,
        kSavedSeconds = 0x19, kSavedMinutes, kSavedHours, kSavedDay, kSavedMonth,
    };
    static constexpr u8 kRegisterSelect = 0x40, kPageSelect = 0x80;  // main status
    static constexpr u8 kClockStart = 0x08, kPowerFail = 0x10;       // real time mode
    static constexpr u8 kTimeSave = 0x80;                            // time save control

    // The year register counts from `year_base`.
    explicit Dp8572(int year_base);

    // Seconds since the Unix epoch (UTC), fractional; must not go backwards.
    void set_time_source(std::function<double()> source) { source_ = std::move(source); }

    u8 read(unsigned index);
    void write(unsigned index, u8 value);

private:
    static constexpr unsigned kFirstCounter = kHundredths, kLastCounter = kWeekday;
    bool running() const { return (mode_[0] & kClockStart) != 0; }
    void load_counters();    // from the time
    void set_time();         // from the counters
    u8& selected(unsigned index);

    int year_base_;
    std::function<double()> source_;
    double offset_ = 0;  // the clock's time - the source's
    int weekday_offset_ = 0;  // days from the date's weekday to the one shown
    u8 main_ = 0;
    std::array<u8, 4> mode_{};                     // RS = 1: registers 1 to 4
    std::array<std::array<u8, 32>, 2> page_{};     // registers 1 to 4 of the first: RS = 0
};

}  // namespace vb
