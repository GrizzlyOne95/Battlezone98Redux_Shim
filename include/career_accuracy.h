#pragma once
// Career weapon accuracy (issue #1109): shots the local player's own weapons
// fire and how many of them hit a non-allied target, plus sniper kills (a
// player round sniping the pilot out of a non-allied craft or person).
// Persisted as profile.<key>.career.shotsFired / shotsHit / snipes and
// shown on the Career screen. Runs whenever [Career] StatsTracking is on; reads engine state only,
// never writes gameplay, sim or network state.
//
// Native seams (Docs/CAREER_ACCURACY.md):
//   * entry detour on the OrdnanceClass factory 0x00586FF0: every round any
//     weapon builds; the player's are recorded by Ordnance pointer.
//   * call thunk at 0x0058416C in Ordnance::SimulateAll: names the ordnance
//     being simulated, so splash from its explosion maps back to the shot.
//   * the shared DamageAlloc adapters in hud_feedback.cpp credit the hit.
//   * call redirect at 0x005D6FA3 in SniperShell::Hit (the IsRemote call
//     that runs only after a successful snipe) counts the snipe.
#include <cstdint>

namespace BZROpenShim::CareerAccuracy
{
    // Career tracking is on and the game build is the qualified one:
    // HudFeedback then installs the shared DamageAlloc adapters.
    bool WantsDamage() noexcept;

    // Frame thread (HudFeedback::Tick). Installs the two seams (retrying
    // like the other HUD installers) and moves counted shots/hits into the
    // career record every few seconds.
    void Tick();

    // HudFeedback supplies the engine team relation once its rows bind:
    // allied(team) is true when that team is friendly to the local player.
    // Only asked for a recorded shot. Without it, same-team only.
    using TeamAllied = bool (*)(int team) noexcept;
    void SetTeamRelation(TeamAllied allied) noexcept;

    // DamageAlloc adapters, sim thread, before the original runs. object is
    // the complete GameObject, damage the engine DAMAGE record.
    void NoteDamage(const void* object, const void* damage) noexcept;

    // Splinter payload bridge: rounds built inside this scope are another
    // weapon's children, not shots.
    struct ChildOrdnanceScope
    {
        ChildOrdnanceScope() noexcept;
        ~ChildOrdnanceScope();
        ChildOrdnanceScope(const ChildOrdnanceScope&) = delete;
        ChildOrdnanceScope& operator=(const ChildOrdnanceScope&) = delete;
    };

    // Mission boundary: forget in-flight shots (pointers die with the world).
    void ResetMission() noexcept;
    // Session end: hand anything still counted to the career writer.
    void FlushToCareer();
}

namespace BZROpenShim::Hooks
{
    // career_stats.cpp: queue the deltas for the current profile (career and
    // mission totals) and wake the writer. Game thread. A periodic call pins
    // the session's mission key; the session-end call uses it and releases it.
    void RecordCareerAccuracy(long fired, long hit, long snipes, bool sessionEnd);
}
