#pragma once
// bzr_hooks_internal.h
// BZR Open Shim - what the translation units split out of bzr_hooks.cpp
// share with it: Ogre ABI types and the helpers each one calls. Everything
// here lives in BZROpenShim::Hooks (formerly bzr_hooks.cpp's anonymous
// namespace). Not a public interface; keep it to what a split-out file needs.
#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "bzr_hooks.h"
#include "rts_markers.h"
#include "scrap_probe_cache_policy.h"
#include "rts_build_queue_policy.h"
#include "rts_order_queue_policy.h"
#include "quicksave_key_policy.h"
#include "stable_id_list.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "faction_vfx_setting.h"
#include "shield_push_mode.h"

namespace BZROpenShim
{
    // Set by ResolveBzrHooks from its isSteam argument.
    extern bool g_IsSteamExe;
    // GameObject::GetHandle, resolved by ResolveBzrHooks from patches.json;
    // 0 until then, and every caller stands down on 0.
    extern uintptr_t g_GameObjectGetHandleAddr;
    using FnPlayGlobalSound = int(__cdecl*)(const char* filename, uint32_t arg1, uint32_t arg2, uint32_t arg3);

    using FnCarrierGetWeapon = void* (__thiscall*)(void* carrier, int slot);

    using FnHudSpriteLookup = int(__cdecl*)(const char* spriteName);
    extern FnHudSpriteLookup g_BzrFn_HudSpriteLookup;
    bool SetStockScrapPilotPanelsVisible(bool visible);

    using FnGetLocalPlayerNetId = uint16_t(__cdecl*)();
    using FnGetTeamNum = int(__cdecl*)(int handle);
    using FnGetPlayerHandle = int(__cdecl*)();
    using FnRecordDeath = void(__cdecl*)(int killedTeam, int killerTeam);
    using FnResolveObj76GameObject = void*(__cdecl*)(void*);
    void* __cdecl GameObjectFromHandleGog(int handle);
    extern FnGetLocalPlayerNetId g_BzrFn_GetLocalPlayerNetId;
    extern FnGetPlayerHandle g_BzrFn_GetPlayerHandle;
    extern FnGetTeamNum g_BzrFn_GetTeamNum;
    extern FnRecordDeath g_BzrFn_RecordDeath;
    extern FnResolveObj76GameObject g_BzrFn_ResolveObj76GameObject;

    void InstallShadowFarOverrideIfPossible();
    void InstallEffectLightShadowFixIfPossible();

    using FnEngineFlameAddFlame = void(__thiscall*)(void* self, const void* transform, float scale);
    using FnEngineFlameControl = void(__thiscall*)(void* self);
    using FnEngineFlameSubmit = void(__thiscall*)(void* self, void* camera);
    using FnEngineFlameResolveTexture = int(__cdecl*)(BzrString* textureName);
    using FnExuGetTeamEngineFlameColor = int(__cdecl*)(int team);
    extern FnEngineFlameAddFlame g_BzrFn_EngineFlameAddFlame;
    extern FnEngineFlameControl g_BzrFn_EngineFlameControl;
    extern FnEngineFlameResolveTexture g_BzrFn_EngineFlameResolveTexture;
    extern FnEngineFlameSubmit g_BzrFn_EngineFlameSubmit;

    using FnCarrierGetSelectedMask = uint32_t(__thiscall*)(void* carrier);
    using FnTeamEnemyPInt = bool(__thiscall*)(void* team, int targetTeam);
    // PREREQ_WhatIs(itemName) -> prereq id, 0 when the name is not in the
    // strategic AI's enumerated unit/building universe.
    using FnPrereqWhatIs = uint16_t(__cdecl*)(const char*);
    // Multi-producer maker registration. InitObjectClasses walks the build
    // trees of every load-time root; FindObjectClass keys the resulting list on
    // the built class alone, so a class reachable from two producers keeps only
    // the first producer it was seen under, and SetMaker writes that one into
    // makers[0]. Collect the pairs FindObjectClass rejects, and append them
    // after Units_Init has filled makers[0] for every accepted pair.
    using FnAiFindObjectClass = uint32_t(__cdecl*)(void* objClass, void* buildClass);
    using FnAiUnitsInit = void(__cdecl*)();
    using FnAiIsBuilding = uint8_t(__cdecl*)(void* objClass);
    using FnAiClass2UnitType = void*(__cdecl*)(void* objClass);
    using FnAiClass2BuildingType = void*(__cdecl*)(void* objClass, int zero);
    using FnAiGetPrereq = uint16_t(__cdecl*)(void* objClass);
    struct AiExtraMakerPair { void* objClass; void* buildClass; };
    extern std::vector<AiExtraMakerPair> g_AiExtraMakerPairs;
    extern volatile long g_AiMultiProducerMakerLogBudget;
    extern volatile long g_AipPrereqCensusEmitted;
    extern volatile long g_AipResolveTraceBudget;
    extern volatile long g_NeutralAttackOrderLogBudget;
    extern std::unordered_set<uintptr_t> g_PilotCarrierNullLoggedObjects;
    extern bool g_ScavengerNetProcessGuardEnabled;

    using FnCommandHandler = void(__cdecl*)(uint16_t id, const char* cmd);
    using FnHelpLog = void(__cdecl*)(void* obj, const char* text);
    using FnHelpUi = void(__cdecl*)(int channel, const char* text);
    using FnBanLookup = void* (__cdecl*)(uint16_t id);
    using FnIsHost = int(__cdecl*)();
    extern FnBanLookup g_BzrFn_BanLookup;
    extern FnCommandHandler g_BzrFn_CommandHandler;
    extern FnHelpLog g_BzrFn_HelpLog;
    extern FnHelpUi g_BzrFn_HelpUi;
    extern FnIsHost g_BzrFn_IsHost;
    extern void** g_BzrPtr_920168;

    using FnGetSelected = void* (__thiscall*)(void* list);
    using FnNetPlayerSetData = void(__thiscall*)(void* thisPtr, uint32_t slot, uint8_t* data, uint32_t len);
    using FnNetPlayerSetFlagBuffer = void(__thiscall*)(void* thisPtr, const uint8_t* data, uint32_t len);
    using FnSetMyFlag = void(__cdecl*)();
    using FnUiTextEntryClear = void (__thiscall*)(void*);
    extern FnGetSelected g_BzrFn_GetSelected;
    extern FnNetPlayerSetData g_BzrFn_NetPlayerSetData;
    extern FnNetPlayerSetFlagBuffer g_BzrFn_NetPlayerSetFlagBuffer;
    extern FnSetMyFlag g_BzrFn_SetMyFlag;
    extern FnUiSetStr g_BzrFn_TextEntryAppendText;
    extern FnUiTextEntryClear g_BzrFn_TextEntryClear;
    extern void** g_BzrPtr_94557C;
    extern void** g_BzrPtr_9456D0;
    extern uint8_t* g_BzrPtr_CurrentUser;

    extern void (__thiscall* g_BzrFn_TextEntrySetInputLimit)(void*, int);

    // ---------------------------------------------------------------------
    // BZR function pointers (GOG v2.2.301 addresses)
    // ---------------------------------------------------------------------
    using FnVehicleListSet = void(__thiscall*)(void* thisPtr, BzrString a, BzrString b);
    using FnVehicleListLoad = void(__thiscall*)(void* thisPtr, BzrString* name);
    using FnVehicleListStep = void(__thiscall*)(void* thisPtr);
    using FnVehicleListFinalize = void(__thiscall*)(void* thisPtr);
    extern FnVehicleListFinalize g_BzrFn_VehicleListFinalize;
    extern FnVehicleListLoad g_BzrFn_VehicleListLoad;
    extern FnVehicleListStep g_BzrFn_VehicleListRefresh1;
    extern FnVehicleListStep g_BzrFn_VehicleListRefresh2;
    extern FnVehicleListSet g_BzrFn_VehicleListSet;
    extern void** g_BzrPtr_945478;
    extern void** g_BzrPtr_94548C;
    extern void** g_BzrPtr_94555C;

    struct BuildItem;
    using FnBuildItemInit = void(__cdecl*)(BuildItem& item, int64_t token);
    using FnBuildItemCleanup = void(__cdecl*)(BuildItem& item);
    extern BuildItem* g_BzrBuildMenuRoot;
    extern FnBuildItemCleanup g_BzrFn_CleanupBuildItem;
    extern FnBuildItemInit g_BzrFn_InitBuildItem;

    // Producer nested build menus (producer_build_menu.cpp). The functions are
    // the stock targets of the vtable slots the menu patches replace, and the
    // vtables identify which producer type an object is.
    using FnModeListUpdate = void(__thiscall*)(void* self);
    using FnSetActiveMode = bool(__thiscall*)(void* self, int mode);
    using FnObjectDeselect = void(__thiscall*)(void* self);
    using FnControlPanelLifecycle = void(__thiscall*)(void* self);
    using FnModeListSetMode = void(__thiscall*)(void* modeList, int slot, int mode, int enabled);
    extern FnModeListUpdate g_BzrFn_ProducerUpdateModeList;
    extern FnSetActiveMode g_BzrFn_ProducerSetActiveMode;
    extern FnObjectDeselect g_BzrFn_GameObjectDeselect;
    extern FnModeListUpdate g_BzrFn_ConstructionRigUpdateModeList;
    extern FnSetActiveMode g_BzrFn_ConstructionRigSetActiveMode;
    extern FnObjectDeselect g_BzrFn_ConstructionRigDeselect;
    extern FnControlPanelLifecycle g_BzrFn_ControlPanelPostLoad;
    extern FnControlPanelLifecycle g_BzrFn_ControlPanelCleanup;
    extern FnModeListSetMode g_BzrFn_ModeListSetMode;
    extern void* g_BzrVtbl_Producer;
    extern void* g_BzrVtbl_Recycler;
    extern void* g_BzrVtbl_Factory;
    extern void* g_BzrVtbl_ConstructionRig;
    extern uint8_t* g_BzrPtr_ClassLoadAssetsFlag;

    using FnLoadScreenPrep = void(__cdecl*)();
    using FnSetShellState = void(__cdecl*)(int state);
    using FnBzrStringCtorFromCStr = void(__thiscall*)(BzrString* self, const char* text);
    using FnBzrStringDtor = void(__thiscall*)(BzrString* self);
    using FnLoadScreenClearSelection = void(__cdecl*)(BzrString* text);
    extern FnBzrStringCtorFromCStr g_BzrFn_BzrStringCtorFromCStr;
    extern FnBzrStringDtor g_BzrFn_BzrStringDtor;
    extern FnLoadScreenClearSelection g_BzrFn_LoadScreenClearSelection;
    extern FnLoadScreenPrep g_BzrFn_LoadScreenPrep;
    extern FnSetShellState g_BzrFn_SetShellState;
    extern FnUiDialogAction g_BzrFn_UiDialogAdvance;
    extern FnUiDialogAction g_BzrFn_UiDialogSetEnabled;

    using FnGameObjectClassBuild = void*(__thiscall*)(void* objectClass,
                                                      void* transform,
                                                      int team,
                                                      int independent,
                                                      int seqNo,
                                                      void* existingObject);
    extern FnGameObjectClassBuild g_BzrFn_SprayEmitterBuildOriginal;

    using FnGameObjectRelation = bool(__thiscall*)(void* thisPtr, void* other);
    using FnGameObjectGetObjByHandle = void* (__cdecl*)(int handle);
    using FnShieldTowerSimulate = void(__thiscall*)(void* thisPtr, float dt);
    using FnMagnetMineSimulate = void(__thiscall*)(void* thisPtr, float dt);
    using FnProximityMineSimulate = void(__thiscall*)(void* thisPtr, float dt);
    using FnShieldTowerPowerUpdate = void(__fastcall*)(void* thisPtr);
    using FnMatrixInverse = void(__cdecl*)(void* outMatrix, const void* inMatrix);
    using FnVectorTransform = void(__cdecl*)(float* dst, const float* src, int count, const void* matrix);
    using FnRangeSearch = void(__thiscall*)(void* rangeSearch,
                                            double minX,
                                            double minZ,
                                            double maxX,
                                            double maxZ,
                                            void* outResults);
    // Returns bool in AL only: the exhausted path is `xor al, al`, so the upper
    // EAX bytes are stale. Declared uint32_t, the loop never saw the end and
    // walked off the grid (crash in RangeNext once a craft entered the box).
    using FnRangeResultsGetNext = bool(__thiscall*)(void* results, uint32_t** outHandlePtr);
    extern FnShieldTowerSimulate g_BzrFn_BuildingSimulate;
    extern FnRangeSearch g_BzrFn_CollisionRangeSearch;
    extern FnGameObjectRelation g_BzrFn_GameObjectEnemyP;
    extern FnGameObjectRelation g_BzrFn_GameObjectFriendP;
    extern FnGameObjectGetObjByHandle g_BzrFn_GameObjectGetObjByHandle;
    extern FnMagnetMineSimulate g_BzrFn_MagnetMineSimulateOriginal;
    extern FnMatrixInverse g_BzrFn_MatrixInverse;
    extern FnProximityMineSimulate g_BzrFn_MineSimulate;
    extern FnProximityMineSimulate g_BzrFn_ProximityMineSimulateOriginal;
    extern FnRangeResultsGetNext g_BzrFn_RangeResultsGetNext;
    extern FnShieldTowerPowerUpdate g_BzrFn_ShieldTowerPowerUpdate;
    extern FnShieldTowerSimulate g_BzrFn_ShieldTowerSimulateOriginal;
    extern FnVectorTransform g_BzrFn_VectorTransform;

    using FnCalcRangeCraft = void(__cdecl*)(void* craft,
                                            float* closeRange,
                                            float* range,
                                            float* time,
                                            void** weapon);
    using FnAttackTaskDoState = void(__thiscall*)(void* thisPtr);
    using FnTerrainGetIntersection = int(__cdecl*)(double startX,
                                                   double startY,
                                                   double startZ,
                                                   float diffX,
                                                   float diffY,
                                                   float diffZ,
                                                   float* fraction,
                                                   void* outNormal);
    using FnProcessDoSubTask = bool(__thiscall*)(void* thisPtr);
    using FnGetGameTime = float(__cdecl*)();
    using FnFindPlanForObject = void* (__cdecl*)(void* objectPtr, float x, float z);
    using FnAiPathGetLength = float(__thiscall*)(void* pathPtr);
    using FnAiPathDelete = void* (__thiscall*)(void* pathPtr, uint32_t flags);
    using FnRecycleTaskDoGotoScrap = void(__thiscall*)(void* recycleTask);
    extern FnAiPathDelete g_BzrFn_AiPathDelete;
    extern FnAiPathGetLength g_BzrFn_AiPathGetLength;
    extern FnAttackTaskDoState g_BzrFn_AttackTaskDoState;
    extern FnCalcRangeCraft g_BzrFn_CalcRangeCraft;
    extern FnFindPlanForObject g_BzrFn_FindPlanForObject;
    extern FnGetGameTime g_BzrFn_GetGameTime;
    extern FnProcessDoSubTask g_BzrFn_GunTowerProcessDoSubTask;
    extern FnProcessDoSubTask g_BzrFn_OffensiveProcessDoSubTask;
    extern FnRecycleTaskDoGotoScrap g_BzrFn_RecycleTaskDoGotoScrap;
    extern FnTerrainGetIntersection g_BzrFn_TerrainGetIntersection;
    extern FnProcessDoSubTask g_BzrFn_TurretTankProcessDoSubTask;

    using FnSprayBuildingSimulate = void(__thiscall*)(void* thisPtr, float dt);
    using FnTugPostLoad = bool(__thiscall*)(void* thisPtr);
    using FnRigProcessCleanUState2 = void(__thiscall*)(void* process);
    using FnGameObjectHandleGetObj = void*(__cdecl*)(uint32_t handle);
    using FnScriptProducerPredicate = bool(__cdecl*)(int handle);
    using FnAIUnitRemove = void(__cdecl*)(void* unitPtr);
    using FnAIBuildConstructionEnd = void(__cdecl*)(int teamId, int constructType);
    using FnAIBuildReservedAreaRemove = void(__cdecl*)(int teamId, int reservedArea);
    using FnAISpentCreditRefund = void(__cdecl*)(int teamId, void* buildingPtr, void* unitPtr);
    using FnUnitsSOrderStop = void(__cdecl*)(void* unitPtr);
    using FnAIBuildUnassignedCCAdd = void(__cdecl*)(void* teamPtr, void* unitPtr);
    extern FnAIBuildConstructionEnd g_BzrFn_AIBuildConstructionEnd;
    extern FnAIBuildReservedAreaRemove g_BzrFn_AIBuildReservedAreaRemove;
    extern FnAIBuildUnassignedCCAdd g_BzrFn_AIBuildUnassignedCCAdd;
    extern FnAISpentCreditRefund g_BzrFn_AISpentCreditRefund;
    extern FnAIUnitRemove g_BzrFn_AIUnitRemove;
    extern FnSprayBuildingSimulate g_BzrFn_SprayBuildingSimulateOriginal;
    extern FnUnitsSOrderStop g_BzrFn_UnitsSOrderStop;

    using FnUiTextEntryAppendChar = uint8_t (__thiscall*)(void*, uint8_t);
    extern FnUiTextEntryAppendChar g_BzrFn_TextEntryAppendChar;

    using FnPersonSimulate = void(__thiscall*)(void* thisPtr, float dt);
    extern FnPersonSimulate g_BzrFn_PersonSimulate;
    extern float g_TurretAimPitchMultiplierEnhanced;
    void* __fastcall ChunkEffectCreateChunkHook(void* thisPtr,
                                                void* /*edx*/,
                                                void* objectPtr,
                                                const float* velocity,
                                                uint8_t preserveFlag);
    void __fastcall ChunkEffectCreateChunkletHook(void* thisPtr,
                                                  void* /*edx*/,
                                                  const void* positionVec,
                                                  const float* velocity,
                                                  uint8_t preserveFlag);
    void __fastcall ChunkEffectPartialFragmentHook(void* thisPtr,
                                                   void* /*edx*/,
                                                   void* objectPtr,
                                                   const float* velocity,
                                                   uint8_t preserveFlag);
    void __fastcall ChunkEffectFullFragmentHook(void* thisPtr,
                                                void* /*edx*/,
                                                void* objectPtr,
                                                const float* velocity,
                                                uint8_t preserveFlag);

    using FnChunkEffectCreateChunk = void* (__thiscall*)(void* thisPtr,
                                                         void* objectPtr,
                                                         const float* velocity,
                                                         uint8_t preserveFlag);
    using FnChunkEffectCreateChunklet = void(__thiscall*)(void* thisPtr,
                                                          const void* positionVec,
                                                          const float* velocity,
                                                          uint8_t preserveFlag);
    using FnChunkEffectFragmentObject = void(__thiscall*)(void* thisPtr,
                                                          void* objectPtr,
                                                          const float* velocity,
                                                          uint8_t preserveFlag);
    extern FnChunkEffectCreateChunk g_BzrFn_ChunkEffectCreateChunk;
    extern FnChunkEffectCreateChunklet g_BzrFn_ChunkEffectCreateChunklet;
    extern FnChunkEffectFragmentObject g_BzrFn_ChunkEffectFullFragment;
    extern FnChunkEffectFragmentObject g_BzrFn_ChunkEffectPartialFragment;

    using FnChunkResolve = uint32_t(__cdecl*)(void* objectPtr, uint32_t variant);
    extern FnChunkResolve g_BzrFn_ChunkResolve;

    using FnDynamicGeometryPrepare = void(__thiscall*)(void* self);
    using FnLegacyWorldUpdateRenderQueue = void(__thiscall*)(void* self, void* renderQueue);
    extern FnDynamicGeometryPrepare g_BzrFn_DynamicGeometryPrepare;
    extern FnLegacyWorldUpdateRenderQueue g_BzrFn_LegacyWorldUpdateRenderQueue;
    void InstallDynamicGeometryHooks();
    bool RunLegacyWorldQueueWithDynamicGeometryCounters(void* thisPtr, void* renderQueue);

    namespace Hooks
    {
        // --- Ogre ABI value types -----------------------------------------
        struct OgreColourValue
        {
            float r;
            float g;
            float b;
            float a;
        };

        struct OgreVector3
        {
            float x;
            float y;
            float z;
        };

        struct OgreQuaternion
        {
            float w;
            float x;
            float y;
            float z;
        };

        // --- Ogre entry points, resolved by mangled name ------------------
        using FnOgreGetRootSceneNode = void*(__thiscall*)(void*);
        using FnOgreCreateBillboardSet = void*(__thiscall*)(void*, uint32_t);
        using FnOgreCreateChildSceneNode = void*(__thiscall*)(void*, const OgreVector3&, const OgreQuaternion&);
        using FnOgreCreateEntity = void*(__thiscall*)(void*, const std::string&);
        using FnOgreCreateManualObject = void*(__thiscall*)(void*);
        using FnOgreGetResourceGroupManager = void*(__cdecl*)();
        using FnOgreResourceGroupExists = bool(__thiscall*)(void*, const std::string&);
        using FnOgreCreateResourceGroup = void(__thiscall*)(void*, const std::string&, bool);
        using FnOgreAddResourceLocation = void(__thiscall*)(void*, const std::string&, const std::string&, const std::string&, bool, bool);
        using FnOgreInitialiseResourceGroup = void(__thiscall*)(void*, const std::string&);
        using FnOgreAttachObject = void(__thiscall*)(void*, void*);
        using FnOgreSetBillboardsInWorldSpace = void(__thiscall*)(void*, bool);
        using FnOgreSetDefaultDimensions = void(__thiscall*)(void*, float, float);
        using FnOgreSetBillboardMaterialName = void(__thiscall*)(void*, const std::string&, const std::string&);
        using FnOgreCreateBillboard = void*(__thiscall*)(void*, float, float, float, const OgreColourValue&);
        using FnOgreSetBillboardPosition = void(__thiscall*)(void*, float, float, float);
        using FnOgreSetBillboardColour = void(__thiscall*)(void*, const OgreColourValue&);
        using FnOgreDestroyBillboardSet = void(__thiscall*)(void*, void*);
        using FnOgreSetNodePosition = void(__thiscall*)(void*, float, float, float);
        using FnOgreSetNodeOrientation = void(__thiscall*)(void*, float, float, float, float);
        using FnOgreSetVisible = void(__thiscall*)(void*, bool);
        using FnOgreGetLightColour = const OgreColourValue*(__thiscall*)(void*);
        using FnOgreSetLightColour = void(__thiscall*)(void*, float, float, float);
        using FnOgreGetLightRadian = const float*(__thiscall*)(void*);
        using FnOgreGetLightFloat = float(__thiscall*)(void*);
        using FnOgreGetLightVisible = bool(__thiscall*)(void*);
        using FnOgreSetSpotlightRange = void(__thiscall*)(void*, const float*, const float*, float);
        using FnOgreSetAttenuation = void(__thiscall*)(void*, float, float, float, float);
        using FnOgreGetLightType = int(__thiscall*)(void*);
        using FnOgreGetLightVector3 = const OgreVector3*(__thiscall*)(void*);
        using FnOgreGetLightDerivedPosition = const OgreVector3*(__thiscall*)(void*, bool);
        using FnOgreGetCastShadows = bool(__thiscall*)(void*);
        using FnOgreGetRenderQueue = void*(__thiscall*)(void*);
        using FnOgreGetCurrentViewport = void*(__thiscall*)(void*);
        using FnOgreViewportGetCamera = void*(__thiscall*)(void*);
        using FnOgreMovableObjectNotifyCurrentCamera = void(__thiscall*)(void*, void*);
        using FnOgreEntityUpdateRenderQueue = void(__thiscall*)(void*, void*);
        using FnOgreRenderQueueAddRenderablePriority = void(__thiscall*)(void*, void*, uint8_t, uint16_t);
        using FnOgreIsVisible = bool(__thiscall*)(void*);
        using FnOgreGetRenderQueueGroup = uint8_t(__thiscall*)(void*);
        using FnOgreGetNumSubEntities = uint32_t(__thiscall*)(void*);
        using FnOgr