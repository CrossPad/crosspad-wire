// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

/* What a finger does on a pad, out of the two numbers the pad sends. It has
 * two cells side by side, each full at about 120: the pressure is half their
 * sum and the pan their difference, cut at 64. So an edge pressed alone never
 * says more than half the pressure, and a firm press in the middle fills both
 * cells and has no side at all. */
struct PadTouch {
    float force;    ///< 0..1, as much on an edge as in the middle
    float lean;     ///< -1 left .. 1 right, 0 on most of the pad

    static PadTouch from(int pressure, int pan)
    {
        const float p = (float)pressure;
        float side = std::fabs((float)pan);
        // Past the cut: half way between it and the most this pressure allows.
        if (side >= 63) side = 0.5f * (64 + std::max(64.0f, std::min(2 * p, 240 - 2 * p)));
        const float cell = p + 0.5f * side, share = cell > 8 ? std::min(side / cell, 1.0f) : 0.0f;
        const float lean = std::max(share - kDead, 0.0f) / (1 - kDead);
        return {std::min((p + 0.3f * side) / 105, 1.0f), pan < 0 ? -lean : lean};
    }
    static constexpr float kDead = 0.22f;
};
