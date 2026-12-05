// mp_match_modifiers_policy.h
// BZR Open Shim - pure logic for the multiplayer match modifiers
// (src/patches/mp_match_modifiers.cpp, Docs/MP_MATCH_MODIFIERS.md).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Both multipliers are carried as integer hundredths ("centi"): 200 = x2.
// Stock network games double scrap (200) and scale damage by 7/6, which has no
// exact hundredths value; 117 stands for it and maps back to the stock 7.0f
// multiplier (over the untouched 6.0f), so the stock case is bit-identical to
// an unpatched game.
// No engine dependencies; unit tested (tests/mp_match_modifiers_policy_tests.cpp).

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace BZROpenShim
{
    namespace MatchModifiersPolicy
    {
        constexpr int kScrapStock = 200;   // stock `shl ecx,1`
        constexpr int kDamageStock = 117;  // stock * 7.0f / 6.0f
        constexpr int kMinCenti = 25;      // x0.25
        constexpr int kMaxCenti = 50000;   // x500

        constexpr int kScrapPresets[] = { 50, 100, 200, 300, 500, 1000 };
        constexpr int kDamagePresets[] = { 100, 117, 150, 200, 300 };
        constexpr size_t kScrapPresetCount = sizeof(kScrapPresets) / sizeof(kScrapPresets[0]);
        constexpr size_t kDamagePresetCount = sizeof(kDamagePresets) / sizeof(kDamagePresets[0]);

        inline int ClampCenti(int centi)
        {
            return centi < kMinCenti ? kMinCenti : (centi > kMaxCenti ? kMaxCenti : centi);
        }

        // An ini value such as "3", "1.5" or " 0.25 ". Anything that is not a
        // whole finite number fails (the caller keeps stock); a number outside
        // 0.25..500 is clamped. Rounded to the nearest hundredth.
        inline bool ParseMultiplier(const char* text, int& centiOut)
        {
            if (!text)
                return false;
            while (*text == ' ' || *text == '\t')
                ++text;
            if (!*text)
                return false;
            char* end = nullptr;
            const double v = std::strtod(text, &end);
            if (end == text)
                return false;
            while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
                ++end;
            if (*end || !std::isfinite(v))
                return false;
            if (v <= kMinCenti / 100.0)
            {
                centiOut = kMinCenti;
                return true;
            }
            if (v >= kMaxCenti / 100.0)
            {
                centiOut = kMaxCenti;
                return true;
            }
            centiOut = ClampCenti(static_cast<int>(std::floor(v * 100.0 + 0.5)));
            return true;
        }

        // The next preset above `current`, wrapping to the first. A value that is
        // not a preset (from the ini) moves to the first preset above it.
        inline int NextPreset(const int* presets, size_t count, int current)
        {
            if (!presets || count == 0)
                return current;
            for (size_t i = 0; i < count; ++i)
                if (presets[i] > current)
                    return presets[i];
            return presets[0];
        }

        // The scrap amount the stub stores in place of stock `value << 1`.
        // Stock (200) is the same shift, bit for bit. Otherwise
        // round(value * centi / 100), half away from zero, keeping the sign
        // (stock `shl` doubles a negative amount too), saturated to int32.
        inline int32_t ScaleScrap(int32_t value, int centi)
        {
            if (centi == kScrapStock)
                return static_cast<int32_t>(static_cast<uint32_t>(value) << 1);
            const int64_t product = static_cast<int64_t>(value) * ClampCenti(centi);
            // C++ division truncates toward zero, so +-50 rounds half away from zero.
            const int64_t scaled = (product + (product < 0 ? -50 : 50)) / 100;
            if (scaled > INT32_MAX)
                return INT32_MAX;
            if (scaled < INT32_MIN)
                return INT32_MIN;
            return static_cast<int32_t>(scaled);
        }

        // Stock applies its x7/6 only inside Craft::DamageAlloc and only for a
        // locally owned target hit by a shell whose DAMAGE flags say the
        // shooter was remote; live 2.2.301 hits from a guest's tank on the
        // host's tank never carried that flag, so most hits are stock x1.
        // A host-picked value therefore scales every hit at the DamageAlloc
        // entry (DamageEntryScale) and neutralises the 7/6 site (6/6) so it
        // is not applied twice. 117 keeps both stock: entry x1, site 7.0f
        // (bit identical).
        //
        // The damage site computes x * mul / 6.0f; only the mulss operand is
        // re-pointed and the stock 6.0f divisor is never touched, so a change
        // is a single aligned 4-byte store.
        inline float DamageMul(int centi)
        {
            return centi == kDamageStock ? 7.0f : 6.0f;
        }

        // Factor applied to DAMAGE::value at the outermost DamageAlloc entry.
        inline float DamageEntryScale(int centi)
        {
            if (centi == kDamageStock)
                return 1.0f;
            return static_cast<float>(static_cast<double>(ClampCenti(centi)) / 100.0);
        }

        // Lobby value: "<scrapCenti>,<damageCenti>", at most 11 characters, so
        // it fits the engine's 15-character std::string buffer.
        inline bool Encode(int scrapCenti, int damageCenti, char* out, size_t outLen)
        {
            if (!out || outLen == 0)
                return false;
            const int n = std::snprintf(out, outLen, "%d,%d", ClampCenti(scrapCenti), ClampCenti(damageCenti));
            return n > 0 && static_cast<size_t>(n) < outLen;
        }

        namespace Detail
        {
            inline bool ParseCentiField(const char*& p, int& out)
            {
                int v = 0;
                int digits = 0;
                while (*p >= '0' && *p <= '9')
                {
                    if (++digits > 5)
                        return false;
                    v = v * 10 + (*p - '0');
                    ++p;
                }
                if (digits == 0 || v < kMinCenti || v > kMaxCenti)
                    return false;
                out = v;
                return true;
            }
        }

        // Strict: two in-range integers and nothing else. A malformed value
        // fails and the caller keeps stock.
        inline bool Decode(const char* text, int& scrapCenti, int& damageCenti)
        {
            if (!text)
                return false;
            const char* p = text;
            int s = 0, d = 0;
            if (!Detail::ParseCentiField(p, s) || *p != ',')
                return false;
            ++p;
            if (!Detail::ParseCentiField(p, d) || *p != '\0')
                return false;
            scrapCenti = s;
            damageCenti = d;
            return true;
        }

        // "2", "0.5", "1.17", "0.25": hundredths without trailing zeros.
        inline void FormatMultiplier(int centi, char* out, size_t outLen)
        {
            if (!out || outLen == 0)
                return;
            const int whole = centi / 100;
            const int frac = centi % 100;
            if (frac == 0)
                std::snprintf(out, outLen, "%d", whole);
            else if (frac % 10 == 0)
                std::snprintf(out, outLen, "%d.%d", whole, frac / 10);
            else
                std::snprintf(out, outLen, "%d.%02d", whole, frac);
        }

        // What the match runs with: the lobby's value only while every remote
        // player runs this OpenShim build (which also means a network game);
        // stock otherwise.
        inline int EffectiveCenti(bool allPeersOpenShim, int lobbyCenti, int stockCenti)
        {
            return allPeersOpenShim ? lobbyCenti : stockCenti;
        }

        // How long a match (or a peer-set change) may take for every peer's
        // confirmation to arrive. The handshake resends every 2 s for 30 s.
        constexpr uint64_t kSettleMs = 15000;

        // Per-match latch of "every peer confirmed the lobby values".
        //   Idle       not in a network game: stock.
        //   Settling   match started: stock until every peer confirms
        //              (custom) or kSettleMs pass without that (stock for the
        //              rest of the match). A peer-set change restarts the wait.
        //   Latched    decided for the match. Re-evaluated only when the peer
        //              set changes: a stock latch stays stock; a custom latch
        //              that no longer agrees goes to Rechecking.
        //   Rechecking still custom; a newcomer has kSettleMs to confirm, else
        //              stock for the rest of the match.
        // Leaving the network game returns to Idle.
        class MatchLatch
        {
        public:
            enum class Phase { Idle, Settling, Latched, Rechecking };
            enum class Event { None, MatchStart, LatchedCustom, LatchedStock, Recheck, Confirmed, Dropped, MatchEnd };

            Event Tick(bool netGame, uint32_t peerSetGen, bool agree, uint64_t nowMs)
            {
                if (!netGame)
                {
                    if (m_phase == Phase::Idle)
                        return Event::None;
                    m_phase = Phase::Idle;
                    m_custom = false;
                    return Event::MatchEnd;
                }
                Event started = Event::None;
                if (m_phase == Phase::Idle)
                {
                    m_phase = Phase::Settling;
                    m_custom = false;
                    m_gen = peerSetGen;
                    m_deadline = nowMs + kSettleMs;
                    started = Event::MatchStart;
                }
                const bool genChanged = peerSetGen != m_gen;
                m_gen = peerSetGen;
                switch (m_phase)
                {
                case Phase::Settling:
                    if (genChanged)
                        m_deadline = nowMs + kSettleMs;
                    if (agree)
                    {
                        m_phase = Phase::Latched;
                        m_custom = true;
                        return Event::LatchedCustom;
                    }
                    if (nowMs >= m_deadline)
                    {
                        m_phase = Phase::Latched;
                        m_custom = false;
                        return Event::LatchedStock;
                    }
                    return started;
                case Phase::Latched:
                    if (!genChanged || !m_custom || agree)
                        return Event::None;
                    m_phase = Phase::Rechecking;
                    m_deadline = nowMs + kSettleMs;
                    return Event::Recheck;
                case Phase::Rechecking:
                    if (genChanged)
                        m_deadline = nowMs + kSettleMs;
                    if (agree)
                    {
                        m_phase = Phase::Latched;
                        return Event::Confirmed;
                    }
                    if (nowMs >= m_deadline)
                    {
                        m_phase = Phase::Latched;
                        m_custom = false;
                        return Event::Dropped;
                    }
                    return Event::None;
                case Phase::Idle:
                    break;
                }
                return Event::None;
            }

            bool Custom() const { return m_custom; }
            Phase GetPhase() const { return m_phase; }

        private:
            Phase m_phase = Phase::Idle;
            bool m_custom = false;
            uint32_t m_gen = 0;
            uint64_t m_deadline = 0;
        };
    }
}
