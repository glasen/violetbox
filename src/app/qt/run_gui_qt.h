// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <csignal>

#include "app/display_sdl.h"

namespace sg::app {

// The Qt 6 window; otherwise as run_gui().
int run_gui_qt(Settings settings, const GuiOptions& options, volatile std::sig_atomic_t& stop,
               volatile std::sig_atomic_t& next_disc);

}  // namespace sg::app
