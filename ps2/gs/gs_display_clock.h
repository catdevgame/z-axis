#pragma once

// Frame interpolation's display clock (gs_interpolate.h's VblankClock; runtime/frame_interpolation.h uses it): the
// rate the guest's vblanks really come at, and the display times of the refreshes in order.

#include "gs/gs_interpolate.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace zx::gs_interpolate
{
    // The period between the guest's vblanks on the host clock. Paced, 16.7 ms: a running mean of the intervals
    // near it (a stall or an unpaced burst is not a period). On a host too slow for the game's rate the vblanks
    // come as fast as the host makes the frames (the game in slow motion), and the display time has to move at that
    // rate: at the PS2's it runs ahead of the game between two vblanks and falls back at the next (pictures
    // shown out of order, 1 refresh in 5 with the game at 36 a second). So when six of the last kRecent intervals
    // are over an eighth away from the period on one side, the period is the middle of them. (Six: a stall and a
    // few slow frames after it are not a rate.)
    struct VblankPeriod
    {
        static constexpr size_t kRecent = 8;
        int64_t periodNs = VblankClock::kNominalNs;
        int64_t recent[kRecent]{};
        size_t count = 0;
        void interval(int64_t dt)
        {
            if (dt < VblankClock::kNominalNs / 2 || dt > VblankClock::kNominalNs * 8)
                return; // (an unpaced burst, a stall)
            recent[count++ % kRecent] = dt;
            if (count >= kRecent)
            {
                int64_t sorted[kRecent];
                std::copy(recent, recent + kRecent, sorted);
                std::sort(sorted, sorted + kRecent);
                // (the third and the sixth: six intervals are at or over the one, six at or under the other)
                const bool slower = (sorted[2] - periodNs) * 8 > periodNs, faster = (periodNs - sorted[kRecent - 3]) * 8 > periodNs;
                if (slower || faster)
                {
                    periodNs = (sorted[kRecent / 2 - 1] + sorted[kRecent / 2]) / 2;
                    return;
                }
            }
            if (dt * 4 > periodNs * 3 && dt * 4 < periodNs * 5)
                periodNs += (dt - periodNs) / 32;
        }
    };
    // The display times of the refreshes in order never go back: one that would (the vblank after it came later
    // than the period said, or the delay grew) shows what the refresh before showed. kReset ticks back or more is
    // a new start.
    struct DisplayTime
    {
        static constexpr double kReset = 8.0;
        double last = -1.0;
        double at(double tick)
        {
            if (last >= 0.0 && tick < last && last - tick < kReset)
                tick = last;
            last = tick;
            return tick;
        }
    };
    // ZX_INTERP_CLOCK=old (comparisons: tools/checks/interp_steps.py): the display clock as it was before these: the
    // period only ever near the PS2's, the display time running on past the next vblank and back at it.
    bool oldDisplayClock();
}
