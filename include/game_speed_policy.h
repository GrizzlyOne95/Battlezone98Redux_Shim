#pragma once
// game_speed_policy.h
// Pure rules for [SinglePlayer] GameSpeed (precise_timestep.cpp). No Windows
// calls, so tests/game_speed_policy_tests.cpp can exercise them directly.
//
// Game time advances by the integer millisecond dt that SetLoopTimes measures
// (and clamps to 200 ms). Game speed scales the real frame interval: each
// frame the wrapper asks Step() how many game milliseconds to hand the engine
// for the real milliseconds that passed, and carries the fraction to the next
// frame so 1.5x and 0.5x are exact over time.

#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace BZROpenShim
{
    namespace GameSpeedPolicy
    {
        // Speeds are stored in thousandths, so 1.0x is 1000.
        constexpr uint32_t kUnity = 1000;
        constexpr uint32_t kMinMilli = 250;   // 0.25x
        constexpr uint32_t kMaxMilli = 4000;  // 4x
        // SetLoopTimes clamps its integer dt to this; a larger step would be
        // cut by the engine anyway.
        constexpr uint32_t kEngineClampMs = 200;

        // "2", "1.5", "0.5x" -> thousandths. False for anything else, or a value
        // outside kMinMilli..kMaxMilli.
        inline bool ParseSpeed(const char* text, uint32_t& outMilli)
        {
            if (text == nullptr)
                return false;
            while (*text == ' ' || *text == '\t')
                ++text;
            char* end = nullptr;
            const double value = std::strtod(text, &end);
            if (end == text || !std::isfinite(value))
                return false;
            if (*end == 'x' || *end == 'X')
                ++end;
            while (*end == ' ' || *end == '\t')
                ++end;
            if (*end != '\0')
                return false;
            const double milli = std::floor(value * 1000.0 + 0.5);
            if (milli < kMinMilli || milli > kMaxMilli)
                return false;
            outMilli = static_cast<uint32_t>(milli);
            return true;
        }

        struct StepResult
        {
            // Game ms to hand the engine this frame; 0 means "not yet": less
            // than one game millisecond has accumulated (slow motion at a very
            // high frame rate), so the caller waits for the clock to tick.
            uint32_t gameMs = 0;
            // The engine clamp cut this step; the cut time is dropped, not
            // carried, so a slow frame cannot snowball into later ones.
            bool clamped = false;
        };

        // realMs: whole real milliseconds since the previous frame.
        // remainder: carried fraction in game ms; updated in place.
        inline StepResult Step(uint32_t realMs, uint32_t speedMilli, double& remainder)
        {
            StepResult result;
            const double wanted = static_cast<double>(realMs) * speedMilli / kUnity + remainder;
            if (wanted < 1.0)
                return result;  // remainder untouched; the caller re-measures
            if (wanted >= static_cast<double>(kEngineClampMs))
            {
                result.gameMs = kEngineClampMs;
                result.clamped = wanted > static_cast<double>(kEngineClampMs);
                remainder = 0.0;
                return result;
            }
            result.gameMs = static_cast<uint32_t>(wanted);
            remainder = wanted - static_cast<double>(result.gameMs);
            return result;
        }

        // The engine can read its clock a millisecond (late) after the wrapper
        // did: its dt comes out as gameMs + late, and it stores that later
        // reading as the previous clock, so those real milliseconds belong to
        // this frame and the next interval excludes them. They passed as 1x
        // game time but were owed at `speed`: credit (speed - 1) * late.
        inline void ChargeOvershoot(uint32_t requestedMs, uint32_t engineMs, uint32_t speedMilli,
                                    double& remainder)
        {
            if (engineMs > requestedMs && engineMs < kEngineClampMs)
                remainder += (static_cast<double>(speedMilli) / kUnity - 1.0) *
                             static_cast<double>(engineMs - requestedMs);
        }
    }
}
