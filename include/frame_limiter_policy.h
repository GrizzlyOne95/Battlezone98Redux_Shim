#pragma once
// frame_limiter_policy.h
// Pure rules for [Graphics] FrameLimit (src/patches/frame_limiter.cpp). No
// Windows calls, so tests/frame_limiter_policy_tests.cpp can exercise them
// directly.
//
// The limiter holds the frame loop back after each frame so frames start no
// closer together than one interval. Times are in performance-counter ticks.

#include <cstdint>
#include <cstdlib>

namespace BZROpenShim
{
    namespace FrameLimiterPolicy
    {
        constexpr uint32_t kOff = 0;
        // Below 20 the game's own 200 ms step clamp is close and the shell
        // becomes hard to use; above 1000 the cap is finer than the wait.
        constexpr uint32_t kMinFps = 20;
        constexpr uint32_t kMaxFps = 1000;

        // "60", " 144 " -> frames per second; "0" and "off" -> kOff. False for
        // anything else, including a number outside kMinFps..kMaxFps.
        inline bool ParseLimit(const char* text, uint32_t& outFps)
        {
            if (text == nullptr)
                return false;
            while (*text == ' ' || *text == '\t')
                ++text;
            if ((text[0] == 'o' || text[0] == 'O') && (text[1] == 'f' || text[1] == 'F') &&
                (text[2] == 'f' || text[2] == 'F'))
            {
                const char* rest = text + 3;
                while (*rest == ' ' || *rest == '\t')
                    ++rest;
                if (*rest != '\0')
                    return false;
                outFps = kOff;
                return true;
            }
            if (*text < '0' || *text > '9')
                return false;  // no sign, no leading text
            char* end = nullptr;
            const unsigned long value = std::strtoul(text, &end, 10);
            if (end == text)
                return false;
            while (*end == ' ' || *end == '\t')
                ++end;
            if (*end != '\0')
                return false;
            if (value == 0)
            {
                outFps = kOff;
                return true;
            }
            if (value < kMinFps || value > kMaxFps)
                return false;
            outFps = static_cast<uint32_t>(value);
            return true;
        }

        // Ticks between frame starts for a cap, rounded to nearest. 0 when the
        // limiter is off or the tick rate is unknown.
        inline int64_t IntervalTicks(uint32_t fps, int64_t ticksPerSecond)
        {
            if (fps == kOff || ticksPerSecond <= 0)
                return 0;
            return (ticksPerSecond + static_cast<int64_t>(fps) / 2) / static_cast<int64_t>(fps);
        }

        struct PaceState
        {
            bool armed = false;
            // When the frame that just finished was allowed to start.
            int64_t anchor = 0;
        };

        // Called once per frame, after the frame has been presented. Returns
        // how many ticks to wait before the next frame may start (0 = none)
        // and moves the anchor to that start.
        //  - The first frame after the limiter turns on only sets the anchor.
        //  - A frame that ran over by less than one interval starts the next
        //    one at once and keeps the grid, so the average rate still holds.
        //  - A frame that ran over by more (a hitch, a load, a breakpoint)
        //    restarts the grid from now; lost time is never made up in a burst.
        //  - The wait is never longer than one interval, whatever the clock or
        //    a changed limit did to the anchor.
        inline int64_t Advance(PaceState& state, int64_t now, int64_t interval)
        {
            if (interval <= 0)
            {
                state.armed = false;
                return 0;
            }
            if (!state.armed)
            {
                state.armed = true;
                state.anchor = now;
                return 0;
            }
            const int64_t target = state.anchor + interval;
            const int64_t wait = target - now;
            if (wait <= 0)
            {
                state.anchor = (-wait > interval) ? now : target;
                return 0;
            }
            if (wait > interval)
            {
                state.anchor = now + interval;
                return interval;
            }
            state.anchor = target;
            return wait;
        }

        // Splits one wait into a timer sleep and a short busy-wait. A timer
        // wakes late by up to its granularity, so the sleep stops |margin|
        // ticks early and the caller spins out the rest on the counter.
        // Returns the ticks to sleep; 0 means spin for the whole wait.
        inline int64_t SleepTicks(int64_t wait, int64_t margin)
        {
            if (wait <= 0 || margin < 0 || wait <= margin)
                return 0;
            return wait - margin;
        }
    }
}
