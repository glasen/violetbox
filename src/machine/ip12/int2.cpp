// SPDX-License-Identifier: GPL-2.0-or-later
// References: NetBSD sys/arch/sgimips/dev/int.c, int2reg.h; MAME sgi/int2.cpp.
#include "machine/ip12/int2.h"

#include "core/log.h"

namespace vb::ip12 {

namespace {
constexpr double kPitClock = 1.0e6;  // counter 2's; its output clocks counters 0 and 1
constexpr u8 kConfigBits = 0x1F;
constexpr u8 kHoldRetrace = 1u << 3;  // (configuration) 0 clears the retrace interrupt

void set_bit(u8& bits, unsigned bit, bool level) { bits = static_cast<u8>(level ? bits | 1u << bit : bits & ~(1u << bit)); }
}  // namespace

Int2::Int2(Scheduler& scheduler, double cpu_hz) : pit_(scheduler, cpu_hz, {0.0, 0.0, kPitClock}) {
    pit_.set_quiet(2, true);  // of counter 2 only the rate matters
    pit_.set_output_callback([this](unsigned counter, bool level) {
        if (counter >= timer_.size() || !level || programming_pit_) return;
        timer_[counter] = true;
        update();
    });
}

void Int2::reset() {
    pit_.reset();
    pit_.set_clock(0, 0);
    pit_.set_clock(1, 0);
    status_ = mask_ = map_mask_ = {};
    map_status_ = config_ = 0;
    timer_ = {};
    update();
}

void Int2::set(u8& status, unsigned bit, bool level) {
    set_bit(status, bit, level);
    update();
}

void Int2::update() {
    set_bit(status_[0], kMapped0, map_status_ & map_mask_[0]);
    set_bit(status_[1], kMapped1, map_status_ & map_mask_[1]);
    const std::array<bool, kLines> now = {(status_[0] & mask_[0]) != 0, (status_[1] & mask_[1]) != 0, timer_[0], timer_[1]};
    for (unsigned i = 0; i < kLines; ++i) {
        if (now[i] == lines_[i]) continue;
        lines_[i] = now[i];
        if (on_line_) on_line_(static_cast<Line>(i), now[i]);
    }
}

u8 Int2::read(unsigned reg) {
    switch (reg) {
        case kStatus0: return status_[0];
        case kMask0: return mask_[0];
        case kStatus1: return status_[1];
        case kMask1: return mask_[1];
        case kMapStatus: return map_status_;
        case kMapMask0: return map_mask_[0];
        case kMapMask1: return map_mask_[1];
        case kConfig: return config_;
        case kPit: case kPit + 1: case kPit + 2: return pit_.read(reg - kPit);
        default: return 0;
    }
}

void Int2::write(unsigned reg, u8 value) {
    switch (reg) {
        case kMask0: mask_[0] = value; break;
        case kMask1: mask_[1] = value; break;
        case kMapMask0: map_mask_[0] = value; break;
        case kMapMask1: map_mask_[1] = value; break;
        case kConfig:
            config_ = value & kConfigBits;
            if (!(value & kHoldRetrace)) set_bit(status_[1], kRetrace, false);
            break;
        case kTimerClear:
            for (unsigned i = 0; i < timer_.size(); ++i)
                if (value & 1u << i) timer_[i] = false;
            break;
        case kPit: case kPit + 1: case kPit + 2: case kPit + 3: {
            programming_pit_ = true;
            pit_.write(reg - kPit, value);
            const double hz = pit_.output_frequency(2);
            pit_.set_clock(0, hz);
            pit_.set_clock(1, hz);
            programming_pit_ = false;
            return;
        }
        default: VB_LOG(Debug, "int2", "write to register %u = %02x", reg, value); return;
    }
    update();
}

}  // namespace vb::ip12
