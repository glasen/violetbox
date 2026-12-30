// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// Minimal levelled logging. Formatting cost is only paid when the level is enabled.
#pragma once

#include "core/types.h"

namespace vb::log {

enum class Level : int { Trace = 0, Debug, Info, Warn, Error, Off };

void set_level(Level level);
Level level();
void write(Level level, const char* tag, const char* fmt, ...) VB_PRINTF(3, 4);

}  // namespace vb::log

#define VB_LOG(lvl, tag, ...)                                                   \
    do {                                                                        \
        if (::vb::log::Level::lvl >= ::vb::log::level())                        \
            ::vb::log::write(::vb::log::Level::lvl, tag, __VA_ARGS__);          \
    } while (0)
