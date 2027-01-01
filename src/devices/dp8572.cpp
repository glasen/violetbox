// SPDX-License-Identifier: GPL-2.0-or-later
// References: National Semiconductor DP8570A/DP8572A data sheets.
#include "devices/dp8572.h"

#include <algorithm>
#include <cmath>
#include <ctime>

#include "devices/calendar.h"

namespace vb {

// The battery has kept it going: the clock runs, and shows the source's time.
Dp8572::Dp8572(int year_base) : year_base_(year_base), source_([] { return static_cast<double>(std::time(nullptr)); }) {
    mode_[0] = kClockStart | kPowerFail;
}

void Dp8572::load_counters() {
    const s64 centis = static_cast<s64>(std::floor((source_() + offset_) * 100));
    const s64 whole = (centis >= 0 ? centis : centis - 99) / 100;
    const s64 days = (whole >= 0 ? whole : whole - 86399) / 86400;
    const unsigned seconds = static_cast<unsigned>(whole - days * 86400);
    s64 year;
    unsigned month, day;
    civil_from_days(days, year, month, day);
    const unsigned day_of_year = static_cast<unsigned>(days - days_from_civil(year, 1, 1)) + 1;
    auto& r = page_[0];
    r[kHundredths] = to_bcd(static_cast<unsigned>(centis - whole * 100));
    r[kSeconds] = to_bcd(seconds % 60);
    r[kMinutes] = to_bcd(seconds / 60 % 60);
    r[kHours] = to_bcd(seconds / 3600);
    r[kDay] = to_bcd(day);
    r[kMonth] = to_bcd(month);
    r[kYear] = to_bcd(static_cast<unsigned>(((year - year_base_) % 100 + 100) % 100));
    r[kDayOfYear] = to_bcd(day_of_year % 100);
    r[kDayOfYearHundreds] = static_cast<u8>(day_of_year / 100);
    r[kWeekday] = static_cast<u8>((((days + weekday_offset_) % 7) + 7 + 4) % 7 + 1);  // 1970-01-01 was a Thursday; 1 = Sunday
}

// (SGI's PROM starts an unset clock with month and day 0.)
void Dp8572::set_time() {
    const auto& r = page_[0];
    const unsigned month = std::clamp(from_bcd(r[kMonth]), 1u, 12u), day = std::max(from_bcd(r[kDay]), 1u);
    const s64 days = days_from_civil(year_base_ + static_cast<int>(from_bcd(r[kYear])), month, day);
    const s64 seconds = days * 86400 + from_bcd(r[kHours]) * 3600 + from_bcd(r[kMinutes]) * 60 + from_bcd(r[kSeconds]);
    offset_ = static_cast<double>(seconds) + from_bcd(r[kHundredths]) / 100.0 - source_();
    weekday_offset_ = static_cast<int>((r[kWeekday] + 6 - ((days % 7) + 7 + 4) % 7) % 7);  // (it counts on its own)
}

u8& Dp8572::selected(unsigned index) {
    if (main_ & kPageSelect) return page_[1][index];
    return index <= mode_.size() && (main_ & kRegisterSelect) ? mode_[index - 1] : page_[0][index];
}

u8 Dp8572::read(unsigned index) {
    index &= 31;
    if (index == kMainStatus) return main_;
    if (running()) load_counters();
    return selected(index);
}

void Dp8572::write(unsigned index, u8 value) {
    index &= 31;
    if (index == kMainStatus) {
        main_ = value & (kRegisterSelect | kPageSelect);  // no interrupt is ever pending
        return;
    }
    const bool ran = running();
    if (ran) load_counters();  // where it stops, or what a written counter does not change
    u8& reg = selected(index);
    // The saved time follows the clock for as long as the bit is set.
    const bool saves = &reg == &page_[0][kTimeSaveControl] && ((value | reg) & kTimeSave);
    reg = value;
    const bool first_page = !(main_ & kPageSelect);
    if (saves)
        std::copy_n(&page_[0][kSeconds], kSavedMonth - kSavedSeconds + 1, &page_[0][kSavedSeconds]);
    const bool counter = first_page && index >= kFirstCounter && index <= kLastCounter;
    if (running() && (!ran || counter)) set_time();
}

}  // namespace vb
