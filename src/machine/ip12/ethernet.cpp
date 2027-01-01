// SPDX-License-Identifier: GPL-2.0-or-later
// References: what IRIX 5.3's driver and SGI's PROM do with it; NetBSD
// sys/arch/sgimips/hpc/if_sq.c.
#include "machine/ip12/ethernet.h"

#include <algorithm>

#include "core/log.h"
#include "machine/ip12/dma.h"

namespace vb::ip12 {

namespace {
constexpr u32 kEndOfFrame = 1u << 31, kTxInterrupt = 1u << 15;  // in a descriptor's count word, to send
constexpr u32 kHandedOver = 1u << 31;                           // and to receive
constexpr unsigned kTxStatusShift = 16, kRxStatusShift = 8;
constexpr std::size_t kMinFrame = 60, kMaxFrame = 1518;
}  // namespace

Ethernet::Ethernet(Bus& bus, Scheduler& scheduler, double cpu_hz, IrqCallback irq)
    : bus_(bus), scheduler_(scheduler), cpu_hz_(cpu_hz), on_irq_(std::move(irq)), tx_timer_(scheduler, [this] { transmit(); }),
      rx_timer_(scheduler, [this] { receive_waiting(); }) {}

void Ethernet::reset() {
    regs_.fill(0);
    tx_timer_.cancel();
    seeq_.reset();
    on_irq_(false);
}

void Ethernet::set_network(net::NetBackend* network) {
    network_ = network;
    rx_timer_.cancel();
}

// On a wire of 10 Mbit/s, with 24 bytes of preamble, checksum and gap.
u64 Ethernet::wire_cycles(std::size_t bytes) const {
    const double bits = 8.0 * static_cast<double>(std::max(bytes, kMinFrame) + 24);
    return static_cast<u64>(bits / (fast_io_ ? 1e9 : 10e6) * cpu_hz_) + 1;
}

// A reply comes no sooner than another machine could give it: IRIX loses
// those that arrive as the question leaves (see ip22::Hpc3).
void Ethernet::poll_network() {
    if (!network_ || rx_timer_.active() || !network_->pending()) return;
    const u64 now = scheduler_.now();
    rx_timer_.schedule_in(std::max(now, wire_free_) - now + static_cast<u64>(200e-6 * cpu_hz_) + wire_cycles(0));
}

void Ethernet::receive_waiting() {
    if (!network_) return;
    if (scheduler_.now() < wire_free_) return;  // sending again: poll_network() waits for that
    // At full speed a frame waits for the driver to have a buffer.
    if (fast_io_ && !(reg(kControl) & kReset) &&
        (!(reg(kRxStatus) & kRxActive) || !(read_descriptor(bus_, reg(kRxNext)).count & kHandedOver))) {
        rx_timer_.schedule_in(static_cast<u64>(50e-6 * cpu_hz_) + 1);
        return;
    }
    std::vector<u8> frame;
    if (!network_->receive(frame)) return;
    receive(frame);
    rx_timer_.schedule_in(wire_cycles(frame.size()));
}

void Ethernet::interrupt() {
    reg(kControl) |= kInterrupt;
    on_irq_(true);
}

void Ethernet::receive(const std::vector<u8>& frame) {
    if (!seeq_.accepts(frame.data(), frame.size()) || frame.size() > kMaxFrame) return;
    ++frames_received_;
    if (!(reg(kRxStatus) & kRxActive)) return;  // lost
    const u32 at = reg(kRxNext);
    const Descriptor d = read_descriptor(bus_, at);
    if (!(d.count & kHandedOver)) return;
    reg(kRxCurrent) = at;

    std::vector<u8> data(2 + std::max(frame.size(), kMinFrame) + 1);
    std::copy(frame.begin(), frame.end(), data.begin() + 2);
    const u8 status = Seeq8003::kRxGood | Seeq8003::kRxEndOfFrame;
    data.back() = status;
    const u32 room = d.count & kDmaCount, n = std::min(room, static_cast<u32>(data.size()));
    dma_write(bus_, d.buffer, data.data(), n);
    bus_.write<u32>(at & kDmaAddress, (d.count & ~(kHandedOver | kDmaCount)) | (room - n));

    VB_LOG(Trace, "ethernet", "received %zu bytes at %08x, left %u%s", frame.size(), at, room - n, d.last() ? ", last buffer" : "");
    const bool too_big = n < data.size();
    if (too_big) reg(kControl) |= kTooBig;
    const bool stops = too_big || d.last();
    if (!stops) reg(kRxNext) = d.next;
    reg(kRxStatus) = (stops ? 0 : kRxActive) | u32{status} << kRxStatusShift;
    if (seeq_.received(status) || stops) interrupt();
}

// Sends the frame at the next descriptor, and then the one after it.
void Ethernet::transmit() {
    if (!(reg(kTxStatus) & kTxActive)) return;
    reg(kTxPreviousFrame) = reg(kTxFrame);
    reg(kTxFrame) = reg(kTxNext);
    std::vector<u8> frame;
    Descriptor d;
    do {
        reg(kTxCurrent) = reg(kTxNext);
        d = read_descriptor(bus_, reg(kTxCurrent));
        const std::size_t at = frame.size();
        frame.resize(at + (d.count & kDmaCount));
        dma_read(bus_, d.buffer, frame.data() + at, d.count & kDmaCount);
        reg(kTxNext) = d.next;
    } while (!(d.count & kEndOfFrame) && !d.last() && frame.size() <= kMaxFrame);

    const bool whole = (d.count & kEndOfFrame) && frame.size() <= kMaxFrame;
    if (whole) {
        frame.resize(std::max(frame.size(), kMinFrame));
        ++frames_sent_;
        if (network_) network_->send(frame.data(), frame.size());
    }
    VB_LOG(Trace, "ethernet", "sent %zu bytes from %08x%s", frame.size(), reg(kTxFrame), d.last() ? ", last one" : "");
    wire_free_ = scheduler_.now() + wire_cycles(frame.size());
    const u8 status = whole ? Seeq8003::kTxDone : Seeq8003::kTxUnderflow;
    reg(kTxStatus) = (d.last() ? 0 : kTxActive) | u32{status} << kTxStatusShift;
    if (seeq_.transmitted(status, network_ != nullptr) || (d.count & kTxInterrupt)) interrupt();
    if (!d.last()) tx_timer_.schedule_in(wire_cycles(frame.size()));
}

u32 Ethernet::read(u32 offset) { return offset >= kSeeq ? seeq_.read((offset - kSeeq) / 4) : reg(offset); }

void Ethernet::write(u32 offset, u32 value) {
    if (offset >= kSeeq) return seeq_.write((offset - kSeeq) / 4, static_cast<u8>(value));
    switch (offset) {
        case kControl: {  // the interrupt and the error are cleared by writing them
            if (value & kReset) reset();
            const u32 kept = reg(kControl) & (kInterrupt | kTooBig) & ~value;
            reg(kControl) = (value & ~(kInterrupt | kTooBig)) | kept;
            if (!(kept & kInterrupt)) on_irq_(false);
            return;
        }
        case kRxStatus: reg(offset) = reg(kControl) & kReset ? 0 : value & kRxActive; return;
        case kTxStatus: {
            const bool was_active = reg(offset) & kTxActive;
            reg(offset) = reg(kControl) & kReset ? 0 : value & kTxActive;
            if (!reg(offset)) tx_timer_.cancel();
            else if (!was_active) tx_timer_.schedule_in(static_cast<u64>(2e-6 * cpu_hz_) + 1);  // after a short setup
            return;
        }
        default: reg(offset) = value; return;
    }
}

}  // namespace vb::ip12
