// music_restore_buffer_policy.h
// BZR Open Shim - bounded retry policy for DirectSound RestoreBuffer (#1068).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Pure decision logic kept free of Windows headers so CTest can exercise every
// branch on any host.

#pragma once

#include <cstdint>

namespace BZROpenShim::MusicRestoreBuffer
{
    constexpr int32_t kSOk = 0;
    constexpr int32_t kSFalse = 1;
    constexpr int32_t kCoENotInitialized = static_cast<int32_t>(0x800401F0u);
    constexpr int32_t kEFail = static_cast<int32_t>(0x80004005u);
    constexpr int32_t kDsErrBufferLost = static_cast<int32_t>(0x88780096u);

    constexpr uint32_t kStatusBufferLost = 0x2u;

    // 20 attempts with 10 ms sleeps between retries (~190 ms worst case) gives
    // transient focus/device transitions time to recover without wedging the
    // music stream critical section when an output device is unplugged.
    constexpr uint32_t kDefaultMaxAttempts = 20u;
    constexpr uint32_t kRetrySleepMs = 10u;

    struct RestoreOutcome
    {
        int32_t hr = kEFail;
        uint32_t attempts = 0;
        int32_t lastRestoreHr = kSOk;
        bool wasLost = false;
        bool exhausted = false;
    };

    // Mirrors stock CSound::RestoreBuffer (0x004394A0) return values and
    // 1-byte outWasRestored contract, but calls Restore once per iteration,
    // sleeps between every retry regardless of error code, and gives up after
    // maxAttempts so callers holding the music stream lock cannot deadlock.
    template <typename GetStatusFn, typename RestoreFn, typename SleepFn>
    RestoreOutcome RestoreLostBufferBounded(
        bool hasBuffer,
        uint8_t* outWasRestored,
        GetStatusFn&& getStatus,
        RestoreFn&& restore,
        SleepFn&& sleepMs,
        uint32_t maxAttempts = kDefaultMaxAttempts,
        uint32_t retrySleepMs = kRetrySleepMs)
    {
        RestoreOutcome outcome;
        if (!hasBuffer)
        {
            outcome.hr = kCoENotInitialized;
            return outcome;
        }

        if (outWasRestored)
            *outWasRestored = 0;

        uint32_t status = 0;
        const int32_t statusHr = getStatus(&status);
        if (statusHr < 0)
        {
            outcome.hr = kEFail;
            return outcome;
        }

        if ((status & kStatusBufferLost) == 0)
        {
            outcome.hr = kSFalse;
            return outcome;
        }

        outcome.wasLost = true;
        const uint32_t limit = maxAttempts > 0 ? maxAttempts : 1u;
        int32_t lastHr = kEFail;

        for (uint32_t attempt = 0; attempt < limit; ++attempt)
        {
            ++outcome.attempts;
            lastHr = restore();
            outcome.lastRestoreHr = lastHr;
            if (lastHr == kSOk)
            {
                if (outWasRestored)
                    *outWasRestored = 1;
                outcome.hr = kSOk;
                return outcome;
            }
            if (attempt + 1u < limit && retrySleepMs > 0)
                sleepMs(retrySleepMs);
        }

        outcome.exhausted = true;
        outcome.hr = lastHr < 0 ? lastHr : kEFail;
        return outcome;
    }
} // namespace BZROpenShim::MusicRestoreBuffer
