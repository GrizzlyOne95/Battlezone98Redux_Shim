// OpenShim SDK provider.
//
// This is the runtime side of the export boundary: winmm.dll exports thunks,
// and this table is what they forward to. It lives with the OpenShim runtime
// in plugins/openshim.dll, which installs it through InstallBuiltIn below.
//
// The 52 bodies below were lifted verbatim out of winmm_proxy.cpp, which now
// holds only real WinMM forwarding. That is what breaks the
// winmm_proxy.cpp -> bzr_hooks.cpp dependency: the marshalling that needed
// bzr_hooks lives here, on the runtime side, instead of in the proxy.

#include "openshim_sdk_bridge.h"
#include "winmm_proxy.h"
#include "bzr_hooks.h"
#include "contextual_hud.h"
#include "native_hud_runtime.h"
#include "geometry_contact_test.h"
#include "shim_log.h"
#include "hook_engine.h"
#include "cloak_class.h"
#include "mru_class.h"
#include "service_depot.h"
#include "techbuilding.h"
#include "os_version_handshake.h"
#include "remote_object_smoothing.h"
#include "sp_player_paint.h"
#include <cstdio>
#include <cstring>

extern "C" BOOL WINAPI OpenShimImpl_GetNetworkTrafficSnapshot(void* output, DWORD size);

namespace
{
    void LogHudBridgeCall(const char* functionName, const char* spriteName)
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Info,
            "hudbridge",
            "%s sprite=%s",
            functionName ? functionName : "<null>",
            spriteName ? spriteName : "<null>");
    }

    void LogHudBridgeResult(const char* functionName, const char* spriteName, BOOL result)
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Info,
            "hudbridge",
            "%s sprite=%s => %s",
            functionName ? functionName : "<null>",
            spriteName ? spriteName : "<null>",
            result ? "true" : "false");
    }
}

extern "C" DWORD WINAPI OpenShimImpl_GetGeometryContactCapabilities() { return BZROpenShim::GeometryContactTest::Capabilities(); }
extern "C" BOOL WINAPI OpenShimImpl_SetGeometryContact(DWORD handle, BOOL enabled) { return BZROpenShim::GeometryContactTest::Set(handle, enabled); }
extern "C" BOOL WINAPI OpenShimImpl_ClearGeometryContact() { return BZROpenShim::GeometryContactTest::Clear(); }
extern "C" BOOL WINAPI OpenShimImpl_GetGeometryContactStats(DWORD handle, DWORD* enabled, DWORD* parts, DWORD* faces, DWORD* checks, DWORD* hits, DWORD* fallbacks)
{ return BZROpenShim::GeometryContactTest::Stats(handle, enabled, parts, faces, checks, hits, fallbacks); }

// Native meters use screen-space geometry, independent of the atlas API.
extern "C" DWORD WINAPI OpenShimImpl_GetNativeHudLayoutCapabilities()
{
    if (BZROpenShim::NativeHud::Runtime::Capabilities() == 0)
        BZROpenShim::ContextualHud::EnsureNativeHudAdapter();
    return BZROpenShim::NativeHud::Runtime::Capabilities();
}
extern "C" BOOL WINAPI OpenShimImpl_GetNativeHudMeterRect(LPCSTR name, int* x, int* y, int* w, int* h)
{
    return BZROpenShim::NativeHud::Runtime::GetRect(name, false, x, y, w, h) ? TRUE : FALSE;
}
extern "C" BOOL WINAPI OpenShimImpl_GetNativeHudMeterDefaultRect(LPCSTR name, int* x, int* y, int* w, int* h)
{
    return BZROpenShim::NativeHud::Runtime::GetRect(name, true, x, y, w, h) ? TRUE : FALSE;
}
extern "C" BOOL WINAPI OpenShimImpl_SetNativeHudMeterRect(LPCSTR name, int x, int y, int w, int h)
{
    if (BZROpenShim::NativeHud::Runtime::Capabilities() == 0)
        BZROpenShim::ContextualHud::EnsureNativeHudAdapter();
    return BZROpenShim::NativeHud::Runtime::SetRect(name, x, y, w, h) ? TRUE : FALSE;
}
extern "C" BOOL WINAPI OpenShimImpl_SetNativeHudMeterVisible(LPCSTR name, BOOL visible)
{
    if (BZROpenShim::NativeHud::Runtime::Capabilities() == 0)
        BZROpenShim::ContextualHud::EnsureNativeHudAdapter();
    return BZROpenShim::NativeHud::Runtime::SetVisible(name, visible != FALSE) ? TRUE : FALSE;
}
extern "C" BOOL WINAPI OpenShimImpl_RestoreNativeHudMeter(LPCSTR name)
{
    return BZROpenShim::NativeHud::Runtime::Restore(name) ? TRUE : FALSE;
}
extern "C" BOOL WINAPI OpenShimImpl_RestoreAllNativeHudMeters()
{
    return BZROpenShim::NativeHud::Runtime::RestoreAll() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetUnderAttackAlertMode(int mode)
{
    return BZROpenShim::SetUnderAttackAlertModeFromBridge(mode) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetTargetReticlePopupMode(int mode)
{
    return BZROpenShim::SetTargetReticlePopupModeFromBridge(mode) ? TRUE : FALSE;
}

extern "C" DWORD WINAPI OpenShimImpl_GetUnitVoThrottle()
{
    return BZROpenShim::GetUnitVoThrottleFromBridge();
}

extern "C" BOOL WINAPI OpenShimImpl_SetUnitVoThrottle(DWORD milliseconds)
{
    return BZROpenShim::SetUnitVoThrottleFromBridge(milliseconds) ? TRUE : FALSE;
}

extern "C" DWORD WINAPI OpenShimImpl_GetUnitVoQueueDepth()
{
    return BZROpenShim::GetUnitVoQueueDepthFromBridge();
}

extern "C" BOOL WINAPI OpenShimImpl_SetUnitVoQueueDepth(DWORD depth)
{
    return BZROpenShim::SetUnitVoQueueDepthFromBridge(depth) ? TRUE : FALSE;
}

extern "C" DWORD WINAPI OpenShimImpl_GetUnitVoQueueStaleMs()
{
    return BZROpenShim::GetUnitVoQueueStaleMsFromBridge();
}

extern "C" BOOL WINAPI OpenShimImpl_SetUnitVoQueueStaleMs(DWORD milliseconds)
{
    return BZROpenShim::SetUnitVoQueueStaleMsFromBridge(milliseconds) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetUnitVoMuted()
{
    return BZROpenShim::GetUnitVoMutedFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetUnitVoMuted(BOOL muted)
{
    return BZROpenShim::SetUnitVoMutedFromBridge(muted != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetBomberAiRangeEnabled(BOOL enabled)
{
    return BZROpenShim::SetBomberAiRangeEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetLegacyTankAiEnabled(BOOL enabled)
{
    return BZROpenShim::SetLegacyTankAiEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetLegacyTankAiMode(int mode)
{
    return BZROpenShim::SetLegacyTankAiModeFromBridge(mode) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiFollowEngageEnabled(BOOL enabled)
{
    return BZROpenShim::SetAiFollowEngageEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiDefendRefreshEnabled(BOOL enabled)
{
    return BZROpenShim::SetAiDefendRefreshEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiHold(int handle, BOOL hold)
{
    return BZROpenShim::SetAiHoldFromBridge(handle, hold != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetRallyPointsAllowedInNetwork(BOOL allowed)
{
    return BZROpenShim::SetRallyPointsAllowedInNetworkFromBridge(allowed != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetCoopProductionSharingAllowedInNetwork(BOOL allowed)
{
    return BZROpenShim::SetCoopProductionSharingAllowedInNetworkFromBridge(allowed != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetCraftPaint(DWORD handle, const char* paint)
{
    return BZROpenShim::SpPlayerPaint::SetCraftPaint(handle, paint) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetLocalCraftPaint(DWORD* handle, char* paint, DWORD size)
{
    uint32_t craft = 0;
    const char* key = nullptr;
    if (!handle || !paint || !BZROpenShim::SpPlayerPaint::GetLocalCraftPaint(craft, key) ||
        std::strlen(key) >= size)
        return FALSE;
    *handle = craft;
    strcpy_s(paint, size, key);
    return TRUE;
}

extern "C" BOOL WINAPI OpenShimImpl_HoldRemotePose(DWORD handle, const double* pos, const float* rot)
{
    if (!handle || !pos || !rot)
        return FALSE;
    return BZROpenShim::HoldRemotePose(static_cast<uint32_t>(handle), *reinterpret_cast<const double(*)[3]>(pos),
                                       *reinterpret_cast<const float(*)[9]>(rot))
               ? TRUE
               : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_AllPeersMatch(void)
{
    return BZROpenShim::OsVersionHandshake::AllPeersMatchOpenShim() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_MpGateLiftActive(void)
{
    return BZROpenShim::OsVersionHandshake::MpGateLiftActive() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetDepotMultiUnitServiceNetworkEnabled(BOOL enabled)
{
    return BZROpenShim::SetDepotMultiUnitServiceNetworkEnabled(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetTechBuildingNetworkEnabled(BOOL enabled)
{
    return BZROpenShim::SetTechBuildingNetworkEnabled(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetMruNetworkEnabled(BOOL enabled)
{
    return BZROpenShim::SetMruNetworkEnabled(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_PollMruDeployChange(DWORD* handle, BOOL* deployed)
{
    if (!handle || !deployed)
        return FALSE;
    uint32_t h = 0;
    bool d = false;
    if (!BZROpenShim::PollMruDeployChange(h, d))
        return FALSE;
    *handle = h;
    *deployed = d ? TRUE : FALSE;
    return TRUE;
}

extern "C" int WINAPI OpenShimImpl_SetMruRemoteDeployed(DWORD handle, BOOL deployed)
{
    return BZROpenShim::SetMruRemoteDeployed(handle, deployed != FALSE);
}

extern "C" int WINAPI OpenShimImpl_GetLocalMruDeployStates(DWORD* handles, int* deployed, int capacity)
{
    static_assert(sizeof(DWORD) == sizeof(uint32_t), "DWORD handles");
    return BZROpenShim::GetLocalMruDeployStates(reinterpret_cast<uint32_t*>(handles), deployed, capacity);
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiStrandedCreditAllowedInNetwork(BOOL allowed)
{
    return BZROpenShim::SetAiStrandedCreditAllowedInNetworkFromBridge(allowed != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetArmoryPowerupTargetingNetworkEnabled(BOOL enabled)
{
    return BZROpenShim::SetArmoryPowerupTargetingNetworkFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetCloakClassNetworkEnabled(BOOL enabled)
{
    return BZROpenShim::SetCloakClassNetworkEnabled(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetCompanionVersionHash(DWORD hash)
{
    BZROpenShim::OsVersionHandshake::SetCompanionVersionHash(static_cast<uint32_t>(hash));
    return TRUE;
}

extern "C" BOOL WINAPI OpenShimImpl_AllPeersMatchCompanion(void)
{
    return BZROpenShim::OsVersionHandshake::AllPeersMatchCompanion() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetHowitzerVolleyEnabled(BOOL enabled)
{
    return BZROpenShim::SetHowitzerVolleyEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetWeaponMaskCarrierBiasEnabled(BOOL enabled)
{
    return BZROpenShim::SetWeaponMaskCarrierBiasEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiOdfGameplayTuningEnabled(BOOL enabled)
{
    return BZROpenShim::SetAiOdfGameplayTuningEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiUnitTuning(void* objectPtr,
                                                        float engageRange,
                                                        float weaponRangeMin,
                                                        float retargetPeriod)
{
    return BZROpenShim::SetAiUnitTuningFromBridge(objectPtr, engageRange, weaponRangeMin, retargetPeriod)
               ? TRUE
               : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiUnitTuningV2(void* objectPtr,
                                                          float engageRange,
                                                          float weaponRangeMin,
                                                          float retargetPeriod,
                                                          float kiteDesiredRange,
                                                          float kiteEnterRange,
                                                          float kiteExitRange,
                                                          BOOL kitePreserveLos)
{
    return BZROpenShim::SetAiUnitTuningFromBridge(objectPtr,
                                                  engageRange,
                                                  weaponRangeMin,
                                                  retargetPeriod,
                                                  kiteDesiredRange,
                                                  kiteEnterRange,
                                                  kiteExitRange,
                                                  kitePreserveLos != FALSE)
               ? TRUE
               : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAiUnitTuningV3(void* objectPtr,
                                                          float engageRange,
                                                          float weaponRangeMin,
                                                          float retargetPeriod,
                                                          float kiteDesiredRange,
                                                          float kiteEnterRange,
                                                          float kiteExitRange,
                                                          BOOL kitePreserveLos,
                                                          float kiteStrafe,
                                                          float kiteSwitchPeriod)
{
    return BZROpenShim::SetAiUnitTuningFromBridge(objectPtr,
                                                  engageRange,
                                                  weaponRangeMin,
                                                  retargetPeriod,
                                                  kiteDesiredRange,
                                                  kiteEnterRange,
                                                  kiteExitRange,
                                                  kitePreserveLos != FALSE,
                                                  kiteStrafe,
                                                  kiteSwitchPeriod)
               ? TRUE
               : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_ClearAiUnitTuning(void* objectPtr)
{
    return BZROpenShim::ClearAiUnitTuningFromBridge(objectPtr) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_ClearAllAiUnitTuning()
{
    return BZROpenShim::ClearAllAiUnitTuningFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetTurretAimPitchEnabled(BOOL enabled)
{
    return BZROpenShim::SetTurretAimPitchEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetAttackRevealEnabled(BOOL enabled)
{
    return BZROpenShim::SetAttackRevealEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetRawMouseInputEnabled()
{
    return BZROpenShim::GetRawMouseInputEnabledFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetRawMouseInputEnabled(BOOL enabled)
{
    return BZROpenShim::SetRawMouseInputEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetJumpSnipeCrouchEnabled(BOOL enabled)
{
    return BZROpenShim::SetJumpSnipeCrouchEnabledFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetShotConvergence()
{
    return BZROpenShim::GetShotConvergenceFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetShotConvergence(BOOL enabled)
{
    return BZROpenShim::SetShotConvergenceFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetPlayerReticleShotConvergence()
{
    return BZROpenShim::GetPlayerReticleShotConvergenceFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetPlayerReticleShotConvergence(BOOL enabled)
{
    return BZROpenShim::SetPlayerReticleShotConvergenceFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" float WINAPI OpenShimImpl_GetSmartReticleRange()
{
    return BZROpenShim::GetSmartReticleRangeFromBridge();
}

extern "C" BOOL WINAPI OpenShimImpl_SetSmartReticleRange(float range)
{
    return BZROpenShim::SetSmartReticleRangeFromBridge(range) ? TRUE : FALSE;
}

extern "C" float WINAPI OpenShimImpl_GetRadarSizeScale()
{
    return BZROpenShim::GetRadarSizeScaleFromBridge();
}

extern "C" BOOL WINAPI OpenShimImpl_SetRadarSizeScale(float scale)
{
    return BZROpenShim::SetRadarSizeScaleFromBridge(scale) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetScrapPilotHudTopLefts(
    int* scrapLeft, int* scrapTop, int* pilotLeft, int* pilotTop)
{
    return BZROpenShim::GetScrapPilotHudTopLeftsFromBridge(
        scrapLeft, scrapTop, pilotLeft, pilotTop) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetScrapPilotHudTopLefts(
    int scrapLeft, int scrapTop, int pilotLeft, int pilotTop)
{
    return BZROpenShim::SetScrapPilotHudTopLeftsFromBridge(
        scrapLeft, scrapTop, pilotLeft, pilotTop) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_RestoreScrapPilotHudStock()
{
    return BZROpenShim::RestoreScrapPilotHudStockFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetGlobalTurbo()
{
    return BZROpenShim::GetGlobalTurboFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetGlobalTurbo(BOOL enabled)
{
    return BZROpenShim::SetGlobalTurboFromBridge(enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_HasUnitTurboHooks()
{
    return BZROpenShim::HasUnitTurboHooksFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetUnitTurbo(DWORD handle)
{
    return BZROpenShim::GetUnitTurboFromBridge(handle) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_SetUnitTurbo(DWORD handle, BOOL enabled)
{
    return BZROpenShim::SetUnitTurboFromBridge(handle, enabled != FALSE) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_ResetMissionHookOverrides()
{
    return BZROpenShim::ResetMissionHookOverridesFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_IsMissionSimulationActive()
{
    return BZROpenShim::IsMissionSimulationActiveFromBridge() ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetHudSpriteRect(LPCSTR name, int* x, int* y, int* w, int* h)
{
    LogHudBridgeCall("OpenShimGetHudSpriteRect", name);
    const BOOL result = BZROpenShim::GetHudSpriteRectFromBridge(name, x, y, w, h) ? TRUE : FALSE;
    if (result)
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Info,
            "hudbridge",
            "OpenShimGetHudSpriteRect sprite=%s => true rect=(%d,%d,%d,%d)",
            name ? name : "<null>",
            x ? *x : 0,
            y ? *y : 0,
            w ? *w : 0,
            h ? *h : 0);
    }
    else
    {
        LogHudBridgeResult("OpenShimGetHudSpriteRect", name, result);
    }
    return result;
}

extern "C" BOOL WINAPI OpenShimImpl_SetHudSpriteRect(LPCSTR name, int x, int y, int w, int h)
{
    BZROpenShim::LogShimA(
        BZROpenShim::LogLevel::Info,
        "hudbridge",
        "OpenShimSetHudSpriteRect sprite=%s rect=(%d,%d,%d,%d)",
        name ? name : "<null>",
        x,
        y,
        w,
        h);
    const BOOL result = BZROpenShim::SetHudSpriteRectFromBridge(name, x, y, w, h) ? TRUE : FALSE;
    LogHudBridgeResult("OpenShimSetHudSpriteRect", name, result);
    return result;
}

extern "C" BOOL WINAPI OpenShimImpl_SetHudSpriteVisible(LPCSTR name, BOOL visible)
{
    BZROpenShim::LogShimA(
        BZROpenShim::LogLevel::Info,
        "hudbridge",
        "OpenShimSetHudSpriteVisible sprite=%s visible=%s",
        name ? name : "<null>",
        visible ? "true" : "false");
    const BOOL result = BZROpenShim::SetHudSpriteVisibleFromBridge(name, visible != FALSE) ? TRUE : FALSE;
    LogHudBridgeResult("OpenShimSetHudSpriteVisible", name, result);
    return result;
}

extern "C" BOOL WINAPI OpenShimImpl_RestoreHudSprite(LPCSTR name)
{
    LogHudBridgeCall("OpenShimRestoreHudSprite", name);
    const BOOL result = BZROpenShim::RestoreHudSpriteFromBridge(name) ? TRUE : FALSE;
    LogHudBridgeResult("OpenShimRestoreHudSprite", name, result);
    return result;
}

extern "C" BOOL WINAPI OpenShimImpl_RestoreAllHudSprites()
{
    BZROpenShim::LogShimA(
        BZROpenShim::LogLevel::Info,
        "hudbridge",
        "OpenShimRestoreAllHudSprites");
    const BOOL result = BZROpenShim::RestoreAllHudSpritesFromBridge() ? TRUE : FALSE;
    BZROpenShim::LogShimA(
        BZROpenShim::LogLevel::Info,
        "hudbridge",
        "OpenShimRestoreAllHudSprites => %s",
        result ? "true" : "false");
    return result;
}

namespace
{
    // Redux's soundtrack layer on GOG 2.2.301. The legacy _StartMusic and
    // _StopMusic wrappers (0x00406670 / 0x004068E0) are dead stubs on this
    // build; these are the functions the world loader, the shell and the
    // mission lifecycle actually call. See the Music::* entries in
    // scripts/patches.json for identity evidence.
    typedef void(__cdecl* MusicSelectTrackFn)(int track, int loopFirst, int loopSkip, int loopLast);
    typedef void(__cdecl* MusicVoidFn)();
    typedef int(__cdecl* ResourceSizeFn)(const char* name);

    struct MusicEntryPoints
    {
        MusicSelectTrackFn selectTrack = nullptr;
        MusicVoidFn start = nullptr;
        MusicVoidFn stop = nullptr;
        ResourceSizeFn resourceSize = nullptr;
        MusicVoidFn pause = nullptr;
        MusicVoidFn resume = nullptr;
        const int* selectedTrack = nullptr;

        bool Complete() const
        {
            return selectTrack && start && stop && resourceSize;
        }
    };

    // Resolved once and latched either way: a miss logs its [RESOLVE] lines
    // on the first call and every later call refuses without rescanning.
    const MusicEntryPoints& GetMusicEntryPoints()
    {
        static const MusicEntryPoints s_entryPoints = []
        {
            MusicEntryPoints entryPoints;
            entryPoints.selectTrack = reinterpret_cast<MusicSelectTrackFn>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::SelectTrack")));
            entryPoints.start = reinterpret_cast<MusicVoidFn>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::Start")));
            entryPoints.stop = reinterpret_cast<MusicVoidFn>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::Stop")));
            entryPoints.resourceSize = reinterpret_cast<ResourceSizeFn>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::ResourceSize")));
            entryPoints.pause = reinterpret_cast<MusicVoidFn>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::Pause")));
            entryPoints.resume = reinterpret_cast<MusicVoidFn>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::Resume")));
            entryPoints.selectedTrack = reinterpret_cast<const int*>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Music::SelectedTrack")));
            if (!entryPoints.Complete())
            {
                BZROpenShim::LogShimA(
                    BZROpenShim::LogLevel::Warn,
                    "music",
                    "Music entry points unresolved (select=%p start=%p stop=%p size=%p); "
                    "the OpenShim music exports will refuse every call",
                    reinterpret_cast<void*>(entryPoints.selectTrack),
                    reinterpret_cast<void*>(entryPoints.start),
                    reinterpret_cast<void*>(entryPoints.stop),
                    reinterpret_cast<void*>(entryPoints.resourceSize));
            }
            return entryPoints;
        }();
        return s_entryPoints;
    }

    // Fail closed: the entry points are only trusted on a build the patcher
    // positively identified, the same predicate every other bridge into
    // engine code gates on.
    const MusicEntryPoints* AcquireMusicEntryPoints(const char* exportName)
    {
        if (!HookEngine::IsKnownBuild())
        {
            static bool s_refused = false;
            if (!s_refused)
            {
                s_refused = true;
                BZROpenShim::LogShimA(
                    BZROpenShim::LogLevel::Warn,
                    "music",
                    "%s refused: unsupported game build",
                    exportName);
            }
            return nullptr;
        }

        const MusicEntryPoints& entryPoints = GetMusicEntryPoints();
        return entryPoints.Complete() ? &entryPoints : nullptr;
    }

    bool TryQueryResourceSize(ResourceSizeFn resourceSize, const char* name, int& outSize)
    {
        __try
        {
            outSize = resourceSize(name);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool TrySelectAndStartTrack(const MusicEntryPoints& entryPoints, int index)
    {
        __try
        {
            // One track in every slot is how the shell loops a single track:
            // the end-of-track advancer steps past loopLast and wraps back to
            // loopFirst. A skip of -1 never matches.
            entryPoints.selectTrack(index, index, -1, index);
            entryPoints.start();
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool TryMusicCall(MusicVoidFn stop)
    {
        __try
        {
            stop();
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }
}

// Plays music track <index> ("%02d.ogg", e.g. 7 -> 07.ogg) and loops it,
// replacing the mission's own track and loop range. Returns FALSE on an
// unsupported build, when the entry points did not resolve, for a negative
// index, or when the resource layer cannot find the file; in each case the
// current music is left untouched. TRUE means the engine accepted the track:
// it stays silent if the player's music volume is 0, and requesting the track
// that is already playing lets it continue rather than restarting it.
extern "C" BOOL WINAPI OpenShimImpl_SetMusicTrack(int index)
{
    const MusicEntryPoints* entryPoints = AcquireMusicEntryPoints("OpenShimSetMusicTrack");
    if (!entryPoints)
        return FALSE;

    if (index < 0)
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Warn,
            "music",
            "OpenShimSetMusicTrack refused: negative index %d",
            index);
        return FALSE;
    }

    // Music::Start clears the selected track to -1 when the file is missing,
    // after Music::SelectTrack has already stopped whatever was playing.
    // Checking first keeps a bad index from silencing the mission.
    char name[16] = {};
    std::snprintf(name, sizeof(name), "%02d.ogg", index);
    int size = 0;
    if (!TryQueryResourceSize(entryPoints->resourceSize, name, size))
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Error,
            "music",
            "OpenShimSetMusicTrack faulted querying %s",
            name);
        return FALSE;
    }
    if (size < 1)
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Warn,
            "music",
            "OpenShimSetMusicTrack refused: %s not found",
            name);
        return FALSE;
    }

    if (!TrySelectAndStartTrack(*entryPoints, index))
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Error,
            "music",
            "OpenShimSetMusicTrack faulted starting %s",
            name);
        return FALSE;
    }

    BZROpenShim::LogShimA(
        BZROpenShim::LogLevel::Info,
        "music",
        "OpenShimSetMusicTrack index=%d (%s, %d bytes)",
        index,
        name,
        size);
    return TRUE;
}

// Stops the soundtrack and releases its stream. Idempotent: TRUE when nothing
// was playing. The mission does not restart it on its own; the next
// OpenShimSetMusicTrack, mission start or shell visit does.
extern "C" BOOL WINAPI OpenShimImpl_StopMusic()
{
    const MusicEntryPoints* entryPoints = AcquireMusicEntryPoints("OpenShimStopMusic");
    if (!entryPoints)
        return FALSE;

    if (!TryMusicCall(entryPoints->stop))
    {
        BZROpenShim::LogShimA(
            BZROpenShim::LogLevel::Error,
            "music",
            "OpenShimStopMusic faulted");
        return FALSE;
    }

    BZROpenShim::LogShimA(
        BZROpenShim::LogLevel::Info,
        "music",
        "OpenShimStopMusic");
    return TRUE;
}

extern "C" BOOL WINAPI OpenShimImpl_PauseMusic()
{
    const MusicEntryPoints* entryPoints = AcquireMusicEntryPoints("OpenShimPauseMusic");
    return entryPoints && entryPoints->pause && TryMusicCall(entryPoints->pause) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_ResumeMusic()
{
    const MusicEntryPoints* entryPoints = AcquireMusicEntryPoints("OpenShimResumeMusic");
    return entryPoints && entryPoints->resume && TryMusicCall(entryPoints->resume) ? TRUE : FALSE;
}

extern "C" BOOL WINAPI OpenShimImpl_GetMusicTrack(int* outIndex)
{
    if (!outIndex)
        return FALSE;
    const MusicEntryPoints* entryPoints = AcquireMusicEntryPoints("OpenShimGetMusicTrack");
    __try
    {
        *outIndex = -1;
        if (!entryPoints || !entryPoints->selectedTrack)
            return FALSE;
        // The selected track survives Stop. Read the engine, not a cache of
        // SDK requests: the shell, TRN loader and playlist can also change it.
        *outIndex = *entryPoints->selectedTrack;
        return TRUE;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return FALSE;
    }
}

// Implementations that live in their own subsystems.
namespace BZROpenShim { extern "C" int32_t __cdecl OpenShimImpl_CaptureDeveloperSnapshot(OpenShimDeveloperSnapshot* outSnapshot); }
extern "C" DWORD WINAPI OpenShimImpl_GetActiveRendererBackend(void);
namespace BZROpenShim { extern "C" const OpenShimApiV2* __cdecl OpenShimImpl_GetApi(uint32_t requestedVersion); }
namespace BZROpenShim { extern "C" uint32_t __cdecl OpenShimImpl_GetBzrDistribution(void); }
extern "C" DWORD WINAPI OpenShimImpl_GetEffectiveRenderProfile(void);
extern "C" UINT WINAPI OpenShimImpl_GetRenderApiVersion(void);
extern "C" DWORD WINAPI OpenShimImpl_GetRenderCapabilities(void);
extern "C" UINT WINAPI OpenShimImpl_GetRenderEffectApiVersion(void);
extern "C" BOOL WINAPI OpenShimImpl_GetRenderEffectStatus(DWORD effectId, BZROpenShim::RenderEffects::Abi::StatusV1* status, DWORD statusSize);
extern "C" DWORD WINAPI OpenShimImpl_GetRequestedContentRenderProfile(void);
extern "C" DWORD WINAPI OpenShimImpl_GetUserRenderProfile(void);
namespace BZROpenShim { extern "C" int32_t __cdecl OpenShimImpl_LogDeveloperSnapshot(void); }
extern "C" DWORD WINAPI OpenShimImpl_RequestRenderProfile(DWORD profileRequest);
extern "C" BOOL WINAPI OpenShimImpl_ResetRenderEffects(void);
namespace BZROpenShim { extern "C" int32_t __cdecl OpenShimImpl_ResolveLocalFirstPersonEntity(void** outEntity, uint64_t* outGeneration); }
extern "C" DWORD WINAPI OpenShimImpl_SetBZRNetNickname(LPCSTR nickname);
extern "C" DWORD WINAPI OpenShimImpl_SetRenderEffectEnabled(DWORD effectId, BOOL enabled);
extern "C" DWORD WINAPI OpenShimImpl_SetRenderEffectFloat(DWORD effectId, DWORD paramId, float value);
extern "C" BOOL WINAPI OpenShimImpl_SupportsRenderProfile(DWORD profile);

extern "C" BOOL WINAPI OpenShimImpl_HasNativeDamageResistance(void);
extern "C" BOOL WINAPI OpenShimImpl_SetUnitDamageMultiplier(void* object, DWORD handle, float multiplier);
extern "C" BOOL WINAPI OpenShimImpl_ClearUnitDamageMultiplier(DWORD handle);
extern "C" BOOL WINAPI OpenShimImpl_ResetUnitDamageMultipliers(void);

namespace
{
    // Legacy v1 C++ API, adapted to the table's plain-C signatures.
    uint32_t __cdecl LegacyGetShimVersion()
    {
        return BZROpenShim::GetShimVersion();
    }
    int32_t __cdecl LegacyIsCompatibleGameVersion()
    {
        return BZROpenShim::IsCompatibleGameVersion() ? 1 : 0;
    }
    int32_t __cdecl LegacyIsPatchingComplete()
    {
        return BZROpenShim::IsPatchingComplete() ? 1 : 0;
    }
    uint32_t __cdecl LegacyGetAppliedPatchCount()
    {
        return BZROpenShim::GetAppliedPatchCount();
    }
    uint32_t __cdecl LegacyGetBzrDistribution()
    {
        return static_cast<uint32_t>(BZROpenShim::GetBzrDistribution());
    }
}

namespace
{
    // Static, so installing it is a pointer store with no allocation and no
    // loader work -- safe to do from DllMain while this TU still ships
    // inside winmm.dll. constexpr so the completeness checks below run at
    // compile time; it also guarantees constant initialization.
    constexpr OpenShimSdkProviderTable g_ProviderTable = {
        .structSize = sizeof(OpenShimSdkProviderTable),
        .OpenShimImpl_CaptureDeveloperSnapshot = BZROpenShim::OpenShimImpl_CaptureDeveloperSnapshot,
        .OpenShimImpl_ClearAiUnitTuning = OpenShimImpl_ClearAiUnitTuning,
        .OpenShimImpl_ClearAllAiUnitTuning = OpenShimImpl_ClearAllAiUnitTuning,
        .OpenShimImpl_GetActiveRendererBackend = OpenShimImpl_GetActiveRendererBackend,
        .OpenShimImpl_GetApi = BZROpenShim::OpenShimImpl_GetApi,
        .OpenShimImpl_GetBzrDistribution = BZROpenShim::OpenShimImpl_GetBzrDistribution,
        .OpenShimImpl_GetEffectiveRenderProfile = OpenShimImpl_GetEffectiveRenderProfile,
        .OpenShimImpl_GetGlobalTurbo = OpenShimImpl_GetGlobalTurbo,
        .OpenShimImpl_GetHudSpriteRect = OpenShimImpl_GetHudSpriteRect,
        .OpenShimImpl_GetMusicTrack = OpenShimImpl_GetMusicTrack,
        .OpenShimImpl_GetPlayerReticleShotConvergence = OpenShimImpl_GetPlayerReticleShotConvergence,
        .OpenShimImpl_GetRadarSizeScale = OpenShimImpl_GetRadarSizeScale,
        .OpenShimImpl_GetRawMouseInputEnabled = OpenShimImpl_GetRawMouseInputEnabled,
        .OpenShimImpl_GetRenderApiVersion = OpenShimImpl_GetRenderApiVersion,
        .OpenShimImpl_GetRenderCapabilities = OpenShimImpl_GetRenderCapabilities,
        .OpenShimImpl_GetRenderEffectApiVersion = OpenShimImpl_GetRenderEffectApiVersion,
        .OpenShimImpl_GetRenderEffectStatus = OpenShimImpl_GetRenderEffectStatus,
        .OpenShimImpl_GetRequestedContentRenderProfile = OpenShimImpl_GetRequestedContentRenderProfile,
        .OpenShimImpl_GetScrapPilotHudTopLefts = OpenShimImpl_GetScrapPilotHudTopLefts,
        .OpenShimImpl_GetShotConvergence = OpenShimImpl_GetShotConvergence,
        .OpenShimImpl_GetSmartReticleRange = OpenShimImpl_GetSmartReticleRange,
        .OpenShimImpl_GetUnitTurbo = OpenShimImpl_GetUnitTurbo,
        .OpenShimImpl_GetUnitVoMuted = OpenShimImpl_GetUnitVoMuted,
        .OpenShimImpl_GetUnitVoQueueDepth = OpenShimImpl_GetUnitVoQueueDepth,
        .OpenShimImpl_GetUnitVoQueueStaleMs = OpenShimImpl_GetUnitVoQueueStaleMs,
        .OpenShimImpl_GetUnitVoThrottle = OpenShimImpl_GetUnitVoThrottle,
        .OpenShimImpl_GetUserRenderProfile = OpenShimImpl_GetUserRenderProfile,
        .OpenShimImpl_HasUnitTurboHooks = OpenShimImpl_HasUnitTurboHooks,
        .OpenShimImpl_IsMissionSimulationActive = OpenShimImpl_IsMissionSimulationActive,
        .OpenShimImpl_LogDeveloperSnapshot = BZROpenShim::OpenShimImpl_LogDeveloperSnapshot,
        .OpenShimImpl_PauseMusic = OpenShimImpl_PauseMusic,
        .OpenShimImpl_RequestRenderProfile = OpenShimImpl_RequestRenderProfile,
        .OpenShimImpl_ResetMissionHookOverrides = OpenShimImpl_ResetMissionHookOverrides,
        .OpenShimImpl_ResetRenderEffects = OpenShimImpl_ResetRenderEffects,
        .OpenShimImpl_ResolveLocalFirstPersonEntity = BZROpenShim::OpenShimImpl_ResolveLocalFirstPersonEntity,
        .OpenShimImpl_RestoreAllHudSprites = OpenShimImpl_RestoreAllHudSprites,
        .OpenShimImpl_RestoreHudSprite = OpenShimImpl_RestoreHudSprite,
        .OpenShimImpl_RestoreScrapPilotHudStock = OpenShimImpl_RestoreScrapPilotHudStock,
        .OpenShimImpl_ResumeMusic = OpenShimImpl_ResumeMusic,
        .OpenShimImpl_SetAiOdfGameplayTuningEnabled = OpenShimImpl_SetAiOdfGameplayTuningEnabled,
        .OpenShimImpl_SetAiUnitTuning = OpenShimImpl_SetAiUnitTuning,
        .OpenShimImpl_SetAiUnitTuningV2 = OpenShimImpl_SetAiUnitTuningV2,
        .OpenShimImpl_SetAiUnitTuningV3 = OpenShimImpl_SetAiUnitTuningV3,
        .OpenShimImpl_SetAttackRevealEnabled = OpenShimImpl_SetAttackRevealEnabled,
        .OpenShimImpl_SetBZRNetNickname = OpenShimImpl_SetBZRNetNickname,
        .OpenShimImpl_SetBomberAiRangeEnabled = OpenShimImpl_SetBomberAiRangeEnabled,
        .OpenShimImpl_SetGlobalTurbo = OpenShimImpl_SetGlobalTurbo,
        .OpenShimImpl_SetHowitzerVolleyEnabled = OpenShimImpl_SetHowitzerVolleyEnabled,
        .OpenShimImpl_SetHudSpriteRect = OpenShimImpl_SetHudSpriteRect,
        .OpenShimImpl_SetHudSpriteVisible = OpenShimImpl_SetHudSpriteVisible,
        .OpenShimImpl_SetJumpSnipeCrouchEnabled = OpenShimImpl_SetJumpSnipeCrouchEnabled,
        .OpenShimImpl_SetMusicTrack = OpenShimImpl_SetMusicTrack,
        .OpenShimImpl_SetPlayerReticleShotConvergence = OpenShimImpl_SetPlayerReticleShotConvergence,
        .OpenShimImpl_SetRadarSizeScale = OpenShimImpl_SetRadarSizeScale,
        .OpenShimImpl_SetRawMouseInputEnabled = OpenShimImpl_SetRawMouseInputEnabled,
        .OpenShimImpl_SetRenderEffectEnabled = OpenShimImpl_SetRenderEffectEnabled,
        .OpenShimImpl_SetRenderEffectFloat = OpenShimImpl_SetRenderEffectFloat,
        .OpenShimImpl_SetScrapPilotHudTopLefts = OpenShimImpl_SetScrapPilotHudTopLefts,
        .OpenShimImpl_SetShotConvergence = OpenShimImpl_SetShotConvergence,
        .OpenShimImpl_SetSmartReticleRange = OpenShimImpl_SetSmartReticleRange,
        .OpenShimImpl_SetTargetReticlePopupMode = OpenShimImpl_SetTargetReticlePopupMode,
        .OpenShimImpl_SetTurretAimPitchEnabled = OpenShimImpl_SetTurretAimPitchEnabled,
        .OpenShimImpl_SetUnderAttackAlertMode = OpenShimImpl_SetUnderAttackAlertMode,
        .OpenShimImpl_SetUnitTurbo = OpenShimImpl_SetUnitTurbo,
        .OpenShimImpl_SetUnitVoMuted = OpenShimImpl_SetUnitVoMuted,
        .OpenShimImpl_SetUnitVoQueueDepth = OpenShimImpl_SetUnitVoQueueDepth,
        .OpenShimImpl_SetUnitVoQueueStaleMs = OpenShimImpl_SetUnitVoQueueStaleMs,
        .OpenShimImpl_SetUnitVoThrottle = OpenShimImpl_SetUnitVoThrottle,
        .OpenShimImpl_SetWeaponMaskCarrierBiasEnabled = OpenShimImpl_SetWeaponMaskCarrierBiasEnabled,
        .OpenShimImpl_StopMusic = OpenShimImpl_StopMusic,
        .OpenShimImpl_SupportsRenderProfile = OpenShimImpl_SupportsRenderProfile,
        .legacyGetShimVersion = LegacyGetShimVersion,
        .legacyIsCompatibleGameVersion = LegacyIsCompatibleGameVersion,
        .legacyIsPatchingComplete = LegacyIsPatchingComplete,
        .legacyGetAppliedPatchCount = LegacyGetAppliedPatchCount,
        .legacyGetBzrDistribution = LegacyGetBzrDistribution,
        .OpenShimImpl_GetNativeHudLayoutCapabilities = OpenShimImpl_GetNativeHudLayoutCapabilities,
        .OpenShimImpl_GetNativeHudMeterRect = OpenShimImpl_GetNativeHudMeterRect,
        .OpenShimImpl_GetNativeHudMeterDefaultRect = OpenShimImpl_GetNativeHudMeterDefaultRect,
        .OpenShimImpl_SetNativeHudMeterRect = OpenShimImpl_SetNativeHudMeterRect,
        .OpenShimImpl_SetNativeHudMeterVisible = OpenShimImpl_SetNativeHudMeterVisible,
        .OpenShimImpl_RestoreNativeHudMeter = OpenShimImpl_RestoreNativeHudMeter,
        .OpenShimImpl_RestoreAllNativeHudMeters = OpenShimImpl_RestoreAllNativeHudMeters,
        .OpenShimImpl_HasNativeDamageResistance = OpenShimImpl_HasNativeDamageResistance,
        .OpenShimImpl_SetUnitDamageMultiplier = OpenShimImpl_SetUnitDamageMultiplier,
        .OpenShimImpl_ClearUnitDamageMultiplier = OpenShimImpl_ClearUnitDamageMultiplier,
        .OpenShimImpl_ResetUnitDamageMultipliers = OpenShimImpl_ResetUnitDamageMultipliers,
        .OpenShimImpl_GetGeometryContactCapabilities = OpenShimImpl_GetGeometryContactCapabilities,
        .OpenShimImpl_SetGeometryContact = OpenShimImpl_SetGeometryContact,
        .OpenShimImpl_ClearGeometryContact = OpenShimImpl_ClearGeometryContact,
        .OpenShimImpl_GetGeometryContactStats = OpenShimImpl_GetGeometryContactStats,
        .OpenShimImpl_GetNetworkTrafficSnapshot = OpenShimImpl_GetNetworkTrafficSnapshot,
        .OpenShimImpl_SetLegacyTankAiEnabled = OpenShimImpl_SetLegacyTankAiEnabled,
        .OpenShimImpl_SetLegacyTankAiMode = OpenShimImpl_SetLegacyTankAiMode,
        .OpenShimImpl_SetAiFollowEngageEnabled = OpenShimImpl_SetAiFollowEngageEnabled,
        .OpenShimImpl_SetAiDefendRefreshEnabled = OpenShimImpl_SetAiDefendRefreshEnabled,
        .OpenShimImpl_SetAiHold = OpenShimImpl_SetAiHold,
        .OpenShimImpl_SetRallyPointsAllowedInNetwork = OpenShimImpl_SetRallyPointsAllowedInNetwork,
        .OpenShimImpl_SetCoopProductionSharingAllowedInNetwork = OpenShimImpl_SetCoopProductionSharingAllowedInNetwork,
        .OpenShimImpl_SetMruNetworkEnabled = OpenShimImpl_SetMruNetworkEnabled,
        .OpenShimImpl_PollMruDeployChange = OpenShimImpl_PollMruDeployChange,
        .OpenShimImpl_SetMruRemoteDeployed = OpenShimImpl_SetMruRemoteDeployed,
        .OpenShimImpl_GetLocalMruDeployStates = OpenShimImpl_GetLocalMruDeployStates,
        .OpenShimImpl_HoldRemotePose = OpenShimImpl_HoldRemotePose,
        .OpenShimImpl_SetAiStrandedCreditAllowedInNetwork = OpenShimImpl_SetAiStrandedCreditAllowedInNetwork,
        .OpenShimImpl_AllPeersMatch = OpenShimImpl_AllPeersMatch,
        .OpenShimImpl_MpGateLiftActive = OpenShimImpl_MpGateLiftActive,
        .OpenShimImpl_SetDepotMultiUnitServiceNetworkEnabled = OpenShimImpl_SetDepotMultiUnitServiceNetworkEnabled,
        .OpenShimImpl_SetTechBuildingNetworkEnabled = OpenShimImpl_SetTechBuildingNetworkEnabled,
        .OpenShimImpl_SetArmoryPowerupTargetingNetworkEnabled = OpenShimImpl_SetArmoryPowerupTargetingNetworkEnabled,
        .OpenShimImpl_SetCompanionVersionHash = OpenShimImpl_SetCompanionVersionHash,
        .OpenShimImpl_AllPeersMatchCompanion = OpenShimImpl_AllPeersMatchCompanion,
        .OpenShimImpl_SetCraftPaint = OpenShimImpl_SetCraftPaint,
        .OpenShimImpl_GetLocalCraftPaint = OpenShimImpl_GetLocalCraftPaint,
        .OpenShimImpl_SetCloakClassNetworkEnabled = OpenShimImpl_SetCloakClassNetworkEnabled,
    };

    // Designated initializers enforce order but not completeness: a slot left
    // out is silently null, and its export then returns the unavailable value
    // on every call. Every export in openshim_sdk_exports.inc, and every
    // legacy slot, has to be filled.
    static_assert(g_ProviderTable.structSize == sizeof(OpenShimSdkProviderTable),
                  "the built-in provider must report its full size");
#define OPENSHIM_SDK_EXPORT(ret, cc, name, impl, params, args, unavail) \
    static_assert(g_ProviderTable.impl != nullptr, #impl " is missing from the provider table");
#include "openshim_sdk_exports.inc"
#undef OPENSHIM_SDK_EXPORT
    static_assert(g_ProviderTable.legacyGetShimVersion != nullptr &&
                      g_ProviderTable.legacyIsCompatibleGameVersion != nullptr &&
                      g_ProviderTable.legacyIsPatchingComplete != nullptr &&
                      g_ProviderTable.legacyGetAppliedPatchCount != nullptr &&
                      g_ProviderTable.legacyGetBzrDistribution != nullptr,
                  "a legacy slot is missing from the provider table");
}

extern "C" __declspec(dllexport) const OpenShimSdkProviderTable* __cdecl
OpenShimSdkProvider_GetTable(void)
{
    return &g_ProviderTable;
}

namespace BZROpenShim::SdkProvider
{
    // Called from BZPlugin_Load in plugins/openshim.dll. In the plugin,
    // SdkBridge::InstallProvider forwards through the bootstrap API table
    // (bootstrap_service_client.cpp) into winmm.dll's bridge, so the plugin
    // pushes its table rather than the bootstrap pulling it.
    bool InstallBuiltIn()
    {
        return BZROpenShim::SdkBridge::InstallProvider(&g_ProviderTable);
    }
}
