// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/enet.h"

#include <algorithm>
#include <utility>

namespace sg::ip19 {

namespace {
constexpr u32 kSeeqBase = 0xA200, kTxBase = 0xA250, kRxBase = 0xA2A0, kLoopback = 0x8010;
enum : unsigned { kBaseLow, kBaseHigh, kLimit, kIndex, kTop };  // of a ring's registers
constexpr u32 kData = 2, kStatus = 2044;
constexpr std::size_t kMinFrame = 60, kMaxFrame = 1514;  // without the frame check sequence
constexpr double kBitsPerSecond = 10e6;

// The Seeq's register behind one of the EPC's: here the transmit command comes before the receive command.
unsigned seeq_register(u32 off) {
    const unsigned reg = (off - kSeeqBase) >> 3 & 7;
    return reg < 6 ? reg : reg ^ 1;
}
}  // namespace

Enet::Enet(Scheduler& scheduler, double cpu_hz, Bus& bus, std::function<void(bool)> interrupt)
    : bus_(bus), interrupt_(std::move(interrupt)), cpu_hz_(cpu_hz),
      send_timer_(scheduler, [this] { send_one(); }),
      receive_timer_(scheduler, [this] { collect(); }),
      hold_off_timer_(scheduler, [this] {
          event_ = false;
          interrupt_(true);
      }) {}

u64 Enet::cycles(std::size_t bytes) const {
    const std::size_t wire = std::max(bytes, kMinFrame) + 24;  // preamble, check sequence and gap
    return static_cast<u64>(static_cast<double>(wire) * 8 / kBitsPerSecond * cpu_hz_);
}

u32 Enet::read(u32 off) {
    if (off < 0xA000) return 0;  // collision counters and the transceiver's state
    if (off < kTxBase) return seeq_.read(seeq_register(off));
    const Ring& r = off < kRxBase ? tx_ : rx_;
    const unsigned reg = (off - (off < kRxBase ? kTxBase : kRxBase)) >> 3 & 7;
    return reg == kIndex ? r.index : r.regs[reg];
}

void Enet::write(u32 off, u32 v) {
    if (off < 0xA000) {
        if (off == kLoopback) loopback_ = v & 1;
        return;
    }
    if (off < kTxBase) {
        if (off >= kSeeqBase + 0x40) return;
        seeq_.write(seeq_register(off), static_cast<u8>(v));
        return;
    }
    const bool sends = off < kRxBase;
    Ring& r = sends ? tx_ : rx_;
    const unsigned reg = (off - (sends ? kTxBase : kRxBase)) >> 3 & 7;
    r.regs[reg] = v;
    switch (reg) {
        case kBaseLow: r.base = (r.base & ~u64{0xFFFFFFFF}) | v; break;
        case kBaseHigh: r.base = (r.base & 0xFFFFFFFF) | u64{v & 0xFF} << 32; break;
        case kLimit: r.limit = v & 7; break;
        case kIndex: r.index = v & r.mask(); break;
        case kTop: r.top = v & r.mask(); break;
        default: break;
    }
    if (sends) start_sending();
}

void Enet::reset_bits(u32 bits, bool set, u32 now) {
    reset_ = now;
    if (bits & kResetSeeq) {
        seeq_.reset();
        send_timer_.cancel();
        if (!set) start_sending();
    }
    if (!(bits & kArm)) return;
    armed_ = set;
    if (!set) {
        hold_off_timer_.cancel();
        interrupt_(false);
    } else if (event_) {
        event();
    }
}

void Enet::event() {
    event_ = true;
    if (!armed_ || hold_off_timer_.active()) return;
    static constexpr double kHoldOffSeconds[4] = {2.5e-3, 1.5e-3, 0.8e-3, 1e-6};
    hold_off_timer_.schedule_in(static_cast<u64>(kHoldOffSeconds[(reset_ & kHoldOff) >> 7] * cpu_hz_));
}

void Enet::start_sending() {
    if (send_timer_.active() || tx_.index == tx_.top || (reset_ & kResetSeeq)) return;
    sending_.clear();
    if (const u8* const b = bus_.host_read_ptr(tx_.buffer())) {
        const std::size_t length = std::min<std::size_t>(b[0] | (b[1] & 7) << 8, kMaxFrame);
        sending_.assign(b + kData, b + kData + length);
    }
    send_timer_.schedule_in(cycles(sending_.size()));
}

void Enet::send_one() {
    const u8 status[4] = {0, Seeq8003::kTxDone, 0, 0};
    bus_.write_block(tx_.buffer() + kStatus, status, sizeof status);
    tx_.advance();
    ++frames_sent;
    sending_.resize(std::max(sending_.size(), kMinFrame));
    if (loopback_) take_in(sending_.data(), sending_.size());
    else if (net_) net_->send(sending_.data(), sending_.size());
    if (seeq_.transmitted(Seeq8003::kTxDone, net_ != nullptr || loopback_)) event();
    seeq_.read(7);  // the EPC collects the status
    start_sending();
}

void Enet::collect() {
    if (!net_ || !net_->pending()) return;
    if (reset_ & kResetSeeq || rx_.index == rx_.top) {  // held, or no buffer: they wait outside
        receive_timer_.schedule_in(static_cast<u64>(cpu_hz_ * 1e-3));
        return;
    }
    std::vector<u8> frame;
    if (!net_->receive(frame)) return;
    take_in(frame.data(), frame.size());
    receive_timer_.schedule_in(cycles(frame.size()));
}

void Enet::take_in(const u8* frame, std::size_t length) {
    if (length > kMaxFrame || rx_.index == rx_.top || !seeq_.accepts(frame, length)) return;
    std::vector<u8> padded(frame, frame + length);
    padded.resize(std::max(length, kMinFrame));
    constexpr u8 kGood = Seeq8003::kRxGood | Seeq8003::kRxEndOfFrame;
    const u8 status[4] = {0, kGood, static_cast<u8>(padded.size() >> 8), static_cast<u8>(padded.size())};
    bus_.write_block(rx_.buffer() + kData, padded.data(), static_cast<u32>(padded.size()));
    bus_.write_block(rx_.buffer() + kStatus, status, sizeof status);
    rx_.advance();
    ++frames_received;
    if (seeq_.received(kGood)) event();
    seeq_.read(6);  // the EPC collects the status
}

}  // namespace sg::ip19
