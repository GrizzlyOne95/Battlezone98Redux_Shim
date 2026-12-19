// Generated from the shipped export definitions -- the single source of truth
// for winmm.dll's OpenShim* surface. Every consumer of this list (the export
// thunks, the provider table, and the drift test) expands the same entries, so
// a signature cannot disagree between them.
//
// OPENSHIM_SDK_EXPORT(ret, callconv, exported name, impl name, (params), (args), value-when-unavailable)
//
// OPENSHIM_SDK_EXPORT_NS covers the five exports declared inside namespace
// BZROpenShim in the public header; they are __cdecl, not WINAPI.

#ifndef OPENSHIM_SDK_EXPORT_NS
#define OPENSHIM_SDK_EXPORT_NS OPENSHIM_SDK_EXPORT
#define OPENSHIM_SDK_EXPORT_NS_WAS_DEFAULTED
#endif

// Appended exports live AFTER the existing legacy provider block. Consumers
// other than the provider layout expand them just like ordinary exports.
#ifndef OPENSHIM_SDK_EXPORT_APPEND
#define OPENSHIM_SDK_EXPORT_APPEND OPENSHIM_SDK_EXPORT
#define OPENSHIM_SDK_EXPORT_APPEND_WAS_DEFAULTED
#endif

OPENSHIM_SDK_EXPORT_NS(int32_t, __cdecl, OpenShimCaptureDeveloperSnapshot, OpenShimImpl_CaptureDeveloperSnapshot, (BZROpenShim::OpenShimDeveloperSnapshot* outSnapshot), (outSnapshot), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimClearAiUnitTuning, OpenShimImpl_ClearAiUnitTuning, (void* objectPtr), (objectPtr), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimClearAllAiUnitTuning, OpenShimImpl_ClearAllAiUnitTuning, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetActiveRendererBackend, OpenShimImpl_GetActiveRendererBackend, (void), (), 0)
OPENSHIM_SDK_EXPORT_NS(const BZROpenShim::OpenShimApiV2*, __cdecl, OpenShimGetApi, OpenShimImpl_GetApi, (uint32_t requestedVersion), (requestedVersion), nullptr)
OPENSHIM_SDK_EXPORT_NS(uint32_t, __cdecl, OpenShimGetBzrDistribution, OpenShimImpl_GetBzrDistribution, (void), (), 0)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetEffectiveRenderProfile, OpenShimImpl_GetEffectiveRenderProfile, (void), (), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetGlobalTurbo, OpenShimImpl_GetGlobalTurbo, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetHudSpriteRect, OpenShimImpl_GetHudSpriteRect, (LPCSTR name, int* x, int* y, int* w, int* h), (name, x, y, w, h), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetMusicTrack, OpenShimImpl_GetMusicTrack, (int* outIndex), (outIndex), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetPlayerReticleShotConvergence, OpenShimImpl_GetPlayerReticleShotConvergence, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(float, WINAPI, OpenShimGetRadarSizeScale, OpenShimImpl_GetRadarSizeScale, (void), (), 0.0f)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetRawMouseInputEnabled, OpenShimImpl_GetRawMouseInputEnabled, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(UINT, WINAPI, OpenShimGetRenderApiVersion, OpenShimImpl_GetRenderApiVersion, (void), (), 0)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetRenderCapabilities, OpenShimImpl_GetRenderCapabilities, (void), (), 0)
OPENSHIM_SDK_EXPORT(UINT, WINAPI, OpenShimGetRenderEffectApiVersion, OpenShimImpl_GetRenderEffectApiVersion, (void), (), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetRenderEffectStatus, OpenShimImpl_GetRenderEffectStatus, (DWORD effectId, BZROpenShim::RenderEffects::Abi::StatusV1* status, DWORD statusSize), (effectId, status, statusSize), FALSE)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetRequestedContentRenderProfile, OpenShimImpl_GetRequestedContentRenderProfile, (void), (), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetScrapPilotHudTopLefts, OpenShimImpl_GetScrapPilotHudTopLefts, (int* scrapLeft, int* scrapTop, int* pilotLeft, int* pilotTop), (scrapLeft, scrapTop, pilotLeft, pilotTop), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetShotConvergence, OpenShimImpl_GetShotConvergence, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(float, WINAPI, OpenShimGetSmartReticleRange, OpenShimImpl_GetSmartReticleRange, (void), (), 0.0f)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetUnitTurbo, OpenShimImpl_GetUnitTurbo, (DWORD handle), (handle), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimGetUnitVoMuted, OpenShimImpl_GetUnitVoMuted, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetUnitVoQueueDepth, OpenShimImpl_GetUnitVoQueueDepth, (void), (), 0)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetUnitVoQueueStaleMs, OpenShimImpl_GetUnitVoQueueStaleMs, (void), (), 0)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetUnitVoThrottle, OpenShimImpl_GetUnitVoThrottle, (void), (), 0)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimGetUserRenderProfile, OpenShimImpl_GetUserRenderProfile, (void), (), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimHasUnitTurboHooks, OpenShimImpl_HasUnitTurboHooks, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimIsMissionSimulationActive, OpenShimImpl_IsMissionSimulationActive, (void), (), FALSE)
OPENSHIM_SDK_EXPORT_NS(int32_t, __cdecl, OpenShimLogDeveloperSnapshot, OpenShimImpl_LogDeveloperSnapshot, (void), (), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimPauseMusic, OpenShimImpl_PauseMusic, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimRequestRenderProfile, OpenShimImpl_RequestRenderProfile, (DWORD profileRequest), (profileRequest), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimResetMissionHookOverrides, OpenShimImpl_ResetMissionHookOverrides, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimResetRenderEffects, OpenShimImpl_ResetRenderEffects, (void), (), FALSE)
OPENSHIM_SDK_EXPORT_NS(int32_t, __cdecl, OpenShimResolveLocalFirstPersonEntity, OpenShimImpl_ResolveLocalFirstPersonEntity, (void** outEntity, uint64_t* outGeneration), (outEntity, outGeneration), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimRestoreAllHudSprites, OpenShimImpl_RestoreAllHudSprites, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimRestoreHudSprite, OpenShimImpl_RestoreHudSprite, (LPCSTR name), (name), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimRestoreScrapPilotHudStock, OpenShimImpl_RestoreScrapPilotHudStock, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimResumeMusic, OpenShimImpl_ResumeMusic, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetAiOdfGameplayTuningEnabled, OpenShimImpl_SetAiOdfGameplayTuningEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetAiUnitTuning, OpenShimImpl_SetAiUnitTuning, (void* objectPtr, float engageRange, float weaponRangeMin, float retargetPeriod), (objectPtr, engageRange, weaponRangeMin, retargetPeriod), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetAiUnitTuningV2, OpenShimImpl_SetAiUnitTuningV2, (void* objectPtr, float engageRange, float weaponRangeMin, float retargetPeriod, float kiteDesiredRange, float kiteEnterRange, float kiteExitRange, BOOL kitePreserveLos), (objectPtr, engageRange, weaponRangeMin, retargetPeriod, kiteDesiredRange, kiteEnterRange, kiteExitRange, kitePreserveLos), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetAiUnitTuningV3, OpenShimImpl_SetAiUnitTuningV3, (void* objectPtr, float engageRange, float weaponRangeMin, float retargetPeriod, float kiteDesiredRange, float kiteEnterRange, float kiteExitRange, BOOL kitePreserveLos, float kiteStrafe, float kiteSwitchPeriod), (objectPtr, engageRange, weaponRangeMin, retargetPeriod, kiteDesiredRange, kiteEnterRange, kiteExitRange, kitePreserveLos, kiteStrafe, kiteSwitchPeriod), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetAttackRevealEnabled, OpenShimImpl_SetAttackRevealEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimSetBZRNetNickname, OpenShimImpl_SetBZRNetNickname, (LPCSTR nickname), (nickname), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetBomberAiRangeEnabled, OpenShimImpl_SetBomberAiRangeEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetGlobalTurbo, OpenShimImpl_SetGlobalTurbo, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetHowitzerVolleyEnabled, OpenShimImpl_SetHowitzerVolleyEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetHudSpriteRect, OpenShimImpl_SetHudSpriteRect, (LPCSTR name, int x, int y, int w, int h), (name, x, y, w, h), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetHudSpriteVisible, OpenShimImpl_SetHudSpriteVisible, (LPCSTR name, BOOL visible), (name, visible), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetJumpSnipeCrouchEnabled, OpenShimImpl_SetJumpSnipeCrouchEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetMusicTrack, OpenShimImpl_SetMusicTrack, (int index), (index), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetPlayerReticleShotConvergence, OpenShimImpl_SetPlayerReticleShotConvergence, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetRadarSizeScale, OpenShimImpl_SetRadarSizeScale, (float scale), (scale), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetRawMouseInputEnabled, OpenShimImpl_SetRawMouseInputEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimSetRenderEffectEnabled, OpenShimImpl_SetRenderEffectEnabled, (DWORD effectId, BOOL enabled), (effectId, enabled), 0)
OPENSHIM_SDK_EXPORT(DWORD, WINAPI, OpenShimSetRenderEffectFloat, OpenShimImpl_SetRenderEffectFloat, (DWORD effectId, DWORD paramId, float value), (effectId, paramId, value), 0)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetScrapPilotHudTopLefts, OpenShimImpl_SetScrapPilotHudTopLefts, (int scrapLeft, int scrapTop, int pilotLeft, int pilotTop), (scrapLeft, scrapTop, pilotLeft, pilotTop), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetShotConvergence, OpenShimImpl_SetShotConvergence, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetSmartReticleRange, OpenShimImpl_SetSmartReticleRange, (float range), (range), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetTargetReticlePopupMode, OpenShimImpl_SetTargetReticlePopupMode, (int mode), (mode), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetTurretAimPitchEnabled, OpenShimImpl_SetTurretAimPitchEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetUnderAttackAlertMode, OpenShimImpl_SetUnderAttackAlertMode, (int mode), (mode), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetUnitTurbo, OpenShimImpl_SetUnitTurbo, (DWORD handle, BOOL enabled), (handle, enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetUnitVoMuted, OpenShimImpl_SetUnitVoMuted, (BOOL muted), (muted), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetUnitVoQueueDepth, OpenShimImpl_SetUnitVoQueueDepth, (DWORD depth), (depth), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetUnitVoQueueStaleMs, OpenShimImpl_SetUnitVoQueueStaleMs, (DWORD milliseconds), (milliseconds), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetUnitVoThrottle, OpenShimImpl_SetUnitVoThrottle, (DWORD milliseconds), (milliseconds), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSetWeaponMaskCarrierBiasEnabled, OpenShimImpl_SetWeaponMaskCarrierBiasEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimStopMusic, OpenShimImpl_StopMusic, (void), (), FALSE)
OPENSHIM_SDK_EXPORT(BOOL, WINAPI, OpenShimSupportsRenderProfile, OpenShimImpl_SupportsRenderProfile, (DWORD profile), (profile), FALSE)

// Native HUD layout v1: availability stays zero until a native adapter qualifies.
OPENSHIM_SDK_EXPORT_APPEND(DWORD, WINAPI, OpenShimGetNativeHudLayoutCapabilities, OpenShimImpl_GetNativeHudLayoutCapabilities, (void), (), 0)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimGetNativeHudMeterRect, OpenShimImpl_GetNativeHudMeterRect, (LPCSTR name, int* x, int* y, int* w, int* h), (name, x, y, w, h), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimGetNativeHudMeterDefaultRect, OpenShimImpl_GetNativeHudMeterDefaultRect, (LPCSTR name, int* x, int* y, int* w, int* h), (name, x, y, w, h), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetNativeHudMeterRect, OpenShimImpl_SetNativeHudMeterRect, (LPCSTR name, int x, int y, int w, int h), (name, x, y, w, h), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetNativeHudMeterVisible, OpenShimImpl_SetNativeHudMeterVisible, (LPCSTR name, BOOL visible), (name, visible), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimRestoreNativeHudMeter, OpenShimImpl_RestoreNativeHudMeter, (LPCSTR name), (name), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimRestoreAllNativeHudMeters, OpenShimImpl_RestoreAllNativeHudMeters, (void), (), FALSE)

// Mission-scoped resistance. Capability is false unless the native site qualifies.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimHasNativeDamageResistance, OpenShimImpl_HasNativeDamageResistance, (void), (), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetUnitDamageMultiplier, OpenShimImpl_SetUnitDamageMultiplier, (void* object, DWORD handle, float multiplier), (object, handle, multiplier), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimClearUnitDamageMultiplier, OpenShimImpl_ClearUnitDamageMultiplier, (DWORD handle), (handle), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimResetUnitDamageMultipliers, OpenShimImpl_ResetUnitDamageMultipliers, (void), (), FALSE)
// Opt-in legacy GEO vehicle contact experiment (GOG only).
OPENSHIM_SDK_EXPORT_APPEND(DWORD, WINAPI, OpenShimGetGeometryContactCapabilities, OpenShimImpl_GetGeometryContactCapabilities, (void), (), 0)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetGeometryContact, OpenShimImpl_SetGeometryContact, (DWORD handle, BOOL enabled), (handle, enabled), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimClearGeometryContact, OpenShimImpl_ClearGeometryContact, (void), (), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimGetGeometryContactStats, OpenShimImpl_GetGeometryContactStats, (DWORD handle, DWORD* enabled, DWORD* parts, DWORD* faces, DWORD* checks, DWORD* hits, DWORD* fallbacks), (handle, enabled, parts, faces, checks, hits, fallbacks), FALSE)

// Local-client BZR UDP observations; copied versioned record, no payload/addresses.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimGetNetworkTrafficSnapshot, OpenShimImpl_GetNetworkTrafficSnapshot, (void* output, DWORD size), (output, size), FALSE)

// Mission-scoped OpenShim Legacy Tank AI (1.4/TRO attack AI) switch.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetLegacyTankAiEnabled, OpenShimImpl_SetLegacyTankAiEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetLegacyTankAiMode, OpenShimImpl_SetLegacyTankAiMode, (int mode), (mode), FALSE)

// Mission-scoped, single-player native AI orders (Docs/NATIVE_HOLD_DEFEND_FOLLOW.md).
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetAiFollowEngageEnabled, OpenShimImpl_SetAiFollowEngageEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetAiDefendRefreshEnabled, OpenShimImpl_SetAiDefendRefreshEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetAiHold, OpenShimImpl_SetAiHold, (int handle, BOOL hold), (handle, hold), FALSE)

// Mission-scoped network-game (co-op) opt-in for producer rally points (Docs/PRODUCER_RALLY_POINTS.md).
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetRallyPointsAllowedInNetwork, OpenShimImpl_SetRallyPointsAllowedInNetwork, (BOOL allowed), (allowed), FALSE)

// Mission-scoped network-game (co-op) opt-in for shared human-team scrap/pilot pools.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetCoopProductionSharingAllowedInNetwork, OpenShimImpl_SetCoopProductionSharingAllowedInNetwork, (BOOL allowed), (allowed), FALSE)

// Mission-scoped network-game (co-op) opt-in and deploy relay for the MRU class (Docs/MRU_CLASS.md "Multiplayer").
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetMruNetworkEnabled, OpenShimImpl_SetMruNetworkEnabled, (BOOL enabled), (enabled), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimPollMruDeployChange, OpenShimImpl_PollMruDeployChange, (DWORD* handle, BOOL* deployed), (handle, deployed), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(int, WINAPI, OpenShimSetMruRemoteDeployed, OpenShimImpl_SetMruRemoteDeployed, (DWORD handle, BOOL deployed), (handle, deployed), -2)
OPENSHIM_SDK_EXPORT_APPEND(int, WINAPI, OpenShimGetLocalMruDeployStates, OpenShimImpl_GetLocalMruDeployStates, (DWORD* handles, int* deployed, int capacity), (handles, deployed, capacity), 0)

// Network-game script hold of a remote object's pose for this frame and the next (Docs/REMOTE_POSE_HOLD.md).
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimHoldRemotePose, OpenShimImpl_HoldRemotePose, (DWORD handle, const double* pos, const float* rot), (handle, pos, rot), FALSE)

// Mission-scoped network-game (co-op) opt-in for the AIStrandedCredit AI build-stall fix.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetAiStrandedCreditAllowedInNetwork, OpenShimImpl_SetAiStrandedCreditAllowedInNetwork, (BOOL allowed), (allowed), FALSE)
// Multiplayer OpenShim version handshake (src/patches/os_version_handshake.cpp, ACTIVE_PATCHES.md).
// AllPeersMatch: network game and every remote player announced this build. MpGateLiftActive: that,
// and the host set [Multiplayer] LiftGatesWhenAllOpenShim = 1.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimAllPeersMatch, OpenShimImpl_AllPeersMatch, (void), (), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimMpGateLiftActive, OpenShimImpl_MpGateLiftActive, (void), (), FALSE)

// Mission-scoped network-game (co-op) opt-in for multi-unit Hangar/Supply/ServiceDepot servicing.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetDepotMultiUnitServiceNetworkEnabled, OpenShimImpl_SetDepotMultiUnitServiceNetworkEnabled, (BOOL enabled), (enabled), FALSE)

// Mission-scoped network-game (co-op) opt-in for classLabel = "techbuilding" (Docs/TECHBUILDING.md).
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetTechBuildingNetworkEnabled, OpenShimImpl_SetTechBuildingNetworkEnabled, (BOOL enabled), (enabled), FALSE)

// Mission-scoped network-game (co-op) opt-in for [Fixes] ArmoryPowerupTargeting.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetArmoryPowerupTargetingNetworkEnabled, OpenShimImpl_SetArmoryPowerupTargetingNetworkEnabled, (BOOL enabled), (enabled), FALSE)

// Companion (Extra Utilities) version match over the same handshake (#1320). SetCompanionVersionHash:
// the hash this machine announces, 0 = none. AllPeersMatchCompanion: network game and every remote
// player announced that same companion hash; a peer on an OpenShim build without the field never matches.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetCompanionVersionHash, OpenShimImpl_SetCompanionVersionHash, (DWORD hash), (hash), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimAllPeersMatchCompanion, OpenShimImpl_AllPeersMatchCompanion, (void), (), FALSE)

// Co-op maps only, display only (Docs/SP_PLAYER_PAINT.md "Co-op"): the paint each player chose, shared by the mission script.
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetCraftPaint, OpenShimImpl_SetCraftPaint, (DWORD handle, const char* paint), (handle, paint), FALSE)
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimGetLocalCraftPaint, OpenShimImpl_GetLocalCraftPaint, (DWORD* handle, char* paint, DWORD size), (handle, paint, size), FALSE)

// Mission-scoped network-game opt-in for [WeaponClass] classLabel = "cloak" (Docs/CLOAK_CLASS.md).
OPENSHIM_SDK_EXPORT_APPEND(BOOL, WINAPI, OpenShimSetCloakClassNetworkEnabled, OpenShimImpl_SetCloakClassNetworkEnabled, (BOOL enabled), (enabled), FALSE)

#ifdef OPENSHIM_SDK_EXPORT_APPEND_WAS_DEFAULTED
#undef OPENSHIM_SDK_EXPORT_APPEND
#undef OPENSHIM_SDK_EXPORT_APPEND_WAS_DEFAULTED
#endif

#ifdef OPENSHIM_SDK_EXPORT_NS_WAS_DEFAULTED
#undef OPENSHIM_SDK_EXPORT_NS
#undef OPENSHIM_SDK_EXPORT_NS_WAS_DEFAULTED
#endif
