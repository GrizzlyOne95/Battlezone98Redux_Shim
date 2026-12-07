#pragma once

// modern_rts_ai.h
// Native hooks for the Modern RTS AI suite (issue #1228):
//   - [Gameplay] RtsAttackMove (default 0)
//   - [Gameplay] SquadFormations (default 0: Off/Wedge/Line/Box/Column/Echelon)
//   - [Gameplay] SquadCombatAi (default 0)
//   - [Gameplay] SquadFocusFire (default 0)
//   - [Gameplay] ScavengerThreatAvoidance (default 0)
//   - [Gameplay] SmartStuckRecovery (default 0)
//
// All options default OFF, fail closed if any address/prologue mismatches,
// and stand down in network games unless MpGateLiftActive() is true.

#include <cstdint>

namespace BZROpenShim::Hooks
{
    void InstallModernRtsAiHooksIfPossible();
    void ReloadModernRtsAiConfig();
    void RefreshModernRtsAiState();
    void ResetModernRtsAi();

    // Attack-Move integration (called by rts_order_queue.cpp / ControlPanel hooks).
    bool IsRtsAttackMoveActive();
    bool IsRtsAttackMoveModifierHeld();
    void MarkUnitsAttackMove(const uint32_t* handles, int count);
    void ClearUnitsAttackMove(const uint32_t* handles, int count);
    const char* FormatRtsAttackMoveLabel(bool queueHeld, const char* stockLabel);

    // Squad Formations group-move destination fan-out (called by rts_order_queue.cpp).
    bool IsSquadGroupMoveFanoutActive();
    bool TryComputeSquadGroupMoveOffset(int slot,
                                        int count,
                                        float dirX,
                                        float dirZ,
                                        float& outDx,
                                        float& outDz);

    // Squad Combat AI friendly-fire flank-step (called from AttackTask DoStand/DoBlast site hooks).
    void ApplySquadFriendlyFireFlankStep(void* attackTask);

    // Scavenger Threat Avoidance + Scrap Blacklist (called from ScoreScrapCandidateFromCallsite).
    // Returns true if the candidate scrap should be rejected or penalized; writes adjusted score to outScore.
    bool ApplyScavengerScrapThreatAndBlacklist(void* craft,
                                               void* candidateObject,
                                               float candidateX,
                                               float candidateZ,
                                               float currentScore,
                                               float& outScore);
} // namespace BZROpenShim::Hooks
