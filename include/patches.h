// patches.h
// BZR Open Shim - patch definitions for BZR.exe v2.2.301
//
// Copyright (C) 2025 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once
#include "hook_engine.h"
#include <vector>

namespace BZROpenShim
{
    // Signature check block - 256 bytes at this address must match before patching
    // Default address, can be overridden by config
    static constexpr uint32_t DEFAULT_BZR_SIGNATURE_ADDR = 0x00868300;

    // -----------------------------------------------------------------------
    // Hop-fix trampoline addresses in this DLL.
    // -----------------------------------------------------------------------
    struct BzrString;
    extern "C" {
        void __cdecl Trampoline_HopFix1();
        void __cdecl Trampoline_HopFix2();
        void __cdecl Trampoline_HopFix3();
        void __cdecl Trampoline_Probe_MapSorting();
        void __cdecl Trampoline_VehicleListModFix1();
        void __cdecl Trampoline_VehicleListModFix4();
        void __cdecl Trampoline_CommandHelp();
        void __cdecl Trampoline_JoinerEventHook();
        void __cdecl Trampoline_BanButtonHook1();
        void __cdecl Trampoline_BanButtonHook2();
        void __cdecl Trampoline_AutoSaveLoadButtonHook();
        void __cdecl Trampoline_RestartMissionPauseHook();
        void __cdecl Trampoline_RestartMissionFailureHook();
        // Run the stock Restart handler body (ecx = the screen, as stock).
        void __fastcall Trampoline_RestartMissionPauseStock(void* screen);
        void __fastcall Trampoline_RestartMissionFailureStock(void* screen);
        void __cdecl Trampoline_TurretCraftAimPitchMultiplier();
        void __cdecl Trampoline_TurretTankAimPitchMultiplier();
        void __cdecl Trampoline_UnderAttackAlertHook1();
        void __cdecl Trampoline_UnderAttackAlertHook2();
        void __cdecl Trampoline_OffensiveAttackRevealHook();
        void __cdecl Trampoline_TurretTankAttackRevealHook();
        void __cdecl Trampoline_EngineFlameHoverCraftEmit();
        void __cdecl Trampoline_ArtilleryWeaponSelect();
        void __cdecl Trampoline_LayMinesWeaponSelect();
        void __cdecl Trampoline_LayMinesSetSelected();
        void __cdecl Trampoline_ArtilleryTriggerVolley();
        void __cdecl Trampoline_LensFlareMatMgrGuard1();
        void __cdecl Trampoline_LensFlareMatMgrGuard2();
    }

    // -----------------------------------------------------------------------
    // Return-jump pointer storage (filled at patch time by the loader).
    // Each holds the address in BZR.exe where its trampoline resumes.
    // -----------------------------------------------------------------------
    inline void* g_RetAddr_HopFix1           = nullptr;
    inline void* g_RetAddr_HopFix2           = nullptr;
    inline void* g_RetAddr_HopFix3           = nullptr;
    inline void* g_RetAddr_Probe_MapSorting  = nullptr;
    inline void* g_RetAddr_VehicleListModFix1 = nullptr;
    inline void* g_RetAddr_VehicleListModFix4 = nullptr;
    inline void* g_RetAddr_CommandHelpHandled = nullptr;
    inline void* g_RetAddr_CommandHelpFallback = nullptr;
    inline void* g_RetAddr_JoinerEventHook    = nullptr;
    inline void* g_RetAddr_BanHook1           = nullptr;
    inline void* g_RetAddr_BanHook2           = nullptr;
    inline void* g_RetAddr_AutoSaveLoadHook   = nullptr;
    // Global the AutoSave load-button site loads (mov eax, [global]); read
    // from the site in ResolveStaticReturnPointers before the hook goes in.
    inline uint32_t g_AutoSaveLoadReplayGlobal = 0;
    // First instruction after the 7-byte prologue of the stock Restart
    // handlers (pause 0x00788F40, failure 0x00791F50) the restart hooks
    // replay to run the stock body (#1609).
    inline void* g_RetAddr_RestartMissionPause   = nullptr;
    inline void* g_RetAddr_RestartMissionFailure = nullptr;
    inline void* g_RetAddr_TurretCraftAimPitchMultiplier = nullptr;
    inline void* g_RetAddr_TurretTankAimPitchMultiplier = nullptr;
    inline void* g_RetAddr_UnderAttackAlertHook1 = nullptr;
    inline void* g_RetAddr_UnderAttackAlertHook2 = nullptr;
    inline void* g_RetAddr_OffensiveAttackRevealHook = nullptr;
    inline void* g_RetAddr_TurretTankAttackRevealHook = nullptr;
    inline void (*g_BZRFnPtr_JoinerEventOriginal)() = nullptr;
    inline void** g_MapListObject = nullptr;

    // -----------------------------------------------------------------------
    // LensFlare::~LensFlare singleton guards.
    //
    // Each holds the address of its own detour site in BZR.exe. The stolen
    // bytes are exactly the two instructions the trampoline replays, so the
    // trampolines derive both of their destinations from this one value:
    // site+5 resumes after the replay, site+13 skips the virtual call. The
    // two sites have identical relative layout, so no other address is baked
    // into the guards. See scripts/patches.json for the scanned sites.
    // -----------------------------------------------------------------------
    inline void* g_Site_LensFlareMatMgrGuard1 = nullptr;
    inline void* g_Site_LensFlareMatMgrGuard2 = nullptr;

    // Helper functions (implemented in trampolines.cpp and the src/patches hook files)
    void InstallBriefingAssetOverrides();
    void InstallOgreMaterialCollisionGuard(bool enabled);
    // Runs the latched Ogre installer requests on the main thread (#1409).
    void RunPendingOgreInstallersOnMainThread();
    // Main thread, before Ogre parses the Modable group.
    void InstallOgreMaterialCollisionGuardBeforeModableParse();

    // -----------------------------------------------------------------------
    // Build the active hop-fix patch list.
    // -----------------------------------------------------------------------
    inline std::vector<HookEngine::PatchDef> BuildPatchList()
    {

        std::vector<HookEngine::PatchDef> patches =
        {
            // Custom planets only; a .pvi sidecar opts into time-based loop
            // points and screen-owned intro audio. Stock planet calls stay stock.
            { 0, HookEngine::PatchType::REL32, {}, "Custom Planet Video Playback", false, {} },
            // MultGMission team-path lookups: a missing teamNa path falls back instead of crashing.
            { 0, HookEngine::PatchType::REL32, {}, "MultG Team Path Find Init", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "MultG Team Path Find Respawn", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "MultG Team Path Find Reset", false, {} },
            // TRN cloud layer draws after (in front of) the TRN sky planets (#1709).
            { 0, HookEngine::PatchType::REL32, {}, "Sky Cloud Layer Draw", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Campaign Manifest ID", false, {} },
            // Main-menu banner follows the SP 98/TRO toggle (odyssey.ogv in TRO).
            { 0, HookEngine::PatchType::REL32, {}, "TRO Banner Mode Refresh 1/2", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "TRO Banner Mode Refresh 2/2", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "TRO Banner Movie Name", false, {} },
            // TRO 1.3 [CraftClass] cloakOnSound / cloakOffSound ODF keys.
            { 0, HookEngine::PatchType::REL32, {}, "Craft Cloak PlaySound", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Craft Decloak PlaySound", false, {} },
            // TRO 1.3 faction win/fail screens and mod-provided BD/CRA briefing frames.
            { 0, HookEngine::PatchType::REL32, {}, "TRO Mission Success Image", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "TRO Mission Failed Image", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "TRO Mission Briefing Image", false, {} },
            // The map-description loader has a 2400-byte stack array and
            // appends a NUL after copying. Clamp to 2399, not 2400: the stock
            // limit triggers its range-check failure for any larger .des.
            // One guarded write changes both the comparison and assignment.
            { 0, HookEngine::PatchType::BYTES, { 0x81, 0xBD, 0x54, 0xF6, 0xFF, 0xFF, 0x5F, 0x09, 0x00, 0x00, 0x76, 0x0A, 0xC7, 0x85, 0x54, 0xF6, 0xFF, 0xFF, 0x5F, 0x09, 0x00, 0x00 }, "Map Description Bounds Guard", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Map Sorting", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "GameObject Handle Stale Slot Guard", false, {} },
            // ODF legacy-section compatibility (odf_item_hooks.cpp): JMP5
            // detours on the engine UseItem/GetItemSize/UnlockItem trio so
            // ODF text is normalized before the ParameterDB parser runs.
            // Each site re-verifies its prologue and builds an original-call
            // trampoline at install; any failure keeps stock behavior.
            { 0, HookEngine::PatchType::JMP5, {}, "ODF UseItem Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "ODF GetItemSize Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "ODF UnlockItem Hook", false, {} },
            // EditTerrain keeps a mission-owned Ogre texture at +0xBC and an
            // independent "map initialized" latch at +0xD0. Mission cleanup
            // releases the texture but leaves the latch set, so entering the
            // editor in a later mission skips reconstruction. The next terrain
            // edit then dereferences the null texture while refreshing the
            // lower-right world map. Test the resource itself instead; this is
            // the same seven-byte CMP with only its field displacement changed.
            { 0, HookEngine::PatchType::BYTES, { 0x83, 0xB8, 0xBC, 0x00, 0x00, 0x00, 0x00 }, "Editor World Map Resource Lifetime Guard", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Map List Rewrite for Hop-Fix 1/3", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Map List Rewrite for Hop-Fix 2/3", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Map List Rewrite for Hop-Fix 3/3", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Main Menu Version Text OpenShim", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Startup Log Version Text OpenShim", false, {} },
            // View setup stores the screen-space 2D depth floor as
            // near * 1.0000001, one float ULP in front of the near plane. HUD
            // text, gauges, weapon icons and the reticle all sit on that floor,
            // so for some far-clip values (driven by the TRN's NormalView
            // VisibilityRange) the projected z rounds past the near plane and
            // the whole layer is clipped. Repoint the mulss operand at a
            // constant with real margin; see Docs/Archive/2026/FEEDBACK_MASTER_20260909.md
            // section 12.1.
            { 0, HookEngine::PatchType::DWORD, {}, "HUD 2D Depth Floor Margin", false, {} },
            // ASCII saves (/asciisave) print every float and double with "%g",
            // which keeps 6 significant digits: 999999.875f is written as
            // "1e+06" and loads back as 1000000.0f, so script sentinels such
            // as BlackDog11's explodeTime == 999999.9f never match again and
            // the mission soft-locks. Repoint the two push imm32 operands of
            // the shared "%g\r\n" literal at OpenShim-owned "%.9g\r\n" and
            // "%.17g\r\n", which round-trip every float and double. The stock
            // readers ("%g"/"%lg") parse either, so stock can load the saves.
            // [Fixes] AsciiSavePrecision.
            { 0, HookEngine::PatchType::DWORD, {}, "ASCII Save Float Precision", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "ASCII Save Double Precision", false, {} },
            // cUI_SinglePlayer sets LoadMission_SinglePlayer to layer 10, sets
            // its text (creating the rendered text slot at layer 12), and then
            // erroneously calls SetLayer(3) after SetText. Because cUI_Text
            // only writes its slot layer byte during SetText/SetColor/SetVisible,
            // the button drops to layer 3 while its text stays at layer 12.
            // NOP the stray 19-byte SetLayer(3) call so it stays at layer 10
            // like trainingMission_SinglePlayer.
            { 0, HookEngine::PatchType::BYTES, { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 }, "SinglePlayerUI Load Button Stray SetLayer", false, {} },
            // Full-screen video backdrops use layer 9 (Ogre queue 69) and
            // full-screen movies use layer 10 (queue 70), while button text on
            // layer-10 buttons renders at layer 12 (queue 73, layer+61 in
            // FUN_00686520/FUN_00686590), letting text draw over full-screen
            // video. Raise backdrop layers to 14 (queue 74) and full-screen
            // video layers to 15 (queue 75).
            { 0, HookEngine::PatchType::BYTE1, { 0x0E }, "Fullscreen Video Overlay Layer MainScreen", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0E }, "Fullscreen Video Overlay Layer MissionSuccess", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0E }, "Fullscreen Video Overlay Layer SinglePlayer", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer MainScreen Intro", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer MainScreen Credits", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer SinglePlayer TRO Intro", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer MissionSuccess Credits", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer MissionSuccess Outro 1", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer MissionSuccess Outro 2", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x0F }, "Fullscreen Video Layer MissionSuccess Outro 3", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0xEB }, "Vehicle List Mod Fix 3/4 (Always Update Vehicle Control)", false, {} },
            // The UI render-frame catch (0x007C7340) runs the quality ladder, which
            // quits the application once exhausted and otherwise repopulates the options
            // screen through a stale pointer once options has been opened (AV at
            // 0x007C3B6F). The Lua error alert and the pause menu render through it, so
            // one Ogre exception while either was up killed the game. The funclet now
            // jumps straight to its log-and-continue branch (JMP 0x007C737B).
            { 0, HookEngine::PatchType::BYTES, { 0xEB, 0x39 }, "UI Render Exception Fail-Soft", false, {} },
            // Rewrites the whole `push 0x10188` that supplies DSBUFFERDESC.dwFlags
            // for the streaming music buffer, adding DSBCAPS_GLOBALFOCUS (0x8000)
            // so DirectSound stops muting it when the game loses foreground. The
            // guard and the payload both cover the five-byte instruction rather
            // than the immediate alone, so a build whose layout moved cannot land
            // this on some other instruction's operand.
            { 0, HookEngine::PatchType::BYTES, { 0x68, 0x88, 0x81, 0x01, 0x00 }, "Music Buffer Global Focus", false, {} },
            // SetPlatform writes the engine's input-smoothing bypass flag
            // (0x009198F4) as 1 only for the iOS platform and 0 otherwise.
            // Rewriting the whole else-branch `mov dword [0x9198F4], 0` to store
            // 1 makes every call leave UserProcess's steer/pitch/throttle/strafe
            // low-pass off -- BZCC's "Control Smoothing: Off". Opt-in. The payload is
            // empty here: FillControlSmoothingPayload builds it from the flag address
            // the matched site spells, so no build's address lives in this table.
            { 0, HookEngine::PatchType::BYTES, {}, "Disable Control Smoothing", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Chunk Render Resolve Hook", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Target Reticle Popup Recent-Hit Getter Hook", false, {} },
            // Person::Simulate selected-mask call: substitute only the carrier
            // getter so a malformed pilot with no carrier gets mask 0 and the
            // remainder of the stock simulation continues.
            { 0, HookEngine::PatchType::REL32, {}, "Pilot Carrier Null Guard", false, {} },
            // The same null carrier reached through a second accessor: a
            // five-slot loop calls Carrier::GetWeapon without checking
            // Person+0x1A0, so guarding GetSelected alone left this live.
            { 0, HookEngine::PatchType::REL32, {}, "Pilot Carrier Weapon Null Guard", false, {} },
            // Null reads a mission script or a bad ODF can reach (#1587, #1589,
            // #1591; script_crash_guards.cpp).
            { 0, HookEngine::PatchType::REL32, {}, "Patrol Missing AI Guard", false, {} },
            // test eax,eax / je +2C / movsx eax,[eax+38h] / nops: skip the
            // display-name copy when the weapon class was not found.
            { 0, HookEngine::PatchType::BYTES, { 0x85, 0xC0, 0x74, 0x2C, 0x0F, 0xBE, 0x40, 0x38, 0x90, 0x90, 0x90, 0x90, 0x90 }, "Unknown Weapon Powerup Name Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Unknown Weapon Armory Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Late SetAIControl Guard", false, {} },
            // The same kind of null read in unit and weapon code (#1762,
            // #1779; object_crash_guards.cpp).
            { 0, HookEngine::PatchType::REL32, {}, "Pickup Missing Path Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Dispenser Missing Payload Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Weapon Mine Missing Weapon Build Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Weapon Mine Missing Weapon Arm Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Weapon Mine Missing Weapon Simulate Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Weapon Mine Missing Weapon Remove Guard", false, {} },
            // The same, for a weapon with no ordnance class (#1812).
            { 0, HookEngine::PatchType::REL32, {}, "Weapon Missing Ordnance Simulate Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AI Fire Control Missing Ordnance Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Ballistic Aim Missing Ordnance Guard", false, {} },
            // SetAIControl after the mission has started (#1591).
            { 0, HookEngine::PatchType::REL32, {}, "AI Control Toggle Tick", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AI Control Toggle Query Lua", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AI Control Toggle Query Removal", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AI Control Toggle Mission Reset", false, {} },
            // Person::Simulate's sniper-crouch scan dereferences every
            // Carrier::GetWeapon result for the selected mask; an empty
            // selected hardpoint gets a non-SNIP stand-in instead of null.
            { 0, HookEngine::PatchType::REL32, {}, "Person Sniper Scan Weapon Null Guard", false, {} },
            // AI_Team_Compute_Other calls ScavengerProcess::GetScrapPosition on
            // whatever AI process a team scavenger holds; a remote scavenger
            // holds a NetProcess and the callee writes -1.0f past its 0x18-byte
            // allocation. The call goes through a type-checking guard.
            { 0, HookEngine::PatchType::REL32, {}, "Scavenger Process Scrap Position Guard", false, {} },
            // ShellCasings: the OrdnanceClass factory call of an accepted
            // Cannon/Mortar/SniperGun and MachineGun shot goes through a
            // bridge that runs the factory, then queues a cosmetic casing.
            // Removed at startup when [General] ShellCasings = 0.
            { 0, HookEngine::PatchType::REL32, {}, "Shell Casings Cannon Shot Call", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Shell Casings MachineGun Shot Call", false, {} },

            // PathBlockFaces: BlockCells entry detour. ODFs with pathBlock =
            // "faces"/"none" block only the path-grid cells inside their
            // collision solids; every other object keeps the stock box.
            // Removed at startup when [General] PathBlockFaces = 0.
            { 0, HookEngine::PatchType::JMP5, {}, "Path Block Faces BlockCells Hook", false, {} },
            // ProducerRallyPoints set mode: entry detours of the ground and
            // object aim GetCommand and ControlPanel::BroadcastCommand.
            // Pass-throughs unless V armed set mode; without all three, V
            // keeps the immediate rally set.
            { 0, HookEngine::PatchType::JMP5, {}, "Producer Rally Ground Command Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Producer Rally Object Command Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Producer Rally Broadcast Command Hook", false, {} },
            // Co-op production sharing keeps Team objects distinct and routes
            // only the shared scrap/pilot resource methods for teams 1-4.
            { 0, HookEngine::PatchType::JMP5, {}, "Co-op Production Team AddScrap Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Co-op Production Team SetScrap Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Co-op Production Team AddMaxScrap Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Co-op Production Team AddPilot Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Co-op Production Team AddMaxPilot Hook", false, {} },
            // RtsMarkers: pass-through on ControlPanel::BroadcastCommand
            // (what, GameObject*) that notes an order ping for the local
            // player. Without it, object orders draw no ping.
            { 0, HookEngine::PatchType::JMP5, {}, "RTS Markers Object Command Hook", false, {} },
            // FastMenuTransitions: main menu, Instant Action, Multiplayer and
            // Custom Campaigns keep their mounts but skip the Modable
            // clear+initialise while the group holds the main set; the mission
            // mount and the MP game room catch it up. All ten sites or none.
            // Removed at startup when [General] FastMenuTransitions = 0.
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild Main Store", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild Main Gate", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild IA Store", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild IA Gate", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild MP Store", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild MP Gate", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild List Store", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild List Gate", false, {} },
            // Campaign enter (optional pair, dropped by OPENSHIM_DISABLE_DEFER_CAMPAIGN_MOUNT).
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild Campaign Store", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Deferred Modable Rebuild Campaign Gate", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Deferred Modable Rebuild Mission Mount Call", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Deferred Modable Rebuild MP Room Mount Call", false, {} },
            // LensFlare::~LensFlare at 0x004F9250 runs from an atexit thunk
            // during CRT exit, after Ogre::MaterialManager has been destroyed.
            // It calls getSingleton and dereferences the null result twice for
            // a vtable+0x38 virtual call. Both sites are 5-byte JMP5 detours:
            // null resumes past the call with the pushed std::string argument
            // still balanced, non-null replays the stolen instructions, so the
            // remainder of the destructor (state byte, local string cleanup,
            // sub-objects, base dtors) behaves exactly as stock.
            { 0, HookEngine::PatchType::JMP5, {}, "LensFlare MaterialManager Guard 1/2", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "LensFlare MaterialManager Guard 2/2", false, {} },
            // The atexit thunk 0x00866C60 is the destructor's only entry point
            // at process exit; NOPing its 5-byte call keeps the whole
            // destructor from running after Ogre has torn MaterialManager down.
            // This covers the sub-object release at 0x004C85D0, which faults
            // before the two guarded derefs above.
            { 0, HookEngine::PatchType::BYTES, { 0x90, 0x90, 0x90, 0x90, 0x90 }, "LensFlare Exit Destructor Skip", false, {} },
            // HoverCraft::UpdateSounds' turbo-stop lookup: stop the craft's
            // own cached turbo loop, never the thrust loop that shares its
            // filename (which left +0x2C0 dangling and heap-corrupting).
            { 0, HookEngine::PatchType::REL32, {}, "HoverCraft Turbo Sound Stop Guard", false, {} },
            // HoverCraft construction collects every type-67 (throttle nacelle)
            // geo into an eight-slot stack array with no bound check; a ninth
            // overran the /GS cookie. The rewritten store stops at eight.
            { 0, HookEngine::PatchType::BYTES, { 0x8B, 0x85, 0x3C, 0xFF, 0xFF, 0xFF, 0x83, 0xF8, 0x08, 0x7D, 0x36, 0x8B, 0x8D, 0x50, 0xFF, 0xFF, 0xFF, 0x89, 0x4C, 0x85, 0xD0, 0x40, 0x89, 0x85, 0x3C, 0xFF, 0xFF, 0xFF, 0xEB, 0x23, 0x90, 0x90, 0x90 }, "HoverCraft Nacelle Array Cap", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "World Builder Save Destination Dialog", false, {} },
            // ControlPanel target-list EnemyP call: an opt-in local order
            // authoring relaxation. The global EnemyP implementation stays stock.
            { 0, HookEngine::PatchType::REL32, {}, "Neutral Attack Order Target Hook", false, {} },
            // AIP_Load_Account's one PREREQ_WhatIs call, wrapped by a
            // pass-through probe. It exists to log what the AI's construction
            // program resolves each item_name to; the stock result is always
            // returned unchanged, so no build decision moves.
            { 0, HookEngine::PatchType::REL32, {}, "AIP Prereq Name Resolve Probe", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AIP Prereq Name Resolve Probe Force Matching", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AIP Prereq Name Resolve Probe Building Matching", false, {} },
            // AddObjectClass's duplicate test, and the Units_Init call that
            // finishes class registration. Together they let a built class
            // carry every producer that can make it instead of only the first.
            { 0, HookEngine::PatchType::REL32, {}, "AI Multi Producer Maker Collect", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "AI Multi Producer Maker Apply", false, {} },
            // Redirect the sun's one contribution to the global ScreenFlash so
            // the fullscreen white quad can be dropped without touching the sun
            // disc, the six lens-flare sprites, or the two explosion callers of
            // the same ScreenFlash method. See include/sun_flash.h. The guard
            // covers the original rel32 operand, and the payload is only built
            // after SunFlash::VerifyCallSite confirms the preceding byte is a
            // CALL rel32 that resolves to ScreenFlash::AddFlash.
            { 0, HookEngine::PatchType::REL32, {}, "Sun Screen Flash Contribution Hook", false, {} },
            // The two explosion callers of the same ScreenFlash::AddFlash, so
            // [Display] ExplosionFlash can cap or drop the one-frame white
            // strobe, and the three player-damage callers of AddColorFlash for
            // [Display] DamageFlash. See include/screen_flash.h; each is
            // verified like the sun site.
            { 0, HookEngine::PatchType::REL32, {}, "Explosion Screen Flash Hook 1/2", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Explosion Screen Flash Hook 2/2", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Screen Flash Hook 1/3", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Screen Flash Hook 2/3", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Screen Flash Hook 3/3", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Reveal Probe 1/4", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Reveal Probe 2/4", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Reveal Probe 3/4", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Damage Reveal Probe 4/4", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Splinter Emitter Owner Propagation", false, {} },
            // [Display] FactionConstructionBlobs (construction_blob_faction.cpp).
            { 0, HookEngine::PatchType::REL32, {}, "Construction Blob Faction Producer Build Tag", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Construction Blob Faction Rig Unbuild Tag", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Portal Blob Render Out Effect Tag", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Portal Blob Render In Effect Tag", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Portal Blob Render Portal Update Tag", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "HoverCraft Engine Flame Emit Hook 1/2", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "HoverCraft Engine Flame Emit Hook 2/2", false, {} },
            // Redirect the two AI weapon-selection call sites so artillery and
            // lay-mines honour weaponMask. Each guard covers the original rel32
            // operand, so a build whose layout moved fails closed and the stock
            // call stays in place.
            { 0, HookEngine::PatchType::REL32, {}, "Artillery Weapon Mask Select Hook", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "LayMines Weapon Mask Select Hook", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "LayMines Weapon Mask Trigger Hook", false, {} },
            // Synchronized multi-hardpoint artillery volley. Each of these
            // replaces the five bytes of one indirect `Weapon::Trigger` virtual
            // call inside ArtilleryProcess::DoAttack with a CALL rel32, so the
            // guard covers the whole original instruction pair rather than an
            // operand. A build whose encoding moved fails the guard and the
            // stock indirect call stays in place.
            { 0, HookEngine::PatchType::BYTES, {}, "Artillery Volley Trigger Hook 1/4", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Artillery Volley Trigger Hook 2/4", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Artillery Volley Trigger Hook 3/4", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Artillery Volley Trigger Hook 4/4", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Engine Flame Control VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Engine Flame Submit VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Construction Blob Faction PreLoad VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Construction Blob Faction Control VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Construction Blob Faction Submit VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Portal Blob Render PreLoad VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Portal Blob Render Control VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Portal Blob Render Submit VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Chunk Effect Simulate VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Legacy World Update RenderQueue VTable Hook", false, {} },
            // Producer nested build menus (producer_build_menu.cpp): each
            // entry swaps one stock vtable slot, guarded by its stock pointer.
            { 0, HookEngine::PatchType::DWORD, {}, "Producer UpdateModeList VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Recycler UpdateModeList VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Factory UpdateModeList VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Producer SetActiveMode VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Recycler SetActiveMode VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Factory SetActiveMode VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Producer Deselect VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Recycler Deselect VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Factory Deselect VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "ConstructionRig UpdateModeList VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "ConstructionRig SetActiveMode VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "ConstructionRig Deselect VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "ControlPanel PostLoad VTable Hook", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "ControlPanel Cleanup VTable Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Vehicle List Mod Fix 1/4 (Force Mod-Scoped Assets 1/3)", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Vehicle List Mod Fix 2/4 (Force Mod-Scoped Assets 2/3)", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Vehicle List Mod Fix 4/4 (Force Mod-Scoped Assets 3/3)", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Custom Command /help Handler", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Joiner Event Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Ban Button Hook 1/2", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Ban Button Hook 2/2", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "AutoSave Load Button Hook", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Restart Mission Hook Pause", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Restart Mission Hook Failure", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "TurretCraft Aim Pitch Multiplier", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "TurretTank Aim Pitch Multiplier", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Under Attack Alert Hook 1/2", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Under Attack Alert Hook 2/2", false, {} },
            // Attack-reveal trampolines remain compiled for future requalification,
            // but the curated patches.json intentionally omits their call sites
            // because the previous definitions were known to crash the GOG build.
            // Keep them out of the active registry so a deliberately absent unsafe
            // patch is not misreported as stale deployment configuration.
            // Confirmed Redux 2.2.301 compatibility defects. These sites are
            // hash-gated, must resolve uniquely, and are applied by
            // redux_compatibility.cpp rather than the generic patch loop.
            { 0, HookEngine::PatchType::BYTES, {}, "Redux Numeric Locale Compatibility Call", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Redux TRN Binary Writer Mode", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Redux TRN Canonical Fwrite Hook", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Redux BZN Comma Decimal Float Read", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Redux BZN Comma Decimal Double Read", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "P2P Reliable Send Backlog", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "P2P Reliable First Retry", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "P2P Reliable Retry Interval", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "P2P Early Unreliable Drop Log", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "P2P Early Unreliable Deliver", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "P2P Early NAK Accept", false, {} },
            { 0, HookEngine::PatchType::BYTES, {}, "Sync Join Default On", false, {} },
            // "Infinite" sixth step of the MP Lives button; always on, armed
            // all-or-nothing by mp_lives_infinite.cpp.
            { 0, HookEngine::PatchType::BYTES, { 0x06 }, "Infinite Lives Click Max", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x06 }, "Infinite Lives Config Clamp", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Infinite Lives Host Label", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Infinite Lives Lobby Label", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "Infinite Lives Launch Fill", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Lobby Drop Keeps Match Local", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Lobby Drop Keeps Match Remote", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Lobby Drop Keeps Match Ping", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Ally Lock Survives UI Rebuild", false, {} },
            // Stock defects found by reading the game code (#1821-#1840):
            // stock_bug_fixes.cpp, save_side_data.cpp.
            { 0, HookEngine::PatchType::REL32, {}, "Inst4X Mission Defaults Default Build", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Inst4X Mission Defaults Named Build", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x89, 0x45, 0x98, 0x85, 0xC0, 0x74, 0x07, 0x83, 0xA0, 0xEC, 0x00, 0x00, 0x00, 0x00, 0x90, 0x90 }, "Black Dog 8 Missing APC Guard", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x89, 0x45, 0xF0, 0x85, 0xC0, 0x74, 0x3F, 0x8D, 0x48, 0x18, 0x8B, 0x11, 0xFF, 0x52, 0x0C, 0x90, 0x90, 0x90, 0x90, 0x90 }, "Turret Tank Attack Missing Target Guard", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x89, 0x45, 0xAC, 0x85, 0xC0, 0x74, 0x1E, 0x8D, 0x48, 0x18, 0x8B, 0x11, 0xFF, 0x52, 0x1C, 0x90, 0x90, 0x90, 0x90, 0x90 }, "Queued Hull Voice Player Guard", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Music Stream Reuse", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x8B, 0x45, 0xE0, 0xC7, 0x00, 0x01, 0x00, 0x00, 0x00, 0xC6, 0x40, 0x13, 0x00, 0x6A, 0x0F, 0xFF, 0x75, 0x08, 0x83, 0xC0, 0x04, 0x50 }, "ODF Cache Name Length", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Sprite Table Name Width Full", false, {} },
            { 0, HookEngine::PatchType::DWORD, {}, "Sprite Table Name Width Short", false, {} },
            { 0, HookEngine::PatchType::BYTE1, { 0x24 }, "Sprite Table Long Line", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x8B, 0x85, 0x74, 0xFF, 0xFF, 0xFF, 0x33, 0xC9, 0x8A, 0x14, 0x08, 0x88, 0x54, 0x0D, 0xD4, 0x84, 0xD2, 0x74, 0x06, 0x41, 0x83, 0xF9, 0x27, 0x72, 0xEF, 0xEB, 0x40 }, "Object Label Save Length", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Missing Debriefing Text", false, {} },
            { 0, HookEngine::PatchType::BYTES, { 0x75, 0x14 }, "ODF Block Comment End", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Map Time Decimal", false, {} },
            { 0, HookEngine::PatchType::JMP5, {}, "AIP Comment At End Of File", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Save Side Data Mission Save", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Save Side Data Normal Save", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Save Side Data Load", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Objective Text Panel Load", false, {} },
            { 0, HookEngine::PatchType::REL32, {}, "Objective Text Script Add", false, {} },
        };

        // Future: could also load this list from JSON
        return patches;
    }
} // namespace BZROpenShim
