// SPDX-License-Identifier: GPL-2.0-or-later
#include "devices/wd95a.h"

#include <algorithm>
#include <cstdio>

namespace sg {

namespace {
// Register numbers (an even number each; on the IO4 they are 8 bytes apart)
enum : unsigned { kCtl = 0 };
enum : unsigned { kCdbSize1 = 12, kCdbSize2 = 14, kSc0 = 26, kSc1 = 28, kProgramAddress = 34, kProgramPort = 36,
                 kVersion = 72 };  // setup mode
enum : unsigned {                                                                                                   // normal mode
    kIsr = 4, kStopu = 6, kUei = 8, kIsrMask = 10, kStopuMask = 12, kUeiMask = 14, kSqadr = 20, kDestId = 26, kSrcId = 28,
    kFlag = 30, kCount0 = 32, kStatusReg = 40, kFifoStatus = 42, kDpr = 64,
};
constexpr u8 kCtlSetup = 0x01, kCtlAbort = 0x02, kCtlKill = 0x04, kCtlLoad = 0x08, kCtlLoadLast = 0x10, kCtlReset = 0x20;
constexpr u8 kIsrStop = 0x01, kIsrStopu = 0x04, kIsrUei = 0x08, kIsrBusy = 0x10, kIsrInt = 0x80;
constexpr u8 kStopuAbort = 0x01, kStopuTimeout = 0x02, kStopuCount = 0x10;
constexpr u8 kUeiDisconnect = 0x04;
}  // namespace

Wd95a::Wd95a(Scheduler& scheduler, double cycles_per_us)
    : scheduler_(scheduler), cycles_per_us_(cycles_per_us), timer_(scheduler, [this] { run(); }) {}

void Wd95a::continue_soon(double us) {
    if (running_ && !timer_.active()) timer_.schedule_in(static_cast<u64>(us * cycles_per_us_) + 1);
}

// ---- Host interface ---------------------------------------------------------

u8 Wd95a::isr() const {
    u8 v = isr_;
    if (stopu_ & normal_[kStopuMask]) v |= kIsrStopu;
    if (uei_ & normal_[kUeiMask]) v |= kIsrUei;
    if (v & normal_[kIsrMask]) v |= kIsrInt;
    return v;
}

void Wd95a::update_irq() {
    const bool level = (isr() & kIsrInt) != 0;
    if (level == irq_) return;
    irq_ = level;
    if (irq_cb_) irq_cb_(level);
}

u8 Wd95a::read(unsigned reg) {
    if (reg >= 128) return 0;
    if (setup_mode_) {
        if (reg == kSc0 || reg == kSc1) return 0;  // the bus lines, all released
        if (reg == kVersion) return 0x20;          // single-ended bus
        if (reg >= kProgramPort && reg < kProgramPort + 8)
            return static_cast<u8>(program_[setup_[kProgramAddress] & 0x7F] >> (4 * (reg - kProgramPort)));
        return setup_[reg];
    }
    const u32 count = counts_.empty() ? 0 : counts_.front().bytes;
    switch (reg) {
        case kIsr: return isr();
        case kStopu: return stopu_;
        case kUei: return uei_;
        case kSqadr: return pc_;
        case kCount0: return static_cast<u8>(count);
        case kCount0 + 2: return static_cast<u8>(count >> 8);
        case kCount0 + 4: return static_cast<u8>(count >> 16);
        case kStatusReg: return static_cast<u8>((counts_.empty() ? 0 : 1) | (counts_.size() > 1 ? 2 : 0) | (running_ ? 4 : 0));
        case kSrcId: case kFifoStatus: return 0;
        default: return normal_[reg];
    }
}

void Wd95a::load_count(bool last, bool clear) {
    const u32 n = count_holding_[0] | u32{count_holding_[1]} << 8 | u32{count_holding_[2]} << 16;
    count_holding_ = {};
    if (clear) counts_.clear();
    else if (counts_.size() < 2) counts_.push_back({n, last});
    continue_soon();
}

void Wd95a::write(unsigned reg, u8 v) {
    if (reg >= 128) return;
    if (reg == kCtl) {
        setup_mode_ = v & kCtlSetup;
        if (v & kCtlReset) bus_reset();
        if (v & (kCtlAbort | kCtlKill)) {
            running_ = false;
            timer_.cancel();
            stopu_ |= kStopuAbort;
        }
        if (v & (kCtlLoad | kCtlLoadLast)) load_count(v & kCtlLoadLast, (v & kCtlLoad) && (v & kCtlLoadLast));
        update_irq();
        return;
    }
    if (setup_mode_) {
        if (reg >= kProgramPort && reg < kProgramPort + 8) {
            const unsigned shift = 4 * (reg - kProgramPort);  // four ports, two apart: 0, 8, 16, 24
            u32& word = program_[setup_[kProgramAddress] & 0x7F];
            word = (word & ~(0xFFu << shift)) | u32{v} << shift;
            if (shift == 24) ++setup_[kProgramAddress];
        } else setup_[reg] = v;
        return;
    }
    switch (reg) {
        case kIsr: isr_ &= ~v; break;
        case kStopu: stopu_ &= ~v; break;
        case kUei: uei_ &= ~v; break;
        case kSqadr:
            pc_ = v & 0x7F;
            running_ = true;
            continue_soon();
            break;
        case kCount0: case kCount0 + 2: case kCount0 + 4: count_holding_[(reg - kCount0) / 2] = v; break;
        default: normal_[reg] = v; break;
    }
    update_irq();
}

void Wd95a::bus_reset() {
    for (ScsiTarget* t : targets_)
        if (t) t->bus_reset();
    target_ = nullptr;
    running_ = false;
    timer_.cancel();
    counts_.clear();
}

// ---- The program --------------------------------------------------------------
//
// Bits 28-27 say what the result of the operation (bits 18-0) does:
//   00 true: jump      01 false: jump     (to bits 25-19; otherwise go on)
//   10 true: stop      11 false: stop
// A stop leaves the instruction's own address in SQADR.

void Wd95a::run() {
    for (unsigned n = 0; running_ && n < 1000; ++n) {
        const u32 word = program_[pc_];
        const Outcome r = execute(word & 0x7FFFF);
        if (r == Outcome::Wait) return;
        if (r == Outcome::Halt) break;  // running_ is off
        const unsigned type = word >> 27 & 3;
        const bool act = (r == Outcome::True) == ((type & 1) == 0);
        if (act && (type & 2)) {
            running_ = false;
            isr_ |= kIsrStop;
        } else pc_ = act ? word >> 19 & 0x7F : (pc_ + 1) & 0x7F;
    }
    if (running_) {
        if (on_trace) on_trace("wd95a: the program does not end");
        halt_unexpectedly(kStopuAbort);
    }
    update_irq();
}

void Wd95a::halt_unexpectedly(u8 stopu) {
    running_ = false;
    stopu_ |= stopu;
}

// Operations: a kind (bits 18-13), a bus phase or function (12-10) and an
// operand (9-0): dual-port register in 5-1, count or value from bit 6 up.
Wd95a::Outcome Wd95a::execute(u32 op) {
    const unsigned kind = op >> 13, function = op >> 10 & 7, reg = op >> 1 & 0x1F, value = op >> 6 & 0xF;
    const auto result = [](bool b) { return b ? Outcome::True : Outcome::False; };
    switch (kind) {
        case 0x01: case 0x03: case 0x05:  // a bit of the FLAG register
        case 0x21: case 0x23: case 0x25:
            return result(normal_[kFlag] >> (kind >> 1 & 3) & 1);
        case 0x10: case 0x2C: return transfer(function, reg, value);
        case 0x12: return Outcome::False;  // a further message, only after reselection
        case 0x20: return result(phase() == function);
        case 0x26: return result(normal_[kDpr + 2 * reg] == (op >> 6 & 0x7F));
        case 0x29: return Outcome::True;  // after a data phase
        case 0x2D: return control(function, !(op & 1));
        default: break;
    }
    if (on_trace) {
        char s[80];
        std::snprintf(s, sizeof s, "wd95a: unknown instruction %08x at %02x", program_[pc_], pc_);
        on_trace(s);
    }
    halt_unexpectedly(kStopuAbort);
    return Outcome::Halt;
}

Wd95a::Outcome Wd95a::control(unsigned function, bool data) {
    switch (function) {
        case 1: return select(false);
        case 2: return select(true);
        case 4: return data ? data_phase() : Outcome::True;
        case 5: atn_ = messages_wanted_ = true; return Outcome::True;
        case 6: atn_ = false; return Outcome::True;
        case 7:  // release ACK: after the last message the target leaves the bus
            if (status_sent_ && message_in_.empty()) target_ = nullptr;
            return Outcome::True;
        default: return Outcome::True;
    }
}

Wd95a::Outcome Wd95a::select(bool atn) {
    target_ = targets_[normal_[kDestId] & 15];
    atn_ = messages_wanted_ = atn;
    have_command_ = status_sent_ = data_out_ = false;
    lun_ = 0;
    message_out_.clear();
    message_in_.clear();
    cdb_.clear();
    data_.clear();
    data_at_ = 0;
    if (target_) return Outcome::True;
    halt_unexpectedly(kStopuTimeout);  // reported at once, not after the programmed time
    return Outcome::Halt;
}

unsigned Wd95a::phase() const {
    if (!target_) return kBusFree;
    if (!message_in_.empty()) return kMessageIn;
    if (messages_wanted_) return kMessageOut;
    if (!have_command_) return kCommand;
    if (data_at_ < data_.size()) return data_out_ ? kDataOut : kDataIn;
    return status_sent_ ? kMessageIn : kStatus;
}

// Bytes between the dual-port registers and the bus.
Wd95a::Outcome Wd95a::transfer(unsigned wanted, unsigned reg, unsigned count) {
    if (phase() != wanted) return Outcome::False;
    u8* const r = &normal_[kDpr];
    const auto at = [&](unsigned i) -> u8& { return r[2 * ((reg + i) & 0x1F)]; };
    switch (wanted) {
        case kMessageOut:
            for (unsigned i = 0; i < count; ++i) message_out_.push_back(at(i));
            break;
        case kMessageIn:
            for (unsigned i = 0; i < count; ++i) {
                if (message_in_.empty()) return Outcome::False;
                at(i) = message_in_.front();
                message_in_.pop_front();
            }
            break;
        case kCommand: {
            const unsigned length = count == 15 ? group_length(at(0), setup_[kCdbSize1], setup_[kCdbSize2]) : count;
            for (unsigned i = 0; i < length; ++i) cdb_.push_back(at(i));
            start_command();
            break;
        }
        case kStatus:
            at(0) = status_;
            status_sent_ = true;
            message_in_.push_back(0x00);  // COMMAND COMPLETE
            break;
        default: return Outcome::False;
    }
    // ATN was released before the last byte: the target has all messages.
    if (wanted == kMessageOut && !atn_) {
        messages_wanted_ = false;
        message_done();
    }
    return Outcome::True;
}

unsigned Wd95a::group_length(u8 opcode, u8 size1, u8 size2) {
    switch (opcode >> 5) {
        case 0: return 6;
        case 1: case 2: return 10;
        case 5: return 12;
        case 3: return (size1 & 15) + 1u;
        case 4: return (size1 >> 4) + 1u;
        case 6: return (size2 & 15) + 1u;
        default: return (size2 >> 4) + 1u;
    }
}

// The target acts on the messages it was sent. Transfer agreements are
// accepted as proposed, except for wide transfers: these targets have 8 bits.
void Wd95a::message_done() {
    const std::vector<u8> m = std::move(message_out_);
    message_out_.clear();
    for (std::size_t i = 0; i < m.size(); ++i) {
        if (m[i] & 0x80) lun_ = m[i] & 7;
        else if (m[i] >= 0x20 && m[i] < 0x30) ++i;  // queue tag
        else if (m[i] == 0x01 && i + 1 < m.size()) {
            const std::size_t end = std::min(m.size(), i + 2 + m[i + 1]);
            std::vector<u8> answer(m.begin() + static_cast<std::ptrdiff_t>(i), m.begin() + static_cast<std::ptrdiff_t>(end));
            if (answer.size() >= 4 && answer[2] == 0x03) answer[3] = 0;
            message_in_.insert(message_in_.end(), answer.begin(), answer.end());
            i = end - 1;
        } else if (m[i] == 0x06 || m[i] == 0x0C) {  // ABORT, BUS DEVICE RESET
            if (m[i] == 0x0C && target_) target_->bus_reset();
            target_ = nullptr;
            uei_ |= kUeiDisconnect;
            return;
        }
    }
}

void Wd95a::start_command() {
    have_command_ = true;
    if (lun_) cdb_[1] = static_cast<u8>((cdb_[1] & 0x1F) | lun_ << 5);
    cdb_.resize(std::max<std::size_t>(cdb_.size(), 16));
    ScsiTarget::Result r = target_->command(cdb_.data(), static_cast<unsigned>(cdb_.size()));
    status_ = r.status;
    data_out_ = r.data_out_length != 0;
    data_ = std::move(r.data_in);
    if (data_out_) data_.assign(r.data_out_length, 0);
    data_at_ = 0;
}

// Moves data until the target has no more or the transfer count is used up. A
// count that is not the last one interrupts when it is done, so that the host
// can load the next.
Wd95a::Outcome Wd95a::data_phase() {
    const unsigned now = phase();
    if (now != kDataIn && now != kDataOut) return Outcome::True;
    if (counts_.empty()) return Outcome::Wait;
    Count& c = counts_.front();
    if (c.bytes == 0) {
        halt_unexpectedly(kStopuCount);
        return Outcome::Halt;
    }
    const u32 n = static_cast<u32>(std::min<std::size_t>(c.bytes, data_.size() - data_at_));
    u8* const p = data_.data() + data_at_;
    const u32 moved = data_out_ ? from_memory_(p, n) : to_memory_(p, n);
    if (moved == 0) return Outcome::Wait;  // the host's DMA channel is not started yet
    data_at_ += moved;
    c.bytes -= moved;
    if (c.bytes == 0 && !c.last) {
        counts_.pop_front();
        if (counts_.empty()) isr_ |= kIsrBusy;
        update_irq();
    }
    if (data_at_ == data_.size() && data_out_) status_ = target_->finish_data_out(cdb_.data(), data_);
    timer_.schedule_in(static_cast<u64>(cycles_per_us_ * (1 + moved / 20.0)));  // 20 MB/s
    return Outcome::Wait;
}

}  // namespace sg
