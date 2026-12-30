// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
// A graphics board in the GIO graphics slot, as the machine and the front
// end see it: the slot's bus window, reset, its interrupt, and the picture
// it puts out.
#pragma once

#include <functional>

#include "core/types.h"
#include "machine/machine.h"
#include "mem/bus.h"

namespace sg::ip22 {

class GfxBoard : public Device, public Display {
public:
    // The device the machine maps over the whole graphics slot (the board,
    // or a wrapper that decodes the slot for it).
    virtual Device& slot_device() { return *this; }
    virtual void reset() = 0;

    // The board's interrupt lines to the system: the line (board-defined)
    // and its level. How each reaches the CPU depends on the machine (Indy).
    void set_irq_callback(std::function<void(unsigned, bool)> cb) { irq_cb_ = std::move(cb); }

    // Draws no faster than the real board. The processor then has to wait at
    // times: `stall` is told until which cycle.
    virtual void set_real_speed(bool) {}
    void set_stall_callback(std::function<void(u64)> stall) { stall_ = std::move(stall); }

    virtual u64 frames() const = 0;

protected:
    void set_irq(unsigned line, bool level) {
        if (irq_cb_) irq_cb_(line, level);
    }

    void stall_processor(u64 until) {
        if (stall_) stall_(until);
    }

private:
    std::function<void(unsigned, bool)> irq_cb_;
    std::function<void(u64)> stall_;
};

}  // namespace sg::ip22
