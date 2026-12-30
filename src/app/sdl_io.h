// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// What SDL3 does for the machine: it plays and records its audio, and its
// scan codes name the host's keys for the machine's keyboard.
#pragma once

#include <SDL3/SDL.h>

#include <memory>

#include "machine/machine.h"

namespace vb::app {

struct AudioOptions {
    bool output = true;  // what the HAL2 DAC plays goes to the default output device
    bool input = false;  // the HAL2 ADC records from the default recording device
};

// Connects the machine's audio to the host for as long as it lives; null for
// a machine without sound (the Onyx).
class AudioOutput {
public:
    virtual ~AudioOutput() = default;
};
std::unique_ptr<AudioOutput> start_audio(Machine& machine, AudioOptions options);

// Sends a host key press or release to the machine's keyboard, by position.
// `repeat`: the host's key repeat for a key still held, sent as the
// keyboard's typematic repeat (where the key's mode allows it).
void send_key(Machine& machine, SDL_Scancode scancode, bool down, bool repeat = false);

}  // namespace vb::app
