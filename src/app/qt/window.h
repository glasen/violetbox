// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <csignal>
#include <string>

#include "app/settings.h"

namespace vb::app {

struct WindowOptions {
    bool list = false;  // open the list of machines, not the one described by the settings
    // Where the machine's settings are saved when the user changes them;
    // empty: nowhere. A machine from the list also saves its discs at the end.
    std::string settings_file;
    std::string screenshot;  // saved when the window closes
    std::string log_file;    // where messages go when not on a terminal (shown in About)
};

// Runs the window until it is closed or `stop` becomes set. `next_disc` is
// a request (from a signal) to change to the next CD-ROM disc. Returns the
// exit status, or -1 if no window could be opened.
int run_window(Settings settings, const WindowOptions& options, volatile std::sig_atomic_t& stop,
               volatile std::sig_atomic_t& next_disc);

}  // namespace vb::app
