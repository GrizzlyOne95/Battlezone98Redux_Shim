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
// only when the broadcast is exactly the stock floor value, 48.
//
// Why exactly 48 (FUN_005732d0, host side): interval = maxPing / DivisorPing,
// then min(LimitHi), then max(LimitLow), then & ~3; the wire byte is
// interval >> 2. Before the governor reaches phase 2 the broadcast is the
// .data initial 50 >> 2, also 48. So a stock host sends 48 both before it has
// measured ping and whenever maxPing / 3 <= 51 ms; every ping-derived stock
// value is >= 52. Anything else (36..44 from an OpenShim host with a lower
// LimitLow, or >= 52 from anyone) carried ping information and is kept.
// Known ambiguity: an OpenShim host with a lower LimitLow also sends 48 when
// maxPing / 3 lands in 48..51 (ping about 144..155 ms); the wire cannot tell
// that from the stock floor, so that narrow band is lowered too.

#pragma once

#include <algorithm>
#include <cstdint>

namespace BZROpenShim
{
    namespace NetSendInterval
    {
        // Stock LimitLowNPPI. A stock host broadcasts 50 & ~3 = 48 while it
        // sits on that floor or has not measured ping yet.
        constexpr uint32_t kStockLimitLowMs = 50;
        constexpr uint32_t kStockHostFloorWireMs = kStockLimitLowMs & ~3u;
        // A send floor below 48 needs at least this cap (B/s), or the send
        // tick skips while usage exceeds the cap; see net_optimizer.cpp.
        constexpr uint32_t kMinBandwidthForFastSend = 48000;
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
        // jitter floor, and only when the host broadcast the stock floor
        // value (48), which carries no ping information.
        inline uint32_t ReclampClientSendInterval(uint32_t stockResult,
                                                  uint32_t hostIntervalMs,
                                                  uint32_t floorMs,
                                                  uint32_t jitterFloorMs)
        {
            if (floorMs == 0)
                return stockResult;
            if (hostIntervalMs != kStockHostFloorWireMs)
                return stockResult;
            const uint32_t target = std::max(floorMs, jitterFloorMs);
            return std::min(stockResult, target);
        }

        // Default NetMinSendIntervalMs when the key is absent: the tuned floor
        // only if the effective MinBandwidth leaves room for it, else 0 (stock).
        // effectiveMinBandwidth 0 means "the game's own value", which is the
        // stock 4000 unless a mod's net.ini reaches it, so it counts as too low.
        inline uint32_t DefaultIntervalForBandwidth(uint32_t tunedDefaultMs,
                                                    uint32_t effectiveMinBandwidth)
        {
            return effectiveMinBandwidth >= kMinBandwidthForFastSend ? tunedDefaultMs : 0;
        }
    }
}
