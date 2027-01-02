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
#include "rally_save_policy.h"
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
        using FnOgreCreateEntityInGroup = void*(__thiscall*)(void*, const std::string&, const std::string&, const std::string&);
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
        using FnOgreGetSubEntity = void*(__thiscall*)(void*, uint32_t);
        using FnOgreEntityBoolQuery = bool(__thiscall*)(void*);
        using FnOgreEntityU16Query = uint16_t(__thiscall*)(void*);
        using FnOgreEntityIntQuery = int(__thiscall*)(void*);
        using FnOgreEntityGetSkeleton = void*(__thiscall*)(void*);
        using FnOgreSkeletonGetBoneByIndex = void*(__thiscall*)(void*, uint16_t);
        using FnOgreBoneSetManuallyControlled = void(__thiscall*)(void*, bool);
        using FnOgreNodeSetScale = void(__thiscall*)(void*, float, float, float);
        using FnOgreStringQuery = const std::string&(__thiscall*)(void*);
        using FnOgreProcessQueuedUpdates = void(__cdecl*)();
        using FnOgreNumAttachedObjects = uint16_t(__thiscall*)(void*);
        using FnOgreGetAttachedObjectByIndex = void*(__thiscall*)(void*, uint16_t);
        using FnOgreManualObjectSetDynamic = void(__thiscall*)(void*, bool);
        using FnOgreManualObjectEstimateCount = void(__thiscall*)(void*, uint32_t);
        using FnOgreManualObjectBegin = void(__thiscall*)(
            void*, const std::string&, int, const std::string&);
        using FnOgreManualObjectBeginUpdate = void(__thiscall*)(void*, uint32_t);
        using FnOgreManualObjectVertex3 = void(__thiscall*)(void*, float, float, float);
        using FnOgreManualObjectTexture2 = void(__thiscall*)(void*, float, float);
        using FnOgreManualObjectIndex = void(__thiscall*)(void*, uint32_t);
        using FnOgreManualObjectEnd = void*(__thiscall*)(void*);
        using FnOgreManualObjectUpdateRenderQueue = void(__thiscall*)(void*, void*);
        using FnOgreMovableSetCastShadows = void(__thiscall*)(void*, bool);
        // Diagnostic-only. Ogre grows ManualObject::mAABB monotonically across
        // beginUpdate() cycles (it is reset only by clear()), so the batch's
        // aggregate bounds are read back rather than assumed.
        using FnOgreManualObjectGetBoundingBox = const void*(__thiscall*)(void*);
        using FnOgreManualObjectGetBoundingRadius = float(__thiscall*)(void*);

        // Cached GetProcAddress on OgreMain.dll; one warning per missing name.
        // The cache is keyed by the name's address first, so pass a string
        // literal (or other storage that never changes), never a buffer.
        void* ResolveOgreProcRaw(const char* name);
        template<typename T>
        T ResolveOgreProc(const char* name)
        {
            return reinterpret_cast<T>(ResolveOgreProcRaw(name));
        }
        bool TryGetOgreModuleRange(uintptr_t& outBase, uintptr_t& outEnd);
        bool IsLiveOgreLight(const void* light);
        void* GetOgreSceneManagerRuntime();
        const char* TryGetRttiClassName(const void* object, char* buffer, size_t bufferSize);

        // --- Settings --------------------------------------------------------
        inline constexpr char kUserConfigSinglePlayerSection[] = "SinglePlayer";
        inline constexpr char kUserConfigDisplaySection[] = "Display";
        inline constexpr char kUserConfigNetworkSection[] = "Network";
        uint16_t ReadLocalPlayerNetIdValue();
        bool TryGetEnvFloat(const char* name, float& outValue);
        std::string ToLowerAscii(std::string value);
        bool TryReadSteam64Value(uint64_t& outValue);

        // --- Shared helpers and engine state (the *_helpers.cpp files, bzr_hooks.cpp) --
        uintptr_t GetMainModuleBase();
        bool IsExuModuleLoaded();
        // VirtualProtect + memcpy + flush; false if the page cannot be made writable.
        bool WritePatchBytes(uintptr_t address, const uint8_t* bytes, size_t len);
        // Target of the E8 call at callInstr; 0 when it is not an E8.
        uint32_t ResolveRel32Target(uint8_t* callInstr);
        // True once the SetRunning mission seam is hooked; its enter/exit
        // callbacks then drive the per-world baseline resets.
        extern bool g_MissionSeamInstalled;
        inline constexpr size_t kGameObjectArenaSlotCapacity = 4096;
        inline constexpr size_t kGameObjectVelocityOffset = 0x12C; // world velocity vec3
        // Confirmed on the shipped image: Ordnance::Init stores its owner obj76
        // argument ([ebp+0xC]) here at 0x00585292, and zeroes the paired handle
        // at +0xDC (0x005852A4) when that argument is null.
        inline constexpr size_t kOrdnanceOwnerObjOffset = 0xD8;
        static_assert(kOrdnanceOwnerObjOffset == ObjectLayout::kOrdnanceOwnerObj,
                      "ordnance owner obj76 disagrees with bzr_object_layout.h");
        bool IsSinglePlayerSession();
        // Right edge (screen px) of the frame behind the top-left command menu;
        // false in the alternate menu layout or before the menu is laid out.
        bool GetCommandMenuFrameRight(int viewportWidth, int& outRight);
        bool TryGetGameObjectFieldBase(void* objectPtr, uint8_t*& outBase);
        bool TryGetGameObjectFromObj76(void* obj76, void*& outGameObject);
        bool IsNeutralTeamObject(void* objectPtr);
        // Directory of the game executable; legacy per-mod cfg files live there.
        std::filesystem::path GetConfigModuleDirectory();
        char* TrimAsciiInPlace(char* text);
        // Resolved by ResolveBzrHooks from patches.json ("PlayGlobalSound").
        extern FnPlayGlobalSound g_BzrFn_PlayGlobalSound;

        // --- Headlights (headlights.cpp) -------------------------------------
        inline constexpr size_t kHeadlightObjectSlotCount = 4096;
        static_assert(kGameObjectArenaSlotCapacity == kHeadlightObjectSlotCount,
                      "arena capacity forward constant out of sync");
        inline constexpr size_t kHeadlightObjectSlotSize = 0x400;
        // Redux's verified handle mapping (mirrors EXU GameObject::GetObj):
        // object = arena + (handle >> 20) * 0x400, the arena being
        // EngineGlobals::GameObjectArena (0x0260DB20 on GOG).
        struct HeadlightOgreApi
        {
            FnOgreGetLightColour getDiffuse = nullptr;
            FnOgreSetLightColour setDiffuse = nullptr;
            FnOgreGetLightColour getSpecular = nullptr;
            FnOgreSetLightColour setSpecular = nullptr;
            FnOgreGetLightRadian getInnerAngle = nullptr;
            FnOgreGetLightRadian getOuterAngle = nullptr;
            FnOgreGetLightFloat getFalloff = nullptr;
            FnOgreSetSpotlightRange setRange = nullptr;
            FnOgreGetLightVisible getVisible = nullptr;
            FnOgreSetVisible setVisible = nullptr;
            // Attenuation half of the light. Stock BZR sets this once at
            // headlight creation (0x0067F599: setAttenuation(600, 1, 0.007,
            // 0.0002)) and never revisits it, so the shim owns any change.
            FnOgreSetAttenuation setAttenuation = nullptr;
            FnOgreGetLightFloat getAttenuationRange = nullptr;
            FnOgreGetLightFloat getAttenuationConstant = nullptr;
            FnOgreGetLightFloat getAttenuationLinear = nullptr;
            FnOgreGetLightFloat getAttenuationQuadratic = nullptr;
            FnOgreGetLightFloat getPowerScale = nullptr;
            FnOgreGetLightType getType = nullptr;
            FnOgreGetLightDerivedPosition getDerivedPosition = nullptr;
            FnOgreGetLightVector3 getDerivedDirection = nullptr;
            FnOgreGetCastShadows getCastShadows = nullptr;
        };
        HeadlightOgreApi& GetHeadlightOgreApi();
        void HueToHeadlightRgb(float hue, float& r, float& g, float& b);
        bool IsLiveHeadlightObjectSlot(void* gameObject);
        void* TryGetHeadlightPlayerObject();
        void InitializeHeadlightConfig();
        void RefreshHeadlightState();
        void RevertHeadlightsToBaseline();
        void ReapplyHeadlightConfigFromUserConfig();
        // The headlight baselines are stamped with a world generation that the
        // SetRunning mission seam advances, so baseline invalidation never has
        // to infer a world change from allocator behavior.
        void HeadlightNotifyMissionRunStateChanged(bool enteringSimulation);
        void InstallEmissionLightFixIfPossible();
        void VerifyExpectedOgreExportsIfPossible();

        // --- Weapon convergence and smart reticle (weapon_convergence_hooks.cpp) ---
        inline constexpr size_t kGameObjectDistributedObjectOffset = 0x18;
        inline constexpr size_t kGameObjectObjOffset = 0xF4;
        inline constexpr size_t kObj76TransformOffset = 0x20;
        struct SmartReticleRangeSite
        {
            uintptr_t instructionAddr;
            uint8_t opcode[4];
            uint8_t opcodeLen;
        };
        inline constexpr float kSmartReticleRangeStock = 200.0f;
        inline constexpr size_t kGameObjectGetTeamVtableOffset = 0x4;
        // Identifies a raw arena entry as a live GameObject WITHOUT calling
        // anything through its vtable.
        //
        // The arena hands back entries that are not GameObjects at all --
        // including objects whose vtable is an abstract base table. One such
        // table is 0x00878E94, whose slots 0, 1 and 3 all point at 0x0083E98E,
        // the import thunk for msvcr120!_purecall. Calling slot 1 there reaches
        // _purecall -> abort -> __fastfail(7), which raises 0xC0000409 with
        // subcode 7. __fastfail bypasses SEH entirely, so the __try below (and
        // any other handler) cannot contain it: the process dies immediately.
        // That is the crash captured in battlezone98redux.exe.23280.dmp.
        //
        // So the vtable is used only as a type tag -- compared, never invoked.
        // Slot 1 of every GameObject-family vtable in .rdata is the same
        // GameObject::GetTeam (the GameObjectGetTeam row), which makes an
        // exact pointer compare a positive identification rather than a
        // heuristic, and rejects abstract/_purecall tables and foreign objects
        // alike. Rebased to the live image; 0 when the row is not bound, which
        // no vtable slot equals, so every check fails closed.
        uintptr_t ExpectedGameObjectGetTeamAddr();
        // The main image's import address table slot for dllName!importName,
        // found through the import name table so it follows the build. 0 when
        // the image does not import it by name.
        uintptr_t FindMainImageImportSlot(const char* dllName, const char* importName);
        inline constexpr uintptr_t kGogPreferredImageBase = 0x00400000;
        bool IsLikelyGameObjectEntry(void* objectPtr);
        bool WritePointerValue(uintptr_t address, void* value);
        extern bool g_PlayerReticleShotConvergenceBaselineEnabled;
        extern bool g_PlayerReticleShotConvergenceEnabled;
        extern bool g_ShotConvergenceBaselineEnabled;
        extern bool g_ShotConvergenceEnabled;
        extern float g_SmartReticleRange;
        extern float g_SmartReticleRangeBaseline;
        extern bool g_SmartReticleRangeOwnedByBridge;
        void RefreshShotConvergencePatchState();
        float ClampSmartReticleRange(float range);
        void RefreshSmartReticleRangeState();
        void RevertShotConvergenceToBaseline();
        void RevertSmartReticleRangeToBaseline();

        // --- HUD sprite rect table (hud_sprite_rects.cpp) ----------------------
        struct HudSpriteRectRecord
        {
            int16_t x = 0;
            int16_t y = 0;
            int16_t w = 0;
            int16_t h = 0;
            float u0 = 0.0f;
            float v0 = 0.0f;
            float u1 = 0.0f;
            float v1 = 0.0f;
            uint32_t flags18 = 0;
            // Not this sprite's: rows are 0x24 apart from 0x025F8F38 and this
            // record starts at row+8, so these are the NEXT row's material
            // pointer and its SharedPtr info pointer. Read only; never write.
            uint32_t nextRowMaterial = 0;
            uint32_t nextRowUseCount = 0;
        };
        extern std::vector<uintptr_t> g_HudSpriteCachedPanelAddresses;
        extern bool g_HudSpriteFallbackDiscoveryAttempted;
        extern ULONGLONG g_HudSpriteFallbackDiscoveryBackoffMs;
        extern ULONGLONG g_HudSpriteFallbackDiscoveryLastTick;
        extern std::unordered_set<uintptr_t> g_HudSpriteHiddenAddresses;
        extern std::unordered_map<int, HudSpriteRectRecord> g_HudSpriteHiddenEntries;
        extern std::unordered_map<int, HudSpriteRectRecord> g_HudSpriteOriginalEntries;
        extern std::unordered_map<uintptr_t, HudSpriteRectRecord> g_HudSpriteOriginalEntriesByAddress;
        extern HudSpriteRectRecord* g_HudSpriteRectTableBase;
        extern bool g_HudSpriteRectTableDiscoveryAttempted;
        extern ULONGLONG g_HudSpriteRectTableDiscoveryBackoffMs;
        extern ULONGLONG g_HudSpriteRectTableDiscoveryLastTick;
        extern bool g_ScrapPilotHudPanelOverrideActive;
        extern bool g_ScrapPilotHudPanelOverrideVisible;
        bool TryGetHudSpriteCurrentRecord(int spriteId, HudSpriteRectRecord& outRecord);

        // --- Scrap/pilot HUD legacy layout (scrap_pilot_hud.cpp) ---------------
        inline constexpr size_t kScrapPilotHudPointCount = 6;
        inline constexpr size_t kScrapPilotHudValueCount = kScrapPilotHudPointCount * 2;
        // BZ 1.5's plates, taken from the shipped 1.5 asset: spritea.stb in
        // bzone152.zfs places scrap_panel at (0,94) 58x34 and pilot_panel at
        // (70,102) 58x26 inside scrncut.map. Every pixel in both regions is one
        // of exactly two ARGB4444 values -- 0xF000 opaque black or 0x0000
        // transparent -- so the art carries no texture detail at all and these
        // run tables reproduce the silhouettes pixel for pixel (1534 and 1299
        // solid pixels respectively).
        struct ScrapPilotHudPlateRun
        {
            uint8_t y0;
            uint8_t y1;
            uint8_t x0;
            uint8_t x1;
        };
        struct ScrapPilotHudPlate
        {
            const ScrapPilotHudPlateRun* runs;
            size_t runCount;
        };
        extern ULONGLONG g_ScrapPilotHudLastRefreshTick;
        extern bool g_ScrapPilotHudLegacyLayoutEnabled;
        extern bool g_LegacyMissionTimerEnabled;
        extern bool g_LegacyHudEnabled;
        void RefreshScrapPilotHudLayout();
        void RefreshLegacyHud();
        // True while the Legacy 1.5 HUD draws (option on and its art loaded).
        bool LegacyHudActive();
        void ReloadScrapPilotHudColors();
        void RevertScrapPilotHudToBaseline();

        // --- Career statistics and PKTRACE (career_stats.cpp) ------------------
        inline constexpr int kQueuedLoadNameBufferLen = 16;
        // The QueuedLoadPathBuffer / QueuedLoadNameBuffer rows; 0 when not
        // bound. Career stats and the multiplayer flags bind these and
        // NetPlayerByTeam into their own row sets instead.
        uintptr_t QueuedLoadPathBufferAddr();
        uintptr_t QueuedLoadNameBufferAddr();
        struct CareerPendingVictim
        {
            bool inUse = false;
            int victimHandle = 0;
            int damagerHandle = 0;
            // Sampled at damage time and sticky thereafter. See the note on
            // SimKill in BZROpenShim.h: GetPlayerHandle moves the instant the
            // player's craft dies, so this cannot be re-derived at kill time.
            bool victimWasLocalPlayer = false;
            bool damagerWasLocalPlayer = false;
            uint64_t firstSeenMs = 0;
            uint64_t lastDamageMs = 0;
            // Research extension for player-kill correlation: retain teams,
            // and enough attacker history to tell a clean last-hit from a
            // genuine multi-attacker window.
            int victimTeam = 0;
            int damagerTeam = 0;
            uint32_t damageSequence = 0;
            // There is one slot per victim, so a second attacker overwrites
            // the first. Count the changeovers instead of trying to recover
            // them from the table afterwards, which cannot work.
            int distinctDamagers = 0;
            uint64_t lastDistinctDamagerMs = 0;
            // CareerKillClass::Category as an int (kills-by-type record),
            // resolved on the drain while the victim is still alive. 9 = Other.
            int killClass = 9;
            // Set when a multiplayer death claimed killClass; it is not parked again.
            bool classSpent = false;
        };
        int GetGameObjectActualTeam(void* objectPtr);
        bool SatelliteWorldIsLive();
        bool TryGetGameObjectHandleValue(void* objectPtr, int& outHandle);
        extern ULONGLONG g_CareerStatsMpHookFirstAttemptTick;
        extern bool g_CareerStatsMpHookInstallAttempted;
        extern bool g_CareerStatsMpHookInstalled;
        extern ULONGLONG g_CareerStatsMpHookLastAttemptTick;
        extern bool g_CareerStatsMpHookMismatchLogged;
        extern bool g_DistributedRecordDeathIntHookInstalled;
        extern volatile long g_PlayerKillTraceBudget;
        extern InlineDetour32 g_RecordDeathDetour;
        extern bool g_TracePlayerKills;
        extern bool g_TraceKillCredit;
        extern volatile long g_KillCreditTraceBudget;
        void InstallKillCreditTraceHooksIfPossible();
        extern char g_LastKnownQueuedMissionName[kQueuedLoadNameBufferLen + 1];
        void RememberQueuedMissionName(const char* name);
        void StartCareerStatsMpSessionWorker();
        void ClearCareerPendingVictims();
        void PublishDamageForCareerStatsFromProbe(void* victim, void* damage);
        bool ShouldTracePlayerKills();
        void TickCareerPendingVictims();
        void InstallDistributedRecordDeathIntHookIfPossible();
        void InitializeCareerStatsConfig();
        void RevertCareerStatsToBaseline();
        bool IsCareerStatsTrackingEnabled();
        void TickCareerSessionState();
        void InstallCareerStatsMpHookIfPossible();

        // --- Satellite visibility fix (satellite_visibility.cpp) ---------------
        inline constexpr size_t kGameObjectClassOffset = 0xF8;
        inline constexpr size_t kObjectClassTypeOffset = 0x1C;
        // Live GOG 2.2.301 View_Record. The previous value 0x004FD770 (VA
        // 0x008FD770) has *zero* cross-references anywhere in .text -- the
        // satellite gate below was reading unreferenced memory, so every
        // [SATVIS] sample taken before 2026-08-17 is void. The real record is
        // written by the satellite view setter (0x0061BD20) at 0x0061BE27:
        //   mov [0x008EAAD4], 0            ; previous view
        //   mov [0x008EAAD8], 3            ; Current_View = OVER_VIEW
        //   mov [0x008EACB8], ecx          ; overview object
        //   mov [0x008EAAD0], 0x0061BC90   ; Update_Camera = Set_Satellite_View
        // Base 0x008EAAD0 + kPresetViewCurrentViewOffset (0x8) lands on
        // 0x008EAAD8, which matches the independently derived
        // kGogViewModeAddr used by the target-camera fix.
        // The ViewRecord row; 0 when it is not bound.
        uintptr_t ViewRecordAddr();
        inline constexpr bool kHopOutAttackAlertFixEnabledDefault = false;
        // SelectionDisplay::Render carries the complete Redux GameObject pointer,
        // while the inherited GameObject interface (whose slot +4 is GetTeam)
        // begins at +0x18. Calling slot +4 from the complete-object vtable was
        // the crash-prone behavior in the original NEUTRAL_ONLY experiment.
        inline constexpr size_t kGameObjectInterfaceOffset = 0x18;
        // CORRECTED 2026-08-17. 0x00462450 is NOT GetPerceivedTeam -- it is
        // GameObject::GetTeam, and it returns the *actual* team. It occupies
        // slot 1 of the interface vtable in all twelve GameObject-family
        // vtables in .rdata, beside GetClass/SetTeam/GetPosition. The
        // non-virtual GetPerceivedTeam is 0x004625B0, it reads
        // [complete+0x180], and it appears in no vtable at all.
        //
        // Because 0x00462450 runs on the interface subobject (complete+0x18),
        // its [this+0x15C] resolves to complete+0x174 -- the actual team, a
        // different field 0xC below perceivedTeam. Reading that operand as if
        // it were perceivedTeam is what produced the bogus "save base is
        // complete-0xC" rule that shifted every visibility offset below.
        //
        // The save walker's base register IS the complete object. Two
        // independent confirmations:
        //   * SetPerceivedTeam (0x004DB4F0) writes [this+0x180] and is called
        //     with the complete pointer from Craft::AbandonPilot (0x004ADF20)
        //     and SetDamageFlags (0x004DC29C).
        //   * WeaponMine::Simulate reads the mine position at complete+0x108 /
        //     +0x10C / +0x110, and the walker records "pos" size=12 at +0x108.
        inline constexpr size_t kGameObjectActualTeamOffset = 0x174;
        inline constexpr size_t kGameObjectPerceivedTeamOffset = 0x180;
        inline constexpr int kGameTeamMin = 0;
        inline constexpr int kGameTeamMax = 15;
        inline constexpr size_t kGameObjectIlluminationOffset = 0xE8;
        inline constexpr size_t kGameObjectIsObjectiveOffset = 0x189;
        inline constexpr size_t kGameObjectIsVisibleOffset = 0x18C;
        inline constexpr size_t kGameObjectSeenOffset = 0x190;
        // CORRECTED 2026-09-19, and no longer advisory. This was 0x214, which
        // is where BZ 1.5 keeps targetHandle -- the Redux shift was never
        // applied. In Redux 0x214 is maxAmmo, stored XOR-obfuscated with
        // 0x33333333 (GameObject::GetMaxAmmo 0x0046D060 reads [this+0x214] and
        // unscrambles it), so the [SATVIS] `target` column has been printing a
        // scrambled ammo count for its whole life. Every value it recorded
        // before this commit should be discarded rather than reinterpreted.
        //
        // The real field comes from the engine's own accessor pair, the same
        // way the owner handle below it does:
        //   GameObject::SetTarget 0x0049F450 -- 0x0049F479 `mov [eax+0x21C],ecx`
        //   GameObject::GetTarget 0x00462610 -- 0x0046261A `mov ecx,[eax+0x21C]`
        //                                       then GetObj 0x004DA060
        // reached from the Lua bindings at .rdata 0x0087C4CC "SetTarget" /
        // 0x0087C4D8 "GetTarget" (table slots 0x00871D18 / 0x00871D20, the two
        // immediately above SetOwner).
        //
        // Complete-object relative and non-virtual, so it shares a base with
        // the fields above: the call site at 0x005AA94E does `sub ecx,0x18`
        // before calling GetTarget and re-adds 0x18 to the result, and neither
        // accessor appears anywhere in .rdata.
        //
        // BZ 1.5's PDB struct corroborates the ordering: targetHandle 0x214,
        // hitch 0x218, ownerHandle 0x21C -- the same three fields adjacent in
        // the same order, uniformly +0x8 here.
        inline constexpr size_t kGameObjectTargetHandleOffset = 0x21C;
        inline constexpr long kCameraTypeOverView = 3;
        // Some render-queue helpers are inlined or unexported from the shipped
        // OgreMain.dll; resolve those by raw image offset from the module base.
        // The offsets are only meaningful in the OgreMain both storefronts
        // ship, so anything else (a patch that updates OgreMain) gets nullptr.
        bool IsKnownOgreMainBuild(HMODULE ogreMain);
        template<typename T>
        T ResolveOgreProcByOffset(uintptr_t offset)
        {
            if (!offset)
                return nullptr;

            static HMODULE ogreMain = nullptr;
            if (!ogreMain)
                ogreMain = GetModuleHandleA("OgreMain.dll");
            if (!ogreMain || !IsKnownOgreMainBuild(ogreMain))
                return nullptr;

            return reinterpret_cast<T>(reinterpret_cast<uint8_t*>(ogreMain) + offset);
        }
        inline constexpr long kSatVisValidateBudgetDefault = 240;
        inline constexpr DWORD kSatVisValidateIntervalMs = 1000;
        size_t CollectLiveGameObjectsFromArena(void** outObjects, size_t capacity);
        bool LooksLikeOgreObject(const void* candidate);
        extern DWORD g_SatelliteVisibilityLastTick;
        extern volatile long g_SatelliteVisibilityLogBudget;
        extern DWORD g_SatelliteVisibilityLogIntervalMs;
        extern uint32_t g_SatelliteVisibilityObjectLimit;
        extern bool g_TraceSatelliteVisibility;
        bool IsSatelliteOverviewActive();
        // test_satellite_view.cpp: OPENSHIM_TEST_SATELLITE_VIEW=1 enters
        // satellite view without input for background live tests.
        void TickTestSatelliteView();
        void InitializeHopOutAttackAlertConfig();
        void RefreshSatelliteVisibilityFixState();
        void InitializeSatelliteVisibilityFixConfig(bool resetTracking);
        extern bool g_SatVisTestPreHideEnabled;
        extern int g_SatVisTestPreHideTeam;
        extern std::unordered_set<void*> g_SatVisTestPreHidden;
        extern bool g_SatVisValidateEnabled;
        extern volatile long g_SatVisValidateBudget;
        extern DWORD g_SatVisValidateLastTick;
        void MaybeSuppressStaleHopOutAttackAlert();
        void ResetHopOutAttackAlertTracking();
        void MaybeLogSatelliteVisibilitySample();
        void SyncSatelliteVisibility();
        void LogSatelliteVisibilityValidationSample();

        // --- Ogre dedupe crash fixes (ogre_dedupe_crash_fixes.cpp) -------------
        void InstallParticleTemplateDedupeHookIfPossible();
        void InstallUiManualObjectDedupeHookIfPossible();

        // --- Raw mouse input (raw_mouse_input.cpp) -----------------------------
        // Bound by RawMouseInputSignaturesMatch(); 0 until then.
        extern uintptr_t g_RawMouseInputEnabledAddr;
        extern uintptr_t g_RawMouseInputProcessAddr;
        extern bool g_RawMouseInputSignaturesMatch;
        extern bool g_RawMouseInputProcessHookInstalled;
        extern long g_RawMouseInputTraceBudget;
        bool ShouldTraceRawMouseInput();
        bool RawMouseInputSignaturesMatch();
        void InstallRawMouseInputProcessHookIfPossible();
        bool ResolveRawMouseInputPreference(const char*& outSource);

        // --- Background run test toggle (background_run.cpp) -------------------
        void InstallBackgroundRunIfRequested();

        // --- Shadow far distance correction (shadow_far_distance_hook.cpp) -----

        // --- Engine flames (engine_flames.cpp) ---------------------------------
        inline constexpr size_t kEngineFlameObjectSize = 0x1250;
        // GameObject -> ODF name chain, verified on the live GOG exe from GetOdf
        // (0x004FFFD0): the class accessor is a virtual on the sub-object at
        // GameObject+0x18 (vtable[0] returns GameObjectClass*), and the ODF name
        // is an INLINE char[8] buffer at GameObjectClass+0x30 (read by address,
        // not a pointer). The unit's faction is the first character of that name
        // (a=NSDF, s=CCA, c=CRA, b=Black Dog). Note: the char* at class+0x18 that
        // GetClassLabel returns is the gameplay category ("wingman", "tank"...),
        // which has no faction prefix -- do not use it here.
        inline constexpr size_t kGameObjectClassSubObjOffset = 0x18;
        inline constexpr size_t kGameObjectClassOdfNameMax = 8;
        // Faction jet flames (openshim.ini [Display] JetFlames). A global cosmetic
        // preference: when on, a unit's engine flame is tinted by its faction
        // (first char of the ODF label) for any team an EXU script has NOT already
        // colored. Purely visual/local, so it applies everywhere including MP.
        inline constexpr bool kJetFlamesEnabledDefault = false;
        // "Faction-Specific VFX" (openshim.ini [Display] FactionVfx): one key
        // for faction engine flames and faction construction/portal blobs.
        // Absent, it falls back to the legacy JetFlames / FactionConstructionBlobs
        // keys (on if either is on). Merge rules: include/faction_vfx_setting.h.
        inline bool ReadFactionVfxEnabled()
        {
            const auto read = [](const char* key) {
                FactionVfx::Tri t;
                t.present = TryGetUserConfigBool("Display", key, t.value);
                return t;
            };
            return FactionVfx::Resolve(read("FactionVfx"), read("JetFlames"),
                                       read("FactionConstructionBlobs"));
        }
        void TickChunkProxyDebug(
            void* currentCamera = nullptr,
            bool allowManualSubmit = true);
        bool TryGetGameObjectWorldPosition(void* gameObject, float (&outPosition)[3]);
        bool TryGetGameObjectWorldPose(void* gameObject,
                                       float (&outPosition)[3],
                                       float (&outForward)[3]);
        extern int g_EngineFlamePrimaryBlackDogTexture;
        extern int g_EngineFlamePrimaryBlueTexture;
        extern int g_EngineFlamePrimaryGreenTexture;
        extern void* g_EngineFlamePrimaryManager;
        extern int g_EngineFlamePrimaryOrangeTexture;
        extern int g_EngineFlamePrimaryRedTexture;
        extern void* g_EngineFlameSecondaryManager;
        extern bool g_EngineFlameVariantsInitAttempted;
        extern bool g_EngineFlameSecondaryVariantsCloned;
        extern bool g_EngineFlameVariantsInitialized;
        extern bool g_EngineFlameVtableHooksInstalled;
        extern bool g_JetFlamesConfigInitialized;
        extern bool g_LoggedEngineFlameTargetFailure;
        extern bool g_LoggedEngineFlameVtableHook;
        void ResolveEngineFlameRuntimeTargets();
        bool TryGetCraftOdfName(void* craftPtr, char* out, size_t outSize);
        // classLabel ("wingman", "person", ...) from class+0x18; see above.
        bool TryGetCraftClassLabel(void* craftPtr, char* out, size_t outSize);
        void InitializeJetFlamesConfig();
        void ResetEngineFlameOdfColors();
        // Re-resolve the flame sprite handles for the new mission's sheets.
        void ResetEngineFlameTextureVariants();
        // Re-arm the once-per-ODF [FLAME-CHECK] assertion for a new mission.
        void ResetEngineFlameRouteChecks();

        // --- AI and unit fixes (ai_unit_fixes.cpp) -----------------------------
        inline constexpr size_t kPersonCarrierOffset = 0x1A0;      // PDB 0x198
        extern bool g_AiMultiProducerMakersEnabled;
        extern bool g_AiMultiProducerMakersActive;
        // Recompute the MP-gated flag from the live net id and return it.
        bool RefreshAiMultiProducerMakersState();
        extern bool g_AipResolveTraceEnabled;
        extern bool g_AllowNeutralAttackOrders;

        // --- AI weapon-mask selection (ai_weapon_mask.cpp) ---------------------
        // Makes artillery / lay-mines AI honour weaponMask, firing every
        // fitted hardpoint the mask names as one synchronized volley.
        //
        // These are enhancements, not restorations -- BZ 1.5 ignores the mask
        // on both paths exactly as stock Redux does -- and under the volley
        // policy they are not no-ops even for content that authors no mask:
        // the stock default 11111 means "every fitted hardpoint", so a stock
        // howitzer with four mortar hardpoints fires four rounds instead of
        // one. Both therefore default OFF, and both are gated to single
        // player because they change simulation outcomes.
        //
        // Split per craft type so the artillery volley can be enabled without
        // the lay-mines one and vice versa.
        inline constexpr bool kAiWeaponMaskArtilleryEnabledDefault = false;
        inline constexpr bool kAiWeaponMaskMinelayerEnabledDefault = false;
        extern bool g_AiWeaponMaskArtilleryEnabled;
        extern bool g_AiWeaponMaskMinelayerEnabled;
        extern bool g_HowitzerVolleyEnabled;
        extern bool g_WeaponMaskCarrierBiasEnabled;
        void RefreshAiWeaponMaskArtilleryState();
        void RevertAiWeaponMaskArtilleryToBaseline();
        void RefreshAiWeaponMaskMinelayerState();
        void RevertAiWeaponMaskMinelayerToBaseline();

        inline constexpr bool kHowitzerVolleyEnabledDefault = false;
        inline constexpr bool kWeaponMaskCarrierBiasEnabledDefault = false;

        // --- Multiplayer moderation (moderation.cpp) ---------------------------
        using BanRecord = StableIdList::Record;
        void SyncNicknameEntriesFromAuthoritativeValue(const char* value);
        extern std::vector<BanRecord> g_BanRecords;
        std::filesystem::path GetBansConfigPath();
        void EnsureBansConfigLoaded();
        bool AddBanConfigEntry(const char* stableId, const BzrString* name, const char* source);
        bool RemoveBanConfigEntry(const char* stableId, const char* source);
        std::vector<BanRecord> GetBanRecordsSnapshot();
        void KickBannedPlayers(const char* source, uint32_t lobby, uint32_t member, int changes);

        // --- Multiplayer lobby UI (lobby_ui.cpp) -------------------------------
        inline constexpr int kFlagPreviewWidth = 64;
        inline constexpr int kFlagPreviewHeight = 32;
        // 1.5 put the flag in a titled panel. Redux has no resizable frame
        // widget to borrow: its lobby panels ("Rooms", "Games", "Chat") are
        // whole pre-rendered panels packed into ui/Multiplayer/multipe_center.png
        // and multipc_center.png, sized for the slots they occupy. So the panel
        // is drawn into the generated PNG instead, matching that art's own edge
        // profile -- sampled off multipe_center.png at 1440x1080, which is the
        // canvas the widget is placed on, so these are 1:1 screen pixels:
        //   border   3px (0,42,0) | 2px (0,127,0) | 2px (0,84,0) | 2px (0,42,0)
        //   header   fill (0,42,0), then 4px (0,127,0) | 3px (0,84,0) | 2px dark
        //   field    1.5-style red with the one-bit emblem rendered black
        inline constexpr int kFlagPanelBorder = 9;
        inline constexpr int kFlagPanelHeaderHeight = 49;
        // Leave a real gutter before the stock W/M buttons. The old 240px plate
        // ended only a few pixels before their hit rectangles and its bright
        // border visibly covered their left edge.
        inline constexpr int kFlagPanelWidth = 224;
        inline constexpr int kFlagPreviewFieldScale = 3;
        inline constexpr uint32_t kLegacyFlagDataSlot = 0x0Du;
        inline constexpr int kLegacyFlagWidth = 64;
        inline constexpr int kLegacyFlagHeight = 32;
        inline constexpr size_t kLegacyFlagPayloadBytes = 0x100;
        inline constexpr size_t kLegacyFlagRowBytes = 8;
        struct FlagCatalogEntry
        {
            std::string fileName;
            std::string displayName;
            std::filesystem::path sourcePath;
        };
        void AppendUniquePath(std::vector<std::filesystem::path>& paths, const std::filesystem::path& candidate);
        std::vector<std::filesystem::path> GetCampaignContentRootCandidates(
            const std::filesystem::path& gameDir);
        bool RedirectCallTarget(uintptr_t callAddress,
                                       uintptr_t originalTarget,
                                       uintptr_t desiredTarget);
        bool ShouldEnableMultiplayerFlagUi();
        extern void* g_ActiveNicknameEntry;
        extern void* g_ActiveNicknameParent;
        extern bool g_FlagApplyPending;
        extern bool g_FlagPayloadReady;
        extern bool g_LobbyNicknameInputHookInstalled;
        extern void* g_NicknameEnterDispatchEntry;
        extern void* g_PendingNicknameConfirmationEntry;
        extern BzrNetNicknameResult g_PendingNicknameConfirmationResult;
        extern bool g_ReplaceNicknameOnNextInput;
        std::filesystem::path GetGeneratedFlagsDirectoryPath();
        // High-resolution flags: the network payload stays the legacy 64x32
        // mask. A client that has the same larger-than-64x32 source image in
        // its flags folder (matched by the hash of the mask it converts to)
        // renders that source as a 2:1 power-of-two coverage texture instead.
        inline constexpr int kHighResFlagMaxWidth = 512;
        uint64_t HashMultiplayerFlagPayload(const uint8_t* data, size_t size);
        // Coverage is top-down rows of width*height bytes (0 = transparent).
        bool TryBuildHighResFlagCoverageForPayloadHash(
            uint64_t payloadHash,
            std::vector<uint8_t>& outCoverage,
            int& outWidth,
            int& outHeight);
        bool TryGetLocalPlayerForFlags(void*& outPlayer);
        bool TryApplySelectedFlagThroughEngine(const char* source);
        bool TryApplyCachedFlagPayload(const char* source);
        void InstallBzrNetRouteObserverIfPossible();
        void InstallCommunityKeyAuthHookIfPossible();
        bool CommunityKeyAuthHookReady();
        void InstallStockLogThrottleIfPossible();
        // Lua save-dump lines the stock log throttle skipped since the last
        // call (OpenShim autosave/QuickSave only).
        long TakeQuietedLuaSaveLogLines();
        void InstallAttackTaskLazyNearestIfRequested();
        void AttackTaskLazyNearestRenderFrameTick();
        void InstallMapFilterExtrasIfEnabled();
        // Hands a character to the Create Game map search box while it is
        // being edited; false leaves it to the caller. mp_map_filter_extras.cpp.
        bool TryRouteMapSearchChar(uint8_t character, FnUiTextEntryAppendChar original, uint8_t& result);
        // Ctrl+letter quick jump in the Create Game map list: true (result 1)
        // when the character was a jump and must not reach the chat entry.
        bool TryRouteMapListLetterJump(uint8_t character, uint8_t& result);
        bool SelectCreateScreenMapByFile(const char* mapFile, char* selected, size_t selectedSize);
        bool IsWidgetLiveChildOfParent(void* parent, void* widget);
        const char* EnsureInvalidThumbnailTextureName();
        // Re-encodes `source` as the PNG `textureName` in OpenShim's registered UI
        // image folder, so SetTextureOff can show an image no mounted content
        // holds. False when it cannot be decoded or written. lobby_ui.cpp.
        bool WriteUiImageCopy(const std::filesystem::path& source, const std::string& textureName);
        void ShowNicknameApplyConfirmation(void* entry, BzrNetNicknameResult result);

        // --- Vehicle list mod fix (vehicle_list_mod_fix.cpp) -------------------
        struct VehicleAssetExceptionCacheEntry
        {
            char assetName[64];
            DWORD suppressUntil;
            DWORD lastSkipLogTick;
        };

        // --- Producer build menu (producer_build_menu.cpp) ---------------------
        inline constexpr size_t kProducerBuildMenuTokenLen = 8;
        struct ProducerBuildMenuEntry
        {
            bool hasValue = false;
            char token[kProducerBuildMenuTokenLen + 1] = {};
            int64_t packedToken = 0;
        };
        struct ProducerBuildMenuConfig
        {
            bool initialized = false;
            bool enabled = false;
            ProducerBuildMenuEntry recycler = {};
            ProducerBuildMenuEntry factory = {};
            ProducerBuildMenuEntry constructionRig = {};
            std::unordered_map<std::string, ProducerBuildMenuEntry> odfOverrides = {};
            std::unordered_map<std::string, ProducerBuildMenuEntry> odfFileEntries = {};
        };
        std::vector<std::filesystem::path> GetProducerOdfDirectoryCandidates();
        bool TryGetObjectOdfToken(void* objectPtr, char (&outToken)[kProducerBuildMenuTokenLen + 1]);
        extern ProducerBuildMenuConfig g_ProducerBuildMenuConfig;
        ProducerBuildMenuEntry NormalizeProducerBuildMenuToken(const char* value);
        // Drops every menu tree, cursor and stub mapping; the stub blocks
        // themselves are kept, since a stale mode value may still name one.
        void ResetProducerBuildMenuRuntime();

        // --- AutoSave load button and restart mission (autosave_restart.cpp) ---
        void ForgetAllChunkProxySceneResources(const wchar_t* reason);
        // destroyAllEntities is about to run: destroy the chunk batch and slot proxies.
        void DestroyChunkProxySceneObjects(void* sceneManager, const wchar_t* reason);
        // Destroys chunk mesh proxy pairs whose slot was released (#1657). Call
        // only where scene objects may be destroyed, never inside a traversal.
        void DestroyRetiredChunkMeshProxyObjects();

        // --- MPAUTH diagnostic (diag_mpauth_trace.cpp) -------------------------
        inline constexpr size_t kOrdnanceObjOffset = 0x14;
        // Budgets for MPAUTH traces (opt-in).
        inline constexpr long kMpauthDwTraceBudgetDefault = 256;
        inline constexpr long kMpauthSplTraceBudgetDefault = 256;
        inline constexpr size_t kObjStateFlagsOffset = 0x14;
        const char* BoolText(bool value);
        bool TryGetEnvLong(const char* name, long& outValue);
        extern bool g_MpauthEnabled;
        extern bool g_MpauthHooksInstalled;
        extern thread_local bool g_MpauthInOrdnanceReceive;
        extern volatile long g_MpauthInstallRetryBudget;
        extern std::unordered_map<uint32_t, int> g_MpauthSplHitCounts;
        extern std::unordered_set<uint32_t> g_MpauthRecentDwRemovedIds;
        extern std::unordered_map<uint32_t, uint64_t> g_MpauthDwRemoveTick;
        extern std::unordered_map<uint32_t, int> g_MpauthDwDeletedRecord;
        void InitializeMpauthConfig();
        void InstallMpauthHooksIfPossible();

        // --- Vehicle skinning diagnostic (diag_vehicle_skinning.cpp) -----------
        struct ChunkBridgeSnapshot
        {
            void* directBridgeRoot = nullptr;
            void* directOgreEntity = nullptr;
            void* directOgreLight = nullptr;
            bool directProbeOk = false;
            void* legacyOwner = nullptr;
            void* ownerBridgeRoot = nullptr;
            void* ownerOgreEntity = nullptr;
            void* ownerOgreLight = nullptr;
            void* ownerObj = nullptr;
            void* ownerEntity = nullptr;
            void* gameObject = nullptr;
            bool ownerProbeOk = false;
            char ownerEntityBaseName[32] = {};
            char ownerOgreFilename[32] = {};
            char ownerResolvedMeshName[48] = {};
            bool ownerNameProbeOk = false;
        };
        inline constexpr size_t kChunkObjectIdentityMaxObjectsPerRefresh = 1024;
        ChunkBridgeSnapshot CaptureChunkBridgeSnapshot(const uint8_t* objectBytes);
        bool TryGetGameObjectMeshName(void* gameObject, char* outMeshName, size_t outMeshNameCapacity);
        bool TryGetGameObjectObj76(void* gameObject, void*& outObj76);
        extern volatile long g_VehicleSkinningTraceBudget;
        extern bool g_VehicleSkinningTraceEnabled;
        extern std::unordered_set<std::string> g_VehicleSkinningTraceFingerprints;
        extern DWORD g_VehicleSkinningTraceIntervalMs;
        extern DWORD g_VehicleSkinningTraceLastTick;
        void RefreshVehicleSkinningDiagnosticsIfNeeded();

        // --- Multiplayer vehicle flags (multiplayer_vehicle_flags.cpp) ---------
        // Ogre::Vector3 global holding the per-map render origin (terrain
        // center); every engine sim->render conversion subtracts it and
        // mirrors Z (render = simX-o.x, simY-o.y, -simZ-o.z). The
        // WorldRenderOrigin row; 0 when it is not bound.
        uintptr_t WorldRenderOriginAddr();
        using FnFlagDisplaySubmit = void(__thiscall*)(void*, void*);
        struct MultiplayerFlagRenderSet
        {
            uint64_t payloadHash = 0;
            std::string materialName;
            std::string resourceGroup;
            std::filesystem::path resourceDirectory;
            bool resourcesReady = false;
            void* sceneManager = nullptr;
            void* billboardSet = nullptr;
            std::vector<void*> billboards;
            size_t usedBillboards = 0;
        };
        int GetGameObjectTeamForLog(void* objectPtr);
        bool HasTerrainLineOfSight(double startX,
                                          double startY,
                                          double startZ,
                                          double endX,
                                          double endY,
                                          double endZ);
        extern FnFlagDisplaySubmit g_BzrFn_FlagDisplaySubmitOriginal;
        extern bool g_MultiplayerFlagRenderHookFailureLogged;
        extern bool g_MultiplayerFlagRenderHookInstalled;
        extern std::unordered_map<uint64_t, MultiplayerFlagRenderSet> g_MultiplayerFlagRenderSets;
        extern bool g_MultiplayerFlagRendererLoggedReady;
        void ForgetMultiplayerFlagSceneResources(const wchar_t* reason);
        void RenderMultiplayerFlags(void* /*camera*/);
        void MaybeDriveMultiplayerFlagRenderFallback();
        void InstallMultiplayerFlagRenderHookIfPossible();

        // --- Perceived-team reveal (perceived_team_reveal.cpp) -----------------
        // Fail-closed safe default: the perceived-team reveal tail is an
        // enhancement, not proven legacy parity, and its hook sites are
        // quarantined from normal registration on main. Shipping a default
        // of false ensures a failed or missing migration cannot leave the
        // experimental behavior enabled for this boot; a user who explicitly
        // wants it can still set AttackRevealPerceivedTeam=1.
        inline constexpr bool kAttackRevealEnabledDefault = false;
        // CORRECTED 2026-09-19. This was 0x220, which is a different field in
        // the tug/cargo path, so the owner walk below never once resolved an
        // owner and PreserveSprayEmitterOwner wrote a craft handle into live
        // engine state. The owner field is +0x224, taken from the engine's own
        // accessor pair rather than from inline stores that merely look like
        // one:
        //
        //   GameObject::SetOwner 0x0046FC40
        //     0x0046FC50 call 0x00462380 (GetHandle) on the argument
        //     0x0046FC58 mov [ecx+0x224], eax
        //     0x0046FC63 mov [edx+0x224], 0        (null owner branch)
        //   GameObject::GetOwner 0x004B0400
        //     0x004B040A mov ecx, [eax+0x224]
        //     0x004B0411 call 0x004DA060 (GetObj)
        //
        // Reached from the Lua bindings: the "SetOwner"/"GetOwner" name
        // literals at .rdata 0x0087C4E4/0x0087C4F0 are entries 0 and 1 of the
        // table at 0x00871D28, whose function pointers are 0x00500820 and
        // 0x00500860; those tail into the handle-level pair 0x005C89D0 /
        // 0x005C8A10, which call the two addresses above.
        //
        // Complete-object relative, unlike the GetTeam family: the call site at
        // 0x005AA91C does `mov ecx, this` / `sub ecx, 0x18` before calling
        // GetOwner, and re-adds 0x18 to the returned pointer before using it as
        // an interface. So this offset shares the base of
        // kGameObjectPerceivedTeamOffset and needs no rebasing.
        //
        // What +0x220 actually is: a tug/cargo claim handle. At 0x004A8229 the
        // engine tests it for zero, lazily fills it with the object's *own*
        // GetHandle when the carrier slot +0xFC is empty (0x004A8255), and
        // clears it again at 0x004A828A when the carrier at +0xF8 is not class
        // 'TUG ' (0x54554700). Writing a foreign handle there both fails to
        // record an owner and suppresses that initialization.
        inline constexpr size_t kGameObjectOwnerHandleOffset = 0x224;
        inline constexpr size_t kProcessOwnerObjectOffset = 0x34;
        void LogArenaPointerFields(const wchar_t* tag, void* object, size_t scanBytes);
        extern bool g_AttackRevealEnabled;
        extern volatile long g_AttackRevealTraceBudget;
        extern volatile long g_DamageRevealTraceBudget;
        extern bool g_OwnedObjectRevealFixActive;
        extern bool g_OwnedObjectRevealFixEnabled;
        extern volatile long g_OwnedObjectRevealTraceBudget;
        extern bool g_TraceDamageReveal;
        void RefreshAttackRevealState();
        void RevertAttackRevealToBaseline();
        void RefreshOwnedObjectRevealFixState();
        bool ShouldTraceOwnedObjectReveal();
        bool ShouldTraceAttackReveal();
        void RevealProcessOwnerPerceivedTeam(void* processPtr, const char* sourceTag);

        inline constexpr long kAttackRevealTraceBudgetDefault = 64;

        // Confirmed Redux defect: damage from a GameObject-owned child reveals
        // only that immediate child, leaving its owning craft disguised.
        // This restores the ownership walk for landed hits. It is gated out of
        // network games because perceivedTeam participates in simulation.
        inline constexpr bool kOwnedObjectRevealFixEnabledDefault = true;
        inline constexpr long kOwnedObjectRevealTraceBudgetDefault = 96;

        // [Fixes] PerceivedTeamTargeting (perceived_team_reveal.cpp). Redux
        // added a cover check to its three target scans: a searcher whose
        // perceivedTeam differs from its team skips every candidate that is
        // not hostile to that perceived team, so a disguised unit never picks
        // a fight that would blow its cover. 1.5 has no such check, and stock
        // missions rely on that (CCA 7's preplaced gun towers, perceived as
        // team 2, are meant to open fire once powered). Removing the check
        // restores 1.5 target selection. Single player only.
        inline constexpr bool kPerceivedTeamTargetingFixEnabledDefault = true;
        void RefreshPerceivedTeamTargetingFixState();
        void RevertPerceivedTeamTargetingFixToBaseline();

        // --- Lifecycle seams (lifecycle_seams.cpp) -----------------------------
        inline constexpr int kBzrRunStateStarted = 5;
        inline constexpr int kBzrRunStateUnknown = -1;
        void DeactivateAllChunkProxySceneResources(const wchar_t* reason);
        void InstallSceneTeardownForgetHooksIfPossible();
        void InstallEntityReloadLifetimeHookIfPossible();
        bool TryReadBzrRunState(int& value);
        void InstallMissionTransitionSeamIfPossible();
        void PinDirect3DModulesForShutdown();

        // --- Shield tower and mine team filters (team_filter_mines.cpp) --------
        struct TeamFilterConfig;
        struct TeamFilterCache;
        struct TeamFilterConfig
        {
            bool parsed = false;
            bool affectAllies = true;
            bool affectEnemies = true;
            // Shield towers only (`shieldPushMode`); mines ignore it.
            ShieldPushMode::Mode pushMode = ShieldPushMode::Mode::Front;
            // Radial mode only (`shieldReflectSpeed`); <= 0 turns ricochet off.
            float reflectSpeed = ShieldPushMode::kDefaultReflectSpeed;
            // Radial ricochet only (`shieldHitExplosion`); 0 = no effect.
            unsigned long long hitExplosionPacked = 0;
            char hitExplosionName[ShieldPushMode::kExplosionNameMax + 1] = {};
        };
        struct TeamFilterCache
        {
            bool initialized = false;
            long odfIndexGeneration = 0;
            std::unordered_map<std::string, TeamFilterConfig> odfEntries = {};
        };
        struct ListNodePtrValue
        {
            ListNodePtrValue* next = nullptr;
            ListNodePtrValue* prev = nullptr;
            void* value = nullptr;
        };
        struct LegacyMat3
        {
            float right_x;
            float right_y;
            float right_z;
            float up_x;
            float up_y;
            float up_z;
            float front_x;
            float front_y;
            float front_z;
            uint32_t padding;
            double posit_x;
            double posit_y;
            double posit_z;
        };
        ProducerBuildMenuEntry NormalizeQuotedOdfToken(const char* value);
        const float* TryCallEntityGetPosition(void* gameObject);
        bool TryGetObjectWorldPositionFromObj76(void* obj76, float (&outPosition)[3]);
        bool TryNormalizeQuotedStringValue(const char* value,
                                                  char* out,
                                                  size_t outSize);
        bool TryParseBoolValue(const char* value, bool& out);
        bool TryResolveOdfFilePath(const char* odfToken, std::filesystem::path& outPath);
        // The text of an ODF as the game itself loads it: the active mod's
        // file, or the packed stock one. Falls back to TryResolveOdfFilePath,
        // which searches every installed mod, only without the item hooks.
        // `source` (optional) receives "game" or the loose file's path.
        bool ReadOdfTextForToken(const char* odfToken, std::string& out, std::string* source = nullptr);
        // Looks a normalized token up in the ODF directory snapshot.
        bool FindIndexedOdfFile(const std::string& token, std::filesystem::path& outPath);
        // Re-snapshots the ODF directories off-thread.
        void RequestOdfIndexRebuild();
        // Per frame: requests a rebuild when a world goes live.
        void TickOdfIndexWorldEdge();
        // Changes whenever the ODF directory index is republished; see
        // odf_helpers.cpp. Per-ODF caches clear themselves when it moves.
        long OdfIndexGeneration();
        extern bool g_MagnetMineSimulateHookInstalled;
        extern TeamFilterCache g_MagnetMineTeamFilterCache;
        extern bool g_MagnetZeroRangeGuardEnabled;
        extern bool g_UnfocusedMouseReleaseEnabled;
        void InstallUnfocusedMouseReleaseIfPossible();
        extern volatile long g_MagnetZeroRangeLogBudget;
        extern bool g_ProximityMineSimulateHookInstalled;
        extern TeamFilterCache g_ProximityMineTeamFilterCache;
        extern bool g_ShieldTowerSimulateHookInstalled;
        extern TeamFilterCache g_ShieldTowerTeamFilterCache;
        void InstallShieldTowerTeamFilterHookIfPossible();
        void InstallMineTeamFilterHooksIfPossible();
        bool TryGetTeamFilterForObject(void* objectPtr, TeamFilterConfig& outConfig, TeamFilterCache& cache, const char* logTag);
        void RunShieldTowerFilteredSimulate(void* shieldTowerPtr, float dt);
        void RunMagnetMineFilteredSimulate(void* magnetMinePtr, float dt);
        void RunProximityMineFilteredSimulate(void* proximityMinePtr, float dt);

        // --- AI ODF tuning (ai_odf_tuning.cpp) ---------------------------------
        inline constexpr float kScrapRetargetPeriodDefault = 2.0f;
        inline constexpr float kScrapRetargetMinImprovementDefault = 25.0f;
        // TerrainGetIntersection row; 0 when it does not bind.
        uintptr_t TerrainGetIntersectionAddr();
        struct RetargetPeriodState
        {
            float appliedDeadline = 0.0f;
            float period = 0.0f;
        };
        struct ScrapPathFailureState
        {
            float retryAfter = 0.0f;
            float x = 0.0f;
            float z = 0.0f;
        };
        struct ScrapRetargetState
        {
            uintptr_t owner = 0;
            float nextCheck = 0.0f;
            float pendingUntil = 0.0f;
            int incumbentHandle = 0;
            bool rescorePending = false;
        };
        struct AiTuningConfig;
        struct AiTuningConfig
        {
            bool parsed = false;
            bool bomberAiRole = false;
            bool legacyAiRole = false;
            // legacyAI = 0: keeps the craft on Redux AI when the global
            // Legacy Tank AI option is on.
            bool legacyAiOptOut = false;
            bool hasEngageRangeAI = false;
            float engageRangeAI = 0.0f;
            bool hasWeaponRangeMinAI = false;
            float weaponRangeMinAI = 0.0f;
            bool derivedBomberWeaponRangeAI = false;
            bool hasRetargetPeriodAI = false;
            float retargetPeriodAI = 0.0f;
            bool hasStuckCheckPeriodAI = false;
            float stuckCheckPeriodAI = 0.0f;
            bool hasStuckReverseTimeAI = false;
            float stuckReverseTimeAI = 0.0f;
            bool hasStuckStrafeTimeAI = false;
            float stuckStrafeTimeAI = 0.0f;
            bool scrapPathingAI = false;
            bool hasScrapPathingAI = false;
            bool hasScrapPathLengthWeightAI = false;
            float scrapPathLengthWeightAI = 1.0f;
            bool hasScrapStraightDistanceWeightAI = false;
            float scrapStraightDistanceWeightAI = 0.05f;
            bool hasScrapPathFailPenaltyAI = false;
            float scrapPathFailPenaltyAI = 250.0f;
            bool hasScrapHardToGetCooldownAI = false;
            float scrapHardToGetCooldownAI = 10.0f;
            bool hasScrapSearchRadiusAI = false;
            float scrapSearchRadiusAI = 0.0f;
            bool hasScrapRetargetPeriodAI = false;
            float scrapRetargetPeriodAI = kScrapRetargetPeriodDefault;
            bool hasScrapRetargetMinImprovementAI = false;
            float scrapRetargetMinImprovementAI = kScrapRetargetMinImprovementDefault;
        };
        struct AiTuningCache
        {
            bool initialized = false;
            long odfIndexGeneration = 0;
            std::unordered_map<std::string, AiTuningConfig> odfEntries = {};
        };
        // Per-unit AI tuning override set at runtime through the EXU bridge.
        // Keyed by GameObject pointer; wins over ODF-level AiTuningConfig and
        // applies regardless of the g_AiOdfGameplayTuningEnabled master toggle
        // because each entry is an explicit script request for that unit.
        struct AiUnitTuningOverride
        {
            bool hasLegacyAi = false;
            bool legacyAi = false;
            bool hasEngageRange = false;
            float engageRange = 0.0f;
            bool hasWeaponRangeMin = false;
            float weaponRangeMin = 0.0f;
            bool hasRetargetPeriod = false;
            float retargetPeriod = 0.0f;
            bool hasKiteRanges = false;
            float kiteDesiredRange = 0.0f;
            float kiteEnterRange = 0.0f;
            float kiteExitRange = 0.0f;
            bool kitePreserveLos = false;
            float kiteStrafe = 0.0f;
            float kiteSwitchPeriod = 0.0f;
        };
        struct CombatKiteState
        {
            bool retreating = false;
            uintptr_t target = 0;
            int strafeDirection = 1;
            ULONGLONG nextStrafeSwitchMs = 0;
        };
        bool TryParseFloatValue(const char* value, float& out);
        bool VtableTypeNameMatches(uintptr_t vtableAddress, const char* expectedName);
        bool VtableDerivesFrom(uintptr_t vtableAddress, const char* typeName);
        extern bool g_AiOdfGameplayTuningActive;
        extern AiTuningCache g_AiTuningCache;
        extern std::unordered_map<uintptr_t, AiUnitTuningOverride> g_AiUnitTuningOverridesByObject;
        extern volatile long g_AiUnitTuningTraceBudget;
        extern InlineDetour32 g_AttackTaskDoStateDetour;
        extern bool g_AttackTaskDoStateHookInstalled;
        extern bool g_LegacyTankAiActive;
        extern bool g_LegacyTankAiAiTeamsOnly;
        extern bool g_CalcRangeCraftHookInstalled;
        extern std::unordered_map<uintptr_t, CombatKiteState> g_CombatKiteStateByObject;
        extern volatile long g_CombatKiteTraceBudget;
        extern bool g_HowitzerUndeployedRetaliationFixActive;
        extern InlineDetour32 g_RecycleTaskDoGotoScrapDetour;
        extern bool g_RetargetPeriodHooksInstalled;
        extern std::unordered_map<uintptr_t, RetargetPeriodState> g_RetargetPeriodStateByProcess;
        extern std::unordered_map<uintptr_t, ScrapPathFailureState> g_ScrapPathFailuresByObject;
        // Recent path-probe results per (scavenger, scrap) pair; see scrap_probe_cache_policy.h.
        extern std::unordered_map<uint64_t, ScrapProbeCachePolicy::Entry> g_ScrapProbeCache;
        extern bool g_ScrapPathScoreHookInstalled;
        extern volatile long g_ScrapPathTraceBudget;
        extern bool g_ScrapRetargetHookInstalled;
        extern std::unordered_map<uintptr_t, ScrapRetargetState> g_ScrapRetargetStateByTask;
        // Drops every AI map keyed by an object, task or process address (#1661).
        void ResetAiPerObjectMissionState();
        extern bool g_SmartScavengerPathingEnabled;
        // Built scavengers skip InitState's 5 s coast (SP + SmartScavengerPathing).
        void RefreshScavengerInstantStartState();
        void RevertScavengerInstantStartToBaseline();
        bool TryGetAiTuningForObject(void* objectPtr, AiTuningConfig& outConfig);
        void InstallAiTuningHooksIfPossible();

        // --- Native hold / defend / follow orders (ai_native_orders.cpp) -------
        void InstallAiNativeOrdersHooksIfPossible();
        void RefreshAiNativeOrdersState();
        bool SetAiFollowEngageEnabled(bool enabled);
        bool SetAiDefendRefreshEnabled(bool enabled);
        bool SetAiHold(int handle, bool hold);
        bool AiHoldHooksReady();
        bool IsAiHeldCraft(void* craft);
        bool IsAiHeldProcess(void* process);
        void ResetAiNativeOrders();

        // --- Turret tank attack orders (turret_attack_orders.cpp) --------------
        void InstallTurretAttackOrdersHooksIfPossible();
        // [Gameplay] TugPiloted (#1308): tug_piloted_pickup.cpp.
        void InstallTugPilotedPickupIfPossible();
        // [Gameplay] PilotFpsAim (#1619): pilot_fps_aim.cpp.
        void InstallPilotFpsAimIfPossible();
        void RefreshTurretAttackOrdersState();
        void ResetTurretAttackOrders();
        void InstallHowitzerAttackApproachHooksIfPossible();
        void RefreshHowitzerAttackApproachState();
        void ResetHowitzerAttackApproach();
        // True while HowitzerAttackApproach is driving this ArtilleryFriend
        // process toward its ordered target (OffensiveProcess::DoSubTask then
        // hides the SNIP retaliation input for it).
        bool IsHowitzerApproachProcess(void* process);
        void NoteHowitzerApproachRetargetSuppressed(void* process);
        void InstallDaywreckerDefenceIfPossible();
        void RefreshDaywreckerDefenceState();
        void ResetDaywreckerDefence();

        // --- Producer rally points (producer_rally_points.cpp) -----------------
        void InstallProducerRallyPointsIfPossible();
        void ReloadProducerRallyPointsConfig();
        void RefreshProducerRallyPointsState();
        void ResetProducerRallyPoints();
        // Save and load (save_side_data.cpp), game thread. Collect: every rally
        // whose producer is alive. Queue: replaces the rallies waiting to be put
        // back once the loaded mission runs; empty for a new game.
        std::vector<RallySave::SavedRally> CollectProducerRalliesForSave();
        void QueueProducerRalliesFromSave(std::vector<RallySave::SavedRally> rallies);
        // Mission-scoped network-game opt-in (SDK OpenShimSetRallyPointsAllowedInNetwork).
        bool SetProducerRallyPointsNetworkAllowed(bool allowed);
        // The rally key ([Gameplay] RallyKey) as the key-binding editor sees
        // it. SetRallyKeyText rebinds live (main thread): nullptr on success,
        // else why the key was refused; it does not touch the ini.
        const char* RallyKeyText();
        const char* SetRallyKeyText(const char* text);
        // Re-reads [Gameplay] RallyKey against the QuickSave chords now in
        // force (QuickSave::LoadConfig runs after the first rally read).
        void ResolveRallyKeyFromConfig();
        // True when chord (a QuickSave chord) would be eaten by the rally key.
        bool RallyKeyClashesWithChord(const QuickSaveKeyPolicy::Chord& chord);
        // The input-method-independent entry points. Main thread; they only
        // edit the rally table (the marker is drawn, not a game object).
        bool SetProducerRally(void* producer, const float pos[3]);
        bool ClearProducerRally(void* producer);
        // The 3D rally beacon (an Ogre-only node + entity, never a game
        // object). Tick: ChunkEffect::Simulate, after the shell casings.
        // Forget: clearScene / destroyAllMovableObjects (Ogre frees them).
        // Destroy: destroyAllEntities, before the stock call.
        void TickProducerRallyMeshes();
        void ForgetProducerRallyMeshes(const wchar_t* reason);
        void DestroyProducerRallySceneObjects(void* sceneManager, const wchar_t* reason);
        // Installs only the shared Recycler/Factory FinishBuild slot hook,
        // independent of the rally (used by AutoGroupNewUnits).
        bool EnsureProducerFinishBuildHook();
        // True once the rally window subclass is in place (it carries the
        // auto-group sort key), so the strip only hints a key that works.
        bool ProducerWindowSubclassed();

        // --- Auto-group new units (auto_group_new_units.cpp) -------------------
        void InstallAutoGroupNewUnitsIfPossible();
        void ReloadAutoGroupNewUnitsConfig();
        void RefreshAutoGroupNewUnitsState();
        void ResetAutoGroupNewUnits();
        // Called by the shared FinishBuild hook after the stock call.
        void AutoGroupOnUnitBuilt(void* producer, void* built);
        // True when a unit of `odf` built now would join or start a keyed
        // group (the AutoGroupOnUnitBuilt rule, membership aside); false while
        // auto-group is not installed. Game thread.
        bool AutoGroupCanPlace(const char* odf);
        // True once auto-group's hooks are installed (ExtendedUnitCap needs it).
        bool AutoGroupNewUnitsReady();
        // The sort key (kAutoGroupSortVk, unmodified): while auto-group is
        // active and an Offense/Defense/Utility list is open with nothing
        // selected, every ungrouped unit in it is placed by the
        // AutoGroupOnUnitBuilt rule. Game thread (the rally WndProc).
        constexpr unsigned kAutoGroupSortVk = 'Y';
        bool AutoGroupSortKeyApplies();
        // Sorts the open category; false when the key does not apply.
        bool AutoGroupSortOpenCategory();

        // --- Extended unit cap / group member list (offense_overflow.cpp) -------
        void InstallOffenseOverflowIfPossible();
        void ReloadOffenseOverflowConfig();
        void RefreshOffenseOverflowState();
        void ResetOffenseOverflow();
        // Frame thread, beside TickGroupStrip.
        void TickOffenseOverflow();
        // The UpdateModeList unit-cap gate as the game sees it: TeamFirstEmptySlot,
        // opened by ExtendedUnitCap for a full offense range that can auto-group.
        // -1: no slot. kOffenseOverflowGateUnbound: TeamFirstEmptySlot not bound.
        constexpr int kOffenseOverflowGateUnbound = -2;
        int OffenseOverflowBuildGate(void* team, int minSlot, int maxSlot, void* cls);
        // ExtendedUnitCap on, installed and single player: auto-group runs too.
        bool OffenseOverflowExtendsAutoGroup();
        // True when a live structure of this range stands for the team while
        // the stock slot scan found none (an overflow structure has teamSlot
        // -1). [Gameplay] ExtendedBuildingCap; service_depot.cpp's Team::FindSlot
        // detour calls it for the ranges the engine asks by slot.
        bool OffenseOverflowBuildingPresence(void* teamPtr, int minSlot, int maxSlot);
        // team_regen.cpp: re-read [Gameplay] PilotRegen/ScrapRegen, reset totals.
        void ResetTeamRegen();
        // service_pod_wait.cpp: [Fixes] PodWaitFix. Refresh installs or
        // removes the SitSpinTask slot (co-op gate); Reset re-reads the key.
        void RefreshServicePodWaitState();
        void ResetServicePodWait();
        // gated_stock_fixes.cpp: launch spread, [Fixes] AiMapCellSpots and
        // AiSkipUnbuildableItems. Reset re-reads the keys; Refresh writes or
        // removes the edits (session gate).
        void ResetGatedStockFixes();
        void RefreshGatedStockFixes();
        // nearest_armory.cpp: [Gameplay] NearestArmoryPods. The Armory that
        // should launch this unit's pod: the nearest free one while the option
        // is active, else `stock` (the one in the team's armory slot).
        void* NearestServiceArmory(void* team, void* unit, void* stock, bool repair);
        void ResetNearestArmory();
        void RefreshNearestArmory();
        // RtsAutoResupply's direct armory pod: drive the unit onto the pod
        // when it lands, then give back a kept Follow/Defend order.
        void NoteArmoryPodRequested(void* unit, bool repair, int keptWhat, uint32_t keptWho);
        // The unit's current order (what, who handle), read for the call above.
        void ReadServicePodWaitOrder(void* unit, int& what, uint32_t& who);
        // The keyed group (0-6) whose member list is open, -1 none.
        int OffenseOverflowMemberGroup();

        // [Gameplay] Bz2ControlScheme: full BZ2/BZCC control scheme parity.
        void InstallBz2ControlSchemeIfPossible();
        void ReloadBz2ControlSchemeConfig();
        void RefreshBz2ControlSchemeState();
        void ResetBz2ControlScheme();
        void TickBz2ControlScheme();
        bool IsBz2ControlSchemeActive();
        int Bz2ControlSchemeMemberGroup();
        // Full path of the key map the engine reads while the scheme has
        // redirected it (input_bz2.map), or empty while the stock input.map
        // is in use.
        std::string Bz2ActiveInputMapPath();
        // Same for gamekey_bz2.map / gamekey.map.
        std::string Bz2ActiveGameKeyMapPath();
        // Clears the game-key table, then re-runs the stock gamekey loader.
        // False if the loader is unbound, faulted or found no file.
        bool ClearAndReloadGameKeyTable();
        // Options -> Controls Reset while the scheme is on: rebuilds both BZ2
        // maps from the stock maps and reloads them. False if the scheme is
        // off or a write/reload failed.
        bool RebuildBz2KeyMapDefaults();
        void TogglePlayerHeadlightsFromHotkey();

        // --- RTS command extras (rts_commands.cpp) -----------------------------
        // Remote target, building cycle, smart command menu, smart
        // Repair/Reload, area select and Hold (Docs/RTS_COMMANDS.md).
        void InstallRtsCommandsIfPossible();
        void ReloadRtsCommandsConfig();
        // Game thread: the first selected commandable rig with a building
        // picked (RtsCommandsPolicy::PickedBuildClass) while Build at Nav is
        // active; false otherwise. Read by the build ghost's nav ghosts.
        bool RtsBuildAtNavPickedRig(void*& rig, uint32_t& buildClass);
        void RefreshRtsCommandsState();
        void ResetRtsCommands();
        // Game thread: true when the object's current and pending command
        // records are both idle (RtsCommandsPolicy::IsIdle); false when
        // unreadable. Read by the order queue (rts_order_queue.cpp).
        bool RtsCommandsUnitIdle(void* obj);
        // True while the world is live, not paused, not in the editor.
        bool RtsCommandsWorldActive();
        // The shared rows of rts_commands.cpp are bound (the idle read works).
        bool RtsCommandsHelpersReady();
        // Frame thread, beside TickOffenseOverflow: key filters (and the
        // queued actions while the scene-mutation drain is not installed).
        void TickRtsCommands();
        // The queued key actions; RunDeferredSceneMutations (frameStarted).
        void RunRtsCommandsPendingActions() noexcept;
        // Options > Input > RTS Actions (main thread). Index = KeyId in
        // rts_commands_policy.h. Set returns nullptr on success, else the
        // reason the key was refused; the caller persists it. An empty text
        // unbinds the action (the rollback of a binding that had no key).
        int RtsCommandKeyCount();
        const char* RtsCommandKeyText(int index);
        const char* SetRtsCommandKeyText(int index, const char* text);
        // The display name of the RTS action whose key filter takes `chord`
        // in a mission (Shift and plain as the action uses them; never Ctrl
        // or Alt chords), else nullptr. Main thread: QuickSave and gamekey
        // rebinding.
        const char* RtsCommandActionTakingChord(const QuickSaveKeyPolicy::Chord& chord);
        // The display name of the RTS action bound to this key in any Shift
        // state, else nullptr. Main thread: rally key rebinding.
        const char* RtsCommandActionUsingKey(unsigned vk, bool extended);

        // --- RTS order queue (rts_order_queue.cpp, Docs/RTS_ORDER_QUEUE.md) -----
        // [Gameplay] RtsOrderQueue: Shift-queued orders. Install: patch thread,
        // retried from InstallAiTuningHooksIfPossible. Everything else runs on
        // the frame/game thread.
        void InstallRtsOrderQueueIfPossible();
        void ReloadRtsOrderQueueConfig();
        // Mission gate reconcile (every 250 ms) and option changes: on, bound
        // and single player; clears the table when it turns off.
        void RefreshRtsOrderQueueState();
        // Mission end / load: drops every queue.
        void ResetRtsOrderQueue();
        // Frame thread, world render tick: drains inline only while the
        // scene-mutation drain is not installed.
        void TickRtsOrderQueue();
        // RunDeferredSceneMutations (frameStarted): ~4 Hz, issues the next
        // entry of each idle unit's queue.
        void RunRtsOrderQueue() noexcept;
        // True while the option is active and some unit holds a queue (the
        // marker tick draws the amber chain for it).
        bool RtsOrderQueueDrawActive();
        // A unit's queued entries in order; the count copied.
        int RtsOrderQueueSnapshot(uint32_t handle, RtsOrderQueuePolicy::Entry* out, int capacity);
        // A player order that did not queue (BroadcastCommand entry listeners
        // in rts_markers.cpp; the unit-menu hooks in rts_commands.cpp): clears
        // the queues of the units it reaches. Game thread, selection intact.
        void NoteRtsOrderQueuePlainBroadcast(void* panel);
        void NoteRtsOrderQueuePlainOrder(const uint32_t* handles, int count);
        // The SPACE row's stock label -> "Queue <label>" while queueing is
        // armed (called by the redirected SPACE label call in
        // producer_rally_points.cpp, after the rally check); else the label.
        const char* RtsOrderQueueSpaceLabel(const char* stockLabel);
        // producer_rally_points.cpp: set mode is armed for the current
        // selection (the next ground confirm sets a rally, not an order).
        bool ProducerRallyConfirmPending();
        // The SPACE label call site is redirected (the queue label chains on it).
        bool ProducerRallySpaceLabelHooked();
        // The BroadcastCommand(where) entry detour 0x004A70C0 is installed (the
        // queue's plain-order clear listens on it).
        bool ProducerRallyBroadcastHookInstalled();

        // --- RTS build queue (rts_build_queue.cpp, Docs/RTS_BUILD_QUEUE.md) -----
        // [Gameplay] RtsBuildQueue: Recycler/Factory build queue. Install: patch
        // thread, retried from InstallAiTuningHooksIfPossible. Everything else
        // runs on the frame/game thread.
        void InstallRtsBuildQueueIfPossible();
        void ReloadRtsBuildQueueConfig();
        // Mission gate reconcile (every 250 ms) and option changes: on, bound
        // and single player; clears the table when it turns off.
        void RefreshRtsBuildQueueState();
        // Mission end / load: drops every queue.
        void ResetRtsBuildQueue();
        // Frame thread, world render tick: drains inline only while the
        // scene-mutation drain is not installed.
        void TickRtsBuildQueue();
        // RunDeferredSceneMutations (frameStarted): ~4 Hz, issues the next
        // entry of each idle producer's queue.
        void RunRtsBuildQueue() noexcept;
        // ProducerSetActiveModeHook, for a build pick (mode >= 0x1b, the
        // GameObjectClass pointer): true when the queue handled it.
        bool RtsBuildQueueOnPick(void* self, int mode);
        // Same hook, modes 0x17, 0xB and 3 (non-build orders): drops the
        // producer's queue.
        void RtsBuildQueueOnPlainOrder(void* self);
        // After Producer::UpdateModeList: keeps build entries pickable while the
        // producer is building, so picks can queue.
        void RtsBuildQueueAfterUpdateModeList(void* self);
        // PRODMENU: true for a nested-menu stub mode (not a buildable class).
        bool IsProducerMenuStubMode(uint32_t mode);
        // Badge scan/painter (producer_badges.cpp): the producer's queue size
        // and whether its next entry waits for scrap or pilots. False: no queue.
        bool RtsBuildQueueBadgeQuery(uint32_t handle, RtsBuildQueuePolicy::BadgeInfo& out);
        // PRODMENU services for UnitLoadouts (producer_build_menu.cpp): the stock
        // Producer::UpdateModeList over an empty page, a button whose cost text
        // is hidden, and a mode-list rebuild through vtable slot 23.
        bool RunProducerUpdateModeListEmptyPage(void* self);
        void HideProducerMenuButtonCost(const void* button);
        void RefreshProducerMenuModeList(void* self);

        // --- Unit loadouts (unit_loadouts.cpp, Docs/UNIT_LOADOUTS.md) ----------
        // [Gameplay] UnitLoadouts: per-unit weapon choices picked in the
        // Recycler/Factory menu (Alt+pick), charged through the build cost and
        // fitted when the unit is built. Install: patch thread, retried from
        // InstallAiTuningHooksIfPossible. Everything else: game thread.
        void InstallUnitLoadoutsIfPossible();
        void ReloadUnitLoadoutsConfig();
        // Mission gate reconcile and option changes: on, bound, single player.
        void RefreshUnitLoadoutsState();
        // Mission end / load: drops loadouts, menus and frozen quotes.
        void ResetUnitLoadouts();
        // ProducerUpdateModeListHook: true when a loadout page was laid out
        // (the stock build page must not be).
        bool UnitLoadoutsUpdateModeList(void* self);
        // ProducerSetActiveModeHook, before PRODMENU: true when the mode was a
        // loadout action (the panel stays open).
        bool UnitLoadoutsOnSetActiveMode(void* self, int mode);
        // ProducerDeselectHook: closes the producer's loadout pages.
        void UnitLoadoutsForgetProducer(void* self);
        // The panel's ALT row text while Alt+pick would open a loadout page
        // (the selected producer shows a unit with weapon slots); else null.
        const char* UnitLoadoutsAltHint();
        // The shared FinishBuild hook (producer_rally_points.cpp), after the
        // stock call: fits the chosen weapons on the new unit.
        void UnitLoadoutsOnUnitBuilt(void* producer, void* built);

        // --- HUD group strip (group_strip.cpp) ---------------------------------
        // Read-only F1-F7 group row on the HUD. Tick: the world render tick
        // (frame/game thread), throttled to 4 Hz internally.
        void ReloadGroupStripConfig();
        void TickGroupStrip();
        void ResetGroupStrip();

        // --- Producer build badges (producer_badges.cpp) -----------------------
        // [Gameplay] RtsProducerBadges, default OFF. Tick: the world render tick
        // (frame/game thread), throttled to 5 Hz internally.
        void ReloadProducerBadgesConfig();
        void TickProducerBadges();
        void ResetProducerBadges();

        // --- Unit behaviour fixes (unit_behavior_fixes.cpp) --------------------
        extern bool g_ApcAlliedTargetDeployFixEnabled;
        extern bool g_ApcAlliedTargetDeployFixInstalled;
        extern FnScriptProducerPredicate g_BzrFn_ScriptCanBuildOriginal;
        extern FnScriptProducerPredicate g_BzrFn_ScriptIsBusyOriginal;
        extern bool g_ConstructorRecycleStaleTargetFixActive;
        extern bool g_ConstructorRecycleStaleTargetFixEnabled;
        extern bool g_ConstructorRecycleStaleTargetFixInstalled;
        extern volatile long g_ConstructorRecycleStaleTargetLogBudget;
        extern bool g_ConstructorRecycleStaleTargetMismatchLogged;
        extern bool g_ConstructorBuildOrderFixActive;
        extern bool g_ConstructorBuildOrderFixEnabled;
        extern bool g_ConstructorBuildOrderPathFixInstalled;
        extern bool g_ConstructorBuildOrderGoalFixInstalled;
        extern volatile long g_ConstructorBuildOrderLogBudget;
        extern bool g_ConstructorRemoteBuildFixActive;
        extern bool g_ConstructorRemoteBuildFixEnabled;
        extern bool g_ConstructorRemoteBuildFixInstalled;
        extern bool g_ConstructorRemoteBuildFixMismatchLogged;
        extern volatile long g_ConstructorRemoteBuildTraceBudget;
        extern bool g_ProducerScriptPredicateHooksEnabled;
        extern bool g_ProducerScriptPredicatesActive;
        bool RefreshProducerScriptPredicatesState();
        extern bool g_ProducerScriptPredicateHooksInstalled;
        extern InlineDetour32 g_ScriptCanBuildDetour;
        extern InlineDetour32 g_ScriptIsBusyDetour;
        extern bool g_SplinterUndeadFixActive;
        extern bool g_SplinterUndeadFixEnabled;
        extern volatile long g_SplinterUndeadTraceBudget;
        extern bool g_SprayBuildingSimulateHookInstalled;
        extern bool g_TugCargoPostLoadFixActive;
        extern bool g_TugCargoPostLoadFixEnabled;
        extern bool g_TugCargoPostLoadFixInstalled;
        extern volatile long g_TugCargoPostLoadLogBudget;
        void InstallProducerScriptPredicateHooksIfPossible();
        void InstallSplinterUndeadFixIfPossible();
        void InstallConstructorRecycleStaleTargetFixIfPossible();
        void InstallConstructorBuildOrderFixIfPossible();
        void RefreshConstructorBuildOrderFixState();
        void InstallTugCargoPostLoadFixIfPossible();
        void RefreshApcAlliedTargetDeployFixState();
        void InstallApcAlliedTargetDeployFixIfPossible();
        // --- Ordnance entity leak fix (ordnance_entity_leak.cpp) ----------------
        extern bool g_OrdnanceEntityLeakFixEnabled;
        void InstallOrdnanceEntityLeakFixIfPossible();
        // Daywrecker fall-on-spawn ODF key (daywrecker_spawn_fall.cpp).
        void InstallDayWreckerSpawnFallIfPossible();
        // MachineGun fires through Cannon::Simulate when its ODF asks (machinegun_cannon_params.cpp).
        void InstallMachineGunCannonParamsIfPossible();
        void InstallChargeGunSalvoGuardIfPossible();
        // Launcher salvoCount/salvoDelay/shotVariance ODF keys (launcher_salvo.cpp).
        void InstallLauncherSalvoIfPossible();
        // SceneManager::destroyAllEntities is about to free every Entity:
        // forget the tracked ordnance Entities. Main thread only.
        void OrdnanceEntityLeakOnSceneEntitiesDestroyed() noexcept;
        bool ShouldTraceConstructorRemoteBuildFix();
        void InstallConstructorRemoteBuildFixIfPossible();

        inline constexpr long kSplinterUndeadTraceBudgetDefault = 32;
        inline constexpr long kConstructorRemoteBuildTraceBudgetDefault = 32;

        // --- UI and camera fixes (ui_camera_fixes.cpp) -------------------------
        inline constexpr int32_t kMultiRenderCountMax = 256;
        // Post-load quake replay fade (#57) helpers. All calls run on the game
        // thread: the arm hook replaces PostLoadScriptUtils' StartQuake call
        // and the fade tick runs from the EarthQuake::Simulate entry detour.
        using FnEarthQuakeSimulate = void(__fastcall*)(void* thisPtr, void* edx, float dt);
        extern bool g_BriefingPageStrideFixEnabled;
        extern bool g_BriefingPageStrideFixInstalled;
        extern bool g_BriefingPagesEnabled;   // briefing_pages.cpp
        extern bool g_BriefingPagesInstalled;
        extern bool g_CinematicSatelliteZoomFixEnabled;
        extern bool g_CinematicSatelliteZoomFixInstalled;
        extern volatile long g_CinematicSatelliteZoomLogBudget;
        extern InlineDetour32 g_EarthQuakeSimulateDetour;
        extern bool g_MultiRenderCountClampEnabled;
        extern bool g_MultiRenderCountClampInstalled;
        extern volatile long g_MultiRenderCountClampLogBudget;
        extern volatile long g_QuakeReplayArmed;
        extern bool g_QuakeReplayFadeEnabled;
        extern bool g_QuakeReplayFadeInstalled;
        extern long g_QuakeReplayFadeSeconds;
        extern bool g_TargetCamSatelliteFixEnabled;
        extern bool g_TargetCamSatelliteFixInstalled;
        extern volatile long g_TargetCamSatelliteLogBudget;
        extern bool g_ThumbnailBmpGuardEnabled;
        extern bool g_ThumbnailBmpGuardInstalled;
        extern bool g_LoadingScreenMissionFixEnabled;
        extern bool g_LoadingScreenMissionFixInstalled;
        extern volatile long g_LoadingScreenMissionLogBudget;
        void InstallBriefingPageStrideFixIfPossible();
        void InstallBriefingPagesIfPossible();
        // Briefing button and page overlay on the MP lobby (lobby_briefing.cpp).
        void InstallLobbyBriefingIfPossible();
        // DATABASE button on Single Player and the Database screen (database_screen.cpp).
        void InstallDatabaseScreenIfPossible();
        // Mode stress ui step: the Single Player screen id while the DATABASE
        // button is installed, else 0 with `why` set.
        uint32_t DatabaseStressScreen(const char*& why);
        uint32_t SkirmishStressScreen(const char*& why);  // skirmish_screen.cpp
        // Screen id of the OpenShim options page in category `name`, or 0 with `why`
        // set (bzr_options_ui.cpp).
        uint32_t OptionsPageStressScreen(const char* name, const char*& why);
        // RESET PROGRESS on the stock campaign screens (campaign_reset.cpp).
        void InstallCampaignResetIfPossible();
        // Longer Load and Save lists with a Delete button (save_list.cpp).
        void InstallSaveListIfPossible();
        // True while a slow Delete of the save at this path still runs: a file
        // written there now could be deleted with it. Game thread only.
        bool SaveDeletePending(const std::filesystem::path& savePath);
        // The AutoSave (0) and QuickSave (1) rows under the ten stock Load
        // rows (autosave_restart.cpp): the save file a row shows on `screen`
        // (false when it has no button there), and a re-read after that file
        // was deleted.
        bool PinnedLoadRowFile(int index, void* screen, std::wstring& fileName);
        void RefreshPinnedLoadRow(int index);
        bool LoadSaveFileFromLoadScreen(void* screen, const char* savePath, const char* logName);
        // SKIRMISH button on Single Player and the Skirmish screen (skirmish_screen.cpp).
        void InstallSkirmishScreenIfPossible();
        // True when the Skirmish screen offers <stem> as a workshop/addon map
        // (MultSTMission, spawn points, geysers, not co-op). Builds the list
        // on first use.
        bool IsSkirmishWorkshopMap(const char* stem);
        // Mode stress ui step: the first stock campaign screen id that gets the
        // RESET PROGRESS button (installed and the campaign has progress), or 0
        // with `why` set. Reads progress only.
        uint32_t CampaignResetStressScreen(const char*& why);
        void InstallMultiRenderCountClampIfPossible();
        void InstallThumbnailBmpGuardIfPossible();
        // Menu Colors for green UI movies: entry detour on cUI_View set-movie.
        void InstallMenuMovieThemeIfPossible();
        extern FnEarthQuakeSimulate g_BzrFn_EarthQuakeSimulateOriginal;
        void InstallQuakeReplayFadeIfPossible();
        void InstallTargetCamSatelliteFixIfPossible();
        // Custom campaign loading screen shows the launched mission's picture (#1062).
        void InstallLoadingScreenMissionFixIfPossible();
        // sniper_eject_aim_fix.cpp: keeps a tilted (ejected) pilot's shot on the reticle.
        extern bool g_SniperEjectAimFixEnabled;
        extern bool g_SniperEjectAimFixActive;
        void RefreshSniperEjectAimFixState();
        extern bool g_SniperEjectAimFixInstalled;
        extern volatile long g_SniperEjectAimLogCount;
        void InstallSniperEjectAimFixIfPossible();
        void InstallCinematicSatelliteZoomFixIfPossible();
        void InstallPlayerFovIfPossible();

        inline constexpr long kQuakeReplayFadeSecondsDefault = 5;

        // --- Lobby screen hooks (lobby_screen_hooks.cpp) -----------------------
        void InstallNicknameTextEntryInputHookIfPossible();
        void InstallStagingChatCommandHookIfPossible();
        void InstallLobbyShowTeamsIfPossible();
        void InstallMultiCreatePreviewFixIfPossible();

        // --- Craft bounds and frustum cull (ogre_entity_frustum_cull.cpp) ------

        // AnimationRateLod detours Obj76::SyncNode (0x00681A00). When it has,
        // puts `hook` between that detour and the stock function, stores the
        // stock function in *original and returns true. False: not detoured.
        bool ChainObj76SyncNodeHook(void* hook, void** original);
        extern bool g_EntityFrustumCullEnabled;
        extern bool g_FrustumCullCensusEnabled;
        extern bool g_RestoreCraftBoundsEnabled;
        extern bool g_BoundsTraceEnabled;
        extern bool g_FogDistanceCullEnabled;
        extern bool g_AnimationRateLodEnabled;
        extern bool g_HalfRateFarShadowsEnabled;
        extern bool g_SkipDebrisShadowsEnabled;
        extern bool g_SkipNonEmissiveGlowEnabled;
        void NoteRenderSyncGuardInstalled();
        void UpdateEntityGlowVisibilityFlagAfterRenderSync(void* entity);
        void ResetAnimationRateLodTracker();
        void InstallEntityFrustumCullingIfEnabled();

        // --- Jump-sniping probe (diag_jump_snipe_probe.cpp) --------------------
        // GetPlayerHandle() — int __cdecl(). Verified on live GOG exe: reads
        // GameObject::userObject (via 0x417C70) + playerHandle global (0x02CC2BDC),
        // round-trips through GameObjectHandle::GetObj (0x462630) / GameObject::GetHandle
        // (0x477590). This is the inner void-overload the Lua wrapper (0x4FFCD0) calls on
        // its non-numeric branch, matching the 1.5 decomp. Previous 0x00514610 was WRONG
        // (mid-instruction, same failure class as the fixed GetObjByHandle).
        // Now the GetPlayerHandle engine_addresses row.
        struct JumpSnipeProbeSnapshot
        {
            bool valid = false;
            int playerHandle = 0;
            void* person = nullptr;
            void* obj = nullptr;
            float velY = 0.0f;
            uint32_t animState = 0;   // on-foot anim FSM state (0..3)
            bool grounded = false;    // vhcl ground-contact flag bit
            long curAnim = 0;
            int animHandle = 0;
            uint32_t selectedMask = 0;
            int selectedSlot = -1;
            uint32_t selectedSig = 0;
            char selectedOdf[17] = {};
            bool sniperSelected = false;
        };
        struct JumpSnipeProbeLogState
        {
            bool initialized = false;
            JumpSnipeProbeSnapshot last = {};
        };
        extern bool g_JumpSnipeProbeInstalled;
        extern JumpSnipeProbeLogState g_JumpSnipeProbeLogState;
        void InstallJumpSnipingProbeIfRequested();

        // --- Global feature configuration (global_feature_config.cpp) ----------
        inline constexpr bool kSplinterUndeadFixEnabledDefault = true;
        inline constexpr float kSmartReticleRangeDefault = 500.0f;
        inline constexpr bool kConstructorRemoteBuildFixEnabledDefault = true;
        // 0 = off, 1 = all teams, 2 = AI teams only (not the local player's team).
        inline constexpr int kLegacyTankAiEnabledDefault = 0;
        inline constexpr bool kHowitzerUndeployedRetaliationFixEnabledDefault = true;
        // Master switch for the ODF-authored AI tuning keys (engageRangeAI,
        // weaponRangeMinAI, retargetPeriodAI, scrapPathingAI and friends).
        // Defaults OFF (options row AI ODF Tuning). Every path it gates requires the ODF to declare one of
        // those keys, except bomber range: a bomber-role craft that authors
        // neither range key gets its longest weapon range as the outer floor.
        inline constexpr bool kAiOdfGameplayTuningEnabledDefault = false;
        inline constexpr bool kTurretAimPitchEnabledDefault = true;
        inline constexpr bool kAllowNeutralAttackOrdersDefault = false;
        // Pure instrumentation for the AIP construction program. Off by default
        // because it prints one line per AIP item name plus a one-shot dump of
        // the whole prereq universe; nothing about the game changes either way.
        inline constexpr bool kAipResolveTraceDefault = false;
        // Always-on fix: give a built class every producer that can make it,
        // instead of only the first one InitObjectClasses happened to reach.
        inline constexpr bool kAiMultiProducerMakersDefault = true;
        inline constexpr char kUserConfigFixesSection[] = "Fixes";
        extern bool g_AiOdfGameplayTuningEnabled;
        extern int g_LegacyTankAiBaselineEnabled;
        extern int g_LegacyTankAiEnabled;
        extern bool g_HowitzerUndeployedRetaliationFixEnabled;
        extern bool g_TurretAimPitchEnabled;
        void RefreshTurretAimPitchState();
        void RefreshAiOdfGameplayTuningState();
        void RefreshLegacyTankAiState();
        void RefreshSplinterUndeadFixState();
        void RefreshTugCargoPostLoadFixState();
        void RefreshConstructorRecycleStaleTargetFixState();
        void RefreshPreciseTimestepState();
        // Re-reads [SinglePlayer] GameSpeed (precise_timestep.cpp); main thread.
        void ReloadGameSpeedConfig();
        // Re-reads [Graphics] FrameLimit (frame_limiter.cpp); main thread.
        void ReloadFrameLimitConfig();
        void RefreshAttackTaskLazyNearestState();
        void RefreshHowitzerUndeployedRetaliationFixState();
        void RefreshConstructorRemoteBuildFixState();
        void InitializeGlobalImprovementConfig();
        void RevertRegisteredFeaturesToBaseline();
        void TickMpGateReconcile();
        // Mission-exit seam: the gate has not run for the next mission yet.
        void NoteMpGateMissionLeft();
        // For hooks that can run while a mission loads, before the gate tick
        // has reconciled the cached flags (#1661).
        bool TugCargoPostLoadFixActiveNow();
        bool AiOdfGameplayTuningActiveNow();
        // [SinglePlayer] SmartScavengerPathing for this scavenger: the session
        // gate, then its scrapPathingAI ODF override (ai_odf_tuning.cpp).
        bool SmartScavengersActiveFor(void* craft);
        // ODF-keyed behaviour with no ini option: single player, a co-op
        // session, or the host's gate lift (include/session_gate_policy.h).
        bool OdfKeyedGameplayAllowed();
        // A choice from a file only this machine has: single player or the
        // host's gate lift.
        bool LocalFileGameplayAllowed();
        // Classified co-op gate + every registered refresh (one pass).
        void RefreshMpGatedFeaturesNow();

        // --- Chunk payload resolution (chunk_payload_resolve.cpp) --------------
        struct ChunkObjectLinkProbe;
        struct ChunkCreateSourceTreeProbe;
        struct ChunkObjectLinkProbe
        {
            const uint8_t* objectBytes = nullptr;
            char objectId[16] = {};
            uint32_t classId = 0;
            uint32_t flags = 0;
            void* geomRef = nullptr;
            char geomName[64] = {};
            char cachedMeshName[48] = {};
            char vdfCandidates[128] = {};
        };
        struct ChunkCreateSourceTreeProbe
        {
            bool valid = false;
            ChunkObjectLinkProbe source = {};
            ChunkObjectLinkProbe parent = {};
            ChunkObjectLinkProbe sibling = {};
            ChunkObjectLinkProbe child = {};
            // The game-side tagENTITY for the owning craft. NOT an Ogre object:
            // it is only good for reading names off fixed offsets.
            void* ownerEntity = nullptr;
            // The craft's Ogre::Entity, reached through the render bridge. This
            // is the one that accepts Ogre calls (getSkeleton, setVisible, ...).
            void* ownerOgreEntity = nullptr;
            char ownerEntityBaseName[32] = {};
            char ownerOgreFilename[32] = {};
            char ownerResolvedMeshName[48] = {};
        };
        struct ChunkVdfRecord
        {
            char name[16] = {};
            char parent[16] = {};
            uint32_t type = 0;
            uint32_t flags = 0;
        };
        struct ChunkVdfAssetInfo
        {
            bool attempted = false;
            bool loaded = false;
            std::vector<ChunkVdfRecord> records = {};
        };
        struct ChunkVdfMeshRef
        {
            char meshBase[48] = {};
            uint32_t type = 0;
        };
        inline constexpr const char* kChunkPayloadResourceRootName = "OpenShimChunkPayloads";
        inline constexpr const char* kChunkPayloadModRelativeDirName = "chunkMeshes";
        inline constexpr const char* kChunkPayloadModRelativeDirNameAlt = "Chunks";
        bool AcquireChunkLogSlot();
        void LogChunkDiagnostic(const char* component, const wchar_t* fmt, ...);
        extern char g_ActiveFragmentSourceOdfName[16];
        extern std::unordered_map<std::string, bool> g_ChunkPayloadMeshExistsCache;
        extern std::unordered_set<std::string> g_ChunkPayloadResolveFailureLogCache;
        extern std::vector<std::filesystem::path> g_ChunkPayloadResourceDirectories;
        extern bool g_EnableChunkMeshProxy;
        extern bool g_TraceChunkEffectRuntime;
        extern bool g_TraceChunkRender;
        std::filesystem::path GetChunkPayloadStockResourceDirectory();
        void RefreshChunkPayloadResourceDirectories();
        std::filesystem::path GetNativeChunkCacheDirectory();
        bool PrepareNativeChunkPayloads(void* entity, char* sourceName = nullptr, size_t capacity = 0);
        void ResetNativeChunkPayloads();
        // Once per process, before WarmNativeChunkCaches: removes obsolete cache
        // versions and expired/over-cap model folders ([General] ChunkCacheMax*).
        void PruneNativeChunkCache();

        // --- SkinnedGibs (skinned_gibs.cpp) --------------------------------
        // Person deaths become rigid per-limb gibs split at runtime from the
        // skinned mesh (or an authored gibs.txt payload), posed at the death
        // frame and simulated by the shim. [General] SkinnedGibs = 0 leaves
        // every path below inert.
        bool IsSkinnedGibsEnabled();
        // [General] FractureOnePiece: craft and buildings whose model is one
        // piece are cut into capped pieces at runtime and thrown like debris
        // (same pool, tick and render path as the gibs, own producer).
        bool IsFractureEnabled();
        // Inside ChunkEffect::FullFragmentObject (outermost call only).
        // Begin captures pose and returns true when this is a person it will
        // gib; End then spawns, hides the body and marks that call's legacy
        // chunks so the proxy renderer skips them.
        // Records that PartialFragmentObject threw stock chunks for obj76's
        // game object, so its FullFragment cut is skipped.
        // shedGeoms: geom names of the chunks the partial fragment created.
        void SkinnedGibsNotePartialFragment(void* obj76, const char* const* shedGeoms, size_t shedCount);
        bool SkinnedGibsBeginFullFragment(void* chunkEffect, void* obj76, const float* velocity);
        // FracturePerPart (off by default, never in MP): inside a partial
        // fragment, right after CreateChunk threw geomName's stock chunk as
        // entry createdIndex, cut that part alone (its bone subtree, minus the
        // parts in shedGeoms thrown earlier in the same walk) and throw the
        // pieces instead. Only that chunk entry is suppressed; the hull stays
        // visible. True only when pieces spawned. shedIncomplete: an earlier
        // chunk of the walk could not be named, so the cut fails closed.
        bool SkinnedGibsReplacePartialChunk(void* chunkEffect, void* obj76, const char* geomName,
                                            uint32_t createdIndex, const float* velocity,
                                            const char* const* shedGeoms, size_t shedCount, bool shedIncomplete);
        void SkinnedGibsEndFullFragment(void* chunkEffect);
        void TickSkinnedGibs(void* chunkEffect, float dt);
        void SubmitSkinnedGibsToRenderQueue(void* renderQueue);
        // True when the entity belongs to an active gib slot (diagnostics only).
        bool IsSkinnedGibEntity(const void* entity);
        void ForgetSkinnedGibSceneResources(const wchar_t* reason);
        void DeactivateSkinnedGibs(const wchar_t* reason);
        // SceneManager::destroyAllEntities is about to free the pool's entities.
        void DestroySkinnedGibSceneObjects(void* sceneManager, const wchar_t* reason);
        // Mission entered (true) or left (false) simulation: arms or stops the
        // per-mission fracture first-use prewarm, driven from TickSkinnedGibs.
        void NotifyFracturePrewarmMissionRunState(bool running);
        void NotifyFracturePrewarmSceneEntitiesDestroyed();
        // PathBlockFaces (path_block.cpp): forget the per-mission blocker
        // registry and ODF cache. No-op when the hook is not installed.
        void ResetPathBlockState(const wchar_t* reason);
        bool IsSkinnedGibSuppressedChunk(const uint8_t* objectBytes, const void* geomRef);
        // Writes the default openshim_gib_flesh.material into the chunk cache
        // root unless a payload directory overrides it. Must run before the
        // payload resource group is initialised.
        void EnsureSkinnedGibFleshMaterial(
            const std::filesystem::path& cacheRoot,
            const std::vector<std::filesystem::path>& payloadDirectories);

        // ShellCasings (shell_casings.cpp): cosmetic casings ejected by
        // cannon-like weapons, simulated and drawn by the shim. [General]
        // ShellCasings = 0 leaves every path below inert.
        bool IsShellCasingsEnabled();
        void TickShellCasings(float dt);
        void SubmitShellCasingsToRenderQueue(void* renderQueue);
        bool IsShellCasingEntity(const void* entity);
        // Gib, casing, chunk-proxy, and generic-chunk-batch objects all hang
        // off the root scene node, so Ogre's own traversal already queues
        // them. Manual submission queued each one again on every world
        // render-queue pass (#793, #1662). OPENSHIM_POOL_MANUAL_SUBMIT=1
        // restores it for all pools (OPENSHIM_CHUNK_MANUAL_SUBMIT=1 for
        // chunks only) for A/B comparison.
        bool ShimPoolManualSubmitEnabled();
        // OPENSHIM_POOL_SUBMIT_CENSUS=1 (ogre_entity_frustum_cull.cpp): counts
        // render-queue submissions of gib/casing/chunk/chunk-batch objects by
        // path. Needs the submission hooks installed.
        extern bool g_PoolSubmitCensusEnabled;
        void NotePoolManualSubmit(bool casing);
        void NoteChunkManualSubmit(bool batch);
        bool IsChunkProxyEntity(const void* entity);
        bool IsGenericChunkBatchObject(const void* movableObject);
        void ForgetShellCasingSceneResources(const wchar_t* reason);
        void DeactivateShellCasings(const wchar_t* reason);
        void DestroyShellCasingSceneObjects(void* sceneManager, const wchar_t* reason);
        // Writes the generated casing mesh and its default materials into
        // the chunk cache root (materials yield to a payload pack's own).
        // Must run before the payload resource group is initialised.
        void EnsureShellCasingAssets(
            const std::filesystem::path& cacheRoot,
            const std::vector<std::filesystem::path>& payloadDirectories);

        // The producer rally beacon's generated mesh and materials, same
        // rules (producer_rally_points.cpp). Run before the group initialises.
        void EnsureRallyBeaconAssets(
            const std::filesystem::path& cacheRoot,
            const std::vector<std::filesystem::path>& payloadDirectories);

        // LaserSight (laser_sight.cpp): an optional beam from the player
        // vehicle's selected weapon. [General] LaserSight = 0 leaves it inert.
        // TickLaserSight runs from the world render-queue hook; the teardown
        // calls mirror the ShellCasings ones above.
        void TickLaserSight();
        void ReloadLaserSightConfig();
        void ForgetLaserSightSceneResources(const wchar_t* reason);
        void DestroyLaserSightSceneObjects(void* sceneManager, const wchar_t* reason);
        void DeactivateLaserSight(const wchar_t* reason);
        // OpenShimSetLaserSightMode/OpenShimGetLaserSightMode backing (0 =
        // default, network games off; 1 = allowed in network games).
        int SetLaserSightMode(int mode);
        int GetLaserSightMode();
        // Writes the generated beam mesh, texture, shader and material into
        // the chunk cache root. Must run before the payload group initialises.
        void EnsureLaserSightAssets(
            const std::filesystem::path& cacheRoot,
            const std::vector<std::filesystem::path>& payloadDirectories);

        // Shim-owned mesh objects on the chunk payload group
        // (chunk_proxy_render.cpp), independent of ChunkMeshes.
        bool EnsureSkinnedGibResourceLocations();
        bool CreateShimOwnedMeshObject(const char* meshName, void*& outSceneManager, void*& outNode, void*& outEntity);
        // The same for a stock mesh (in an engine resource group): skips the
        // chunk payload group registration. Created hidden.
        bool CreateShimOwnedStockMeshObject(const char* meshName, void*& outSceneManager, void*& outNode, void*& outEntity);
        bool ReplaceShimOwnedMeshEntity(void* sceneManager, void* node, void*& entity, const char* meshName);
        bool SetShimOwnedObjectTransform(
            void* node,
            void* entity,
            const float position[3],
            const float orientationWxyz[4],
            const float scale[3]);
        void HideShimOwnedObject(void* node, void* entity);
        // setVisible(false) only: the node keeps its transform. For the pools'
        // draw-distance cull; SetShimOwnedObjectTransform shows it again.
        void HideShimOwnedEntity(void* entity);
        // Derived position and vertical FOV (radians) of the main view camera
        // (the auto-created window's viewport 0), in the same Ogre world space
        // as the pool nodes.
        bool TryGetMainViewCamera(float position[3], float* fovYRadians);
        // The main view's Ogre::Camera, or null; read it once per tick.
        void* GetMainViewCameraObject();
        // Camera::isVisible(Sphere) in the pool nodes' Ogre world space. False
        // when the test could not run (visible is then left as it was).
        bool IsSphereInCameraView(void* camera, const float center[3], float radius, bool& visible);
        void DestroyShimOwnedMeshObject(void* sceneManager, void* node, void* entity);
        // Creates a detached (no node, never rendered) entity of the mesh in
        // the current scene and destroys it at once, leaving the mesh and its
        // materials loaded. False when anything failed.
        bool PrewarmShimOwnedMesh(const char* meshName);
        bool SubmitShimOwnedEntityToRenderQueue(void* sceneManager, void* entity, void* renderQueue);

        // Gib payloads (native_chunk_runtime.cpp). Runtime pieces sit in their
        // bone's bind frame (offset = centre in that frame); authored pieces
        // sit in model space (offset = pivot), and are placed through the
        // bone's skinning transform instead.
        struct SkinnedGibPieceInfo
        {
            std::string resource;
            std::string boneName;
            uint16_t bone = 0;
            float offset[3] = {};
            float radius = 0.0f;
            bool weapon = false;
        };
        struct SkinnedGibModelInfo
        {
            bool authored = false;
            std::string source;
            // Fracture models only; -1 when unknown (not recorded in the cache).
            int capLoops = -1;
            int openLoops = -1;
            std::vector<SkinnedGibPieceInfo> pieces;
        };
        bool TryCaptureEntityMeshIdentity(
            void* entity,
            char* outName,
            size_t nameCapacity,
            char* outGroup,
            size_t groupCapacity);
        bool PrepareSkinnedGibPayloads(const std::string& meshName, const std::string& group, SkinnedGibModelInfo& out);
        // FractureOnePiece: pieces for a whole model, cached under
        // fracture/v1/<hash>/; a model too small or too sparse to cut
        // is cached as a negative result and returns false. cachedOnly never
        // runs the cutter: a cache miss returns false and is not remembered.
        // excludeBones (geom/bone names) are left out of the cut, cached apart.
        // includeBones, when non-empty, cuts only those parts (cached apart).
        // pending, when given, sends a cold cut to a background thread: the call
        // returns false with *pending set, and a later call loads the result.
        bool PrepareFracturePayloads(const std::string& meshName, const std::string& group, SkinnedGibModelInfo& out,
                                     bool cachedOnly = false, const std::vector<std::string>& excludeBones = {},
                                     const std::vector<std::string>& includeBones = {}, bool* pending = nullptr);
        void ResetSkinnedGibPayloads();
        bool TryResolveGeneratedStockChunkFallback(const char* seed, char* out, size_t capacity);
        bool TryResolveNativeChunkPayload(const char* mesh, const char* geom,
            char* out, size_t capacity, bool& handled);
        // Once per new chunk: move its physical origin onto a generated
        // piece's centre. No-op for stock, external or uncentred payloads.
        // geomRef (optional) is the fragment's legacy geometry, whose
        // node-local bounds cross-check the piece frame in the log.
        bool RecenterNativeChunkObject(uint8_t* objectBytes, const char* payloadMeshName,
            const void* geomRef = nullptr);
        bool TryComputeChunkGeomLocalBounds(const void* geomRef, uint32_t& outCount,
            float outMin[3], float outMax[3]);
        std::string NormalizeChunkPayloadComponentName(const char* value);
        bool TryResolveChunkPayloadMeshResource(
            const ChunkObjectLinkProbe& probe,
            const char* preferredMeshName,
            const char* explicitGeomName,
            char* outMeshName,
            size_t outMeshNameCapacity);
        ChunkVdfAssetInfo& GetChunkVdfAssetInfoForMesh(const char* meshName);
        bool BuildChunkVdfSourceCandidateList(
            const char* meshName,
            const ChunkObjectLinkProbe& source,
            const ChunkObjectLinkProbe& parent,
            const ChunkObjectLinkProbe& sibling,
            const ChunkObjectLinkProbe& child,
            char* outText,
            size_t outTextCapacity);
        void PopulateChunkVdfCandidates(const char* meshName, ChunkObjectLinkProbe& probe);
        bool TryInferChunkMeshNameFromGeom(
            const char* geomName,
            uint32_t classId,
            char* outMeshName,
            size_t outMeshNameCapacity);
        void AppendAllChunkMeshBasesForGeom(
            const char* geomName,
            uint32_t classId,
            std::vector<std::string>& outMeshCandidates);
        bool ResolveChunkCreateMeshContext(
            const ChunkCreateSourceTreeProbe& probe,
            char* outMeshName,
            size_t outMeshNameCapacity);
        bool TryInferChunkMeshNameFromTree(
            const ChunkObjectLinkProbe& source,
            const ChunkObjectLinkProbe& parent,
            const ChunkObjectLinkProbe& sibling,
            const ChunkObjectLinkProbe& child,
            char* outMeshName,
            size_t outMeshNameCapacity);

        // --- Chunk identity (chunk_identity.cpp) -------------------------------
        struct ChunkEffectActiveEntry
        {
            const uint8_t* objectBytes = nullptr;
            uint32_t reserved = 0;
            float timer = 0.0f;
            float velocityX = 0.0f;
            float velocityY = 0.0f;
            float velocityZ = 0.0f;
            float omegaX = 0.0f;
            float omegaY = 0.0f;
            float omegaZ = 0.0f;
        };
        struct ChunkObjectIdentityCacheEntry
        {
            char meshName[48] = {};
            char vdfCandidates[128] = {};
            char geomName[64] = {};
            uint32_t classId = 0;
        };
        struct ChunkResolvedBindingEntry
        {
            char meshName[48] = {};
            char payloadMeshName[128] = {};
            char vdfCandidates[128] = {};
            uint32_t sourceClassId = 0;
            uint32_t sourceRootObjectPtr = 0;
            uint32_t sourceOwnerEntityPtr = 0;
            uint32_t sourceOwnerObjPtr = 0;
            uint32_t sourceGameObjectPtr = 0;
            uint32_t sourceRootGameObjectPtr = 0;
            char sourceGeomName[64] = {};
            // Decided when the chunk is made, while the source craft's name is
            // known; the later simulation updates no longer have it (#1859).
            bool suppressed = false;
            DWORD bindTick = 0;
            DWORD lastSeenTick = 0;
        };
        inline constexpr uintptr_t kChunkEffectActiveCountOffset = 0x8028;
        bool TryGetChunkProxyPosition(const uint8_t* objectBytes, float& outX, float& outY, float& outZ);
        extern char g_ActiveFragmentSourceMeshName[48];
        extern std::unordered_map<uintptr_t, ChunkResolvedBindingEntry> g_ChunkResolvedBindingCache;
        extern DWORD g_ChunkResolvedBindingLastPruneTick;
        extern bool g_EnableChunkProxyDebug;
        bool TryReadInlineAsciiBuffer(
            const void* address,
            size_t maxInlineBytes,
            char* outText,
            size_t outTextCapacity);
        bool TryReadOwnerEntityNames(
            const void* ownerEntity,
            char* outEntityBaseName,
            size_t outEntityBaseNameCapacity,
            char* outOgreFilename,
            size_t outOgreFilenameCapacity,
            char* outResolvedMeshName,
            size_t outResolvedMeshNameCapacity);
        bool TryReadChunkGeomIdentity(
            const uint8_t* objectBytes,
            const void*& outGeomRef,
            char* outGeomName,
            size_t outGeomNameCapacity);
        bool TryReadChunkObjectSummary(
            const uint8_t* objectBytes,
            uint32_t& outClassId,
            uint32_t& outFlags,
            void*& outGeomRef,
            char* outGeomName,
            size_t outGeomNameCapacity,
            void*& outOwner);
        bool CaptureChunkObjectLinkProbe(const uint8_t* objectBytes, ChunkObjectLinkProbe& outProbe);
        void EraseChunkResolvedBinding(const uint8_t* objectBytes);
        bool IsActiveFragmentPieceSuppressed(const char* geomName);
        const ChunkResolvedBindingEntry* FindChunkResolvedBindingEntryForGeom(
            const uint8_t* objectBytes,
            const char* liveGeomName);
        void StoreChunkResolvedBinding(
            const uint8_t* objectBytes,
            const ChunkCreateSourceTreeProbe& sourceTreeProbe);
        void TouchChunkResolvedBinding(const uint8_t* objectBytes);
        void PruneChunkResolvedBindingsIfNeeded();
        void PopulateChunkObjectLinkProbeFromIdentityCache(ChunkObjectLinkProbe& probe);
        bool CaptureChunkCreateSourceTreeProbe(
            const uint8_t* sourceBytes,
            ChunkCreateSourceTreeProbe& outProbe);
        bool TryReadChunkEffectCount(const uint8_t* thisBytes, uint32_t& outCount);
        void LogChunkCreateLifecycle(
            const wchar_t* tag,
            void* thisPtr,
            const uint8_t* sourceBytes,
            const float* positionVec,
            const float* velocityVec,
            uint8_t preserveFlag,
            uint32_t countBefore,
            uint32_t countAfter,
            const ChunkEffectActiveEntry* createdEntry,
            const ChunkCreateSourceTreeProbe* sourceTreeProbe);
        bool TryReadChunkObjectLinks(
            const uint8_t* objectBytes,
            const uint8_t*& outParent,
            const uint8_t*& outSibling,
            const uint8_t*& outChild);
        void RefreshChunkObjectIdentityCacheIfNeeded();

        // --- Chunk proxy rendering (chunk_proxy_render.cpp) --------------------
        // ChunkEffectCreateChunk / ChunkEffectCreateChunklet rows; 0 until the
        // create-path trace binds them.
        extern uint32_t g_ChunkEffectCreateChunkAddr;
        extern uint32_t g_ChunkEffectCreateChunkletAddr;
        struct BzrGeoEntry
        {
            uint32_t packedKey;
            void* handle;
            uint32_t unk8;
            uint32_t unkC;
        };
        struct BzrGeoLookup
        {
            uint32_t count;
            uint32_t unk4;
            uint32_t cachedKey;
            BzrGeoEntry* entries;
        };
        struct ChunkProxyTransform
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
            OgreQuaternion orientation = { 1.0f, 0.0f, 0.0f, 0.0f };
            OgreVector3 scale = { 1.0f, 1.0f, 1.0f };
        };
        struct ChunkProxySlot
        {
            const uint8_t* objectBytes = nullptr;
            const void* geomRef = nullptr;
            char geomName[64] = {};
            void* ownerEntity = nullptr;
            char ownerEntityBaseName[32] = {};
            char ownerOgreFilename[32] = {};
            char proofMeshName[128] = {};
            float positionX = 0.0f;
            float positionY = 0.0f;
            float positionZ = 0.0f;
            bool useEntryPosition = false;
            void* billboard = nullptr;
            void* sceneNode = nullptr;
            void* entity = nullptr;
            void* sceneManager = nullptr;
            void* sourceRootObject = nullptr;
            void* ownerObj = nullptr;
            void* sourceGameObject = nullptr;
            void* sourceRootGameObject = nullptr;
            DWORD lastSeenTick = 0;
            uint16_t cameraNotifyCount = 0;
            uint16_t entityUpdateQueueCount = 0;
            uint16_t renderQueueAddCount = 0;
            ChunkProxyTransform genericBatchTransform = {};
            uint8_t genericBatchKind = 0;
            bool active = false;
            bool billboardAssigned = false;
            bool meshAssigned = false;
            bool genericBatchTransformReady = false;
        };
        inline constexpr uint32_t kClassIdChunk = 53;
        extern bool g_AllowUnsafeSteamChunkCreateHooks;
        extern InlineDetour32 g_ChunkEffectCreateChunkDetour;
        extern InlineDetour32 g_ChunkEffectCreateChunkletDetour;
        extern bool g_ChunkEffectCreateHooksInstalled;
        extern bool g_ChunkEffectCreateHooksLogged;
        extern bool g_ChunkEffectCreateHooksMismatchLogged;
        extern ULONGLONG g_ChunkEffectCreateHooksReadyTick;
        extern bool g_ChunkEffectCreateHooksWaitLogged;
        extern bool g_ChunkEffectFragmentHooksInstalled;
        extern InlineDetour32 g_ChunkEffectFullFragmentDetour;
        extern InlineDetour32 g_ChunkEffectPartialFragmentDetour;
        extern bool g_ChunkMeshProxyFailureLogged;
        extern bool g_ChunkMeshProxyInitLogged;
        extern DWORD g_ChunkMeshProxyLastRetryTick;
        extern bool g_ChunkMeshProxyWaitLogged;
        extern std::unordered_map<uintptr_t, uint32_t> g_ChunkObservedClassIds;
        extern bool g_ChunkPayloadResourceLocationsAttempted;
        extern bool g_ChunkPayloadResourceLocationsFailureLogged;
        extern bool g_ChunkPayloadResourceLocationsLogged;
        extern bool g_ChunkPayloadResourceLocationsReady;
        extern void* g_ChunkProxyBillboardSet;
        extern uint32_t g_ChunkProxyCapacity;
        extern float g_ChunkProxyDebugSize;
        extern bool g_ChunkProxyFailureLogged;
        extern bool g_ChunkProxyInitLogged;
        extern DWORD g_ChunkProxyLastRetryTick;
        extern std::vector<ChunkProxySlot> g_ChunkProxySlots;
        extern bool g_ChunkProxyWaitLogged;
        extern uint32_t g_ChunkTraceEntryLimit;
        extern bool g_EnableGenericChunkBatch;
        extern bool g_ForceGenericChunkBatchFailure;
        extern bool g_ForceGenericChunkNonUnitScale;
        extern std::string g_GenericChunkBatchBuiltMaterial;
        extern uint64_t g_GenericChunkBatchBuiltVersion;
        extern int g_GenericChunkBatchEligibility[2];
        extern int g_StockFallbackBatchEligibility[2];
        void ObserveChunkWorldQueueDriver();
        bool ChunkWorldQueueDriverIsActive();
        void WarmNativeChunkCaches();
        extern DWORD g_GenericChunkBatchLastLogTick;
        extern void* g_GenericChunkBatchManualObject;
        extern bool g_GenericChunkBatchRateDiagnostics;
        extern bool g_GenericChunkBatchReuseEnabled;
        extern bool g_GenericChunkBatchReuseObserveOnly;
        extern bool g_GenericChunkBatchRuntimeAvailable;
        extern void* g_GenericChunkBatchSceneManager;
        extern void* g_GenericChunkBatchSceneNode;
        extern bool g_GenericChunkBatchSectionCreated;
        extern bool g_GenericChunkBatchVisible;
        extern uint32_t g_LastChunkEffectLoggedCount;
        extern bool g_TraceChunkRenderVerbose;
        extern bool g_ChunkEventLogging;
        int FindChunkGeoEntryByKey(const BzrGeoLookup* lookup, uint32_t key);
        int FindFirstChunkGeoEntryWithHandle(const BzrGeoLookup* lookup);
        void MaybeLogDx11EnhancedLightingState();
        void SubmitChunkProxiesToRenderQueue(void* renderQueue);
        void TrackChunkProxyDebugObject(
            const uint8_t* objectBytes,
            uint32_t objectType,
            const void* activeHandle,
            const BzrGeoLookup* lookup);
        bool TryReadChunkEffectEntry(
            const uint8_t* thisBytes,
            uint32_t index,
            ChunkEffectActiveEntry& outEntry);
        void LogChunkEffectRuntimeSample(void* thisPtr, float dt);
        void TrackChunkEffectActiveEntries(void* thisPtr);
        void ReleaseChunkProxiesMissingFromActiveList(void* thisPtr);
        void NoteChunkClassTransition(const uint8_t* objectBytes, uint32_t classId);
        void LogChunkResolveSnapshot(
            const char* stage,
            const char* reason,
            const uint8_t* objectBytes,
            uint32_t variant,
            uint32_t stockResolved,
            const void* activeBefore,
            const void* activeAfter,
            const BzrGeoLookup* lookup,
            int selectedIndex,
            uint32_t selectedKey);
        void InstallChunkEffectCreateHooksIfRequested();
        void InstallChunkFragmentWalkHooksIfRequested();

        extern volatile long g_ChunkRenderLogBudget;

        // --- Chunk engine hooks (chunk_engine_hooks.cpp) -----------------------
        extern bool g_EnableChunkRenderFallback;
        extern bool g_EnablePartialFragmentBoneCollapse;

        // --- DynamicGeometry hooks (dynamic_geometry_hooks.cpp) ----------------
        extern InlineDetour32 g_DynamicGeometryPrepareDetour;

        // --- Satellite view limits (satellite_view_limits.cpp) ---------------
        extern float g_SatelliteZoomOutMultiplier;
        extern float g_SatelliteZoomOutMultiplierBaseline;
        extern float g_SatellitePanSpeedMultiplier;
        extern float g_SatellitePanSpeedMultiplierBaseline;
        float ClampSatelliteMultiplier(float value);
        void RefreshSatelliteViewState();
        void RevertSatelliteViewToBaseline();

        // --- Jump-snipe crouch fix (jump_snipe_crouch.cpp) -------------------
        extern bool g_JumpSnipeCrouchEnabled;
        extern bool g_JumpSnipeCrouchBaselineEnabled;
        void RefreshJumpSnipeCrouchPatchState();
        void RevertJumpSnipeCrouchToBaseline();

        // --- Under-attack alert and reticle popup (alert_reticle_modes.cpp) --
        extern bool g_UnderAttackAlertConfigInitialized;
        extern bool g_TargetReticlePopupConfigInitialized;
        void InitializeUnderAttackAlertConfig();
        void RevertUnderAttackAlertToBaseline();
        void ResetUnderAttackAlertCooldown();
        void InitializeTargetReticlePopupConfig();
        void RevertTargetReticlePopupToBaseline();

        // --- Ordnance velocity inheritance (ordnance_velocity.cpp) -----------
        extern bool g_OrdnanceVelocityInheritanceEnabled;
        extern bool g_OrdnanceVelocityInheritanceBaselineEnabled;
        void RefreshOrdnanceVelocityInheritanceState();
        void RevertOrdnanceVelocityInheritanceToBaseline();

        // --- Radar layout and size scale (radar_layout.cpp) ------------------
        extern bool g_RadarLayoutHookInstalled;
        extern float g_RadarSizeScale;
        extern float g_RadarSizeScaleBaseline;
        void InstallRadarLayoutHookIfPossible();
        float ClampRadarSizeScaleSetting(float scale);
        void RefreshRadarSizeScaleState();
        void RevertRadarSizeScaleToBaseline();

        // --- BZRNet route, UDP port and nickname (bzrnet_settings.cpp) -------
        inline constexpr size_t kBzrNetNicknameCapacity = 0x80; // last byte kept NUL
        void InitializeBzrNetConfig();
        int GetBzrNetUdpPort();
        bool IsBzrNetForceRelayActive();
        bool ReadBzrNetNickname(char* out, size_t outSize);
        BzrNetNicknameResult ApplyBzrNetNicknameAuthoritative(
            const char* requestedValue, const char* source);
        // Multiplayer pre-lobby apply: persists like the authoritative path,
        // sends no live keys, recycles an authorised control connection.
        // Both apply paths treat an empty value as "clear the override and
        // use the platform account name".
        BzrNetNicknameResult ApplyBzrNetNicknameForPreLobby(const char* nickname);
        // The stock /nickname= launch argument, if the command line has one.
        bool TryGetLaunchOptionNickname(std::string& out);
        const char* BzrNetNicknameResultName(BzrNetNicknameResult result);
        bool IsAcceptedBzrNetNicknameResult(BzrNetNicknameResult result);

        // --- Global and unit turbo (global_turbo.cpp) ------------------------
        extern bool g_GlobalTurboConfigInitialized;
        void InitializeGlobalTurboConfig();
        void InstallUnitTurboHooksIfPossible();
        void RefreshGlobalTurboPatchState();
        void RevertGlobalTurboToBaseline();

        // --- Sun flare soft occlusion (sun_flare_occlusion.cpp) --------------
        void InitializeSunFlareOcclusionConfig();

        // --- No damage slowdown (no_damage_slowdown.cpp) ---------------------
        void InitializeNoDamageSlowdownConfig();
        void ReloadNoDamageSlowdownConfig();
        void RefreshNoDamageSlowdownState();
        void InitializeModSubfoldersConfig();
        void ReloadModSubfoldersConfig();
        void SetSuppressModSubfolderExpansion(bool suppress);
        void InitializeMpWhitelistTgaConfig();
        void ReloadMpWhitelistTgaConfig();

        // --- MP free camera block (mp_block_freecam.cpp) ---------------------
        void InitializeMpBlockFreeCam();

        // --- Workshop map download in the MP lobby (lobby_workshop_download.cpp) ---
        void InstallLobbyWorkshopDownloadIfPossible();
        // --- GOG Steam Workshop auto-download (gog_workshop_download.cpp) ---
        void InstallGogWorkshopDownloadIfPossible();
        void ShutdownGogWorkshopDownload();
        // Guest net-info "Map:" line: Ready, Downloading N%, Missing, or "-" before the map check.
        std::string FormatLobbyWorkshopMapLine();
        // Warns in openshim.log when a lobby map starts without one of its required
        // Workshop items (lobby_workshop_download.cpp). missionFile: e.g. "xthilwar.bzn".
        void LogMissingWorkshopRequirementsForMission(const char* missionFile);
        // --- SeismicWave extent clamp (seismic_wave_extent_clamp.cpp) --------
        void InitializeSeismicWaveExtentClampConfig();
        // --- SeismicWave walkerVelocityScale (seismic_walker_velocity_scale.cpp)
        void InitializeSeismicWalkerVelocityScale();

        // --- DynamicMain allocator guard (dynamic_alloc_guard.cpp) ------------
        void InitializeDynamicAllocGuardConfig();

        // --- Lua callback alert deferral (lua_callback_alert_defer.cpp) ------
        void InitializeDeferLuaCallbackAlertConfig();
        void InstallEngineAlertLogIfPossible();

        // --- AI construction counter repair (ai_construction_counter_repair.cpp)
        void InitializeAiConstructionCounterRepairConfig();

        // --- AI stranded credit (ai_stranded_credit.cpp) ----------------------
        // [Fixes] AIStrandedCredit, default ON, single-player only.
        void InitializeAiStrandedCreditConfig();
        // Mission-scoped network-game opt-in (SDK OpenShimSetAiStrandedCreditAllowedInNetwork).
        bool SetAiStrandedCreditNetworkAllowed(bool allowed);
        // Mission end / EXU reset: clears the opt-in and the per-team stall clocks.
        void ResetAiStrandedCreditMission();

        // --- Armory powerup targeting (powerup_ai_name.cpp) -------------------
        // [Fixes] ArmoryPowerupTargeting, default ON.
        void InitializePowerupAiNameConfig();
        void InitializeSunTeardownKeepConfig();
        void InitializeTurretRemoteAimConfig();
        // Mission-scoped network-game opt-in (SDK OpenShimSetArmoryPowerupTargetingNetworkEnabled).
        bool SetPowerupAiNameNetworkAllowed(bool allowed);
        void ResetPowerupAiNameMission();

        // --- AI build ledger trace (ai_build_ledger_trace.cpp) ---------------
        // [Diagnostics] TraceAIBuildLedger, default OFF, read-only.
        void InitializeAiBuildLedgerTraceConfig();
        void TickAiBuildLedgerTrace();

        // --- Unit VO queue policy (unit_vo.cpp) ------------------------------
        extern bool g_UnitVoConfigInitialized;
        void InitializeUnitVoConfig();
        void InstallUnitVoQueueHooksIfPossible();
        void RevertUnitVoToBaseline();

        // --- Pilot team restore on boarding (pilot_team_restore.cpp) ----------
        void RefreshPilotTeamRestoreState();
        void RevertPilotTeamRestoreToBaseline();

        // --- Player pilot flashlight (pilot_flashlight.cpp) ------------------
        extern bool g_PilotFlashlightConfigInitialized;
        void InitializePilotFlashlightConfig();
        void RefreshPilotFlashlightState();
        void RevertPilotFlashlightToBaseline();
        void ForgetPilotFlashlight(const wchar_t* reason);
        void PilotFlashlightNotifyMissionRunStateChanged(bool enteringSimulation);
        void PilotFlashlightNotifySceneEntitiesDestroyed();
        // Marks every cached light list dirty when the engine replaces the sun.
        void WatchSunLightReplacement();
        // True when this is the light the engine currently uses as the sun.
        bool IsSceneSunLight(const void* light);
        bool IsPilotOnFoot(void* player);
        // Options whose native hook failed closed; the Options menu shows them Unavailable.
        // Both take string literals (stored by pointer). Reason is null when not failed.
        void MarkOptionHookFailed(const char* iniKey, const char* why);
        void ClearOptionHookFailed(const char* iniKey);
        const char* OptionHookFailureReason(const char* iniKey);
    }
}
