// SPDX-License-Identifier: GPL-2.0-or-later

#include "app/qt/pointer_steering.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>


namespace vb::app {

void PointerSteering::set_target(int x, int y)
{
    x = std::clamp(x, 0, m_width - 1);
    y = std::clamp(y, 0, m_height - 1);
    if (!m_active || (x != m_target_x) || (y != m_target_y))
        m_attempts = 0;
    m_target_x = x;
    m_target_y = y;
    m_active = true;
}


int PointerSteering::predict(int step) const
{
    int const size = std::abs(step);
    int const result = (size <= THRESHOLD) ? size : (THRESHOLD + int((size - THRESHOLD) * m_acceleration));
    return (step < 0) ? -result : result;
}


int PointerSteering::step_towards(int distance) const
{
    // never overshoot; what is left over follows in the next frame
    int const size = std::abs(distance);
    int step = (size <= THRESHOLD) ? size : (THRESHOLD + int((size - THRESHOLD) / m_acceleration));
    step = std::min(step, MAX_STEP);
    return (distance < 0) ? -step : step;
}


void PointerSteering::settled(GuestPointer const &pointer)
{
    auto const known = m_hot_spots.find(pointer.shape);
    if (known == m_hot_spots.end())
    {
        // the picture has changed, but the pointer is where it was going to be
        m_hot_spots.emplace(pointer.shape, point{ std::clamp(m_x - pointer.x, 0, 31), std::clamp(m_y - pointer.y, 0, 31) });
    }
    else
    {
        int const x = pointer.x + known->second.x;
        int const y = pointer.y + known->second.y;

        // after a long movement in one direction, see how much IRIX accelerated it
        if (m_one_way && (std::abs(m_fast) >= 20) && (pointer.shape == m_rest_shape) && (x > 0) && (x < m_width - 1))
        {
            double const measured = double(x - m_rest.x - m_slow) / m_fast;
            if ((measured >= 0.25) && (measured <= 16.0))
                m_acceleration = std::round(measured * 8) / 8;
        }
        m_x = x;
        m_y = y;
    }
    m_rest = { m_x, m_y };
    m_rest_shape = pointer.shape;
    m_slow = m_fast = 0;
    m_one_way = true;
}


PointerSteering::movement PointerSteering::frame(GuestPointer const &pointer)
{
    bool const same = (pointer.x == m_last.x) && (pointer.y == m_last.y) && (pointer.shape == m_last.shape);
    bool const blocked = (std::abs(pointer.x - m_last.x) <= 2) && (std::abs(pointer.y - m_last.y) <= 2);
    m_still = same ? (m_still + 1) : 0;
    m_last = pointer;
    m_quiet++;

    if (!m_active || !pointer.visible)
        return movement();

    switch (m_state)
    {
    case state::UNKNOWN:
        m_state = state::TO_CORNER;
        m_blocked = 0;
        [[fallthrough]];

    case state::TO_CORNER:
        // it may twitch by a pixel while it is being pushed
        m_blocked = blocked ? (m_blocked + 1) : 0;
        if (m_blocked < 6)
        {
            m_quiet = 0;
            return movement{ -100, -100 };
        }
        m_state = state::IN_CORNER;
        [[fallthrough]];

    case state::IN_CORNER:
        if ((m_quiet < SETTLE_FRAMES) || (m_still < 2))
            return movement();
        m_state = state::FOLLOWING;
        m_x = m_y = 0;
        m_hot_spots[pointer.shape] = { std::clamp(-pointer.x, 0, 31), std::clamp(-pointer.y, 0, 31) };
        settled(pointer);
        break;

    case state::FOLLOWING:
        break;
    }

    if ((m_quiet >= SETTLE_FRAMES) && (m_still >= 2))
        settled(pointer);

    movement result;
    result.dx = step_towards(m_target_x - m_x);
    result.dy = step_towards(m_target_y - m_y);
    if (!result.dx && !result.dy)
        return result;

    // a program may be holding on to the pointer, so don't push forever
    if ((m_quiet >= SETTLE_FRAMES) && (++m_attempts > 10))
        return movement();

    int const size = std::abs(result.dx);
    int const sign = (result.dx < 0) ? -1 : 1;
    if (result.dx && ((m_slow * sign) < 0))
        m_one_way = false;
    m_slow += sign * std::min(size, THRESHOLD);
    m_fast += sign * std::max(size - THRESHOLD, 0);

    m_x = std::clamp(m_x + predict(result.dx), 0, m_width - 1);
    m_y = std::clamp(m_y + predict(result.dy), 0, m_height - 1);
    m_quiet = 0;
    return result;
}

}  // namespace vb::app
