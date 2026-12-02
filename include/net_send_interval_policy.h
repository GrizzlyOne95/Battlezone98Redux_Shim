// net_send_interval_policy.h
// BZR Open Shim - state-send interval floor that is safe in mixed lobbies
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Pure math for net.ini [OpenShimSocket] NetMinSendIntervalMs and
// NetPingDivisor (net_optimizer.cpp).
//
// The engine sends this peer's object state every Net::SendInterval ms. The
// host derives it from its worst average peer ping / DivisorPing2NPPI, clamps
// it to [LimitLowNPPI, LimitHiNPPI] (stock 50..333), masks it to a multiple of
// 4 and broadcasts it every 2 s (message 0x4250, one byte holding ms / 4).
// Every client applies it through Net::ApplySendInterval, clamped to its own
// limits and floored at (largest inbound gap / DivisorMPPI2NPPI).
//
// A stock client clamps to its own 50 ms floor, so a lower floor elsewhere
// never makes it send faster. An OpenShim client under a stock host would
// stay at that host's floor; ReclampClientSendInterval lowers it to ours, but
// only when the host's value sits at the stock floor. A host value above it
// was derived from ping and is kept.

#pragma once

#include <algorithm>
#include <cstdint>

namespace BZROpenShim
{
    namespace NetSendInterval
    {
        // Stock LimitLowNPPI. A stock host broadcasts 50 & ~3 = 48 while it
        // sits on that floor.
        constexpr uint32_t kStockLimitLowMs = 50;
        constexpr uint32_t kMinIntervalMs = 16;
        constexpr uint32_t kMaxIntervalMs = 50;
        constexpr uint32_t kMinPingDivisor = 1;
        constexpr uint32_t kMaxPingDivisor = 12;

        // 0 stays 0 ("leave the game's value alone"). Anything else is clamped
        // to [16, 50] and rounded down to the engine's 4 ms step, so 50 gives 48.
        inline uint32_t ClampConfiguredIntervalMs(uint32_t ms)
        {
            if (ms == 0)
                return 0;
            const uint32_t clamped = std::min(std::max(ms, kMinIntervalMs), kMaxIntervalMs);
            return clamped & ~3u;
        }

        // 0 stays 0. The engine divides by it, so never let 0 through otherwise.
        inline uint32_t ClampPingDivisor(uint32_t divisor)
        {
            if (divisor == 0)
                return 0;
            return std::min(std::max(divisor, kMinPingDivisor), kMaxPingDivisor);
        }

        // Runs after the stock apply. stockResult is what the engine just
        // stored; hostIntervalMs is the host's broadcast value (byte * 4);
        // floorMs is the configured floor (0 = off); jitterFloorMs is the
        // engine's own inbound-gap floor (gap / DivisorMPPI2NPPI).
        // Only ever lowers the stock result, never below floorMs or the
        // jitter floor, and only when the host sat on the stock floor.
        inline uint32_t ReclampClientSendInterval(uint32_t stockResult,
                                                  uint32_t hostIntervalMs,
                                                  uint32_t floorMs,
                                                  uint32_t jitterFloorMs)
        {
            if (floorMs == 0)
                return stockResult;
            if (hostIntervalMs > kStockLimitLowMs)
                return stockResult;
            const uint32_t target = std::max(floorMs, jitterFloorMs);
            return std::min(stockResult, target);
        }
    }
}
