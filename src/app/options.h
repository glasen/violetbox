// SPDX-License-Identifier: GPL-2.0-or-later
// The command line: what it asks for, and its help texts.
#pragma once

#include <string>
#include <vector>

#include "app/settings.h"

namespace sg::app {

struct Options {
    Settings settings;
    std::string settings_file, screenshot;
    unsigned long long max_cycles = ~0ull;
    bool headless = false;
    bool imgui = false;       // the Dear ImGui window rather than the Qt one
    bool foreground = false;  // keep the window's messages on the terminal
    bool trace = false, dump_state = false;
    bool machine_given = false;  // something describes a machine: check it and power it on
    std::string print;           // a text asked for (--help, --version): print it and stop
};

// Reads the arguments (without the program's name), fills in what was left
// out and checks that SGI sold such a machine. False with a message for the
// user if not. The ROMs are not looked for yet.
bool parse_options(const std::vector<std::string>& args, Options& o, std::string& error);

std::string help_text();
std::string machine_help(const Platform& p, const Settings& s);  // what the machine can have, and its ROM
std::string debug_help();

}  // namespace sg::app
