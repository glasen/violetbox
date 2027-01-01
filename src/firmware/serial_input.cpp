// SPDX-License-Identifier: GPL-2.0-or-later
#include "firmware/serial_input.h"

#include <array>

namespace vb::firmware {

namespace {

// The keyboard's codes as those of a PC's (set 1), which the PROM reads; kFar: with E0 in front.
constexpr u16 kFar = 0x100;
constexpr std::array<u16, 110> kPcCodes = {
    0, 0, 0x1D, 0x3A, 0x36, 0x2A, 0x01, 0x02, 0x0F, 0x10,                             // 0: -, -, Ctrl, Caps Lock, both Shifts, Esc, 1, Tab, q
    0x1E, 0x1F, 0, 0x03, 0x04, 0x11, 0x12, 0x20, 0x21, 0x2C,                          // 10: a s - 2 3 w e d f z
    0x2D, 0x05, 0x06, 0x13, 0x14, 0x22, 0x23, 0x2E, 0x2F, 0x07,                       // 20: x 4 5 r t g h c v 6
    0x08, 0x15, 0x16, 0x24, 0x25, 0x30, 0x31, 0x09, 0x0A, 0x17,                       // 30: 7 y u j k b n 8 9 i
    0x18, 0x26, 0x27, 0x32, 0x33, 0x0B, 0x0C, 0x19, 0x1A, 0x28,                       // 40: o l ; m , 0 - p [ '
    0x1C, 0x34, 0x35, 0x0D, 0x29, 0x1B, 0x2B, 0x4F, 0x52, 0,                          // 50: Enter . / = ` ] \ pad 1, pad 0, -
    0x0E, 0, 0x4B, 0x50, 0x51, 0x53, 0x47, 0x48, 0x4C, 0x4D,                          // 60: Backspace, Delete, the pad's 4 2 3 . 7 8 5 6
    0, 0, 0, kFar | 0x50, 0x49, 0x4A, 0, 0, 0, 0,                                     // 70: down (73), pad 9, pad -
    kFar | 0x48, kFar | 0x1C, 0x39, 0, 0, 0x1D, 0, 0, 0, 0,                           // 80: up, pad Enter, space, both Alts, Ctrl
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,                                                     // 90
    0, 0, 0, 0, 0, 0, 0, kFar | 0x35, 0x37, 0x4E,                                     // 100: pad / * +
};

}  // namespace

std::optional<std::pair<u8, bool>> SerialInput::next() {
    while (bytes_.empty() && chip_.rx_ready(keyboard_)) {
        const u8 code = chip_.read_data(keyboard_), key = code & 0x7F;
        const u16 pc = key < kPcCodes.size() ? kPcCodes[key] : u16{0};
        if (!pc) continue;
        if (pc & kFar) bytes_.emplace_back(u8{0xE0}, false);
        bytes_.emplace_back(static_cast<u8>((pc & 0x7F) | (code & 0x80)), false);
    }
    while (bytes_.empty() && chip_.rx_ready(mouse_)) {
        const u8 b = chip_.read_data(mouse_);
        if ((b & 0xF8) == 0x80) packet_.clear();  // the first of five
        else if (packet_.empty()) continue;
        packet_.push_back(b);
        if (packet_.size() < 5) continue;
        const auto moved = [this](unsigned first) { return static_cast<s8>(packet_[first]) + static_cast<s8>(packet_[first + 2]); };
        const int right = moved(1), up = moved(2);
        const bool left_button = !(packet_[0] & 4);
        bytes_.emplace_back(static_cast<u8>(8 | (left_button ? 1 : 0) | (right < 0 ? 0x10 : 0) | (up < 0 ? 0x20 : 0)), true);
        bytes_.emplace_back(static_cast<u8>(right), true);
        bytes_.emplace_back(static_cast<u8>(up), true);
        packet_.clear();
    }
    if (bytes_.empty()) return std::nullopt;
    const auto first = bytes_.front();
    bytes_.pop_front();
    return first;
}

void set_up_port(Z85230& chip, unsigned channel, unsigned baud, bool receives) {
    constexpr unsigned kClock = 3672000;
    const unsigned divisor = (kClock + 16 * baud) / (32 * baud) - 2;
    const std::pair<u8, u8> values[] = {
        {u8{4}, u8{0x44}}, {u8{3}, u8{0xC0}}, {u8{5}, u8{0x60}}, {u8{11}, u8{0x50}},  // the clock / 16, by the generator
        {u8{12}, static_cast<u8>(divisor)}, {u8{13}, static_cast<u8>(divisor >> 8)}, {u8{14}, u8{1}},
        {u8{3}, static_cast<u8>(receives ? 0xC1 : 0xC0)}, {u8{5}, u8{0xEA}},
    };
    for (const auto& [reg, value] : values) chip.write_control(channel, reg), chip.write_control(channel, value);
}

}  // namespace vb::firmware
