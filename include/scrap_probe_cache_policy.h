#pragma once
// scrap_probe_cache_policy.h
// Cost bound for [SinglePlayer] SmartScavengerPathing. The scrap score hook
// (src/patches/ai_odf_tuning.cpp, ScoreScrapCandidateFromCallsite) runs one
// FindPlanForObject per scrap candidate a scavenger scores, and every
// scavenger re-scores all scrap each retarget period (2 s). On scrap-heavy
// maps (CR misn05cr) that was 24-100 ms of path planning in one frame, every
// 2 s. These rules reuse a recent probe result per (scavenger, scrap) pair
// and cap fresh probes per sim step by count (kProbesPerStep) and by probe
// time (kProbeMsPerStep; the first probe of a step is always allowed, a
// single stock search was measured at 25 ms). A candidate farther than
// kMaxProbeDistance is never probed. A candidate over a cap scores by its
// last (stale) result, else by its straight distance times
// kUnprobedDetourFactor, and is probed on a later pass. No Windows or engine
// calls (the caller times probes); tests/scrap_probe_cache_policy_tests.cpp.

#include <cmath>
#include <cstddef>

namespace BZROpenShim
{
    namespace ScrapProbeCachePolicy
    {
        // Fresh path plans allowed per sim step across all scavengers.
        constexpr int kProbesPerStep = 6;
        // Fresh probes stop for the rest of a step once their time reaches this.
        constexpr float kProbeMsPerStep = 2.0f;
        // Farther straight-line candidates are never probed.
        constexpr float kMaxProbeDistance = 300.0f;
        // A cached result is reused while it is this young...
        constexpr float kMaxAgeSeconds = 30.0f;
        // ...and the scavenger has moved less than this from where it probed.
        // Scavengers cover 30-50 m per 2 s rescore, so the reuse shifts the
        // cached length by the change in straight distance (EstimatedLength).
        constexpr float kMaxCraftMove = 150.0f;
        // A bad-path verdict depends on where the scavenger stood, so it is
        // reused only near that spot.
        constexpr float kMaxCraftMoveBadPath = 30.0f;
        // Unprobed candidates are assumed to need this much more than the
        // straight distance, so they don't beat probed reachable scrap.
        constexpr float kUnprobedDetourFactor = 1.25f;
        // The scrap counts as the same piece while it stays this close.
        constexpr float kMaxScrapMove = 1.0f;
        // Entries older than this are swept when the cache grows past kSweepSize.
        constexpr float kEvictAgeSeconds = 60.0f;
        constexpr size_t kSweepSize = 512;

        struct Entry
        {
            float time = 0.0f;
            float craftX = 0.0f;
            float craftZ = 0.0f;
            float scrapX = 0.0f;
            float scrapZ = 0.0f;
            float straightAtProbe = 0.0f;
            float pathLength = 0.0f;
            bool badPath = true;
        };

        // Path length for a reused entry: the probed detour (path minus
        // straight) is kept, and the straight part follows the scavenger.
        inline float EstimatedLength(const Entry& e, float straightNow)
        {
            const float detour = e.pathLength - e.straightAtProbe;
            const float estimate = straightNow + (detour > 0.0f ? detour : 0.0f);
            return std::isfinite(estimate) ? estimate : e.pathLength;
        }

        inline bool Reusable(const Entry& e, float now,
                             float craftX, float craftZ,
                             float scrapX, float scrapZ)
        {
            if (!std::isfinite(now) || now < e.time || now - e.time > kMaxAgeSeconds)
                return false;
            if (std::fabs(e.scrapX - scrapX) >= kMaxScrapMove ||
                std::fabs(e.scrapZ - scrapZ) >= kMaxScrapMove)
                return false;
            const float dx = e.craftX - craftX;
            const float dz = e.craftZ - craftZ;
            const float maxMove = e.badPath ? kMaxCraftMoveBadPath : kMaxCraftMove;
            return dx * dx + dz * dz < maxMove * maxMove;
        }

        // Over budget, an expired entry for the same scrap still beats a
        // guess; a bad-path one keeps the scrap penalised until re-probed.
        inline bool StaleUsable(const Entry& e, float now, float scrapX, float scrapZ)
        {
            return std::isfinite(now) && now >= e.time &&
                   now - e.time <= kEvictAgeSeconds &&
                   std::fabs(e.scrapX - scrapX) < kMaxScrapMove &&
                   std::fabs(e.scrapZ - scrapZ) < kMaxScrapMove;
        }

        inline bool WithinProbeDistance(float straight)
        {
            return std::isfinite(straight) && straight <= kMaxProbeDistance;
        }

        inline float UnprobedLength(float straight)
        {
            return straight * kUnprobedDetourFactor;
        }

        // Per-sim-step probe allowance. Game time is constant within one sim
        // step, so a change of time starts a new step.
        struct Budget
        {
            float stepTime = -1.0f;
            int used = 0;
            float spentMs = 0.0f;

            bool TryTake(float now)
            {
                if (now != stepTime)
                {
                    stepTime = now;
                    used = 0;
                    spentMs = 0.0f;
                }
                if (used >= kProbesPerStep || spentMs >= kProbeMsPerStep)
                    return false;
                ++used;
                return true;
            }

            // Report the measured time of a probe taken this step.
            void Spend(float ms)
            {
                if (std::isfinite(ms) && ms > 0.0f)
                    spentMs += ms;
            }
        };

        inline bool Evictable(const Entry& e, float now)
        {
            return !std::isfinite(now) || now < e.time || now - e.time > kEvictAgeSeconds;
        }
    }
}
