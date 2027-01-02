#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "bzr_string.h"

namespace BZROpenShim
{
    // Stock GameObjectHandle::GetObj replacement. Rejects empty/stale pool
    // slots before the stock wrapper dereferences their null object state.
    void* __cdecl GameObjectHandleGetObjHardened(int handle);

    // Stable status returned by the optional OpenShimSetBZRNetNickname bridge.
    // Keep numeric values stable because companion DLLs resolve the C export
    // dynamically and intentionally do not link against OpenShim internals.
    enum class BzrNetNicknameResult : uint32_t
    {
        // Reserved for ABI compatibility with earlier experimental callers.
        NativeSendCompleted = 0,
        StoredForNextConnection = 1,
        InvalidNickname = 2,
        UnsupportedBuild = 3,
        NativeStateInvalid = 4,
        PersistenceFailed = 5,
        LiveSendUnavailable = 6,
        // The lounge control connection was closed so stock can reconnect and
        // send a fresh Authorization containing the persisted nickname.
        ReauthQueued = 7,
    };

    // An empty (or all-whitespace) nickname clears the override, so the next
    // BZRNet connection uses the Steam/GOG account name again.
    BzrNetNicknameResult SetBzrNetNicknameFromBridge(const char* nickname);
    // Runtime-resolved BZR pointers and helpers.
    void ResolveBzrHooks(bool isSteam);
    void RetryDeferredRuntimeHooks();
    // Test seam: sleeps the patch thread when OPENSHIM_TEST_INIT_DELAY_AT names
    // `point`, for OPENSHIM_TEST_INIT_DELAY_MS (1..60000). Reproduces a slow
    // startup, which lands the installs after `point` while the shell renders.
    void TestInitDelayPoint(const char* point);
    // OPENSHIM_NEVER_ACTIVATE: process-wide user32 activation hooks. Idempotent
    // (each call re-sweeps loaded modules); a no-op unless the flag is set.
    // See src/patches/never_activate.cpp.
    void InstallNeverActivateHooks();
    // OPENSHIM_UNCLAMP_WINDOW: GetMonitorInfo reports a large work area so a
    // windowed test client keeps its Ogre.cfg size on a small (disconnected)
    // desktop. A no-op unless the flag is set. See src/patches/window_unclamp.cpp.
    void InstallWindowUnclampIfRequested();
    // For a patch whose trampoline or hook depends on engine addresses from
    // the engine address table (scripts/patches.json "engine_addresses"):
    // the name of the first one that failed to bind, or nullptr when the
    // patch may be written. The patcher removes such patches before filling
    // payloads, so no trampoline calls through a null pointer and no vtable
    // or REL32 hook replaces a stock call it cannot forward.
    const char* FindUnboundEngineHelperForPatch(const char* patchName);
    bool AreInputBindingUiHooksInstalled();
    // True while Options -> Controls waits for the next key to bind. The UI
    // controller holds its own keys back then (#1229), so LB/RB/Start cannot
    // be captured as PageUp/PageDown/Enter bindings.
    bool IsInputBindingCaptureActive();
    // The key map the engine reads now: input.map, or input_bz2.map under
    // [Gameplay] Bz2ControlScheme. Read by the in-mission controller (#1229)
    // to follow the player's rebinds. Empty when the folder is unknown.
    std::wstring ActiveInputMapPathForController();
    // Re-runs the stock ReadMappingTable so the active key map takes effect
    // now. False when the reload is unavailable or faulted.
    bool ReloadInputMapTablesLive();
    bool AreRequiredDeferredRuntimeHooksInstalled();
    void InitBzrHookStrings();
    // Exact-call-site guards installed by the generic patch registry.
    void SetPersonCarrierGetSelectedOriginal(void* target);
    void SetPersonCarrierGetWeaponOriginal(void* target);
    void* __fastcall PersonCarrierGetWeaponGuard(void* carrier, void* edx, int slot);
    void* __fastcall PersonSniperScanGetWeaponGuard(void* carrier, void* edx, int slot);
    // AI_Team_Compute_Other's GetScrapPosition call (0x006A3961): verifies the
    // call target and the three ScavengerProcess-family vtables, then arms the
    // guard. False means the patcher must leave the stock call alone.
    bool ConfigureScavengerProcessGuard(void* originalCallTarget);
    const float* __fastcall ScavengerProcessScrapPositionGuard(void* process, void* edx);
    void SetHoverCraftTurboSoundResolves(void* soundFind, void* soundListHead);
    namespace Hooks
    {
        // Whether a background fracture cut is still running after waiting up to
        // waitMs for it.
        bool IsFractureCutRunning(uint32_t waitMs = 0);
        // Reads the cached piece files on a background thread, so the load on
        // the main thread does not wait for the virus scanner. False when no
        // batch was started. Stop is for unload and exit: no batch starts after it.
        bool StartChunkPieceWarm(const std::vector<std::string>& resources);
        bool IsChunkPieceWarmRunning();
        void StopChunkPieceWarm(uint32_t waitMs);

        // ShellCasings (shell_casings.cpp): REL32 target for the OrdnanceClass
        // factory calls in Cannon::Simulate and MachineGun::Simulate. The
        // original factory must be set before the call is redirected.
        void SetShellCasingFactoryOriginal(void* factory);
        void* GetShellCasingShotBridgeAddress();
        // Called at the live WeaponClass ODF scope seam, not from the shot hook.
        void ObserveShellCasingClass(void* objectClass, const char* casingType, const char* casingMesh,
                                     const char* casingLength) noexcept;

        // PathBlockFaces (path_block.cpp): BlockCells entry detour. Install
        // builds the prologue trampoline and resolves the grid globals; false
        // means the hook must not be written.
        bool InstallPathBlockHook(uint32_t site);
        void* GetPathBlockCellsDetourAddress();

        // ProducerRallyPoints set mode (producer_rally_points.cpp): entry
        // detours of the ground/object aim GetCommand and
        // ControlPanel::BroadcastCommand. Index is -1 for any other patch
        // name. Prepare checks the prologue and builds the trampoline (null:
        // do not write the hook); Note records that the JMP5 landed. Set mode
        // is offered only once all three are noted.
        int ProducerRallyCommandHookIndex(const char* patchName);
        void* PrepareProducerRallyCommandHook(int index, uint32_t site);
        void NoteProducerRallyCommandHookInstalled(int index);
        // Co-op production sharing routes only the scrap/pilot resource fields
        // for human teams 1-4; all other Team state remains independent.
        int CoopProductionSharingHookIndex(const char* patchName);
        uint32_t CoopProductionSharingHookPatchLength(int index);
        void* PrepareCoopProductionSharingHook(int index, uint32_t site);
        void NoteCoopProductionSharingHookInstalled(int index);
        bool CanSelectCoopAlliedProducer(void* target);
        // ProducerSetActiveModeHook, build pick (mode >= 0x1b, the class
        // pointer): true when the producer is another machine's copy and the
        // pick was sent to its owner instead (co-op production sharing).
        bool CoopProductionForwardBuildPick(void* producer, uint32_t mode);
        // Listener seam on the same BroadcastCommand detour (0x004A70C0, the
        // ground-point broadcaster), so no second detour is written there:
        // called on the game thread before the stock call, for every order
        // rally set mode does not consume. One listener; null clears it.
        // RtsMarkers (rts_markers.cpp) uses it for its command pings.
        using BroadcastCommandListener = void (*)(void* panel, int what, const float* where);
        void SetBroadcastCommandListener(BroadcastCommandListener listener);
    }
    // REL32 target at HoverCraft::UpdateSounds' turbo-stop Sound::Find call.
    // Naked: reads the craft from the caller's frame, cdecl (name, owner) args.
    void HoverCraftTurboSoundStopFindThunk();
    void SetControlPanelEnemyPOriginal(void* target);
    uint32_t __fastcall PersonCarrierGetSelectedGuard(void* carrier, void* person);
    bool __fastcall ControlPanelEnemyPAttackOrderHook(
        void* team, void* edx, int targetTeam);
    // AIP construction-program instrumentation. The probe is a pass-through
    // around PREREQ_WhatIs, so installing it never changes what the AI builds;
    // [Diagnostics] AipResolveTrace only decides whether it logs.
    void SetAipPrereqWhatIsOriginal(void* target);
    uint16_t __cdecl AipPrereqWhatIsProbe(const char* itemName);
    uint16_t __cdecl AipPrereqWhatIsProbeForceMatching(const char* itemName);
    uint16_t __cdecl AipPrereqWhatIsProbeBuildingMatching(const char* itemName);

    // Multi-producer maker registration. Stock keeps one producer per built
    // class, so a team whose only producer is not that one cannot build the
    // item at all. [Fixes] AiMultiProducerMakers (on by default) appends the
    // other producers into the makers[] slots stock already reads.
    void SetAiFindObjectClassOriginal(void* target);
    void SetAiUnitsInitOriginal(void* target);
    void SetAiMakerHelperOriginals(void* isBuilding, void* class2Unit,
                                   void* class2Building, void* getPrereq);
    uint32_t __cdecl AiFindObjectClassCollectHook(void* objClass, void* buildClass);
    void __cdecl AiUnitsInitMultiMakerHook();
    void FlushChunkFragmentEventsForShutdown();

    // Wire up the GOG-build player-handle lookup. Only call this once the exact
    // GOG executable has been confirmed (e.g. by SHA-256), because the address
    // is a build constant. Without it TryGetLocalPlayerWorldPosition below can
    // never succeed unless the jump-sniping probe happens to be enabled.
    void ResolveLocalPlayerLookupForVerifiedGogBuild();

    // Local-player world position from the simulation, not the render camera.
    // False when the player handle or object is not resolvable yet.
    bool TryGetLocalPlayerWorldPosition(float& x, float& y, float& z);

    // Vehicle list mod fix helpers (rel32 patch target + helper for jmp stub).
    void __fastcall VehicleListModFix2(void* thisPtr, void* edx, BzrString* name);
    void VehicleListModFix4Helper();

    // Ban button helpers and callbacks.
    void BanButtonCreateHost();
    void BanButtonCreateClient();

    // Multiplayer pre-lobby shell screen. lobby_ui.cpp owns the nickname and
    // flag widgets it borrows from the lobby; prelobby_screen.cpp owns the
    // screen. The widgets are children of the screen's centre panel and die
    // with it.
    bool CreatePreLobbyNicknameAndFlagWidgets(
        void* parent, float nicknameX, float nicknameY, float flagX, float flagY);
    void ResetPreLobbyLobbyWidgets();
    size_t GetPreLobbyLobbyWidgets(void** out, size_t capacity);
    bool IsPreLobbyLobbyWidget(void* view);
    void RefreshPreLobbyLobbyWidgets(bool visible);
    bool PreLobbyGetPendingNickname(char* out, size_t outSize);
    bool PreLobbyApplyNickname(const char* nickname, BzrNetNicknameResult& result);
    void PreLobbyEndNicknameEdit();
    bool PreLobbyForwardChar(uint8_t character);
    // The custom matchmaking server host entry: a text entry edited like the
    // nickname. PreLobbyForwardChar routes characters to whichever of the two
    // is active. `text` is the initial value (blank shows a placeholder).
    bool CreatePreLobbyServerEntry(
        void* parent, float x, float y, float width, float height, const char* text);
    void PreLobbySetServerEntryVisible(bool visible);
    bool PreLobbyGetServerEntryText(char* out, size_t outSize);
    void PreLobbySetServerEntryText(const char* text);
    void PreLobbyEndServerEdit();
    // Stock isNetworkInit (0x00764870): >0 authorised, 0 not yet, -1 unknown.
    int QueryStockIsNetworkInit();
    void __cdecl BanButtonOnClickHost();
    void __cdecl BanButtonOnClickClient();
    void __cdecl BanButtonOnHoverHost(void* param);
    void __cdecl BanButtonOnHoverClient(void* param);
    // 1.5 used a left/right pair; OnClick* advances, OnClickPrev* steps back.
    void __cdecl FlagButtonOnHoverHost(void* param);
    void __cdecl FlagButtonOnHoverClient(void* param);
    void __cdecl NetRouteRefreshHost();
    void __cdecl NetRouteRefreshClient();
    // Re-reads the lobby Game line (Public/Private) and refreshes the net
    // panel only when it changed; safe to call from the lobby's row writes.
    void PollNetInfoGameLine();
    void __cdecl AutoSaveButtonOnClickLoad();
    void AutoSaveLoadButtonCreateFromFrame(void* frameBase);
    void __fastcall RestartMissionPauseHook(void* thisPtr);
    void __fastcall RestartMissionFailureHook(void* thisPtr);
    void __cdecl EngineFlameHoverCraftEmitHook(void* managerPtr, const void* transform, uint32_t scaleBits, void* craftPtr);
    void __fastcall EngineFlameControlHook(void* thisPtr, void* edx);
    void __fastcall EngineFlameSubmitHook(void* thisPtr, void* edx, void* camera);
    void __fastcall ChunkEffectSimulateHook(void* thisPtr, void* edx, float dt);
    void __fastcall DynamicGeometryPrepareHook(void* thisPtr, void* edx);
    void __fastcall DynamicGeometrySetSquaredViewDepthHook(
        void* thisPtr, void* edx, float squaredViewDepth);
    void __fastcall DynamicGeometryAddRenderableHook(
        void* renderQueue, void* edx, void* renderable, uint8_t queueGroup);
    void __fastcall LegacyWorldUpdateRenderQueueHook(void* thisPtr, void* edx, void* renderQueue);
    void __cdecl HandleUnderAttackAlert(float currentTime);
    // Raises the hooked under-attack alert's cooldown so a timestamp at or
    // below `time` no longer alerts; never lowers it.
    void RaiseUnderAttackAlertFloor(float time);
    void __fastcall DamageRevealProbeHook(void* victim, void* edx, void* damage);
    void SetDamageFlagsOriginal(void* original);
    void SetSprayEmitterBuildOriginal(void* original);
    void* SprayEmitterBuildOwnerHook();
    bool SetUnderAttackAlertModeFromBridge(int mode);
    bool SetBomberAiRangeEnabledFromBridge(bool enabled);
    bool SetLegacyTankAiEnabledFromBridge(bool enabled);
    bool SetLegacyTankAiModeFromBridge(int mode);
    bool SetAiFollowEngageEnabledFromBridge(bool enabled);
    bool SetAiDefendRefreshEnabledFromBridge(bool enabled);
    bool SetAiHoldFromBridge(int handle, bool hold);
    bool SetRallyPointsAllowedInNetworkFromBridge(bool allowed);
    bool SetCoopProductionSharingAllowedInNetworkFromBridge(bool allowed);
    bool SetCoopProductionSharingNetworkAllowed(bool allowed);
    void ResetCoopProductionSharing();
    void TickCoopProductionSharing();
    // Team::AddScrap through the resource detour (stock in single player;
    // clamps at the cap and informs the AI credit ledger). False when the
    // detour is not installed.
    bool CoopProductionAddScrap(void* team, int amount);
    bool SetAiStrandedCreditAllowedInNetworkFromBridge(bool allowed);
    bool SetArmoryPowerupTargetingNetworkFromBridge(bool allowed);
    bool SetHowitzerVolleyEnabledFromBridge(bool enabled);
    bool SetWeaponMaskCarrierBiasEnabledFromBridge(bool enabled);
    bool SetAiOdfGameplayTuningEnabledFromBridge(bool enabled);
    bool SetAiUnitTuningFromBridge(void* objectPtr,
                                   float engageRange,
                                   float weaponRangeMin,
                                   float retargetPeriod,
                                   float kiteDesiredRange = -1.0f,
                                   float kiteEnterRange = -1.0f,
                                   float kiteExitRange = -1.0f,
                                   bool kitePreserveLos = false,
                                   float kiteStrafe = -1.0f,
                                   float kiteSwitchPeriod = -1.0f);
    bool ClearAiUnitTuningFromBridge(void* objectPtr);
    bool ClearAllAiUnitTuningFromBridge();
    bool SetTurretAimPitchEnabledFromBridge(bool enabled);
    bool SetAttackRevealEnabledFromBridge(bool enabled);

    // Outcome of a Reset Career Stats request. Destructive and deliberate: the
    // caller is expected to have confirmed with the user first.
    enum class CareerStatsResetResult : uint32_t
    {
        Cleared = 0,       // stats file rewritten empty; a .bak was left behind
        AlreadyEmpty = 1,  // nothing was recorded, so nothing changed
        Failed = 2,        // the file could not be rewritten; old data survives
    };

    CareerStatsResetResult ResetCareerStatsFromBridge();
    bool GetRawMouseInputEnabledFromBridge();
    bool SetRawMouseInputEnabledFromBridge(bool enabled);
    bool SetJumpSnipeCrouchEnabledFromBridge(bool enabled);
    bool GetShotConvergenceFromBridge();
    bool SetShotConvergenceFromBridge(bool enabled);
    bool GetPlayerReticleShotConvergenceFromBridge();
    bool SetPlayerReticleShotConvergenceFromBridge(bool enabled);
    float GetSmartReticleRangeFromBridge();
    bool SetSmartReticleRangeFromBridge(float range);
    float GetRadarSizeScaleFromBridge();
    bool SetRadarSizeScaleFromBridge(float scale);
    bool GetScrapPilotHudTopLeftsFromBridge(
        int* scrapLeft, int* scrapTop, int* pilotLeft, int* pilotTop);
    bool SetScrapPilotHudTopLeftsFromBridge(
        int scrapLeft, int scrapTop, int pilotLeft, int pilotTop);
    bool RestoreScrapPilotHudStockFromBridge();
    bool GetGlobalTurboFromBridge();
    bool SetGlobalTurboFromBridge(bool enabled);
    // Host's co-op turbo mode value (0..3, ClampForCoop applied) for the
    // 'TB' broadcast in os_version_handshake.cpp; -1 when unavailable.
    int GetHostCoopTurboModeValue();
    // Session end: forget the cached co-op turbo mode (idempotent, no-op in SP).
    void InvalidateCoopTurboCache();
    // Session end: drop the network weapon-aim opt-in (idempotent).
    void ClearWeaponAimNetworkOptIn();
    bool HasUnitTurboHooksFromBridge();
    bool GetUnitTurboFromBridge(uint32_t handle);
    bool SetUnitTurboFromBridge(uint32_t handle, bool enabled);
    bool ResetMissionHookOverridesFromBridge();
    bool IsMissionSimulationActiveFromBridge();
    float __fastcall TargetReticlePopupRecentHitGetterHook(void* objectPtr, void* edx);
    void __cdecl RevealProcessOwnerPerceivedTeamOnAttackStateEntry(void* processPtr);
    bool SetTargetReticlePopupModeFromBridge(int mode);
    uint32_t GetUnitVoThrottleFromBridge();
    bool SetUnitVoThrottleFromBridge(uint32_t milliseconds);
    uint32_t GetUnitVoQueueDepthFromBridge();
    bool SetUnitVoQueueDepthFromBridge(uint32_t depth);
    uint32_t GetUnitVoQueueStaleMsFromBridge();
    bool SetUnitVoQueueStaleMsFromBridge(uint32_t milliseconds);
    bool GetUnitVoMutedFromBridge();
    bool SetUnitVoMutedFromBridge(bool muted);
    bool GetHudSpriteRectFromBridge(const char* name, int* outX, int* outY, int* outW, int* outH);
    bool SetHudSpriteRectFromBridge(const char* name, int x, int y, int w, int h);
    bool SetHudSpriteVisibleFromBridge(const char* name, bool visible);
    bool RestoreHudSpriteFromBridge(const char* name);
    bool RestoreAllHudSpritesFromBridge();

    // Custom /help + /ban command intercept.
    bool __cdecl HandleCommandHelpBan(uint16_t id, const char* cmd);

    // Staging-lobby chat (lobby_screen_hooks.cpp). The staging chat box shows
    // the lobby's own chat history, not the deque HelpUi feeds, so command
    // and button feedback is echoed there too. LobbyChatEchoLine adds `line`
    // as a local line only while a LobbyChatEchoScope is open and the staging
    // screen is live; it returns whether it did.
    void BeginLobbyChatEcho();
    void EndLobbyChatEcho();
    bool LobbyChatEchoLine(const char* line);
    struct LobbyChatEchoScope
    {
        LobbyChatEchoScope() { BeginLobbyChatEcho(); }
        ~LobbyChatEchoScope() { EndLobbyChatEcho(); }
        LobbyChatEchoScope(const LobbyChatEchoScope&) = delete;
        LobbyChatEchoScope& operator=(const LobbyChatEchoScope&) = delete;
    };
    // miniid (cUser +0x28) of the row selected in the lobby player list, read
    // the way stock K does (helper [0x009456D0] +0x0C, GetSelected 0x007CB1A0).
    // False when nothing usable is selected.
    bool ReadLobbySelectedMiniId(uint16_t& outId);
    void __cdecl HandleJoinerEvent(uint32_t lobby, uint32_t member, int changes);

    uint32_t __cdecl ChunkRenderResolveHook(void* objectPtr, uint32_t variant);
    // Producer nested build menus: vtable replacements for the producer
    // family's UpdateModeList / SetActiveMode / Deselect, the ConstructionRig's
    // three, and the ControlPanel lifecycle pair that bounds the menu trees.
    bool IsProducerBuildMenuPatchName(const char* name);
    // The hook a producer-menu DWORD patch writes, or 0 for any other name.
    uint32_t ProducerBuildMenuPatchTarget(const char* name);
    void __fastcall ProducerUpdateModeListHook(void* self, void* edx);
    bool __fastcall ProducerSetActiveModeHook(void* self, void* edx, int mode);
    void __fastcall ProducerDeselectHook(void* self, void* edx);
    void __fastcall ConstructionRigUpdateModeListHook(void* self, void* edx);
    bool __fastcall ConstructionRigSetActiveModeHook(void* self, void* edx, int mode);
    void __fastcall ConstructionRigDeselectHook(void* self, void* edx);
    void __fastcall ControlPanelPostLoadHook(void* self, void* edx);
    void __fastcall ControlPanelCleanupHook(void* self, void* edx);
    // AI weapon-mask hardpoint selection. Each replaces one call to a
    // __thiscall engine routine; the trampolines supply the third argument from
    // the patched routine's own stack frame. The patcher hands over each
    // redirected call's verified original target before installing it.
    void SetCarrierGetWeaponOriginal(void* original);
    void SetCarrierSetSelectedOriginal(void* original);
    void* __cdecl OpenShimArtillerySelectWeapon(void* carrier, int slot, void* process);
    void* __cdecl OpenShimLayMinesGetWeapon(void* carrier, int slot, void* task);
    void __cdecl OpenShimLayMinesSetSelected(void* carrier, uint32_t mask, void* task);
    // Synchronized multi-hardpoint volley. Replaces the four
    // `mov r32,[weaponVtbl+8]; call r32` Trigger sites inside
    // ArtilleryProcess::DoAttack so every hardpoint selected by weaponMask
    // fires in the same frame instead of only the one the slot loop picked.
    void __cdecl OpenShimArtilleryTriggerVolley(void* weapon, void* process);
    // Shared state for trampolines.
    extern void* g_VehicleListContext;
    extern void* g_VehicleListParam;


    extern void* g_BanParentHost;
    extern void* g_BanParentClient;
    extern void* g_BanButtonHost;
    extern void* g_BanButtonClient;
    extern void* g_BanLabelHost;
    extern void* g_BanLabelClient;

    extern uint32_t g_BanFlag;
    extern float g_BanX;
    extern float g_BanY;
    extern float g_TurretAimPitchMultiplier;

    // Direct call targets for Vehicle Mod Fix 1/4 stub.
    extern void* g_BzrFn_VehicleFixPre;
    extern void* g_BzrFn_VehicleFixOrig;

    // Empty strings used by BZRNET integration calls.
    extern BzrString g_BzrnetLabel1;
    extern BzrString g_BzrnetLabel2;
    extern BzrString g_BzrnetLabel3;
    extern BzrString g_BzrnetLabel4;
}
