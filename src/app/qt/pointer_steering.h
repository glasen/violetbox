// SPDX-License-Identifier: GPL-2.0-or-later
// Makes the IRIX pointer follow the host's pointer without capturing the mouse.
//
// A PS/2 mouse can only say "moved by this much", and IRIX accelerates fast movements.  This
// predicts where each movement will leave the pointer, and corrects the prediction from the
// position in the graphics hardware whenever the pointer has come to rest.
//
// The hardware holds the position of the pointer's picture, not of its hot spot.  The hot spot of
// each picture is learnt: the first one by pushing the pointer into the top left corner, others
// from the fact that a change of picture doesn't move the pointer.
#pragma once

#include <cstdint>
#include <unordered_map>


namespace sg::app {

struct GuestPointer
{
    int x = 0, y = 0;                   // top left corner of the 32x32 glyph
    std::uint32_t shape = 0;            // tells one glyph from another
    bool visible = false;
};


class PointerSteering
{
public:
    struct movement { int dx = 0, dy = 0; };

    // of the emulated screen, in pixels
    void set_size(int width, int height) { m_width = width; m_height = height; }

    // where the host's pointer is, in pixels of the emulated screen
    void set_target(int x, int y);

    // the host's pointer has left the window: leave the IRIX pointer alone
    void release() { m_active = false; }

    // Call once per emulated frame.  Returns what to tell the emulated mouse.
    movement frame(GuestPointer const &pointer);

    // predicted position of the hot spot
    int x() const { return m_x; }
    int y() const { return m_y; }
    bool calibrated() const { return m_state == state::FOLLOWING; }
    double acceleration() const { return m_acceleration; }

private:
    enum class state { UNKNOWN, TO_CORNER, IN_CORNER, FOLLOWING };
    struct point { int x, y; };

    int m_width = 1280, m_height = 1024;
    static constexpr int THRESHOLD = 4;     // movements up to this size are not accelerated
    static constexpr int MAX_STEP = 127;    // IRIX ignores packets that move much further
    static constexpr int SETTLE_FRAMES = 4; // it takes one or two frames until a movement shows

    int step_towards(int distance) const;
    int predict(int step) const;
    void settled(GuestPointer const &pointer);

    state m_state = state::UNKNOWN;
    bool m_active = false;
    int m_target_x = 0, m_target_y = 0;
    int m_x = 0, m_y = 0;
    int m_blocked = 0;                      // frames the corner has been holding the pointer
    int m_quiet = 0;                        // frames since the last movement was sent
    int m_still = 0;                        // frames since the picture last moved or changed
    int m_attempts = 0;                     // corrections made for the current target
    GuestPointer m_last;
    double m_acceleration = 2.0;
    std::unordered_map<std::uint32_t, point> m_hot_spots;

    // movement since the pointer was last at rest, to measure the acceleration
    point m_rest = { 0, 0 };
    std::uint32_t m_rest_shape = 0;
    int m_slow = 0, m_fast = 0;             // horizontal steps below and above the threshold
    bool m_one_way = true;
};

}  // namespace sg::app
