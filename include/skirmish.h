#pragma once

namespace BZROpenShim
{
    // Native skirmish (issue #1227, phase 0): with [Skirmish] Enabled = 1, a
    // stock strategy map (multst*.bzn) started in single player gets a
    // Recycler and scrap for the player and for an AI team, the AI team's
    // AIP, and a win/loss when one side has no Recycler or Factory left.
    // The stock MultSTMission already builds the player's craft offline.
    // Off by default; never runs in a network game.
    namespace Skirmish
    {
        // Binds the engine rows once. Safe to call from the deferred-hook
        // retry loop.
        void InstallIfPossible();
        // World render tick: runs the state machine inline only when the
        // frameStarted drain is not installed.
        void Tick();
        // frameStarted drain (RunDeferredSceneMutations): builds objects.
        void RunDeferred();
        // Installed and bound: an offline multst load will be set up.
        bool IsActive();
        // Re-reads the [Skirmish] picks (recyclers, plan, ship, scrap, AI
        // mode) from openshim.ini. For the Skirmish screen, before a launch.
        void ReloadConfig();
    }
}
