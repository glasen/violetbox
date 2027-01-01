// SPDX-License-Identifier: GPL-2.0-or-later
// The serial keyboard and mouse of the Indigo and the Onyx (see
// devices/serial_keyboard.h) for the built-in PROM, which reads a PC's.
#pragma once

#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "core/types.h"
#include "devices/z85230.h"

namespace vb::firmware {

class SerialInput {
public:
    SerialInput(Z85230& chip, unsigned keyboard_channel, unsigned mouse_channel) : chip_(chip), keyboard_(keyboard_channel), mouse_(mouse_channel) {}

    // The next byte a PC's would have sent, from the keyboard or (true) the mouse.
    std::optional<std::pair<u8, bool>> next();
    void clear() { bytes_.clear(), packet_.clear(); }

private:
    Z85230& chip_;
    unsigned keyboard_, mouse_;
    std::deque<std::pair<u8, bool>> bytes_;
    std::vector<u8> packet_;  // from the mouse, not complete yet
};

// Sets a serial port up as SGI's PROMs do: 8 bits, one stop bit.
void set_up_port(Z85230& chip, unsigned channel, unsigned baud, bool receives);

}  // namespace vb::firmware
