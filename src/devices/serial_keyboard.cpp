// SPDX-License-Identifier: GPL-2.0-or-later
#include "devices/serial_keyboard.h"

#include <algorithm>

namespace vb {

SerialKeyboard::SerialKeyboard(Scheduler& scheduler, double cpu_hz, Send keyboard, Send mouse)
    : to_keyboard_port_(std::move(keyboard)), to_mouse_port_(std::move(mouse)),
      key_time_(static_cast<u64>(cpu_hz * 11 / 600)), mouse_time_(static_cast<u64>(cpu_hz * 50 / 4800)),
      key_timer_(scheduler, [this] { send_keys(); }), mouse_timer_(scheduler, [this] { send_mouse(); }) {}

void SerialKeyboard::key(u8 code, bool down) {
    keys_.push_back(down ? code : code | 0x80);
    if (!key_timer_.active()) key_timer_.schedule_in(key_time_);
}

void SerialKeyboard::repeat(u8 code) {
    const bool once = code <= kEscape || code == kTab || code == 12 || (code >= 81 && code <= kRightCtrl && code != 82) || (code >= 98 && code <= 106);
    if (repeats_ && !once && keys_.empty()) key(code, true);
}

void SerialKeyboard::control(u8 v) {
    if (v & 1) return;  // lights
    repeats_ = v & 0x80;
    if (v & 0x10) {  // which keyboard is it?
        key(kConfiguration, true);
        key(0, true);  // the switches: a US one
    }
}

void SerialKeyboard::send_keys() {
    if (keys_.empty()) return;
    to_keyboard_port_(keys_.front());
    keys_.pop_front();
    if (!keys_.empty()) key_timer_.schedule_in(key_time_);
}

void SerialKeyboard::move(int right, int up) {
    right_ += right;
    up_ += up;
    if (!mouse_timer_.active()) mouse_timer_.schedule_in(mouse_time_);
}

void SerialKeyboard::button(unsigned which, bool down) {
    const u8 bit = static_cast<u8>(4 >> which);
    released_ = static_cast<u8>(down ? released_ & ~bit : released_ | bit);
    clicks_.push_back(released_);
    if (!mouse_timer_.active()) mouse_timer_.schedule_in(mouse_time_);
}

void SerialKeyboard::mouse_motion(int right, int up, unsigned buttons) {
    if (right || up) move(right, up);
    static constexpr unsigned kWhich[3] = {0, 2, 1};  // left, right, middle to this mouse's order
    for (unsigned i = 0; i < 3; ++i)
        if ((buttons ^ buttons_) >> i & 1) button(kWhich[i], buttons >> i & 1);
    buttons_ = buttons;
}

// Five characters: the buttons, then twice how far the mouse moved.
void SerialKeyboard::send_mouse() {
    if (!clicks_.empty()) {
        released_sent_ = clicks_.front();
        clicks_.pop_front();
    }
    const auto part = [](int& left) {  // (-128 to -121 would look like the first character)
        const int v = std::clamp(left, -120, 120);
        left -= v;
        return static_cast<u8>(v);
    };
    const u8 x1 = part(right_), y1 = part(up_), x2 = part(right_), y2 = part(up_);
    for (const u8 b : {static_cast<u8>(0x80 | released_sent_), x1, y1, x2, y2})
        if (!to_mouse_port_(b)) break;
    if (right_ || up_ || !clicks_.empty()) mouse_timer_.schedule_in(mouse_time_);
}

}  // namespace vb
