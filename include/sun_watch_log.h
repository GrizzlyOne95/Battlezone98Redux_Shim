#pragma once

#include <cstdint>

namespace BZROpenShim
{
namespace SunWatchLog
{
    inline constexpr uint32_t kBurstLimit = 20;
    inline constexpr uint32_t kQuietMs = 10000;

    // The first kBurstLimit events of a mission each log a line; after that,
    // at most one line every kQuietMs carries the count left out since.
    struct Throttle
    {
        uint32_t seen = 0;
        uint32_t skipped = 0;
        uint32_t lastTickMs = 0;

        bool Take(uint32_t nowMs, uint32_t& skippedSinceLast) noexcept
        {
            ++seen;
            if (seen > kBurstLimit && static_cast<uint32_t>(nowMs - lastTickMs) < kQuietMs)
            {
                ++skipped;
                return false;
            }
            skippedSinceLast = skipped;
            skipped = 0;
            lastTickMs = nowMs;
            return true;
        }

        void Reset() noexcept
        {
            seen = 0;
            skipped = 0;
            lastTickMs = 0;
        }
    };

    // Tracks mid-mission transitions of the sun global to null and back.
    // Steady-state null frames stay silent; only the edges emit events.
    enum class NullTransition
    {
        None,
        BecameNull,
        RestoredFromNull,
    };

    struct NullTracker
    {
        bool isNull = false;
        uint32_t nullSinceMs = 0;

        NullTransition ObserveNull(bool activeMidMission, uint32_t nowMs) noexcept
        {
            if (!activeMidMission || isNull)
                return NullTransition::None;
            isNull = true;
            nullSinceMs = nowMs;
            return NullTransition::BecameNull;
        }

        NullTransition ObserveLive(uint32_t nowMs, uint32_t& nullDurationMs) noexcept
        {
            nullDurationMs = 0;
            if (!isNull)
                return NullTransition::None;
            nullDurationMs = static_cast<uint32_t>(nowMs - nullSinceMs);
            isNull = false;
            nullSinceMs = 0;
            return NullTransition::RestoredFromNull;
        }

        void Reset() noexcept
        {
            isNull = false;
            nullSinceMs = 0;
        }
    };

    // Tracks whether the live sun is in the scene manager's per-frame light
    // list (the candidates every renderable's light list is built from).
    // A sun missing from it is unlit world even though the global is live,
    // so this is the direct test of "rebuilt but not in the light lists"
    // (#1391). One frame of absence around a mid-frame rebuild is expected,
    // so a loss is reported only after kMissingConfirmMs of continuous
    // absence, and its end once the sun is back.
    inline constexpr uint32_t kMissingConfirmMs = 1000;

    enum class PresenceTransition
    {
        None,
        ConfirmedMissing,
        RestoredPresent,
    };

    struct PresenceTracker
    {
        bool missing = false;    // absent on the last probe
        bool reported = false;   // ConfirmedMissing already returned for this stretch
        uint32_t missingSinceMs = 0;

        PresenceTransition Observe(bool present, uint32_t nowMs, uint32_t& missingForMs) noexcept
        {
            missingForMs = 0;
            if (present)
            {
                if (!missing)
                    return PresenceTransition::None;
                const bool wasReported = reported;
                missingForMs = static_cast<uint32_t>(nowMs - missingSinceMs);
                Reset();
                return wasReported ? PresenceTransition::RestoredPresent : PresenceTransition::None;
            }
            if (!missing)
            {
                missing = true;
                missingSinceMs = nowMs;
                return PresenceTransition::None;
            }
            missingForMs = static_cast<uint32_t>(nowMs - missingSinceMs);
            if (reported || missingForMs < kMissingConfirmMs)
                return PresenceTransition::None;
            reported = true;
            return PresenceTransition::ConfirmedMissing;
        }

        void Reset() noexcept
        {
            missing = false;
            reported = false;
            missingSinceMs = 0;
        }
    };
}
}
