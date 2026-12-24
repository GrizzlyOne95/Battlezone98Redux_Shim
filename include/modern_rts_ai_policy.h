#pragma once

// modern_rts_ai_policy.h
// Pure, engine-independent policy logic for the Modern RTS AI suite:
//   1. Attack-Move state table & label formatting
//   2. Squad Formations, group-move fan-out, attack arc spread, focus-fire scoring, flank bias
//   3. Scavenger danger-zone memory, scrap blacklisting, and escalating stuck-escape arcs
//
// No Windows or engine headers so host unit tests (tests/modern_rts_ai_tests.cpp)
// can exercise every formula and edge case directly.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace BZROpenShim::ModernRtsAiPolicy
{
    inline constexpr float kPi = 3.14159265358979323846f;

    // -------------------------------------------------------------------------
    // 1. Attack-Move
    // -------------------------------------------------------------------------

    inline constexpr size_t kMaxAttackMoveUnits = 64;
    inline constexpr float kAttackMoveDefaultMaxAgeSec = 180.0f;

    struct AttackMoveEntry
    {
        uint32_t handle = 0;
        float issuedAt = 0.0f;
        bool active = false;
    };

    class AttackMoveTable
    {
    public:
        void ClearAll()
        {
            for (auto& e : m_entries)
                e = {};
            m_count = 0;
        }

        void Mark(uint32_t handle, float now)
        {
            if (handle == 0)
                return;
            int freeSlot = -1;
            int oldestSlot = 0;
            float oldestTime = m_entries[0].issuedAt;
            for (size_t i = 0; i < kMaxAttackMoveUnits; ++i)
            {
                if (m_entries[i].active)
                {
                    if (m_entries[i].handle == handle)
                    {
                        m_entries[i].issuedAt = now;
                        return;
                    }
                    if (m_entries[i].issuedAt < oldestTime)
                    {
                        oldestTime = m_entries[i].issuedAt;
                        oldestSlot = static_cast<int>(i);
                    }
                }
                else if (freeSlot < 0)
                {
                    freeSlot = static_cast<int>(i);
                }
            }
            const int slot = (freeSlot >= 0) ? freeSlot : oldestSlot;
            if (!m_entries[slot].active)
                ++m_count;
            m_entries[slot].handle = handle;
            m_entries[slot].issuedAt = now;
            m_entries[slot].active = true;
        }

        bool Clear(uint32_t handle)
        {
            if (handle == 0)
                return false;
            for (auto& e : m_entries)
            {
                if (e.active && e.handle == handle)
                {
                    e = {};
                    if (m_count > 0)
                        --m_count;
                    return true;
                }
            }
            return false;
        }

        bool IsActive(uint32_t handle) const
        {
            if (handle == 0 || m_count == 0)
                return false;
            for (const auto& e : m_entries)
            {
                if (e.active && e.handle == handle)
                    return true;
            }
            return false;
        }

        void PruneStale(float now, float maxAgeSec = kAttackMoveDefaultMaxAgeSec)
        {
            if (m_count == 0)
                return;
            for (auto& e : m_entries)
            {
                if (e.active && (now - e.issuedAt > maxAgeSec || now < e.issuedAt - 1.0f))
                {
                    e = {};
                    if (m_count > 0)
                        --m_count;
                }
            }
        }

        size_t Count() const { return m_count; }

    private:
        AttackMoveEntry m_entries[kMaxAttackMoveUnits] = {};
        size_t m_count = 0;
    };

    inline bool FormatAttackMoveLabel(bool queueHeld,
                                      const char* queuePrefix,
                                      const char* attackMoveText,
                                      char* out,
                                      size_t outCapacity)
    {
        if (!out || outCapacity < 4)
            return false;
        const char* const base = (attackMoveText && attackMoveText[0]) ? attackMoveText : "Attack-Move";
        if (queueHeld)
        {
            const char* const pref = (queuePrefix && queuePrefix[0]) ? queuePrefix : "Queue";
            const int n = std::snprintf(out, outCapacity, "%s %s", pref, base);
            return n > 0 && static_cast<size_t>(n) < outCapacity;
        }
        const int n = std::snprintf(out, outCapacity, "%s", base);
        return n > 0 && static_cast<size_t>(n) < outCapacity;
    }

    // -------------------------------------------------------------------------
    // 2. Squad Formations & Combat AI
    // -------------------------------------------------------------------------

    enum class FormationKind : int
    {
        Off = 0,
        Wedge = 1,
        Line = 2,
        Box = 3,
        Column = 4,
        Echelon = 5,
    };

    inline FormationKind ParseFormationKind(int raw)
    {
        if (raw < static_cast<int>(FormationKind::Off) || raw > static_cast<int>(FormationKind::Echelon))
            return FormationKind::Off;
        return static_cast<FormationKind>(raw);
    }

    // Computes local follower offset (offsetX right, offsetZ forward; negative Z is behind leader)
    // for 0-based `slot` out of `count` followers.
    inline void ComputeFormationOffset(FormationKind kind,
                                       int slot,
                                       int count,
                                       float spacing,
                                       float& outX,
                                       float& outZ)
    {
        if (slot < 0)
            slot = 0;
        if (count < 1)
            count = 1;
        const float s = (spacing >= 8.0f && spacing <= 80.0f) ? spacing : 22.0f;

        switch (kind)
        {
        case FormationKind::Wedge:
        {
            const int rank = (slot / 2) + 1;
            const float side = (slot % 2 == 0) ? -1.0f : 1.0f;
            outX = side * static_cast<float>(rank) * s;
            outZ = -static_cast<float>(rank) * s;
            return;
        }
        case FormationKind::Line:
        {
            const float center = static_cast<float>(count - 1) * 0.5f;
            outX = (static_cast<float>(slot) - center) * s;
            outZ = -s;
            return;
        }
        case FormationKind::Box:
        {
            int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<float>(count))));
            if (cols < 2)
                cols = 2;
            const int row = slot / cols;
            const int col = slot % cols;
            const int rowCount = std::min(cols, count - row * cols);
            const float center = static_cast<float>(rowCount - 1) * 0.5f;
            outX = (static_cast<float>(col) - center) * s;
            outZ = -static_cast<float>(row + 1) * s;
            return;
        }
        case FormationKind::Column:
        {
            const int row = slot / 2;
            const float side = (slot % 2 == 0) ? -0.5f : 0.5f;
            outX = side * s;
            outZ = -static_cast<float>(row + 1) * s;
            return;
        }
        case FormationKind::Echelon:
        {
            const float step = static_cast<float>(slot + 1) * s * 0.85f;
            outX = step;
            outZ = -step;
            return;
        }
        case FormationKind::Off:
        default:
            outX = 0.0f;
            outZ = -static_cast<float>(slot + 1) * 20.0f;
            return;
        }
    }

    // Projects a formation offset around a group-move destination (center = slot 0 at origin,
    // remaining slots fanned behind/beside along the squad's travel vector `(dirX, dirZ)`).
    inline void ComputeGroupMoveWorldOffset(FormationKind kind,
                                            int slot,
                                            int count,
                                            float spacing,
                                            float dirX,
                                            float dirZ,
                                            float& outDx,
                                            float& outDz)
    {
        if (kind == FormationKind::Off || count <= 1)
        {
            outDx = 0.0f;
            outDz = 0.0f;
            return;
        }
        float len = std::sqrt(dirX * dirX + dirZ * dirZ);
        float fwdX = 0.0f;
        float fwdZ = 1.0f;
        if (len > 1e-3f)
        {
            fwdX = dirX / len;
            fwdZ = dirZ / len;
        }
        // Right vector in BZ XZ plane (Y up): cross(up, fwd) = (fwdZ, -fwdX).
        const float rightX = fwdZ;
        const float rightZ = -fwdX;

        float localX = 0.0f;
        float localZ = 0.0f;
        if (kind == FormationKind::Line || kind == FormationKind::Box)
        {
            ComputeFormationOffset(kind, slot, count, spacing, localX, localZ);
            // Recenter Z so the formation straddles the clicked destination.
            localZ += spacing;
        }
        else if (slot > 0)
        {
            ComputeFormationOffset(kind, slot - 1, count - 1, spacing, localX, localZ);
        }

        outDx = rightX * localX + fwdX * localZ;
        outDz = rightZ * localX + fwdZ * localZ;
    }

    // Spreads attackers around a target in a firing arc instead of stacking >4 in a
    // single-file conga line (`x = 0, z = -(slot+1)*20`).
    inline void ComputeAttackArcOffset(int slot,
                                       int count,
                                       float radius,
                                       float& outX,
                                       float& outZ)
    {
        if (slot < 0)
            slot = 0;
        if (count < 1)
            count = 1;
        const float r = (radius >= 15.0f && radius <= 120.0f) ? radius : 32.0f;
        if (count == 1)
        {
            outX = 0.0f;
            outZ = -r;
            return;
        }
        // Half-angle widens with squad size: 50 deg for 2 units up to 105 deg for 6+ units.
        const float halfDeg = std::min(105.0f, 35.0f + static_cast<float>(count) * 12.0f);
        const float halfRad = halfDeg * (kPi / 180.0f);
        const float t = static_cast<float>(slot) / static_cast<float>(count - 1); // 0..1
        const float angle = -halfRad + t * (2.0f * halfRad);
        outX = std::sin(angle) * r;
        outZ = -std::cos(angle) * r;
    }

    // Lower score = preferred target for Squad Focus Fire.
    inline float ComputeFocusFireScore(float distSq,
                                       float healthRatio,
                                       int squadmatesTargeting,
                                       bool isCurrentTarget)
    {
        const float dist = (distSq > 0.0f) ? std::sqrt(distSq) : 0.0f;
        const float clampedHp = std::max(0.0f, std::min(1.0f, healthRatio));
        float score = dist;
        if (squadmatesTargeting > 0)
        {
            const int capped = std::min(squadmatesTargeting, 4);
            score -= 35.0f + static_cast<float>(capped - 1) * 10.0f;
        }
        // Finish wounded targets faster.
        score -= (1.0f - clampedHp) * 25.0f;
        // Hysteresis so units don't thrash between equally good targets.
        if (isCurrentTarget)
            score -= 15.0f;
        return score;
    }

    // Deterministic lateral flank-step direction (-1 left, +1 right) when MayHitFriends
    // blocks a shot, keyed on unit handle parity so two units step apart rather than together.
    inline float ComputeFlankStrafeDirection(uint32_t unitHandle, int phase)
    {
        const uint32_t mix = (unitHandle * 2654435761u) ^ static_cast<uint32_t>(phase & 1);
        return ((mix & 1u) != 0u) ? 1.0f : -1.0f;
    }

    // -------------------------------------------------------------------------
    // 3. Scavenger Threat Avoidance & Smart Stuck Recovery
    // -------------------------------------------------------------------------

    inline constexpr size_t kMaxDangerZones = 32;
    inline constexpr size_t kMaxScrapBlacklist = 32;
    inline constexpr size_t kMaxStuckTrackers = 64;
    inline constexpr float kThreatHardRejectScore = 1e12f;

    struct DangerZone
    {
        int team = -1;
        float x = 0.0f;
        float z = 0.0f;
        float radiusSq = 0.0f;
        float expireAt = 0.0f;
        bool active = false;
    };

    class DangerZoneTable
    {
    public:
        void Clear()
        {
            for (auto& z : m_zones)
                z = {};
        }

        void Record(int team, float x, float z, float radius, float now, float ttlSec = 50.0f)
        {
            if (radius < 10.0f)
                radius = 10.0f;
            const float rSq = radius * radius;
            int freeSlot = -1;
            int oldestSlot = 0;
            float oldestExpire = m_zones[0].expireAt;

            for (size_t i = 0; i < kMaxDangerZones; ++i)
            {
                auto& e = m_zones[i];
                if (e.active && (now > e.expireAt || now < e.expireAt - ttlSec - 10.0f))
                    e = {};

                if (e.active)
                {
                    // Merge nearby same-team danger zones instead of filling the ring.
                    if (e.team == team)
                    {
                        const float dx = e.x - x;
                        const float dz = e.z - z;
                        if (dx * dx + dz * dz <= 900.0f) // within 30 m
                        {
                            e.x = 0.5f * (e.x + x);
                            e.z = 0.5f * (e.z + z);
                            e.radiusSq = std::max(e.radiusSq, rSq);
                            e.expireAt = now + ttlSec;
                            return;
                        }
                    }
                    if (e.expireAt < oldestExpire)
                    {
                        oldestExpire = e.expireAt;
                        oldestSlot = static_cast<int>(i);
                    }
                }
                else if (freeSlot < 0)
                {
                    freeSlot = static_cast<int>(i);
                }
            }
            const int slot = (freeSlot >= 0) ? freeSlot : oldestSlot;
            m_zones[slot] = { team, x, z, rSq, now + ttlSec, true };
        }

        bool IsPointInDanger(int team, float x, float z, float now) const
        {
            for (const auto& e : m_zones)
            {
                if (!e.active || e.team != team)
                    continue;
                if (now > e.expireAt)
                    continue;
                const float dx = e.x - x;
                const float dz = e.z - z;
                if (dx * dx + dz * dz <= e.radiusSq)
                    return true;
            }
            return false;
        }

    private:
        DangerZone m_zones[kMaxDangerZones] = {};
    };

    struct ScrapBlacklistEntry
    {
        uint32_t scavHandle = 0;
        uint32_t scrapHandle = 0;
        float expireAt = 0.0f;
        bool active = false;
    };

    class ScrapBlacklistTable
    {
    public:
        void Clear()
        {
            for (auto& e : m_entries)
                e = {};
        }

        void Blacklist(uint32_t scavHandle, uint32_t scrapHandle, float now, float ttlSec = 45.0f)
        {
            if (scavHandle == 0 || scrapHandle == 0)
                return;
            int freeSlot = -1;
            int oldestSlot = 0;
            float oldestExpire = m_entries[0].expireAt;
            for (size_t i = 0; i < kMaxScrapBlacklist; ++i)
            {
                auto& e = m_entries[i];
                if (e.active && now > e.expireAt)
                    e = {};
                if (e.active)
                {
                    if (e.scavHandle == scavHandle && e.scrapHandle == scrapHandle)
                    {
                        e.expireAt = now + ttlSec;
                        return;
                    }
                    if (e.expireAt < oldestExpire)
                    {
                        oldestExpire = e.expireAt;
                        oldestSlot = static_cast<int>(i);
                    }
                }
                else if (freeSlot < 0)
                {
                    freeSlot = static_cast<int>(i);
                }
            }
            const int slot = (freeSlot >= 0) ? freeSlot : oldestSlot;
            m_entries[slot] = { scavHandle, scrapHandle, now + ttlSec, true };
        }

        bool IsBlacklisted(uint32_t scavHandle, uint32_t scrapHandle, float now) const
        {
            if (scavHandle == 0 || scrapHandle == 0)
                return false;
            for (const auto& e : m_entries)
            {
                if (e.active && e.scavHandle == scavHandle && e.scrapHandle == scrapHandle && now <= e.expireAt)
                    return true;
            }
            return false;
        }

    private:
        ScrapBlacklistEntry m_entries[kMaxScrapBlacklist] = {};
    };

    // An AI team's scavenger turns back for an enemy near its route once, then
    // not again for kProactiveRetreatCooldownSec: time to drive home, set off
    // again and get past. Without the limit an enemy that stays put sends it
    // home on every trip and the team's economy stops.
    inline constexpr float kProactiveRetreatCooldownSec = 120.0f;

    class ProactiveRetreatLimiter
    {
    public:
        void Clear()
        {
            for (auto& e : m_entries)
                e = {};
        }

        // True, and starts the cooldown, when this scavenger may retreat now.
        bool TryRetreat(uint32_t scavHandle, float now)
        {
            if (scavHandle == 0)
                return false;
            Entry* slot = &m_entries[0];
            for (auto& e : m_entries)
            {
                if (e.scavHandle == scavHandle)
                {
                    // now < e.at: the game clock went back (loaded save).
                    if (now >= e.at && now - e.at < kProactiveRetreatCooldownSec)
                        return false;
                    slot = &e;
                    break;
                }
                if (slot->scavHandle != 0 && (e.scavHandle == 0 || e.at < slot->at))
                    slot = &e;
            }
            *slot = { scavHandle, now };
            return true;
        }

    private:
        struct Entry
        {
            uint32_t scavHandle = 0;
            float at = 0.0f;
        };
        Entry m_entries[64] = {};
    };

    struct StuckEscapeEntry
    {
        uint32_t unitHandle = 0;
        uint32_t lastScrapHandle = 0;
        float lastEpisodeStart = 0.0f;
        float lastTickTime = 0.0f;
        int episodeCount = 0;
        int sameScrapEpisodes = 0;
        bool active = false;
    };

    struct StuckEscapeControl
    {
        float steer = 0.0f;
        float strafe = 0.0f;
        float braccel = -1.0f;
        int episodeCount = 1;
        bool abandonScrap = false;
    };

    class StuckEscapeTracker
    {
    public:
        void Clear()
        {
            for (auto& e : m_entries)
                e = {};
        }

        // Called on each tick while a task is in stuckState == 10 (the stock blind straight-reverse).
        // Detects new stuck episodes (gap > 0.6s since last tick) and escalates escape steering.
        StuckEscapeControl ComputeEscape(uint32_t unitHandle, uint32_t scrapHandle, float now)
        {
            StuckEscapeControl out = {};
            if (unitHandle == 0)
                return out;

            StuckEscapeEntry* entry = FindOrCreate(unitHandle, now);
            const bool newEpisode = (!entry->active) || (now - entry->lastTickTime > 0.6f) || (now < entry->lastTickTime);
            if (!entry->active)
            {
                entry->active = true;
                entry->unitHandle = unitHandle;
                entry->episodeCount = 0;
                entry->sameScrapEpisodes = 0;
                entry->lastScrapHandle = scrapHandle;
            }

            if (newEpisode)
            {
                // Decay episode count if the unit drove cleanly for > 18 s.
                if (now - entry->lastEpisodeStart > 18.0f || now < entry->lastEpisodeStart)
                {
                    entry->episodeCount = 0;
                    entry->sameScrapEpisodes = 0;
                }
                entry->episodeCount += 1;
                entry->lastEpisodeStart = now;
                if (scrapHandle != 0 && scrapHandle == entry->lastScrapHandle)
                {
                    entry->sameScrapEpisodes += 1;
                }
                else
                {
                    entry->lastScrapHandle = scrapHandle;
                    entry->sameScrapEpisodes = (scrapHandle != 0) ? 1 : 0;
                }
            }
            entry->lastTickTime = now;

            const float baseSide = ComputeFlankStrafeDirection(unitHandle, entry->episodeCount);
            out.episodeCount = entry->episodeCount;
            if (entry->episodeCount == 1)
            {
                out.steer = baseSide * 0.65f;
                out.strafe = baseSide * 0.55f;
                out.braccel = -0.90f;
            }
            else if (entry->episodeCount == 2)
            {
                out.steer = baseSide * 1.0f;
                out.strafe = baseSide * 0.90f;
                out.braccel = -1.0f;
            }
            else
            {
                // Episode 3+: hard turn + full strafe to break out of concave rock wedges.
                out.steer = baseSide * 1.0f;
                out.strafe = baseSide * 1.0f;
                out.braccel = -0.60f;
            }
            out.abandonScrap = (scrapHandle != 0 && entry->sameScrapEpisodes >= 2);
            return out;
        }

    private:
        StuckEscapeEntry* FindOrCreate(uint32_t unitHandle, float now)
        {
            int freeSlot = -1;
            int oldestSlot = 0;
            float oldestTick = m_entries[0].lastTickTime;
            for (size_t i = 0; i < kMaxStuckTrackers; ++i)
            {
                if (m_entries[i].active)
                {
                    if (m_entries[i].unitHandle == unitHandle)
                        return &m_entries[i];
                    if (m_entries[i].lastTickTime < oldestTick)
                    {
                        oldestTick = m_entries[i].lastTickTime;
                        oldestSlot = static_cast<int>(i);
                    }
                }
                else if (freeSlot < 0)
                {
                    freeSlot = static_cast<int>(i);
                }
            }
            const int slot = (freeSlot >= 0) ? freeSlot : oldestSlot;
            m_entries[slot] = {};
            m_entries[slot].lastTickTime = now;
            return &m_entries[slot];
        }

        StuckEscapeEntry m_entries[kMaxStuckTrackers] = {};
    };
} // namespace BZROpenShim::ModernRtsAiPolicy
