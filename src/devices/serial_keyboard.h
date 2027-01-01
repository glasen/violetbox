// SPDX-License-Identifier: GPL-2.0-or-later
// The keyboard of the 4D series, the Indigo and the Onyx, and its mouse:
// two serial devices, described in IRIX's keyboard(7) and mouse(7).
#pragma once

#include <deque>
#include <functional>

#include "core/scheduler.h"
#include "core/types.h"

namespace vb {

class SerialKeyboard {
public:
    // The codes of the keys, as keyboard(7) lists them.
    enum Key : u8 {
        kLeftCtrl = 2, kCapsLock, kRightShift, kLeftShift, kEscape, kOne, kTab,
        kLeftAlt = 83, kRightAlt, kRightCtrl, kF1, kConfiguration = 110,
    };

    using Send = std::function<bool(u8)>;  // false: not listening, the character is lost
    SerialKeyboard(Scheduler& scheduler, double cpu_hz, Send keyboard, Send mouse);

    void key(u8 code, bool down);
    void repeat(u8 code);  // the host repeats a key that is held
    void move(int right, int up);
    void button(unsigned which, bool down);  // 0, 1, 2: left, middle, right
    // Both, as Machine::mouse_motion() gets them.
    void mouse_motion(int right, int up, unsigned buttons);

    // A control byte from the machine.
    void control(u8 v);

private:
    void send_keys();
    void send_mouse();

    Send to_keyboard_port_, to_mouse_port_;
    u64 key_time_, mouse_time_;  // CPU cycles for a character at 600 baud, and for five at 4800
    std::deque<u8> keys_;
    bool repeats_ = false;
    int right_ = 0, up_ = 0;                  // not sent yet
    u8 released_ = 7, released_sent_ = 7;     // a bit for each button that is up: left is bit 2
    unsigned buttons_ = 0;                    // held, as mouse_motion() had them
    std::deque<u8> clicks_;                   // states of the buttons still to send
    Timer key_timer_, mouse_timer_;
};

}  // namespace vb
