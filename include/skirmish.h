#pragma once

namespace BZROpenShim
{
    // Native skirmish (issue #1227): with [Skirmish] Enabled = 1 (the
    // default, owner decision 2026-12-07), a stock strategy map (multst*.bzn)
    // started in single player gets a Recycler and scrap for the player and
    // for an AI team (and an optional second AI: ally, enemy or
    // free-for-all), the AI teams' AIPs, and a win/loss when you or every
    // enemy side has no Recycler or Factory left (include/skirmish_policy.h).
    // The stock MultSTMission already builds the player's craft offline.
    // Never runs in a network game.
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
        // This single-player mission is a running skirmish and `team` is one of its AI
        // teams. Also true after a skirmish save is loaded.
        bool RunsAiTeam(int team);
        // Re-reads the [Skirmish] picks (recyclers, plan, ship, scrap, AI
        // mode) from openshim.ini. For the Skirmish screen, before a launch.
        void ReloadConfig();
        // A non-stock strategy map (a workshop or addon map) launched from the
        // Skirmish screen: loads of that stem are set up like a multst map, and
        // the map's own <stem>.lua is not served (CR's skirmish stub is, when
        // installed). Empty clears it; the stock Instant Action screen clears
        // it so a plain IA load of the same map stays stock.
        void SetLaunchedMap(const char* stem);
        // The engine is about to read this mission file (a map's .bzn or a
        // save): tells a new game from a loaded one.
        void NoteMissionLoading(const char* path);
        // The latched stem (lowercase), or empty.
        const char* LaunchedMap();
        // From the mission mount bridge, after the stock mount (0x0076E6C0,
        // `workshop` = its this, `mode` = its first arg). An offline load of
        // the latched map: mounts that map's multiplayer list entry through
        // buildSingleIAResource (folder, Ogre overlay, enabled mods), which a
        // single-player mount never finds. No-op otherwise.
        void MountLaunchedMap(void* workshop, int mode, const char* name);
        // Main menu built: clears the latch once its map was mounted, so a
        // later Load Game or stock load does not inherit it.
        void OnMainMenuBuilt();
        // The rows MountLaunchedMap needs are bound on this build.
        bool CanMountWorkshopMaps();
    }
}
