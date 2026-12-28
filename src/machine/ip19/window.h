// SPDX-License-Identifier: GPL-2.0-or-later
// A window for the IP19 machine: RealityEngine2's picture, keyboard and mouse.
#pragma once

#include <memory>

#include "machine/ip19/ip19.h"

namespace sg::ip19 {

class Window {
public:
    virtual ~Window() = default;
    // Takes the user's input and shows the picture. False: the window was closed.
    virtual bool update() = 0;
};
std::unique_ptr<Window> open_window(Machine& machine);  // throws std::runtime_error

}  // namespace sg::ip19
