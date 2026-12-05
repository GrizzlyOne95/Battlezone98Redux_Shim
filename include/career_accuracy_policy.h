// career_accuracy_policy.h
// BZR Open Shim - shot ledger and display text for Career weapon accuracy.
//
// Pure policy, no engine access. A shot is one ordnance round the local
// player's own weapon built. Ordnance is pooled (a dead round is reused with
// Init only), so a record is keyed by the Ordnance pointer and dropped every
// time the factory hands that pointer out again. A shot is credited with at
// most one hit, whatever its direct impact and splash touch, so accuracy can
// never pass 100%.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace BZROpenShim::CareerAccuracy
{
    enum class Credit : unsigned char
    {
        NotRecorded,     // not one of the player's shots (or evicted)
        WrongDamager,    // the damage names another owner (a victim's death blast)
        Allied,          // the player's own team or an ally
        NotTarget,       // neutral (team 0) or an unreadable team
        AlreadyCredited, // the shot already counted its hit
        Credited,
    };

    // Whether damage or a snipe on a victim of victimTeam scores for a
    // shooter of shooterTeam. alliedByRelation: the engine's team relation
    // says the victim's team is friendly to the player. Neutral (team 0)
    // objects are props, not targets: splash on one must not score.
    inline Credit ClassifyVictim(int victimTeam, int shooterTeam, bool alliedByRelation) noexcept
    {
        if (victimTeam <= 0 || victimTeam >= 16) return Credit::NotTarget; // neutral or unreadable
        if (victimTeam == shooterTeam || alliedByRelation) return Credit::Allied;
        return Credit::Credited;
    }

    struct ShotRecord
    {
        uintptr_t ordnance = 0;
        uintptr_t owner = 0; // owner OBJ76 the factory was given
        int team = -1;       // owner's team when the shot was fired
        bool credited = false;
    };

    // Fixed storage: no allocation on the fire or damage path. When more of
    // the player's rounds are in flight than there are slots, the oldest record
    // is overwritten and that round can no longer score (it still counted as
    // fired), which errs on the low side.
    template <size_t N>
    class ShotLedger
    {
    public:
        void Clear() noexcept { slots_ = {}; next_ = 0; }

        // Called for every ordnance the factory returns, the player's or not.
        void Forget(uintptr_t ordnance) noexcept
        {
            if (!ordnance) return;
            for (ShotRecord& slot : slots_)
                if (slot.ordnance == ordnance) slot = ShotRecord{};
        }

        void Record(uintptr_t ordnance, uintptr_t owner, int team) noexcept
        {
            if (!ordnance) return;
            Forget(ordnance);
            slots_[next_] = ShotRecord{ordnance, owner, team, false};
            next_ = (next_ + 1) % N;
        }

        // victimTeam: the damaged object's team; see ClassifyVictim.
        Credit TryCredit(uintptr_t ordnance, uintptr_t damager, int victimTeam, bool alliedByRelation) noexcept
        {
            if (!ordnance) return Credit::NotRecorded;
            for (ShotRecord& slot : slots_)
            {
                if (slot.ordnance != ordnance) continue;
                if (slot.owner != damager) return Credit::WrongDamager;
                const Credit victim = ClassifyVictim(victimTeam, slot.team, alliedByRelation);
                if (victim != Credit::Credited) return victim;
                if (slot.credited) return Credit::AlreadyCredited;
                slot.credited = true;
                return Credit::Credited;
            }
            return Credit::NotRecorded;
        }

        // The record for a recorded round, else null.
        const ShotRecord* Find(uintptr_t ordnance) const noexcept
        {
            for (const ShotRecord& slot : slots_)
                if (ordnance && slot.ordnance == ordnance) return &slot;
            return nullptr;
        }

        bool Contains(uintptr_t ordnance) const noexcept
        {
            for (const ShotRecord& slot : slots_)
                if (ordnance && slot.ordnance == ordnance) return true;
            return false;
        }

    private:
        std::array<ShotRecord, N> slots_{};
        size_t next_ = 0;
    };

    // "-" before the first recorded shot, else one decimal and a percent
    // sign. Hits are clamped to shots: records from separate profiles or a
    // hand-edited file must not show more than 100%.
    inline std::string FormatAccuracy(long long fired, long long hit)
    {
        if (fired <= 0) return "-";
        if (hit < 0) hit = 0;
        if (hit > fired) hit = fired;
        char buffer[16] = {};
        std::snprintf(buffer, sizeof(buffer), "%.1f%%",
                      static_cast<double>(hit) * 100.0 / static_cast<double>(fired));
        return buffer;
    }
}
