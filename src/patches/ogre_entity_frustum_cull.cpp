// SPDX-License-Identifier: MIT
//
// Copyright (C) 2026 BZR Open Shim contributors
//
// Craft visibility: restoring finite Ogre bounds, and the superseded private
// frustum test kept beside it as a fallback.
//
// The defect
// ----------
// Battlezone 98 Redux gives craft meshes an infinite Ogre bounding box at
// runtime. Measured, from the opt-in census below:
//
//     type=Ogre::Entity extent=2 meshExtent=2 sampleMesh=avtank.mesh
//
// `extent=2` is `AxisAlignedBox::EXTENT_INFINITE`, and `meshExtent=2` places it
// on `Mesh::getBounds()` itself rather than on an attachment. The shipped asset
// is fine -- `avtank.mesh` declares min=(-3.16,-0.06,-3.74) max=(3.16,2.76,2.96)
// in its M_MESH_BOUNDS chunk -- so something overwrites those bounds after load.
// Terrain entities keep finite bounds (`RenderableTileCluster_*`, extent=1).
//
// That "something" is now known exactly, and the block comment above
// MeshSetBoundsHook carries the full call-site derivation: Redux's first-person
// view entity builder at 0x0067E5A0 writes an unconditional never-cull box onto
// the mesh it is given, and for craft that ship no dedicated cockpit model it is
// given the craft's *own* mesh name. Ogre::Mesh is a shared resource, so a
// cockpit's "always visible" policy lands on the mesh every world instance of
// that craft renders from.
//
// Ogre's frustum test short-circuits on an infinite box ("Infinite boxes always
// visible"), and `SceneNode::_updateBounds` merges object boxes into the node's,
// so an infinitely bounded object also makes its scene node infinite. Both the
// node-level test in `SceneNode::_findVisibleObjects` and any per-object test
// therefore always pass. Redux additionally runs `DefaultSceneManager`, whose
// `RenderQueue::processVisibleObject` performs no frustum test of its own.
//
// Measured consequence, static camera, DX11, 20 tanks, profiler enabled:
//
//     orientation=facing (all 20 in view)   avtank00 high-pssm  20.6 submits/f
//     orientation=away   (all 20 BEHIND)    avtank00 high-pssm  20.6 submits/f
//
// Identical. Every craft in the mission is submitted to the main camera every
// frame no matter where the camera points, and every craft is submitted to every
// PSSM cascade as well.
//
// Two repairs live in this file
// -----------------------------
// 1. RESTORED BOUNDS ([Fixes] RestoreCraftBounds, default ON) -- the current
//    architecture. `Mesh::_setBounds` substitutes a finite box, derived from the
//    serializer's own M_MESH_BOUNDS box, on exactly the meshes that were handed
//    an infinite one. Ogre's native visibility traversal then works normally.
//    Nothing else is patched: with this path alone, `processVisibleObject` and
//    `Entity::_updateRenderQueue` keep their stock instruction stream.
//
// 2. PRIVATE FRUSTUM CULL (on by default, `OPENSHIM_DISABLE_ENTITY_FRUSTUM_
//    CULLING=1` to disable) -- the first repair experiment, retained as a
//    fallback. It modifies no Ogre state: the last finite box each mesh was
//    given is remembered, inflated by a margin, transformed by the entity's node
//    transform, and tested with Ogre's own `Camera::isVisible`; an entity that
//    fails is suppressed by making `Entity::_updateRenderQueue` a no-op for that
//    one object.
//
// Enabling restoration stands the private cull down, so the two never overlap
// unless `OPENSHIM_FRUSTUM_CULL_WITH_RESTORE=1` asks for both.
//
// Why restoration is preferred, measured on identical workloads:
//
//   * the two reach *identical* main-view decisions -- 21.0 craft submitted by
//     both with everything on screen, 1.0 by both with the camera turned away;
//   * only restoration fixes shadow traversal, which the private cull cannot
//     touch without reimplementing PSSM cascade fitting. Per-cascade craft
//     submissions at idle 20 go from 63/63/63 to 3/60/14.3, using Ogre's own
//     cascade volumes and intersection test;
//   * total submissions fall 23-73% against stock depending on workload, versus
//     0-26% for the private cull.
//
// An earlier version of this file justified *not* restoring the bounds on the
// grounds that Redux might depend on infinite craft bounds for scene queries
// such as targeting or picking. That justification was wrong and is withdrawn.
// Ogre is the renderer; the legacy Battlezone engine owns physics, collision,
// AI, targeting and weapons. The executable imports no Ogre scene-query factory,
// and -- since SceneManager's factories are virtual and could have been reached
// through the vtable without an import -- the five factory slots were located in
// OgreMain's SceneManager vtable (0x354 createAABBQuery, 0x358 createSphereQuery,
// 0x35C createPlaneBoundedVolumeQuery, 0x360 createRayQuery, 0x364
// createIntersectionQuery) and every one of the executable's 171,727 decoded
// instructions was checked: no instruction anywhere references any of those five
// displacements on any register. No Ogre scene query is ever created, so an Ogre
// bounding box cannot feed a gameplay decision.
//
// Deliberate scope limits on the private cull, unchanged:
//
//   * Main-camera traversals only (`onlyShadowCasters == false`). Shadow passes
//     are counted but never culled, so every cascade, every caster and every
//     cascade transition is bit-identical to stock.
//   * Entities only. Particle systems, billboard sets and manual objects keep
//     their exact stock submission behaviour.
//   * Suppression runs while the original `processVisibleObject` runs in full,
//     so the `visibleBounds->merge()` bookkeeping that feeds PSSM cascade
//     fitting is bit-identical by construction rather than replicated.
//
// Skipping `Entity::_updateRenderQueue` also skips the `updateAnimation()` call
// at its tail. That is correct rather than incidental: an entity animates iff it
// is submitted to at least one camera, and shadow passes never cull here, so any
// entity that casts a shadow still animates.
//
// Fail-safe throughout: unresolved exports or a byte-guard mismatch stand both
// features down permanently; a null box, an infinite box with no remembered
// asset bounds, a missing node transform, a mesh with no recorded asset box, or
// a fault anywhere in either decision all fall through to exactly what Redux
// asked for.
//
// Controls:
//   OPENSHIM_DISABLE_RESTORE_CRAFT_BOUNDS=1     keep stock infinite bounds
//                                               ([Fixes] RestoreCraftBounds = 0)
//   OPENSHIM_RESTORE_CRAFT_BOUNDS_SCALE=<k>     centre inflation, default 2.0
//   OPENSHIM_RESTORE_CRAFT_BOUNDS_SCOPE=all     do not exempt *_c/*_fp/*_cockpit
//   OPENSHIM_RESTORE_CRAFT_BOUNDS_MODE=observe  decide and trace, change nothing
//   OPENSHIM_RESTORE_CRAFT_BOUNDS_MODE=infinite substitute infinite writes only
//   OPENSHIM_BOUNDS_TRACE=1                     bounded per-mesh call-site trace
//   OPENSHIM_FRUSTUM_CULL_WITH_RESTORE=1        run both mechanisms
//   OPENSHIM_DISABLE_ENTITY_FRUSTUM_CULLING=1   disable the private cull
//   OPENSHIM_FRUSTUM_CULL_MARGIN=<float>        private-cull half-extent margin
//                                               (default 0.25 = 25%)
//   OPENSHIM_FRUSTUM_CULL_CENSUS=1              per-type bounds census at 1 Hz
//   OPENSHIM_ENABLE_FOG_DISTANCE_CULL=1         skip main-view submission past
//                                               full fog ([Fixes] FogDistanceCull
//                                               = 1, default off)
//   OPENSHIM_SCRAP_SHADOW_DISTANCE=<m>          [Fixes] ScrapShadowDistance
//   OPENSHIM_SCRAP_GLOW=0                       leave scrap out of the glow pass
//                                               ([Fixes] ScrapGlow, default 1)
//   OPENSHIM_SCRAP_DRAW_DISTANCE=<m>            [Fixes] ScrapDrawDistance

// ---------------------------------------------------------------- state -----

#include "bzr_hooks.h"
#include "bzr_object_layout.h"
#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "game_state.h"
#include "openshim_ini.h"
#include "openshim_preset_migration.h"
#include "openshim_assets.h"
#include "terrain_proxy.h"
#include "terrain_tile_blend.h"
#include "bzr_options_ui.h"
#include "remembered_mesh_bounds_table.h"
#include "scrap_render_policy.h"
#include "patches.h"
#include "patcher.h"
#include "fog_wake_feature.h"
#include "mp_vehicle_preview_fix.h"
#include "shim_log.h"
#include "log_rate_limit.h"
#include "x86_length.h"
#include "ogre_shader_cache.h"
#include "ogre_enhanced_light_selection.h"
#include "render_effect_intent.h"
#include "render_profile_runtime.h"
#include "native_ui.h"
#include "../engine/native_ui_validation.h"
#include "ogre_animation_profiler.h"
#include "ogre_profiler_algorithms.h"
#include "weapon_convergence.h"
#include "headlight_falloff.h"
#include "shadow_far_distance.h"
#include "fog_distance_cull.h"
#include "sun_flash.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "pond_class_label.h"
#include "animation_rate_lod.h"
#include "battle_render_pass_opt.h"
#include "fog_distance_cull.h"
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <intrin.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
bool g_EntityFrustumCullEnabled = false;
static bool g_EntityFrustumCullInstalled = false;
static bool g_EntityFrustumCullStoodDown = false;
bool g_FrustumCullCensusEnabled = false;
static float g_FrustumCullMargin = 0.25f;

// ------------------------------------------------ restored craft bounds -----
//
// Instead of emulating culling privately, repair the renderer state that made
// culling impossible. Default ON ([Fixes] RestoreCraftBounds); the switch table
// in bzr_hooks.cpp sets this before install. See the block comment above
// MeshSetBoundsHook for the located call site and the reasoning, and
// reverse_engineering/notes/craft_bounds_architecture_20260822.md for the evidence.
bool g_RestoreCraftBoundsEnabled = false;
static float g_RestoreCraftBoundsScale = 2.0f;
static bool g_RestoreCraftBoundsAllMeshes = false;
static bool g_RestoreCraftBoundsPin = true;
// Observe-only: run the whole decision and trace it, but hand Ogre exactly what
// Redux asked for. This is how the stock call site was characterised without
// perturbing the behaviour being characterised.
static bool g_RestoreCraftBoundsObserveOnly = false;
bool g_BoundsTraceEnabled = false;

// Set only while the original processVisibleObject runs for an object this pass
// decided to cull. Thread-local because Ogre's render traversal is not
// contractually single-threaded even though Redux drives it from one thread.
static thread_local bool t_EntityFrustumCullSuppress = false;

// OPENSHIM_POOL_SUBMIT_CENSUS=1: how often shim-owned gib/casing entities
// reach Entity::_updateRenderQueue, split into Ogre's own scene traversal
// (processVisibleObject, main and shadow passes) and the pools' manual
// submit from the world render-queue hook. Diagnostic only.
bool g_PoolSubmitCensusEnabled = false;
static thread_local int t_PoolCensusTraversalKind = 0; // 0 none, 1 gib, 2 casing
static uint32_t g_PoolCensusManual[2] = {};
static uint32_t g_PoolCensusTraversalMain[2] = {};
static uint32_t g_PoolCensusTraversalShadow[2] = {};
static uint32_t g_PoolCensusQueuedTraversal[2] = {};
static uint32_t g_PoolCensusQueuedOther[2] = {};
static uint32_t g_PoolCensusLastTick = 0;

void NotePoolManualSubmit(bool casing)
{
    ++g_PoolCensusManual[casing ? 1 : 0];
}

static int ClassifyPoolEntity(const void* entity)
{
    if (IsSkinnedGibEntity(entity))
        return 1;
    if (IsShellCasingEntity(entity))
        return 2;
    return 0;
}

static void ReportPoolSubmitCensusIfDue()
{
    const uint32_t now = GetTickCount();
    if (!g_PoolCensusLastTick)
        g_PoolCensusLastTick = now;
    if (now - g_PoolCensusLastTick < 5000)
        return;
    g_PoolCensusLastTick = now;
    LogShimA(
        LogLevel::Info,
        "frustumcull",
        "[POOLSUBMIT] 5s gib manual=%u travMain=%u travShadow=%u queuedTrav=%u queuedOther=%u | "
        "casing manual=%u travMain=%u travShadow=%u queuedTrav=%u queuedOther=%u",
        g_PoolCensusManual[0], g_PoolCensusTraversalMain[0], g_PoolCensusTraversalShadow[0],
        g_PoolCensusQueuedTraversal[0], g_PoolCensusQueuedOther[0],
        g_PoolCensusManual[1], g_PoolCensusTraversalMain[1], g_PoolCensusTraversalShadow[1],
        g_PoolCensusQueuedTraversal[1], g_PoolCensusQueuedOther[1]);
    std::memset(g_PoolCensusManual, 0, sizeof(g_PoolCensusManual));
    std::memset(g_PoolCensusTraversalMain, 0, sizeof(g_PoolCensusTraversalMain));
    std::memset(g_PoolCensusTraversalShadow, 0, sizeof(g_PoolCensusTraversalShadow));
    std::memset(g_PoolCensusQueuedTraversal, 0, sizeof(g_PoolCensusQueuedTraversal));
    std::memset(g_PoolCensusQueuedOther, 0, sizeof(g_PoolCensusQueuedOther));
}

using FnOgreProcessVisibleObject =
    void(__thiscall*)(void*, void*, void*, bool, void*);
using FnOgreEntityUpdateRenderQueueBody = void(__thiscall*)(void*, void*);
using FnOgreMeshSetBounds = void(__thiscall*)(void*, const void*, bool);
using FnOgreMeshDestructor = void(__thiscall*)(void*);
using FnOgreCameraIsVisibleBox = bool(__thiscall*)(void*, const void*, void*);
using FnOgreMovableGetWorldBoundingBox = const void*(__thiscall*)(void*, bool);
using FnOgreMovableGetFullTransform = const void*(__thiscall*)(const void*);
using FnOgreEntityGetMeshPtr = const void*(__thiscall*)(const void*);
using FnOgreMeshGetBoundsQuery = const void*(__thiscall*)(const void*);
using FnOgreResourceGetName = const std::string&(__thiscall*)(const void*);
using FnOgreAabbCtor6 =
    void*(__thiscall*)(void*, float, float, float, float, float, float);
using FnOgreMovableGetParentSceneNode = const void*(__thiscall*)(const void*);
using FnOgreNodeGetParent = const void*(__thiscall*)(const void*);
using FnOgreSceneNodeGetWorldAabb = const void*(__thiscall*)(const void*);

static InlineDetour32 g_ProcessVisibleObjectDetour;
static InlineDetour32 g_EntityUpdateRenderQueueDetour;
static InlineDetour32 g_MeshSetBoundsDetour;
static InlineDetour32 g_MeshDestructorDetour;
static FnOgreProcessVisibleObject g_OgreFn_ProcessVisibleObjectOriginal = nullptr;
static FnOgreEntityUpdateRenderQueueBody g_OgreFn_EntityUpdateRenderQueueOriginal = nullptr;
static FnOgreMeshSetBounds g_OgreFn_MeshSetBoundsOriginal = nullptr;
static FnOgreMeshDestructor g_OgreFn_MeshDestructorOriginal = nullptr;
static FnOgreCameraIsVisibleBox g_OgreFn_CameraIsVisibleBox = nullptr;
static FnOgreMovableGetWorldBoundingBox g_OgreFn_MovableGetWorldBoundingBox = nullptr;
static FnOgreMovableGetFullTransform g_OgreFn_MovableGetFullTransform = nullptr;
static FnOgreEntityGetMeshPtr g_OgreFn_EntityGetMeshPtr = nullptr;
static FnOgreMeshGetBoundsQuery g_OgreFn_MeshGetBounds = nullptr;
static FnOgreResourceGetName g_OgreFn_ResourceGetName = nullptr;
static FnOgreAabbCtor6 g_OgreFn_AabbCtor6 = nullptr;
static FnOgreMovableGetParentSceneNode g_OgreFn_MovableGetParentSceneNode = nullptr;
static FnOgreNodeGetParent g_OgreFn_NodeGetParent = nullptr;
static FnOgreSceneNodeGetWorldAabb g_OgreFn_SceneNodeGetWorldAabb = nullptr;

// ------------------------------------------------- scrap shadow distance ----
//
// [Fixes] ScrapShadowDistance (metres, 0 = off). Render-only: past the threshold
// from the main camera, a scrap piece's shadow-caster submission is skipped.
// The main-view and glow traversals are never touched, so scrap stays visible
// and collectable; nothing here reaches simulation, collision, pickup, AI or
// networking. Pure logic and its tests: include/scrap_render_policy.h.
using FnOgreCameraGetDerivedPosition = const float*(__thiscall*)(const void*);
using FnOgreCameraGetLodCamera = const void*(__thiscall*)(const void*);
static int g_ScrapShadowDistanceMetres = 0;
static bool g_ScrapShadowActive = false;
static FnOgreCameraGetDerivedPosition g_OgreFn_CameraGetDerivedPosition = nullptr;
// Optional. Stock Ogre points a shadow texture camera's LOD camera at the
// viewport camera it renders for (UNVERIFIED in this OgreMain build); when it
// is unset, getLodCamera returns the camera itself and the main camera is used.
static FnOgreCameraGetLodCamera g_OgreFn_CameraGetLodCamera = nullptr;
// RenderGlobals record (signature-checked "RenderGlobals" row). +0x10 is the
// main Camera* (reverse_engineering/notes/redux_scene_ui_boundary_20260921.md:60).
constexpr uintptr_t kRenderGlobalsMainCameraOffset = 0x10;
static ScrapRender::ScrapMeshSet<16> g_ScrapMeshes;
static ScrapRender::ShadowCameraOrder g_ScrapShadowCameraOrder;
static uint64_t g_ScrapShadowSkipped[ScrapRender::kTrackedCascades + 1] = {};
static uint64_t g_ScrapShadowSkippedAtLastLog[ScrapRender::kTrackedCascades + 1] = {};
static uint64_t g_ScrapShadowKept = 0;
static uint64_t g_ScrapShadowKeptAtLastLog = 0;

// ------------------------------------------------- scrap glow ---------------
//
// [Fixes] ScrapGlow (1 = stock, 0 = scrap left out of the glow pass). Scrap
// glows because npscr1/2/3.material inherit BZBase, whose "scheme glow"
// technique samples the piece's EmissiveMap (stock and Enhanced profiles
// alike). Render-only: the main view and shadow casters are untouched. Side
// effect: scrap no longer occludes glow from objects behind it. At the default
// nothing below runs per object. Pure logic: include/scrap_render_policy.h.
static bool g_ScrapGlowEnabled = true;
static bool g_ScrapGlowActive = false;
static uint64_t g_ScrapGlowSkipped = 0;
static uint64_t g_ScrapGlowSkippedAtLastLog = 0;

// ------------------------------------------------- scrap draw distance ------
//
// [Fixes] ScrapDrawDistance (metres, 0 = off). Render-only: past the threshold
// from the viewing camera a scrap piece is not submitted to any pass (main
// view, glow, shadow). The piece still exists, collides and can be picked up;
// nothing here reaches simulation, collision, pickup, AI or networking.
static int g_ScrapDrawDistanceMetres = 0;
static bool g_ScrapDrawActive = false;
static uint64_t g_ScrapDrawSkipped = 0;
static uint64_t g_ScrapDrawSkippedAtLastLog = 0;

// Bounded 1 Hz telemetry.
static uint64_t g_FrustumCullTested = 0;
static uint64_t g_FrustumCullCulled = 0;
static uint64_t g_FrustumCullRecovered = 0;
static uint64_t g_FrustumCullUnrecoverable = 0;
static uint64_t g_FrustumCullShadowSkipped = 0;
static uint64_t g_FrustumCullNonEntity = 0;
static uint64_t g_FrustumCullNonEntityAtLastLog = 0;
static uint64_t g_FrustumCullTestedAtLastLog = 0;
static uint64_t g_FrustumCullCulledAtLastLog = 0;
static uint64_t g_FrustumCullRecoveredAtLastLog = 0;
static uint64_t g_FrustumCullUnrecoverableAtLastLog = 0;
static uint64_t g_FrustumCullShadowSkippedAtLastLog = 0;
static DWORD g_FrustumCullLogTick = 0;

// ------------------------------------------------- fog-distance cull --------
//
// [Fixes] FogDistanceCull, default OFF; set once by the switch table in
// bzr_hooks.cpp before install. Skips main-view submission of entities whose
// nearest planar view depth is past fogEnd + nearClip + margin, where the
// Redux shaders paint every pixel the fog colour anyway. The decision itself
// is include/fog_distance_cull.h; this file only gathers its inputs.
bool g_FogDistanceCullEnabled = false;
bool g_AnimationRateLodEnabled = false;
bool g_HalfRateFarShadowsEnabled = false;
bool g_SkipDebrisShadowsEnabled = false;
bool g_SkipNonEmissiveGlowEnabled = false;
static bool g_AnimationRateLodActive = false;
static bool g_HalfRateFarShadowsActive = false;
static bool g_SkipDebrisShadowsActive = false;
static bool g_SkipNonEmissiveGlowActive = false;

using FnOgreEntityUpdateAnimation = void(__thiscall*)(void*);
using FnOgreEntityHasSkeleton = bool(__thiscall*)(const void*);
using FnOgreEntityGetSkeletonPtr = void*(__thiscall*)(const void*);
using FnOgreEntityGetNumBoneMatrices = unsigned short(__thiscall*)(const void*);
using FnOgreRootGetSingletonPtr = void*(__cdecl*)();
using FnOgreRootGetNextFrameNumber = unsigned long(__thiscall*)(const void*);
using FnObj76SyncNode = void(__cdecl*)(void*, void*);

// Battle render-pass optimization Ogre exports
using FnOgrePrepareShadowTextures = void(__thiscall*)(void*, void*, void*, const void*);
using FnOgrePssmGetShadowCamera = void(__thiscall*)(
    const void*, const void*, const void*, const void*, const void*, void*, size_t);
using FnOgreRenderTargetUpdate = void(__thiscall*)(void*, bool);
using FnOgreSubEntityGetMaterial = const void*(__thiscall*)(const void*);
using FnOgreMaterialGetNumTechniques = unsigned short(__thiscall*)(const void*);
using FnOgreMaterialGetTechnique = void*(__thiscall*)(void*, unsigned short);
using FnOgreTechniqueGetSchemeName = const std::string&(__thiscall*)(const void*);
using FnOgrePassGetColour = const float*(__thiscall*)(const void*);
using FnOgrePassGetNumTUs = unsigned short(__thiscall*)(const void*);
using FnOgrePassGetTU = void*(__thiscall*)(void*, unsigned short);
using FnOgreTUGetTextureName = const std::string&(__thiscall*)(const void*);
using FnOgreMovableSetCastShadows = void(__thiscall*)(void*, bool);
using FnOgreViewportSetVisibilityMask = void(__thiscall*)(void*, uint32_t);
using FnOgreMovableGetVisibilityFlags = uint32_t(__thiscall*)(const void*);
using FnOgreMovableSetVisibilityFlags = void(__thiscall*)(void*, uint32_t);
using FnOgreMovableRemoveVisibilityFlags = void(__thiscall*)(void*, uint32_t);

static FnOgreEntityUpdateAnimation g_OgreFn_EntityUpdateAnimationOriginal = nullptr;
static FnOgreEntityHasSkeleton g_OgreFn_EntityHasSkeleton = nullptr;
static FnOgreEntityGetSkeletonPtr g_OgreFn_EntityGetSkeleton = nullptr;
static FnOgreEntityGetNumBoneMatrices g_OgreFn_EntityGetNumBoneMatrices = nullptr;
static FnOgreRootGetSingletonPtr g_OgreFn_RootGetSingletonPtr = nullptr;
static FnOgreRootGetNextFrameNumber g_OgreFn_RootGetNextFrameNumber = nullptr;
using FnAnimLodEntityBoolQuery = bool(__thiscall*)(void*);
using FnAnimLodEntityIntQuery = int(__thiscall*)(const void*);
static FnAnimLodEntityBoolQuery g_OgreFn_EntityIsHardwareAnimationEnabled = nullptr;
static FnOgreEntityHasSkeleton g_OgreFn_EntityHasVertexAnimation = nullptr;
static FnAnimLodEntityIntQuery g_OgreFn_EntityGetSoftwareAnimationRequests = nullptr;
static FnObj76SyncNode g_Fn_Obj76SyncNodeOriginal = nullptr;
static FnOgrePrepareShadowTextures g_OgreFn_PrepareShadowTexturesOriginal = nullptr;
static FnOgrePssmGetShadowCamera g_OgreFn_PssmGetShadowCameraOriginal = nullptr;
static FnOgreRenderTargetUpdate g_OgreFn_RenderTargetUpdateOriginal = nullptr;
static FnOgreSubEntityGetMaterial g_OgreFn_SubEntityGetMaterial = nullptr;
static FnOgreMaterialGetNumTechniques g_OgreFn_MaterialGetNumTechniques = nullptr;
static FnOgreMaterialGetTechnique g_OgreFn_MaterialGetTechnique = nullptr;
static FnOgreTechniqueGetSchemeName g_OgreFn_TechniqueGetSchemeName = nullptr;
static FnOgrePassGetColour g_OgreFn_PassGetAmbient = nullptr;
static FnOgrePassGetColour g_OgreFn_PassGetDiffuse = nullptr;
static FnOgrePassGetColour g_OgreFn_PassGetSelfIllumination = nullptr;
static FnOgrePassGetNumTUs g_OgreFn_PassGetNumTUs = nullptr;
static FnOgrePassGetTU g_OgreFn_PassGetTU = nullptr;
static FnOgreTUGetTextureName g_OgreFn_TUGetTextureName = nullptr;
static FnOgreMovableSetCastShadows g_OgreFn_MovableSetCastShadows = nullptr;
static FnOgreViewportSetVisibilityMask g_OgreFn_ViewportSetVisibilityMask = nullptr;
static FnOgreMovableGetVisibilityFlags g_OgreFn_MovableGetVisibilityFlags = nullptr;
static FnOgreMovableSetVisibilityFlags g_OgreFn_MovableSetVisibilityFlags = nullptr;
static FnOgreMovableRemoveVisibilityFlags g_OgreFn_MovableRemoveVisibilityFlags = nullptr;
static bool g_RenderSyncGuardInstalled = false;
static bool g_GlowVisibilityMaskActive = false;
static void* g_GlowMaskConfiguredViewport = nullptr;
constexpr uint32_t kGlowPassVisibilityBit = 0x00010000u;

static InlineDetour32 g_EntityUpdateAnimationDetour{};
static InlineDetour32 g_Obj76SyncNodeDetour{};
static InlineDetour32 g_PrepareShadowTexturesDetour{};
static InlineDetour32 g_PssmGetShadowCameraDetour{};
static InlineDetour32 g_RenderTargetUpdateDetour{};
static bool g_CulledBoneSyncActive = false;
// The one Entity whose updateAnimation may be skipped while the original
// processVisibleObject runs (child entities rendered from inside it still update).
static thread_local void* t_EntityAnimLodSkip = nullptr;
static thread_local bool t_InPrepareShadowTextures = false;
static thread_local bool t_SkipNextShadowTargetUpdate = false;
static openshim::animlod::Tracker<1024> g_AnimLodTracker{};
static openshim::animlod::CulledBoneSyncTracker<1024> g_CulledBoneSyncTracker{};
static openshim::renderopt::ShadowCascadeCadence<8> g_ShadowCascadeCadence{};
static openshim::renderopt::MaterialGlowCache<2048> g_MaterialGlowCache{};
static ScrapRender::ScrapMeshSet<256> g_DebrisMeshes{};
static uint64_t g_AnimLodSkipped = 0;
static uint64_t g_CulledBoneSyncSkipped = 0;
static uint64_t g_FarShadowCascadesSkipped = 0;
static uint64_t g_DebrisShadowsSkipped = 0;
static uint64_t g_NonEmissiveGlowSkipped = 0;
static uint64_t g_FogCullFx = 0;

constexpr size_t kOgreBoneCreatorOffset = 0x124;
constexpr size_t kObj76WorldBoneOffset = 0xC8;
constexpr size_t kObj76CockpitBoneOffset = 0xCC;

static void* g_LastGlowSchemeViewport = nullptr;
static bool g_LastGlowSchemeIsGlow = false;

void NoteRenderSyncGuardInstalled()
{
    g_RenderSyncGuardInstalled = true;
    if (g_SkipNonEmissiveGlowActive &&
        g_OgreFn_ViewportSetVisibilityMask && g_OgreFn_MovableGetVisibilityFlags &&
        g_OgreFn_MovableSetVisibilityFlags && g_OgreFn_MovableRemoveVisibilityFlags)
    {
        g_GlowVisibilityMaskActive = true;
    }
}

void ResetAnimationRateLodTracker()
{
    g_AnimLodTracker.Reset();
    g_CulledBoneSyncTracker.Reset();
    g_ShadowCascadeCadence.Reset();
    g_MaterialGlowCache.Reset();
    g_LastGlowSchemeViewport = nullptr;
    g_LastGlowSchemeIsGlow = false;
    g_GlowMaskConfiguredViewport = nullptr;
}

using FnOgreSceneManagerGetFogMode = int(__thiscall*)(const void*);
using FnOgreSceneManagerGetFogFloat = float(__thiscall*)(const void*);
using FnOgreSceneManagerGetCurrentViewport = void*(__thiscall*)(const void*);
using FnOgreViewportGetMaterialScheme = const std::string&(__thiscall*)(const void*);
// Camera::getViewMatrix(bool ownFrustumOnly); true = this camera's own view.
using FnOgreCameraGetViewMatrix = const float*(__thiscall*)(const void*, bool);
using FnOgreFrustumGetFloat = float(__thiscall*)(const void*);
using FnOgreFrustumGetProjectionType = int(__thiscall*)(const void*);
using FnOgreEntityGetNumSubEntities = unsigned int(__thiscall*)(const void*);
using FnOgreEntityGetSubEntity = void*(__thiscall*)(const void*, unsigned int);
using FnOgreSubEntityGetTechnique = void*(__thiscall*)(const void*);
using FnOgreTechniqueGetNumPasses = unsigned short(__thiscall*)(const void*);
using FnOgreTechniqueGetPass = void*(__thiscall*)(void*, unsigned short);
using FnOgrePassGetFogOverride = bool(__thiscall*)(const void*);

static FnOgreSceneManagerGetFogMode g_OgreFn_SceneManagerGetFogMode = nullptr;
static FnOgreSceneManagerGetFogFloat g_OgreFn_SceneManagerGetFogStart = nullptr;
static FnOgreSceneManagerGetFogFloat g_OgreFn_SceneManagerGetFogEnd = nullptr;
static FnOgreSceneManagerGetCurrentViewport g_OgreFn_SceneManagerGetCurrentViewport = nullptr;
static FnOgreViewportGetMaterialScheme g_OgreFn_ViewportGetMaterialScheme = nullptr;
static FnOgreCameraGetViewMatrix g_OgreFn_CameraGetViewMatrix = nullptr;
static FnOgreFrustumGetFloat g_OgreFn_FrustumGetNearClip = nullptr;
static FnOgreFrustumGetProjectionType g_OgreFn_FrustumGetProjectionType = nullptr;
static FnOgreEntityGetNumSubEntities g_OgreFn_EntityGetNumSubEntities = nullptr;
static FnOgreEntityGetSubEntity g_OgreFn_EntityGetSubEntity = nullptr;
static FnOgreSubEntityGetTechnique g_OgreFn_SubEntityGetTechnique = nullptr;
static FnOgreTechniqueGetNumPasses g_OgreFn_TechniqueGetNumPasses = nullptr;
static FnOgreTechniqueGetPass g_OgreFn_TechniqueGetPass = nullptr;
static FnOgrePassGetFogOverride g_OgreFn_PassGetFogOverride = nullptr;
// Resolved once at install from the named patches.json rows "RenderGlobals"
// (signature-checked) and "ViewRecord"; never raw addresses here.
static uintptr_t g_FogCullRenderGlobalsSlot = 0;
static uintptr_t g_FogCullViewRecord = 0;

// 1 Hz telemetry, folded into the [FRUSTUMCULL] line.
static uint64_t g_FogCullMain = 0;
static uint64_t g_FogCullGlow = 0;
static uint64_t g_FogCullKeptOverride = 0;
static uint64_t g_FogCullMainAtLastLog = 0;
static uint64_t g_FogCullGlowAtLastLog = 0;
static uint64_t g_FogCullKeptOverrideAtLastLog = 0;

// Restored-bounds telemetry. Bounded: the trace stops after a fixed number of
// lines and the aggregate is folded into the existing 1 Hz report.
static uint64_t g_RestoreBoundsSubstituted = 0;
static uint64_t g_RestoreBoundsPinned = 0;
static uint64_t g_RestoreBoundsExcluded = 0;
static uint64_t g_RestoreBoundsUnknownAsset = 0;
static uint64_t g_RestoreBoundsSubstitutedAtLastLog = 0;
static uint64_t g_RestoreBoundsPinnedAtLastLog = 0;
static uint32_t g_BoundsTraceFiniteEmitted = 0;
static uint32_t g_BoundsTraceInfiniteEmitted = 0;
// Separate budgets so a flood of ordinary finite writes cannot starve the
// infinite ones, which are the whole point of the instrument.
constexpr uint32_t kBoundsTraceFiniteLimit = 64;
constexpr uint32_t kBoundsTraceInfiniteLimit = 64;
constexpr uint8_t kBoundsTracePerMeshLimit = 3;

// --------------------------------------------- remembered asset bounds ------
//
// The table itself lives in include/remembered_mesh_bounds_table.h so its
// probing, identity reset and deletion are host-tested. Fixed capacity, no
// allocation on any hot path, no unbounded growth: a mesh that does not fit
// simply never gets a recovered box, so its entities are submitted exactly as
// they are today. An entry leaves the table when its mesh is destroyed (the
// Mesh::~Mesh detour below), so an address the allocator hands to a later
// mesh never inherits an earlier mesh's asset box; and a remember whose name
// hash differs from the record's starts the record over, in case it ever did.
constexpr uint32_t kRememberedMeshBoundsCapacity = 1024;
static RememberedMeshBoundsTable<kRememberedMeshBoundsCapacity> g_RememberedMeshBounds;

static const RememberedMeshBounds* FindRememberedMeshBounds(const void* mesh)
{
    return g_RememberedMeshBounds.Find(mesh);
}

static RememberedMeshBounds* FindRememberedMeshBoundsMutable(const void* mesh)
{
    return g_RememberedMeshBounds.FindMutable(mesh);
}

// FNV-1a of the resource name: the identity a record is checked against on
// every remember, so a mesh that reuses a freed address starts its record over
// even if the destructor detour never ran for the old one. 0 when the name is
// unavailable, which the table treats as "unknown", never as a mismatch.
static uint32_t MeshIdentityHash(const void* mesh)
{
    if (!g_OgreFn_ResourceGetName)
        return 0;
    __try
    {
        const std::string& name = g_OgreFn_ResourceGetName(mesh);
        uint32_t hash = 2166136261u;
        for (size_t i = 0; i < name.size(); ++i)
        {
            hash ^= static_cast<unsigned char>(name[i]);
            hash *= 16777619u;
        }
        return hash ? hash : 1u;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

// Called from Mesh::_setBounds while a scrap feature (shadow distance, draw
// distance or glow) is active. Every mesh reaches _setBounds on load, so this
// is where scrap meshes are named once; the per-frame path then only compares
// pointers. A scrap mesh loaded before install is never registered and simply
// keeps stock shadows, glow and draw.
static void RegisterScrapMeshIfNamed(const void* mesh)
{
    if (!(g_ScrapShadowActive || g_ScrapGlowActive || g_ScrapDrawActive || g_SkipDebrisShadowsEnabled) ||
        !mesh || !g_OgreFn_ResourceGetName)
        return;
    __try
    {
        const std::string& name = g_OgreFn_ResourceGetName(mesh);
        if ((g_ScrapShadowActive || g_ScrapGlowActive || g_ScrapDrawActive) &&
            ScrapRender::IsScrapMeshName(name.c_str(), name.size()))
        {
            g_ScrapMeshes.Add(mesh);
        }
        if (g_SkipDebrisShadowsEnabled &&
            openshim::renderopt::IsDebrisMeshName(name.c_str(), name.size()))
        {
            g_DebrisMeshes.Add(mesh);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static void RememberMeshBounds(const void* mesh, const float* box)
{
    if (!mesh)
        return;
    g_RememberedMeshBounds.Remember(mesh, box, MeshIdentityHash(mesh));
}

// Mesh::~Mesh. The record goes before the object does, so an address the
// allocator hands to a later mesh never inherits this one's asset box. The
// table is ours and cannot fault; the original runs exactly as before.
static uint64_t g_RememberedMeshBoundsForgottenLogged = 0;
static void __fastcall MeshDestructorHook(void* mesh, void* /*unusedEdx*/)
{
    g_ScrapMeshes.Remove(mesh);
    g_DebrisMeshes.Remove(mesh);
    if (g_RememberedMeshBounds.Forget(mesh) && g_RememberedMeshBoundsForgottenLogged == 0)
    {
        g_RememberedMeshBoundsForgottenLogged = 1;
        LogShimA(
            LogLevel::Info,
            "frustumcull",
            "[FRUSTUMCULL] first remembered mesh destroyed at %p; its record is forgotten "
            "(live=%u)",
            mesh,
            g_RememberedMeshBounds.Live());
    }
    if (g_OgreFn_MeshDestructorOriginal)
        g_OgreFn_MeshDestructorOriginal(mesh);
}

// ------------------------------------------------------------- resolving ----

// OgreMain exports reach their bodies through incremental-link thunks: the
// exported address is a bare `E9 rel32`. A detour has to patch the body, not
// the thunk, or an internal direct call would bypass it.
static void* ResolveOgreExportBody(const char* mangledName)
{
    HMODULE ogre = GetModuleHandleA("OgreMain.dll");
    if (!ogre || !mangledName)
        return nullptr;
    auto* address = reinterpret_cast<uint8_t*>(GetProcAddress(ogre, mangledName));
    if (!address)
        return nullptr;
    if (address[0] == 0xE9)
    {
        int32_t relative = 0;
        std::memcpy(&relative, address + 1, sizeof(relative));
        return address + 5 + relative;
    }
    return address;
}

// Returns the Mesh* behind an Entity, or null. Safe to call on any object:
// callers gate on the RTTI type or on a failed lookup rather than on this.
static const void* TryGetEntityMesh(const void* entity)
{
    if (!g_OgreFn_EntityGetMeshPtr)
        return nullptr;
    __try
    {
        const void* sharedPtr = g_OgreFn_EntityGetMeshPtr(entity);
        return sharedPtr ? *reinterpret_cast<void* const*>(sharedPtr) : nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return nullptr;
    }
}

// ------------------------------------------------- entity classification ----
//
// Only Ogre::Entity can ever be culled here, because suppression works through
// Entity::_updateRenderQueue. Testing anything else is pure overhead, and the
// scene sends plenty of it: an early census counted roughly 105 Ogre::Light
// visits per frame, every one of which reports a null box and can never be
// culled. Classify once per vtable and cache the verdict.

constexpr uint32_t kEntityVtableCacheCapacity = 256;   // must stay a power of two
static_assert(
    (kEntityVtableCacheCapacity & (kEntityVtableCacheCapacity - 1)) == 0,
    "entity vtable cache must be a power of two");

enum class OgreMovableKind : uint8_t
{
    Other = 0,
    Entity = 1,
    FogCullableFx = 2,
};

struct EntityVtableCacheSlot
{
    const void* vtable = nullptr;
    OgreMovableKind kind = OgreMovableKind::Other;
};

static EntityVtableCacheSlot g_EntityVtableCache[kEntityVtableCacheCapacity];
static uint32_t g_EntityVtableCacheUsed = 0;

static void CopyFrustumCullTypeName(char* destination, size_t capacity, const void* object);

static OgreMovableKind ClassifyOgreMovableObject(const void* object)
{
    const void* vtable = nullptr;
    __try
    {
        vtable = *reinterpret_cast<void* const*>(object);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return OgreMovableKind::Other;
    }
    if (!vtable)
        return OgreMovableKind::Other;

    uint32_t hash = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vtable) >> 4);
    hash *= 2654435761u;
    uint32_t slot = hash & (kEntityVtableCacheCapacity - 1);
    for (uint32_t probe = 0; probe < kEntityVtableCacheCapacity; ++probe)
    {
        EntityVtableCacheSlot& candidate = g_EntityVtableCache[slot];
        if (candidate.vtable == vtable)
            return candidate.kind;
        if (!candidate.vtable)
        {
            // Leave headroom so probing always terminates on an empty slot. A
            // full cache simply stops classifying, which submits everything.
            if (g_EntityVtableCacheUsed >= (kEntityVtableCacheCapacity * 3) / 4)
                return OgreMovableKind::Other;
            char typeName[96] = {};
            CopyFrustumCullTypeName(typeName, sizeof(typeName), object);
            candidate.vtable = vtable;
            // MSVC RTTI decorates Ogre::Entity as ".?AVEntity@Ogre@@". Match the
            // exact decorated name so SubEntity, InstancedEntity and any game
            // type merely containing "Entity" are not swept in.
            if (std::strcmp(typeName, ".?AVEntity@Ogre@@") == 0)
                candidate.kind = OgreMovableKind::Entity;
            else if (openshim::fogcull::IsFogCullableFxTypeName(typeName))
                candidate.kind = OgreMovableKind::FogCullableFx;
            else
                candidate.kind = OgreMovableKind::Other;
            ++g_EntityVtableCacheUsed;
            return candidate.kind;
        }
        slot = (slot + 1) & (kEntityVtableCacheCapacity - 1);
    }
    return OgreMovableKind::Other;
}

static bool IsOgreEntityObject(const void* object)
{
    return ClassifyOgreMovableObject(object) == OgreMovableKind::Entity;
}

// ------------------------------------------------------------- census -------
//
// Opt-in. Answers "which object types reach processVisibleObject and what does
// each report for bounds" from a fixed 24-slot table keyed on vtable and extent
// kind, dumped once per second. This is the instrument that located the defect.

struct FrustumCullCensusSlot
{
    const void* vtable = nullptr;
    int extentKind = -1;
    char typeName[96] = {};
    char sampleMesh[96] = {};
    int sampleMeshExtent = -1;
    uint64_t seen = 0;
    uint64_t culled = 0;
    uint64_t recovered = 0;
    // Bitmask of AxisAlignedBox::Extent values observed on the object's own
    // SceneNode and on that node's parent: bit 0 null, bit 1 finite,
    // bit 2 infinite. This is what answers whether one pathological child can
    // still drag an ancestor's world box to infinite.
    uint8_t nodeExtentMask = 0;
    uint8_t parentNodeExtentMask = 0;
};

static FrustumCullCensusSlot g_FrustumCullCensus[24];
static uint32_t g_FrustumCullCensusUsed = 0;
static uint64_t g_FrustumCullCensusDropped = 0;

static void CopyFrustumCullTypeName(char* destination, size_t capacity, const void* object)
{
    destination[0] = 0;
    struct CompleteObjectLocator32
    {
        uint32_t signature;
        uint32_t offset;
        uint32_t constructorDisplacement;
        const void* typeDescriptor;
        const void* classDescriptor;
    };
    __try
    {
        void* const* vtable = *reinterpret_cast<void* const* const*>(object);
        const auto* locator = vtable
            ? reinterpret_cast<const CompleteObjectLocator32*>(vtable[-1])
            : nullptr;
        const char* name = locator && locator->typeDescriptor
            ? static_cast<const char*>(locator->typeDescriptor) + 8
            : nullptr;
        if (!name)
            return;
        size_t length = 0;
        while (length + 1 < capacity && name[length])
            ++length;
        if (length)
            std::memcpy(destination, name, length);
        destination[length] = 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        destination[0] = 0;
    }
}

static void CopyFrustumCullMeshSample(FrustumCullCensusSlot* slot, const void* entity)
{
    __try
    {
        const void* mesh = TryGetEntityMesh(entity);
        if (!mesh)
            return;
        if (g_OgreFn_ResourceGetName)
        {
            const std::string& name = g_OgreFn_ResourceGetName(mesh);
            const size_t length = (std::min)(name.size(), sizeof(slot->sampleMesh) - 1);
            if (length)
                std::memcpy(slot->sampleMesh, name.c_str(), length);
            slot->sampleMesh[length] = 0;
        }
        if (g_OgreFn_MeshGetBounds)
        {
            const auto* box = static_cast<const float*>(g_OgreFn_MeshGetBounds(mesh));
            if (box)
            {
                uint32_t extent = 0;
                std::memcpy(&extent, box + 6, sizeof(extent));
                slot->sampleMeshExtent = static_cast<int>(extent);
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static void RecordFrustumCullCensus(
    const void* object, int extentKind, bool culled, bool recovered)
{
    const void* vtable = nullptr;
    __try
    {
        vtable = *reinterpret_cast<void* const*>(object);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return;
    }
    FrustumCullCensusSlot* slot = nullptr;
    for (uint32_t index = 0; index < g_FrustumCullCensusUsed; ++index)
    {
        if (g_FrustumCullCensus[index].vtable == vtable &&
            g_FrustumCullCensus[index].extentKind == extentKind)
        {
            slot = &g_FrustumCullCensus[index];
            break;
        }
    }
    if (!slot)
    {
        if (g_FrustumCullCensusUsed >= std::size(g_FrustumCullCensus))
        {
            ++g_FrustumCullCensusDropped;
            return;
        }
        slot = &g_FrustumCullCensus[g_FrustumCullCensusUsed++];
        slot->vtable = vtable;
        slot->extentKind = extentKind;
        CopyFrustumCullTypeName(slot->typeName, sizeof(slot->typeName), object);
        if (std::strstr(slot->typeName, "Entity"))
            CopyFrustumCullMeshSample(slot, object);
    }
    ++slot->seen;
    if (culled)
        ++slot->culled;
    if (recovered)
        ++slot->recovered;

    // Node-chain sampling. Opt-in with the census, so the extra pair of virtual
    // calls per visit never runs in a normal session.
    if (g_OgreFn_MovableGetParentSceneNode && g_OgreFn_SceneNodeGetWorldAabb)
    {
        __try
        {
            const void* node = g_OgreFn_MovableGetParentSceneNode(object);
            if (node)
            {
                const auto* box =
                    static_cast<const float*>(g_OgreFn_SceneNodeGetWorldAabb(node));
                if (box)
                {
                    uint32_t extent = 0;
                    std::memcpy(&extent, box + 6, sizeof(extent));
                    if (extent < 3u)
                        slot->nodeExtentMask |= static_cast<uint8_t>(1u << extent);
                }
                if (g_OgreFn_NodeGetParent)
                {
                    const void* parent = g_OgreFn_NodeGetParent(node);
                    if (parent)
                    {
                        const auto* parentBox = static_cast<const float*>(
                            g_OgreFn_SceneNodeGetWorldAabb(parent));
                        if (parentBox)
                        {
                            uint32_t extent = 0;
                            std::memcpy(&extent, parentBox + 6, sizeof(extent));
                            if (extent < 3u)
                            {
                                slot->parentNodeExtentMask |=
                                    static_cast<uint8_t>(1u << extent);
                            }
                        }
                    }
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }
}

static const char* DescribeExtentMask(uint8_t mask)
{
    switch (mask & 0x7u)
    {
    case 0: return "-";
    case 1: return "null";
    case 2: return "finite";
    case 3: return "null|finite";
    case 4: return "INFINITE";
    case 5: return "null|INFINITE";
    case 6: return "finite|INFINITE";
    default: return "null|finite|INFINITE";
    }
}

static void DumpFrustumCullCensus()
{
    for (uint32_t index = 0; index < g_FrustumCullCensusUsed; ++index)
    {
        FrustumCullCensusSlot& slot = g_FrustumCullCensus[index];
        LogShimA(
            LogLevel::Info,
            "frustumcull",
            "[FRUSTUMCULL][census] type=%s extent=%d meshExtent=%d sampleMesh=%s "
            "nodeExtents=%s parentNodeExtents=%s seen=%llu recovered=%llu culled=%llu",
            slot.typeName[0] ? slot.typeName : "<unknown>",
            slot.extentKind,
            slot.sampleMeshExtent,
            slot.sampleMesh[0] ? slot.sampleMesh : "<none>",
            DescribeExtentMask(slot.nodeExtentMask),
            DescribeExtentMask(slot.parentNodeExtentMask),
            static_cast<unsigned long long>(slot.seen),
            static_cast<unsigned long long>(slot.recovered),
            static_cast<unsigned long long>(slot.culled));
        slot.seen = 0;
        slot.culled = 0;
        slot.recovered = 0;
        slot.nodeExtentMask = 0;
        slot.parentNodeExtentMask = 0;
    }
    if (g_FrustumCullCensusDropped)
    {
        LogShimA(
            LogLevel::Info,
            "frustumcull",
            "[FRUSTUMCULL][census] dropped=%llu (table full)",
            static_cast<unsigned long long>(g_FrustumCullCensusDropped));
    }
}

// --------------------------------------------------------- cull decision ----

enum class FrustumCullOutcome
{
    Submit,        // visible, or no basis for a decision
    Cull,          // entirely outside the camera frustum
    Ineligible,    // null or unrecoverable bounds -- never culled
};

// Ogre's AxisAlignedBox is { Vector3 mMinimum; Vector3 mMaximum; Extent mExtent;
// mutable Vector3* mCorners; }. Camera::isVisible(AABB) reads only the first
// three, through inline accessors, so a stack-built box is safe to pass.
struct ScratchAxisAlignedBox
{
    float minimum[3];
    float maximum[3];
    uint32_t extent;
    const void* corners;
};

// Equivalent to AxisAlignedBox::transformAffine(Matrix4): transform the centre
// and take the absolute-value matrix times the half size. Ogre's Matrix4 is
// Real m[4][4] in row-major order with translation in column 3.
static void TransformLocalBoxAffine(
    const float* matrix, const float* localMin, const float* localMax,
    float safetyMargin, ScratchAxisAlignedBox& out)
{
    float centre[3];
    float halfSize[3];
    for (int axis = 0; axis < 3; ++axis)
    {
        centre[axis] = (localMin[axis] + localMax[axis]) * 0.5f;
        halfSize[axis] = (localMax[axis] - localMin[axis]) * 0.5f;
        // Skeletal animation can carry geometry a little outside the bind-pose
        // bounds the exporter recorded, so the recovered box is inflated before
        // it is trusted. This is a deliberate over-estimate: it can only cause
        // an object to be submitted that could have been culled, never the
        // reverse.
        halfSize[axis] += halfSize[axis] * safetyMargin;
    }

    float newCentre[3];
    float newHalfSize[3];
    for (int row = 0; row < 3; ++row)
    {
        const float* r = matrix + row * 4;
        newCentre[row] = r[0] * centre[0] + r[1] * centre[1] + r[2] * centre[2] + r[3];
        newHalfSize[row] =
            std::fabs(r[0]) * halfSize[0] +
            std::fabs(r[1]) * halfSize[1] +
            std::fabs(r[2]) * halfSize[2];
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        out.minimum[axis] = newCentre[axis] - newHalfSize[axis];
        out.maximum[axis] = newCentre[axis] + newHalfSize[axis];
    }
    out.extent = 1u;  // EXTENT_FINITE
    out.corners = nullptr;
}

// Kept in its own function so the __try/__except does not sit in a scope that
// requires object unwinding.
static FrustumCullOutcome DecideFrustumCull(
    void* movableObject, void* camera, int& extentKind, bool& recovered)
{
    extentKind = -1;
    recovered = false;
    __try
    {
        // MovableObject::getWorldBoundingBox is called non-virtually on
        // purpose. Entity overrides it only to force its child objects to
        // derive their own boxes first; the attachment merge itself happens
        // inside the *virtual* getBoundingBox() that the base implementation
        // calls, so weapons, exhausts and other tag-point children are already
        // included in the box this returns.
        const auto* const worldBox = static_cast<const float*>(
            g_OgreFn_MovableGetWorldBoundingBox(movableObject, true));
        if (!worldBox)
            return FrustumCullOutcome::Ineligible;

        uint32_t extent = 0;
        std::memcpy(&extent, worldBox + 6, sizeof(extent));
        extentKind = static_cast<int>(extent);

        if (extent == 1u)
        {
            return g_OgreFn_CameraIsVisibleBox(camera, worldBox, nullptr)
                ? FrustumCullOutcome::Submit
                : FrustumCullOutcome::Cull;
        }
        if (extent != 2u)
        {
            // EXTENT_NULL: the object has no geometry to bound yet. Ogre would
            // treat this as invisible; this pass declines to make that call.
            return FrustumCullOutcome::Ineligible;
        }

        // Infinite. Try to recover the asset's own bounds for this mesh.
        if (!g_OgreFn_MovableGetFullTransform)
            return FrustumCullOutcome::Ineligible;
        const void* const mesh = TryGetEntityMesh(movableObject);
        if (!mesh)
            return FrustumCullOutcome::Ineligible;
        const RememberedMeshBounds* const remembered = FindRememberedMeshBounds(mesh);
        if (!remembered)
            return FrustumCullOutcome::Ineligible;
        const auto* const transform = static_cast<const float*>(
            g_OgreFn_MovableGetFullTransform(movableObject));
        if (!transform)
            return FrustumCullOutcome::Ineligible;

        ScratchAxisAlignedBox scratch = {};
        TransformLocalBoxAffine(
            transform, remembered->minimum, remembered->maximum,
            g_FrustumCullMargin, scratch);
        recovered = true;
        return g_OgreFn_CameraIsVisibleBox(camera, &scratch, nullptr)
            ? FrustumCullOutcome::Submit
            : FrustumCullOutcome::Cull;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        // Any fault anywhere in the decision means this object is submitted.
        return FrustumCullOutcome::Submit;
    }
}

// Gathers the fog-distance inputs for one non-shadow Entity traversal and
// returns the decision from include/fog_distance_cull.h. Render-globals record
// layout (reverse_engineering/notes/redux_scene_ui_boundary_20260921.md:55-66):
// +0x08 SceneManager, +0x10 main Camera, +0x1C main Viewport. The glow
// compositor re-renders the main camera into a viewport whose material scheme
// is "glow"; that pass also fades to fog (fogColour 0) and may cull too.
// Anything unreadable keeps the object. Own function: __try with no unwinding.
static openshim::fogcull::Decision DecideFxFogDistanceCull(
    void* movableObject, void* camera)
{
    using namespace openshim::fogcull;
    __try
    {
        Inputs in;
        in.featureEnabled = true;
        in.shadowPass = false;

        if (!g_FogCullRenderGlobalsSlot || !g_FogCullViewRecord)
            return Decision::KeepDisabled;
        const uintptr_t record =
            *reinterpret_cast<const uintptr_t*>(g_FogCullRenderGlobalsSlot);
        if (!record)
            return Decision::KeepDisabled;
        void* const sceneManager = *reinterpret_cast<void* const*>(record + 0x08);
        void* const mainCamera = *reinterpret_cast<void* const*>(record + 0x10);
        void* const mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
        if (!sceneManager || !mainCamera || !mainViewport)
            return Decision::KeepDisabled;

        in.isMainCamera = (camera == mainCamera);
        if (!in.isMainCamera)
            return Decision::KeepNotMainCamera;

        void* const viewport = g_OgreFn_SceneManagerGetCurrentViewport(sceneManager);
        if (viewport && viewport == mainViewport)
        {
            in.passAllowed = true;
        }
        else if (viewport)
        {
            const std::string& scheme = g_OgreFn_ViewportGetMaterialScheme(viewport);
            in.passAllowed = (std::strcmp(scheme.c_str(), "glow") == 0);
        }

        in.viewModeAllowed = IsAllowedViewMode(
            *reinterpret_cast<const int32_t*>(g_FogCullViewRecord + 8));
        in.projectionType = g_OgreFn_FrustumGetProjectionType(camera);
        in.fogMode = g_OgreFn_SceneManagerGetFogMode(sceneManager);
        in.fogStart = g_OgreFn_SceneManagerGetFogStart(sceneManager);
        in.fogEnd = g_OgreFn_SceneManagerGetFogEnd(sceneManager);
        in.nearClip = g_OgreFn_FrustumGetNearClip(camera);

        const Decision early = DecideFxGeometry(in);
        if (early != Decision::KeepNoFiniteBounds &&
            early != Decision::KeepInsideFog && early != Decision::Cull)
        {
            return early;
        }

        const auto* const worldBox = static_cast<const float*>(
            g_OgreFn_MovableGetWorldBoundingBox(movableObject, true));
        if (!worldBox)
            return Decision::KeepNoFiniteBounds;
        std::memcpy(&in.extent, worldBox + 6, sizeof(in.extent));
        if (in.extent != kExtentFinite)
            return Decision::KeepNoFiniteBounds;

        const float* const view = g_OgreFn_CameraGetViewMatrix(camera, true);
        if (!view)
            return Decision::KeepInsideFog;
        in.nearestDepth = NearestViewDepthOfAabb(view + 8, worldBox, worldBox + 3);
        return DecideFxGeometry(in);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return Decision::KeepInsideFog;
    }
}

// Ogre::Entity fields AnimationRateLod reads and writes (GOG OgreMain.dll; each
// offset is proved at install from Entity::updateAnimation's own instructions,
// see AnimationRateLodLayoutMatches).
constexpr uint32_t kEntityBoneWorldMatricesOffset = 0x158u;  // Matrix4*
constexpr uint32_t kEntityBoneMatricesOffset = 0x15Cu;       // Matrix4*
constexpr uint32_t kEntityNumBoneMatricesOffset = 0x160u;    // unsigned short
constexpr uint32_t kEntityCurrentHwAnimOffset = 0x180u;      // bool
constexpr uint32_t kEntityLastParentXformOffset = 0x1C4u;    // Matrix4
constexpr uint32_t kEntityChildObjectCountOffset = 0x20Cu;   // map size
constexpr uint32_t kMovableParentFullTransformSlot = 0xB4u;  // vtable byte offset

template <typename T>
static T& EntityField(void* entity, uint32_t offset)
{
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(entity) + offset);
}

// True when Entity::updateAnimation (protected core) at `body` reads the
// fields above at the expected instruction offsets. Opcode and displacement
// are assembled separately so byte scanners do not mistake them for engine
// address literals.
static bool AnimationRateLodLayoutMatches(const uint8_t* body)
{
    struct Probe
    {
        uint32_t at;
        uint8_t opcode[4];
        uint32_t opcodeLength;
        uint32_t displacement;
    };
    static const Probe kProbes[] = {
        { 0x042u, { 0x80, 0xBB }, 2u, kEntityCurrentHwAnimOffset },          // cmp byte [ebx+disp], 0
        { 0x468u, { 0x83, 0xBB }, 2u, kEntityChildObjectCountOffset },       // cmp dword [ebx+disp], 0
        { 0x4CFu, { 0xFF, 0x90 }, 2u, kMovableParentFullTransformSlot },     // call [eax+disp]
        { 0x4DFu, { 0xF3, 0x0F, 0x7F, 0x83 }, 4u, kEntityLastParentXformOffset }, // movdqu [ebx+disp], xmm0
        { 0x5A4u, { 0x0F, 0xB7, 0x83 }, 3u, kEntityNumBoneMatricesOffset },  // movzx eax, word [ebx+disp]
        { 0x5B2u, { 0xFF, 0xB3 }, 2u, kEntityBoneWorldMatricesOffset },      // push [ebx+disp]
        { 0x5B8u, { 0x8D, 0x83 }, 2u, kEntityLastParentXformOffset },        // lea eax, [ebx+disp]
        { 0x5BEu, { 0xFF, 0xB3 }, 2u, kEntityBoneMatricesOffset },           // push [ebx+disp]
    };
    __try
    {
        for (const Probe& probe : kProbes)
        {
            uint8_t expected[8] = {};
            std::memcpy(expected, probe.opcode, probe.opcodeLength);
            std::memcpy(expected + probe.opcodeLength, &probe.displacement, sizeof(uint32_t));
            if (std::memcmp(body + probe.at, expected, probe.opcodeLength + sizeof(uint32_t)) != 0)
                return false;
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool DecideAnimationRateLodSkip(
    void* entity, void* camera, bool shadowPass, bool hasCachedDepth, float cachedNearestDepth)
{
    __try
    {
        if (!g_OgreFn_EntityHasSkeleton || !g_OgreFn_EntityGetNumBoneMatrices ||
            !g_OgreFn_EntityIsHardwareAnimationEnabled || !g_OgreFn_EntityHasVertexAnimation ||
            !g_OgreFn_EntityGetSoftwareAnimationRequests ||
            !g_OgreFn_RootGetSingletonPtr || !g_OgreFn_RootGetNextFrameNumber)
        {
            return false;
        }
        if (!g_OgreFn_EntityHasSkeleton(entity))
            return false;
        if (g_OgreFn_EntityGetNumBoneMatrices(entity) == 0)
            return false;
        // Hardware skinning only (GpuSkinning). Software-skinned entities
        // blend into per-frame temp buffers that Ogre recycles at frame end, so
        // a skipped frame could draw another entity's vertices. The last update
        // must also have run the hardware path (bone world matrices allocated),
        // and child objects on bones need the full update to follow.
        if (!g_OgreFn_EntityIsHardwareAnimationEnabled(entity) ||
            g_OgreFn_EntityHasVertexAnimation(entity) ||
            g_OgreFn_EntityGetSoftwareAnimationRequests(entity) != 0 ||
            !EntityField<bool>(entity, kEntityCurrentHwAnimOffset) ||
            !EntityField<void*>(entity, kEntityBoneWorldMatricesOffset) ||
            !EntityField<void*>(entity, kEntityBoneMatricesOffset) ||
            EntityField<uint32_t>(entity, kEntityChildObjectCountOffset) != 0)
        {
            return false;
        }

        void* const root = g_OgreFn_RootGetSingletonPtr();
        if (!root)
            return false;
        const uint32_t frameIndex =
            static_cast<uint32_t>(g_OgreFn_RootGetNextFrameNumber(root));
        if (shadowPass)
        {
            return g_AnimLodTracker.ShouldSkipUpdateAtLastDepth(
                reinterpret_cast<uintptr_t>(entity), frameIndex);
        }

        float nearestDepth = cachedNearestDepth;
        if (!hasCachedDepth)
        {
            if (!g_OgreFn_MovableGetWorldBoundingBox || !g_OgreFn_CameraGetViewMatrix)
                return false;
            const auto* const worldBox = static_cast<const float*>(
                g_OgreFn_MovableGetWorldBoundingBox(entity, true));
            if (!worldBox)
                return false;
            uint32_t extent = 0;
            std::memcpy(&extent, worldBox + 6, sizeof(extent));
            if (extent != openshim::fogcull::kExtentFinite)
                return false;

            const float* const view = g_OgreFn_CameraGetViewMatrix(camera, true);
            if (!view)
                return false;
            nearestDepth =
                openshim::fogcull::NearestViewDepthOfAabb(view + 8, worldBox, worldBox + 3);
        }

        return g_AnimLodTracker.ShouldSkipUpdate(
            reinterpret_cast<uintptr_t>(entity), frameIndex, nearestDepth);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// The part of Entity::updateAnimation that a skipped frame still needs.
// Under hardware skinning every vertex is placed by mBoneWorldMatrices
// (parent full transform * cached bone matrix), so a moving unit would
// render at last update's position. Recompute them from the current node
// transform; only the bone pose itself (cacheBoneMatrices) stays cached.
static void RefreshSkippedEntityBoneWorldMatrices(void* entity)
{
    using FnGetParentFull = const float*(__thiscall*)(const void*);
    void** const vtable = *static_cast<void***>(entity);
    const auto getParentFull = reinterpret_cast<FnGetParentFull>(
        vtable[kMovableParentFullTransformSlot / sizeof(void*)]);
    const float* const parent = getParentFull(entity);
    float* const world = EntityField<float*>(entity, kEntityBoneWorldMatricesOffset);
    const float* const bones = EntityField<const float*>(entity, kEntityBoneMatricesOffset);
    const unsigned count = EntityField<unsigned short>(entity, kEntityNumBoneMatricesOffset);
    if (!parent || !world || !bones)
        return;
    std::memcpy(&EntityField<float>(entity, kEntityLastParentXformOffset), parent, 16 * sizeof(float));
    for (unsigned i = 0; i < count; ++i)
    {
        const float* const b = bones + i * 16u;
        float* const out = world + i * 16u;
        for (int r = 0; r < 3; ++r)
        {
            const float* const p = parent + r * 4;
            for (int c = 0; c < 4; ++c)
            {
                out[r * 4 + c] = p[0] * b[c] + p[1] * b[4 + c] + p[2] * b[8 + c] +
                    (c == 3 ? p[3] : 0.0f);
            }
        }
        out[12] = 0.0f;
        out[13] = 0.0f;
        out[14] = 0.0f;
        out[15] = 1.0f;
    }
}

static void __fastcall EntityUpdateAnimationHook(void* entity, void* /*unusedEdx*/)
{
    if (entity && entity == t_EntityAnimLodSkip)
    {
        __try
        {
            RefreshSkippedEntityBoneWorldMatrices(entity);
            ++g_AnimLodSkipped;
            return;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            // Fall through to a full update.
        }
    }
    if (g_OgreFn_EntityUpdateAnimationOriginal)
        g_OgreFn_EntityUpdateAnimationOriginal(entity);
}

static void NoteEntitySkeletonVisibility(void* entity, bool visible)
{
    if (!g_CulledBoneSyncActive || !entity || !g_OgreFn_EntityGetSkeleton ||
        !g_OgreFn_RootGetSingletonPtr || !g_OgreFn_RootGetNextFrameNumber)
    {
        return;
    }
    __try
    {
        void* const skeleton = g_OgreFn_EntityGetSkeleton(entity);
        if (!skeleton)
            return;
        void* const root = g_OgreFn_RootGetSingletonPtr();
        if (!root)
            return;
        const uint32_t frameIndex =
            static_cast<uint32_t>(g_OgreFn_RootGetNextFrameNumber(root));
        g_CulledBoneSyncTracker.NoteEntitySkeleton(
            reinterpret_cast<uintptr_t>(skeleton), frameIndex, visible);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static bool ShouldRunObj76SyncNode(void* node)
{
    if (!node || !g_CulledBoneSyncActive ||
        !g_OgreFn_RootGetSingletonPtr || !g_OgreFn_RootGetNextFrameNumber)
    {
        return true;
    }
    __try
    {
        // Always sync first-person cockpit bones at full rate.
        void* const cockpitBone = *reinterpret_cast<void* const*>(
            reinterpret_cast<uintptr_t>(node) + kObj76CockpitBoneOffset);
        if (cockpitBone != nullptr)
            return true;

        void* const worldBone = *reinterpret_cast<void* const*>(
            reinterpret_cast<uintptr_t>(node) + kObj76WorldBoneOffset);
        if (!worldBone)
            return true;

        void* const skeleton = *reinterpret_cast<void* const*>(
            reinterpret_cast<uintptr_t>(worldBone) + kOgreBoneCreatorOffset);
        if (!skeleton)
            return true;

        void* const root = g_OgreFn_RootGetSingletonPtr();
        if (!root)
            return true;

        const uint32_t frameIndex =
            static_cast<uint32_t>(g_OgreFn_RootGetNextFrameNumber(root));
        return g_CulledBoneSyncTracker.ShouldSyncBone(
            reinterpret_cast<uintptr_t>(skeleton), frameIndex);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return true;
    }
}

static void __cdecl Obj76SyncNodeHook(void* node, void* localMat)
{
    if (!ShouldRunObj76SyncNode(node))
    {
        ++g_CulledBoneSyncSkipped;
        return;
    }
    if (g_Fn_Obj76SyncNodeOriginal)
        g_Fn_Obj76SyncNodeOriginal(node, localMat);
}

bool ChainObj76SyncNodeHook(void* hook, void** original)
{
    if (!hook || !original || !g_CulledBoneSyncActive || !g_Fn_Obj76SyncNodeOriginal)
        return false;
    // The hook can run as soon as it is published, so *original comes first.
    *original = reinterpret_cast<void*>(g_Fn_Obj76SyncNodeOriginal);
    InterlockedExchangePointer(
        reinterpret_cast<void* volatile*>(&g_Fn_Obj76SyncNodeOriginal), hook);
    return true;
}

// ------------------------------------------- half-rate far shadow cascades ---
//
// Inside SceneManager::prepareShadowTextures, Ogre calls
// PSSMShadowCameraSetup::getShadowCamera(..., iteration) immediately followed
// by shadowRenderTarget->update(false). Skipping BOTH together on alternating
// frames for cascades 1 & 2 keeps the previous frame's depth texture paired
// with its exact world-space shadow camera matrix (zero camera-turn swimming).
static bool DecideSkipFarShadowCascade(
    const void* mainCameraCandidate, const void* light, void* texCam, size_t iteration)
{
    if (iteration == 0 || !mainCameraCandidate || !texCam ||
        !g_OgreFn_RootGetSingletonPtr || !g_OgreFn_RootGetNextFrameNumber ||
        !g_OgreFn_CameraGetDerivedPosition)
    {
        return false;
    }
    const uintptr_t globalsSlot = EngineGlobals::RenderGlobals();
    if (!globalsSlot)
        return false;
    __try
    {
        const uintptr_t record = *reinterpret_cast<const uintptr_t*>(globalsSlot);
        if (!record)
            return false;
        const void* const mainCamera =
            *reinterpret_cast<const void* const*>(record + kRenderGlobalsMainCameraOffset);
        if (!mainCamera || mainCameraCandidate != mainCamera)
            return false;
        void* const root = g_OgreFn_RootGetSingletonPtr();
        if (!root)
            return false;
        const uint32_t frameIndex =
            static_cast<uint32_t>(g_OgreFn_RootGetNextFrameNumber(root));
        const float* const camPos = g_OgreFn_CameraGetDerivedPosition(mainCamera);
        if (!camPos)
            return false;
        return g_ShadowCascadeCadence.ShouldSkipCascade(
            reinterpret_cast<uintptr_t>(texCam),
            reinterpret_cast<uintptr_t>(mainCamera),
            reinterpret_cast<uintptr_t>(light),
            iteration,
            frameIndex,
            camPos);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static void __fastcall PrepareShadowTexturesHook(
    void* sceneManager, void* /*unusedEdx*/, void* cam, void* vp, const void* lightList)
{
    const bool prevIn = t_InPrepareShadowTextures;
    const bool prevSkip = t_SkipNextShadowTargetUpdate;
    t_InPrepareShadowTextures = true;
    t_SkipNextShadowTargetUpdate = false;
    if (g_OgreFn_PrepareShadowTexturesOriginal)
        g_OgreFn_PrepareShadowTexturesOriginal(sceneManager, cam, vp, lightList);
    t_InPrepareShadowTextures = prevIn;
    t_SkipNextShadowTargetUpdate = prevSkip;
}

static void __fastcall PssmGetShadowCameraHook(
    const void* setup,
    void* /*unusedEdx*/,
    const void* sm,
    const void* cam,
    const void* vp,
    const void* light,
    void* texCam,
    size_t iteration)
{
    if (t_InPrepareShadowTextures && g_HalfRateFarShadowsActive &&
        DecideSkipFarShadowCascade(cam, light, texCam, iteration))
    {
        t_SkipNextShadowTargetUpdate = true;
        ++g_FarShadowCascadesSkipped;
        return;
    }
    t_SkipNextShadowTargetUpdate = false;
    if (g_OgreFn_PssmGetShadowCameraOriginal)
        g_OgreFn_PssmGetShadowCameraOriginal(setup, sm, cam, vp, light, texCam, iteration);
}

static void __fastcall RenderTargetUpdateHook(
    void* renderTarget, void* /*unusedEdx*/, bool swapBuffers)
{
    if (t_InPrepareShadowTextures && t_SkipNextShadowTargetUpdate)
    {
        t_SkipNextShadowTargetUpdate = false;
        return;
    }
    if (g_OgreFn_RenderTargetUpdateOriginal)
        g_OgreFn_RenderTargetUpdateOriginal(renderTarget, swapBuffers);
}

// ------------------------------------------- skip non-emissive glow pass -----
//
// BZBase gives every hull a "scheme glow" technique that binds black.png when
// the unit has no emissive map. Inspect each Material* once and cache whether
// any "glow" technique pass can actually emit light; materials with no "glow"
// technique at all keep default-scheme fallback (return true).
static bool MaterialHasEmissiveGlow(void* material)
{
    if (!material)
        return true;
    const uintptr_t key = reinterpret_cast<uintptr_t>(material);
    bool cached = true;
    if (g_MaterialGlowCache.Lookup(key, cached))
        return cached;

    bool hasEmissive = true;
    __try
    {
        const unsigned short numTechs = g_OgreFn_MaterialGetNumTechniques(material);
        bool sawGlowScheme = false;
        bool anyGlowPassEmissive = false;
        for (unsigned short t = 0; t < numTechs && !anyGlowPassEmissive; ++t)
        {
            void* const tech = g_OgreFn_MaterialGetTechnique(material, t);
            if (!tech)
                continue;
            const std::string& scheme = g_OgreFn_TechniqueGetSchemeName(tech);
            if (std::strcmp(scheme.c_str(), "glow") != 0)
                continue;
            sawGlowScheme = true;
            const unsigned short numPasses = g_OgreFn_TechniqueGetNumPasses(tech);
            for (unsigned short p = 0; p < numPasses; ++p)
            {
                void* const pass = g_OgreFn_TechniqueGetPass(tech, p);
                if (!pass)
                    continue;
                const float* const amb = g_OgreFn_PassGetAmbient(pass);
                const float* const diff = g_OgreFn_PassGetDiffuse(pass);
                const float* const self = g_OgreFn_PassGetSelfIllumination(pass);
                const unsigned short numTUs = g_OgreFn_PassGetNumTUs(pass);
                const char* texName = nullptr;
                size_t texLen = 0;
                if (numTUs >= 1)
                {
                    void* const tu0 = g_OgreFn_PassGetTU(pass, 0);
                    if (tu0)
                    {
                        const std::string& name = g_OgreFn_TUGetTextureName(tu0);
                        texName = name.c_str();
                        texLen = name.size();
                    }
                }
                if (!openshim::renderopt::PassIsNonEmissiveInGlow(
                        amb, diff, self, numTUs, texName, texLen))
                {
                    anyGlowPassEmissive = true;
                    break;
                }
            }
        }
        hasEmissive = !sawGlowScheme || anyGlowPassEmissive;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        hasEmissive = true;
    }

    g_MaterialGlowCache.Store(key, hasEmissive);
    return hasEmissive;
}

static bool IsViewportGlowScheme(void* viewport)
{
    if (!viewport || !g_OgreFn_ViewportGetMaterialScheme)
        return false;
    if (viewport == g_LastGlowSchemeViewport)
        return g_LastGlowSchemeIsGlow;
    const std::string& scheme = g_OgreFn_ViewportGetMaterialScheme(viewport);
    const bool isGlow = (std::strcmp(scheme.c_str(), "glow") == 0);
    g_LastGlowSchemeViewport = viewport;
    g_LastGlowSchemeIsGlow = isGlow;
    return isGlow;
}

static bool EntityHasAnyEmissiveMaterial(void* entity)
{
    const unsigned int numSubs = g_OgreFn_EntityGetNumSubEntities(entity);
    if (numSubs == 0)
        return true;
    for (unsigned int i = 0; i < numSubs; ++i)
    {
        void* const sub = g_OgreFn_EntityGetSubEntity(entity, i);
        if (!sub)
            return true;
        const void* const matSharedPtr = g_OgreFn_SubEntityGetMaterial(sub);
        void* const mat = matSharedPtr ? *reinterpret_cast<void* const*>(matSharedPtr) : nullptr;
        if (!mat || MaterialHasEmissiveGlow(mat))
            return true;
    }
    return false;
}

void UpdateEntityGlowVisibilityFlagAfterRenderSync(void* entity)
{
    if (!g_GlowVisibilityMaskActive || !entity)
        return;
    __try
    {
        const uint32_t flags = g_OgreFn_MovableGetVisibilityFlags(entity);
        // Only tag entities visible to the main camera (bit 0 set; skips hidden
        // flags=0 and player first-person exterior hull flags=6).
        if ((flags & 1u) != 0 && (flags & kGlowPassVisibilityBit) == 0 &&
            EntityHasAnyEmissiveMaterial(entity))
        {
            g_OgreFn_MovableSetVisibilityFlags(entity, flags | kGlowPassVisibilityBit);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static bool IsNonEmissiveGlowSubmission(void* entity, void* camera)
{
    const uintptr_t globalsSlot = EngineGlobals::RenderGlobals();
    if (!globalsSlot)
        return false;
    __try
    {
        const uintptr_t record = *reinterpret_cast<const uintptr_t*>(globalsSlot);
        if (!record)
            return false;
        void* const sceneManager = *reinterpret_cast<void* const*>(record + 0x08);
        void* const mainCamera = *reinterpret_cast<void* const*>(record + 0x10);
        void* const mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
        if (!sceneManager || !mainCamera || !mainViewport || camera != mainCamera)
            return false;
        void* const viewport = g_OgreFn_SceneManagerGetCurrentViewport(sceneManager);
        if (!viewport || viewport == mainViewport)
            return false;
        if (!IsViewportGlowScheme(viewport))
            return false;

        // Restrict the glow viewport to kGlowPassVisibilityBit once so Ogre
        // skips non-emissive entities before _findVisibleObjects on future frames.
        if (g_GlowVisibilityMaskActive && viewport != g_GlowMaskConfiguredViewport)
        {
            g_OgreFn_ViewportSetVisibilityMask(viewport, kGlowPassVisibilityBit);
            g_GlowMaskConfiguredViewport = viewport;
        }

        if (EntityHasAnyEmissiveMaterial(entity))
            return false;

        // Static/non-GameObject entities start with 0xFFFFFFFF flags; clear the
        // glow bit once so they also skip _findVisibleObjects on future frames.
        if (g_GlowVisibilityMaskActive && g_OgreFn_MovableRemoveVisibilityFlags)
        {
            g_OgreFn_MovableRemoveVisibilityFlags(entity, kGlowPassVisibilityBit);
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static openshim::fogcull::Decision DecideFogDistanceCull(
    void* entity, void* camera, bool& glowPass, bool& outHasDepth, float& outNearestDepth)
{
    using namespace openshim::fogcull;
    glowPass = false;
    outHasDepth = false;
    outNearestDepth = 0.0f;
    __try
    {
        Inputs in;
        in.featureEnabled = true;
        in.shadowPass = false;

        if (!g_FogCullRenderGlobalsSlot || !g_FogCullViewRecord)
            return Decision::KeepDisabled;
        const uintptr_t record =
            *reinterpret_cast<const uintptr_t*>(g_FogCullRenderGlobalsSlot);
        if (!record)
            return Decision::KeepDisabled;
        void* const sceneManager = *reinterpret_cast<void* const*>(record + 0x08);
        void* const mainCamera = *reinterpret_cast<void* const*>(record + 0x10);
        void* const mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
        if (!sceneManager || !mainCamera || !mainViewport)
            return Decision::KeepDisabled;

        in.isMainCamera = (camera == mainCamera);
        if (!in.isMainCamera)
            return Decision::KeepNotMainCamera;

        void* const viewport = g_OgreFn_SceneManagerGetCurrentViewport(sceneManager);
        if (viewport && viewport == mainViewport)
        {
            in.passAllowed = true;
        }
        else if (viewport)
        {
            const std::string& scheme = g_OgreFn_ViewportGetMaterialScheme(viewport);
            glowPass = (std::strcmp(scheme.c_str(), "glow") == 0);
            in.passAllowed = glowPass;
        }

        in.viewModeAllowed = IsAllowedViewMode(
            *reinterpret_cast<const int32_t*>(g_FogCullViewRecord + 8));
        in.projectionType = g_OgreFn_FrustumGetProjectionType(camera);
        in.fogMode = g_OgreFn_SceneManagerGetFogMode(sceneManager);
        in.fogStart = g_OgreFn_SceneManagerGetFogStart(sceneManager);
        in.fogEnd = g_OgreFn_SceneManagerGetFogEnd(sceneManager);
        in.nearClip = g_OgreFn_FrustumGetNearClip(camera);

        // Cheap rejections first, before touching bounds or the view matrix.
        const Decision early = DecideGeometry(in);
        if (early != Decision::KeepNoFiniteBounds &&
            early != Decision::KeepInsideFog && early != Decision::Cull)
        {
            return early;
        }

        const auto* const worldBox = static_cast<const float*>(
            g_OgreFn_MovableGetWorldBoundingBox(entity, true));
        if (!worldBox)
            return Decision::KeepNoFiniteBounds;
        std::memcpy(&in.extent, worldBox + 6, sizeof(in.extent));
        if (in.extent != kExtentFinite)
            return Decision::KeepNoFiniteBounds;

        const float* const view = g_OgreFn_CameraGetViewMatrix(camera, true);
        if (!view)
            return Decision::KeepInsideFog;
        in.nearestDepth = NearestViewDepthOfAabb(view + 8, worldBox, worldBox + 3);
        outHasDepth = true;
        outNearestDepth = in.nearestDepth;

        const Decision geometry = DecideGeometry(in);
        if (geometry != Decision::Cull)
            return geometry;

        // A pass with fog_override draws its own (or no) fog, so its pixels
        // are not guaranteed to be the fog colour. Unreadable counts as such.
        bool anyOverride = false;
        const unsigned int subCount = g_OgreFn_EntityGetNumSubEntities(entity);
        for (unsigned int sub = 0; sub < subCount && !anyOverride; ++sub)
        {
            void* const subEntity = g_OgreFn_EntityGetSubEntity(entity, sub);
            void* const technique =
                subEntity ? g_OgreFn_SubEntityGetTechnique(subEntity) : nullptr;
            if (!technique)
            {
                anyOverride = true;
                break;
            }
            const unsigned short passCount = g_OgreFn_TechniqueGetNumPasses(technique);
            for (unsigned short p = 0; p < passCount; ++p)
            {
                void* const pass = g_OgreFn_TechniqueGetPass(technique, p);
                if (!pass || g_OgreFn_PassGetFogOverride(pass))
                {
                    anyOverride = true;
                    break;
                }
            }
        }
        return ApplyMaterial(geometry, anyOverride);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return Decision::KeepDisabled;
    }
}

// --------------------------------------------------------------- hooks ------

// ------------------------------------------- restored-bounds decision -------
//
// Located call site (battlezone98redux.exe 2.2.301, GOG, ImageBase 0x00400000).
// `Mesh::_setBounds` is imported once, at IAT 0x0086979C, and reached from four
// places in `.text`:
//
//   0x0067E76F  <- the only infinite one; see below
//   0x0067F860  bounds = Entity::getBoundingBox() scaled by 2 -- but the whole
//               block is behind an inlined strcmp against "abspow"
//               (0x00878A48) at 0x0067F6EE..0x0067F776, so it runs for that one
//               object and for no craft. An earlier revision of this comment
//               claimed it scaled every craft on every spawn and compounded;
//               that was inferred from the block's contents without reading its
//               guard, and a 20-walker observe run recorded zero such writes.
//   0x0077945F  procedural geometry, finite AABB(min,max) ctor
//   0x00779B05  procedural geometry, finite AABB(min,max) ctor
//
// `??0AxisAlignedBox@Ogre@@QAE@W4Extent@01@@Z` -- the only way this binary can
// name an extent kind directly -- is called exactly once, at 0x0067E744, with
// `push 2` (EXTENT_INFINITE), and its result goes straight into the
// `_setBounds` at 0x0067E76F. So there is one infinite-bounds assignment in the
// whole executable, and it is unconditional within its function.
//
// That function, 0x0067E5A0, builds the *first-person view* entity:
//
//     sprintf(name, "%.*s.mesh", 26, requestedName)
//     entity = sceneManager->createEntity(...)
//     entity->setCastShadows(false)
//     ... store entity/skeleton into the caller's view state ...
//     mesh->_setBounds(AxisAlignedBox(EXTENT_INFINITE), true)
//
// `setCastShadows(false)` plus an unconditional never-cull box is a coherent
// "always draw the cockpit I am sitting in" policy, and for a mesh used only as
// a first-person model it is harmless.
//
// The defect is which mesh it lands on. Its single caller, 0x0067F480, picks the
// first-person mesh name in three ways:
//
//   * a 15-entry table at 0x008ED2E8 -> 0x008ED308 mapping craft to a dedicated
//     model: avartl->avartl_c, avturr->avturr_c, avwalk->avwalk_c, ...,
//     aspilo->aspilo_fp, bsheav->bsheav_fp;
//   * "<name>_cockpit" when that resource exists;
//   * otherwise, at 0x0067FDE8, the craft's *own* mesh name -- taken when the
//     skeleton carries a bone whose fourth character is '2' (the AGR2* group;
//     avtank.skeleton has AGR21bga/agr21bda).
//
// `Ogre::Mesh` is a shared resource. On that third path the never-cull policy is
// written onto the same Mesh every world instance of the craft renders from, so
// an ordinary hovertank standing in the desert inherits a cockpit's
// "always visible" flag. That is the whole of the missing-culling defect, and it
// is renderer state only: Battlezone's own engine owns physics, collision, AI,
// targeting and weapons, and never consults an Ogre bounding box for any of it.
//
// Two consequences drive the policy below.
//
//  1. The repair must be scoped by *mesh*, not by call site. Leaving `*_c`,
//     `*_fp` and `*_cockpit` meshes infinite keeps the intended behaviour for
//     models that really are only ever drawn from inside the cockpit, and
//     repairs exactly the shared craft meshes.
//  2. The policy must be derived from the *asset* box rather than from whatever
//     finite box the mesh happens to be holding when the infinite write lands.
//     For stock craft those are the same value, but the serializer's box is the
//     only one with a defined provenance, so using it keeps the repair
//     idempotent regardless of what else rewrote the bounds first.

static bool MeshIsFirstPersonOnly(const void* mesh)
{
    if (!g_OgreFn_ResourceGetName)
        return false;
    char lowered[128] = {};
    const std::string& name = g_OgreFn_ResourceGetName(mesh);
    const size_t length = (std::min)(name.size(), sizeof(lowered) - 1);
    for (size_t i = 0; i < length; ++i)
        lowered[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
    lowered[length] = 0;

    // Compare on the stem so both "avwalk_c" and "avwalk_c.mesh" match.
    size_t stem = length;
    if (stem >= 5 && std::strcmp(lowered + stem - 5, ".mesh") == 0)
        stem -= 5;

    static const char* const kFirstPersonSuffixes[] = { "_c", "_fp", "_cockpit" };
    for (const char* suffix : kFirstPersonSuffixes)
    {
        const size_t suffixLength = std::strlen(suffix);
        if (stem >= suffixLength &&
            std::strncmp(lowered + stem - suffixLength, suffix, suffixLength) == 0)
        {
            return true;
        }
    }
    return false;
}

static void CopyMeshNameForTrace(char* destination, size_t capacity, const void* mesh)
{
    destination[0] = 0;
    if (!g_OgreFn_ResourceGetName)
        return;
    __try
    {
        const std::string& name = g_OgreFn_ResourceGetName(mesh);
        const size_t length = (std::min)(name.size(), capacity - 1);
        if (length)
            std::memcpy(destination, name.c_str(), length);
        destination[length] = 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        destination[0] = 0;
    }
}

static float AssetBoxRadius(const RememberedMeshBounds& entry)
{
    const float dx = entry.assetMaximum[0] - entry.assetMinimum[0];
    const float dy = entry.assetMaximum[1] - entry.assetMinimum[1];
    const float dz = entry.assetMaximum[2] - entry.assetMinimum[2];
    return 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Bounded: at most kBoundsTraceLimit lines for the whole process lifetime, so a
// mission with hundreds of spawns cannot turn this into per-frame logging.
static void TraceBoundsDecision(
    const void* mesh,
    const char* action,
    uint32_t incomingExtent,
    const float* incoming,
    RememberedMeshBounds& entry,
    const float* substitute,
    const void* callSite)
{
    if (!g_BoundsTraceEnabled)
        return;
    const bool infinite = (incomingExtent == 2u);
    uint8_t& perMesh = infinite ? entry.tracedInfinite : entry.tracedFinite;
    uint32_t& emitted =
        infinite ? g_BoundsTraceInfiniteEmitted : g_BoundsTraceFiniteEmitted;
    const uint32_t limit =
        infinite ? kBoundsTraceInfiniteLimit : kBoundsTraceFiniteLimit;
    if (perMesh >= kBoundsTracePerMeshLimit || emitted >= limit)
        return;
    ++perMesh;
    ++emitted;
    const uint32_t sequence = emitted;

    char meshName[96] = {};
    CopyMeshNameForTrace(meshName, sizeof(meshName), mesh);

    uintptr_t callOffset = 0;
    char callModule[MAX_PATH] = "?";
    HMODULE owner = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(callSite),
            &owner) &&
        owner)
    {
        char modulePath[MAX_PATH] = {};
        if (GetModuleFileNameA(owner, modulePath, MAX_PATH))
        {
            const char* slash = std::strrchr(modulePath, '\\');
            const char* leaf = slash ? slash + 1 : modulePath;
            std::strncpy(callModule, leaf, sizeof(callModule) - 1);
            callModule[sizeof(callModule) - 1] = 0;
        }
        callOffset =
            reinterpret_cast<uintptr_t>(callSite) - reinterpret_cast<uintptr_t>(owner);
    }

    const bool incomingFinite = (incomingExtent == 1u);
    const char* incomingKind =
        incomingExtent == 0u ? "NULL" : (incomingFinite ? "FINITE" : "INFINITE");

    LogShimA(
        LogLevel::Info,
        "frustumcull",
        "[BOUNDSTRACE] #%u mesh=%s action=%s incoming=%s "
        "incomingMin=(%.2f,%.2f,%.2f) incomingMax=(%.2f,%.2f,%.2f) "
        "assetMin=(%.2f,%.2f,%.2f) assetMax=(%.2f,%.2f,%.2f) assetRadius=%.2f "
        "newMin=(%.2f,%.2f,%.2f) newMax=(%.2f,%.2f,%.2f) callSite=%s+0x%IX tid=%lu",
        sequence,
        meshName[0] ? meshName : "<unnamed>",
        action,
        incomingKind,
        incomingFinite ? incoming[0] : 0.0f,
        incomingFinite ? incoming[1] : 0.0f,
        incomingFinite ? incoming[2] : 0.0f,
        incomingFinite ? incoming[3] : 0.0f,
        incomingFinite ? incoming[4] : 0.0f,
        incomingFinite ? incoming[5] : 0.0f,
        entry.assetMinimum[0], entry.assetMinimum[1], entry.assetMinimum[2],
        entry.assetMaximum[0], entry.assetMaximum[1], entry.assetMaximum[2],
        AssetBoxRadius(entry),
        substitute ? substitute[0] : 0.0f,
        substitute ? substitute[1] : 0.0f,
        substitute ? substitute[2] : 0.0f,
        substitute ? substitute[3] : 0.0f,
        substitute ? substitute[4] : 0.0f,
        substitute ? substitute[5] : 0.0f,
        callModule,
        callOffset,
        GetCurrentThreadId());
}

// Smallest axis extent, in world units, a serialized box may have and still be
// trusted to contain a craft. Real craft are metres across on every axis.
constexpr float kMinRestorableAxisExtent = 0.05f;

static bool AssetBoxUsableForRestore(const RememberedMeshBounds& entry)
{
    for (int axis = 0; axis < 3; ++axis)
    {
        const float lo = entry.assetMinimum[axis];
        const float hi = entry.assetMaximum[axis];
        if (!std::isfinite(lo) || !std::isfinite(hi))
            return false;
        if (hi - lo < kMinRestorableAxisExtent)
            return false;
    }
    return true;
}

// Fills `out` with min[3],max[3] and returns true when this _setBounds call
// should be replaced. Runs inside the caller's __try.
static bool DecideRestoredBounds(
    const void* mesh,
    const float* box,
    uint32_t extent,
    float* out,
    const void* callSite)
{
    if (extent != 1u && extent != 2u)
        return false;

    RememberedMeshBounds* entry = FindRememberedMeshBoundsMutable(mesh);
    if (!entry || !entry->haveAsset)
    {
        // No serializer box on record, so there is nothing trustworthy to
        // restore. Stock behaviour, including an infinite box, is preserved.
        if (extent == 2u)
            ++g_RestoreBoundsUnknownAsset;
        return false;
    }

    if (!entry->restoreClassified)
    {
        entry->restoreClassified = true;
        entry->restoreExcluded =
            !g_RestoreCraftBoundsAllMeshes && MeshIsFirstPersonOnly(mesh);
    }
    if (entry->restoreExcluded)
    {
        if (extent == 2u)
            ++g_RestoreBoundsExcluded;
        return false;
    }

    // A culling box is only as good as the serialized one it is built from. A
    // mesh whose exporter wrote a non-finite, inverted or flat box would be
    // culled while on screen, so it keeps the stock infinite box instead.
    if (!AssetBoxUsableForRestore(*entry))
    {
        if (extent == 2u)
            ++g_RestoreBoundsUnknownAsset;
        return false;
    }

    if (extent != 2u && !entry->sawInfinite && !g_RestoreCraftBoundsObserveOnly)
    {
        // This mesh has never been given an infinite box, so there is nothing
        // here to repair and no reason to touch its bounds. Observe mode is
        // exempt because it changes nothing and this gate would otherwise hide
        // any post-load rewrite on exactly the meshes worth measuring: craft
        // that own a dedicated cockpit model never go infinite, so their world
        // mesh is the one nothing else would ever report on.
        return false;
    }

    float policy[6];
    for (int axis = 0; axis < 3; ++axis)
    {
        // Inflate about the box centre, not about the origin. Ogre's
        // AxisAlignedBox::scale(), which 0x0067F860 uses, scales about the
        // origin and is *not* containment-preserving: apammo.mesh has
        // assetMin.y = 0.29, so scaling by 2 lifts the floor of the box to 0.58
        // and leaves real geometry outside it. Centre inflation always contains
        // the asset box.
        const float centre =
            0.5f * (entry->assetMinimum[axis] + entry->assetMaximum[axis]);
        const float half =
            0.5f * (entry->assetMaximum[axis] - entry->assetMinimum[axis]) *
            g_RestoreCraftBoundsScale;
        policy[axis] = centre - half;
        policy[3 + axis] = centre + half;
    }

    if (extent == 2u)
    {
        entry->sawInfinite = true;
        std::memcpy(out, policy, sizeof(policy));
        if (g_RestoreCraftBoundsObserveOnly)
        {
            TraceBoundsDecision(mesh, "observed", extent, box, *entry, out, callSite);
            return false;
        }
        ++g_RestoreBoundsSubstituted;
        TraceBoundsDecision(mesh, "restored", extent, box, *entry, out, callSite);
        return true;
    }

    // A finite write to a mesh the defect *did* touch, landing outside the
    // policy box. No stock path is known to produce one -- the only scale-by-2
    // in the executable is guarded on the name "abspow", which never goes
    // infinite -- so in practice this clamp does not fire; a 20-walker observe
    // run recorded zero. It is kept because it costs nothing and it pins the
    // mesh to one deterministic box if a mod or a future build does rewrite
    // bounds after the infinite write.
    // Only oversized writes are traced; ordinary load-time writes would swamp
    // the budget.
    bool oversized = false;
    for (int axis = 0; axis < 3; ++axis)
    {
        const float tolerance =
            0.02f * std::fabs(policy[3 + axis] - policy[axis]) + 1.0e-3f;
        if (box[axis] < policy[axis] - tolerance ||
            box[3 + axis] > policy[3 + axis] + tolerance)
        {
            oversized = true;
            break;
        }
    }
    if (!oversized)
        return false;

    std::memcpy(out, policy, sizeof(policy));
    if (g_RestoreCraftBoundsObserveOnly)
    {
        TraceBoundsDecision(mesh, "observed-oversized", extent, box, *entry, out, callSite);
        return false;
    }
    if (!g_RestoreCraftBoundsPin)
    {
        TraceBoundsDecision(mesh, "left-oversized", extent, box, *entry, out, callSite);
        return false;
    }

    ++g_RestoreBoundsPinned;
    TraceBoundsDecision(mesh, "pinned", extent, box, *entry, out, callSite);
    return true;
}

// Reported per event rather than on a timer. Bounds writes only happen when a
// craft is created, so the rate is naturally low, and a 1 Hz aggregate loses
// the tail: nothing calls _setBounds again after the last spawn, so the final
// state would never be logged. The hard cap keeps a long mission with heavy
// respawning bounded.
static uint32_t g_RestoreBoundsReportsEmitted = 0;
constexpr uint32_t kRestoreBoundsReportLimit = 256;

static void ReportRestoreBoundsIfDue()
{
    if (!g_RestoreCraftBoundsEnabled)
        return;
    if (g_RestoreBoundsSubstituted == g_RestoreBoundsSubstitutedAtLastLog &&
        g_RestoreBoundsPinned == g_RestoreBoundsPinnedAtLastLog)
    {
        return;
    }
    g_RestoreBoundsSubstitutedAtLastLog = g_RestoreBoundsSubstituted;
    g_RestoreBoundsPinnedAtLastLog = g_RestoreBoundsPinned;
    if (g_RestoreBoundsReportsEmitted >= kRestoreBoundsReportLimit)
        return;
    ++g_RestoreBoundsReportsEmitted;

    LogShimA(
        LogLevel::Info,
        "frustumcull",
        "[RESTOREBOUNDS] restored=%llu pinned=%llu firstPersonLeftInfinite=%llu "
        "noAssetBox=%llu knownMeshes=%u scale=%.2f scope=%s mode=%s",
        static_cast<unsigned long long>(g_RestoreBoundsSubstituted),
        static_cast<unsigned long long>(g_RestoreBoundsPinned),
        static_cast<unsigned long long>(g_RestoreBoundsExcluded),
        static_cast<unsigned long long>(g_RestoreBoundsUnknownAsset),
        g_RememberedMeshBounds.Live(),
        g_RestoreCraftBoundsScale,
        g_RestoreCraftBoundsAllMeshes ? "all" : "shared",
        g_RestoreCraftBoundsObserveOnly
            ? "observe"
            : (g_RestoreCraftBoundsPin ? "pin" : "infinite"));
}

static void __fastcall MeshSetBoundsHook(
    void* mesh, void* /*unusedEdx*/, const void* bounds, bool pad)
{
    const void* const callSite = _ReturnAddress();

    // With RestoreCraftBounds off this is observe-only, exactly as
    // the first repair experiment shipped it: the asset's finite box is
    // captured on its way past so the private cull has something to fall back
    // on, and Ogre's own state is left exactly as Redux wants it.
    float substitute[6] = {};
    bool haveSubstitute = false;

    if (bounds)
    {
        __try
        {
            const auto* box = static_cast<const float*>(bounds);
            uint32_t extent = 0;
            std::memcpy(&extent, box + 6, sizeof(extent));
            if (extent == 1u)
                RememberMeshBounds(mesh, box);
            RegisterScrapMeshIfNamed(mesh);
            if (g_RestoreCraftBoundsEnabled)
            {
                haveSubstitute =
                    DecideRestoredBounds(mesh, box, extent, substitute, callSite);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            haveSubstitute = false;
        }
    }

    if (haveSubstitute && g_OgreFn_AabbCtor6 && g_OgreFn_MeshSetBoundsOriginal)
    {
        // Build the replacement with Ogre's own constructor rather than by
        // writing a hand-laid struct, so the object is correct for whatever
        // AxisAlignedBox layout this OgreMain build actually uses.
        __try
        {
            alignas(16) unsigned char storage[64] = {};
            g_OgreFn_AabbCtor6(
                storage,
                substitute[0], substitute[1], substitute[2],
                substitute[3], substitute[4], substitute[5]);
            g_OgreFn_MeshSetBoundsOriginal(mesh, storage, pad);
            ReportRestoreBoundsIfDue();
            return;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            // Fall through and let the stock call happen.
        }
    }

    if (g_OgreFn_MeshSetBoundsOriginal)
        g_OgreFn_MeshSetBoundsOriginal(mesh, bounds, pad);
    ReportRestoreBoundsIfDue();
}

static void __fastcall EntityUpdateRenderQueueHook(
    void* entity, void* /*unusedEdx*/, void* renderQueue)
{
    if (t_EntityFrustumCullSuppress)
    {
        // This entity's world bounds were tested against the current camera and
        // found entirely outside it. Submitting nothing is the whole point.
        return;
    }
    if (g_PoolSubmitCensusEnabled)
    {
        // Traversal-originated calls are tagged by ProcessVisibleObjectHook;
        // anything else reaching here for a pool entity is the manual path.
        const int kind = t_PoolCensusTraversalKind ? t_PoolCensusTraversalKind
                                                   : ClassifyPoolEntity(entity);
        if (kind)
        {
            if (t_PoolCensusTraversalKind)
                ++g_PoolCensusQueuedTraversal[kind - 1];
            else
                ++g_PoolCensusQueuedOther[kind - 1];
        }
    }
    if (g_OgreFn_EntityUpdateRenderQueueOriginal)
        g_OgreFn_EntityUpdateRenderQueueOriginal(entity, renderQueue);
}

static void ReportFrustumCullIntervalIfDue()
{
    const DWORD now = GetTickCount();
    if (g_FrustumCullLogTick == 0)
    {
        g_FrustumCullLogTick = now;
        return;
    }
    const DWORD windowMs = static_cast<DWORD>(now - g_FrustumCullLogTick);
    // First summary after 1 s proves the culler is live; later ones every
    // 30 s (each reports its own windowMs and per-window deltas).
    static bool s_FirstSummaryLogged = false;
    if (windowMs < (s_FirstSummaryLogged ? 30000u : 1000u))
        return;
    s_FirstSummaryLogged = true;

    const uint64_t tested = g_FrustumCullTested - g_FrustumCullTestedAtLastLog;
    const uint64_t culled = g_FrustumCullCulled - g_FrustumCullCulledAtLastLog;
    const uint64_t recovered = g_FrustumCullRecovered - g_FrustumCullRecoveredAtLastLog;
    const uint64_t unrecoverable =
        g_FrustumCullUnrecoverable - g_FrustumCullUnrecoverableAtLastLog;
    const uint64_t shadowSkipped =
        g_FrustumCullShadowSkipped - g_FrustumCullShadowSkippedAtLastLog;
    const uint64_t nonEntity = g_FrustumCullNonEntity - g_FrustumCullNonEntityAtLastLog;
    g_FrustumCullLogTick = now;
    g_FrustumCullTestedAtLastLog = g_FrustumCullTested;
    g_FrustumCullCulledAtLastLog = g_FrustumCullCulled;
    g_FrustumCullRecoveredAtLastLog = g_FrustumCullRecovered;
    g_FrustumCullUnrecoverableAtLastLog = g_FrustumCullUnrecoverable;
    g_FrustumCullShadowSkippedAtLastLog = g_FrustumCullShadowSkipped;
    g_FrustumCullNonEntityAtLastLog = g_FrustumCullNonEntity;
    const uint64_t fogMain = g_FogCullMain - g_FogCullMainAtLastLog;
    const uint64_t fogGlow = g_FogCullGlow - g_FogCullGlowAtLastLog;
    const uint64_t fogKeptOverride = g_FogCullKeptOverride - g_FogCullKeptOverrideAtLastLog;
    g_FogCullMainAtLastLog = g_FogCullMain;
    g_FogCullGlowAtLastLog = g_FogCullGlow;
    g_FogCullKeptOverrideAtLastLog = g_FogCullKeptOverride;

    uint64_t scrapSkipped[ScrapRender::kTrackedCascades + 1] = {};
    for (uint32_t i = 0; i <= ScrapRender::kTrackedCascades; ++i)
    {
        scrapSkipped[i] = g_ScrapShadowSkipped[i] - g_ScrapShadowSkippedAtLastLog[i];
        g_ScrapShadowSkippedAtLastLog[i] = g_ScrapShadowSkipped[i];
    }
    const uint64_t scrapKept = g_ScrapShadowKept - g_ScrapShadowKeptAtLastLog;
    g_ScrapShadowKeptAtLastLog = g_ScrapShadowKept;

    const uint64_t scrapGlowSkipped = g_ScrapGlowSkipped - g_ScrapGlowSkippedAtLastLog;
    g_ScrapGlowSkippedAtLastLog = g_ScrapGlowSkipped;

    const uint64_t scrapDrawSkipped = g_ScrapDrawSkipped - g_ScrapDrawSkippedAtLastLog;
    g_ScrapDrawSkippedAtLastLog = g_ScrapDrawSkipped;

    // Per-pass split: casters skipped in shadow cameras 0/1/2 (+ any further
    // camera), casters kept, and live scrap meshes. Cascade numbering is by
    // first appearance after a non-shadow traversal; telemetry only.
    char scrapText[160] = {};
    if (g_ScrapShadowActive)
    {
        std::snprintf(
            scrapText,
            sizeof(scrapText),
            " scrapShadowSkipped=%llu/%llu/%llu(+%llu) scrapShadowKept=%llu "
            "scrapMeshes=%u scrapShadowDistance=%d",
            static_cast<unsigned long long>(scrapSkipped[0]),
            static_cast<unsigned long long>(scrapSkipped[1]),
            static_cast<unsigned long long>(scrapSkipped[2]),
            static_cast<unsigned long long>(scrapSkipped[3]),
            static_cast<unsigned long long>(scrapKept),
            g_ScrapMeshes.Live(),
            g_ScrapShadowDistanceMetres);
    }
    char scrapGlowText[64] = {};
    if (g_ScrapGlowActive)
    {
        std::snprintf(
            scrapGlowText,
            sizeof(scrapGlowText),
            " scrapGlowSkipped=%llu scrapMeshes=%u",
            static_cast<unsigned long long>(scrapGlowSkipped),
            g_ScrapMeshes.Live());
    }
    // Submissions skipped across all passes (main, glow and shadow cascades).
    char scrapDrawText[80] = {};
    if (g_ScrapDrawActive)
    {
        std::snprintf(
            scrapDrawText,
            sizeof(scrapDrawText),
            " scrapDrawSkipped=%llu scrapDrawDistance=%d",
            static_cast<unsigned long long>(scrapDrawSkipped),
            g_ScrapDrawDistanceMetres);
    }

    LogShimA(
        LogLevel::Info,
        "frustumcull",
        "[FRUSTUMCULL] windowMs=%lu tested=%llu culled=%llu (%.1f%%) "
        "recoveredBounds=%llu ineligible=%llu nonEntity=%llu shadowPassSkipped=%llu "
        "rememberedMeshes=%u margin=%.2f "
        "fogCulledMain=%llu fogCulledGlow=%llu fogKeptOverride=%llu animLodSkippedTotal=%llu%s%s%s",
        static_cast<unsigned long>(windowMs),
        static_cast<unsigned long long>(tested),
        static_cast<unsigned long long>(culled),
        tested ? (100.0 * static_cast<double>(culled) / static_cast<double>(tested)) : 0.0,
        static_cast<unsigned long long>(recovered),
        static_cast<unsigned long long>(unrecoverable),
        static_cast<unsigned long long>(nonEntity),
        static_cast<unsigned long long>(shadowSkipped),
        g_RememberedMeshBounds.Live(),
        g_FrustumCullMargin,
        static_cast<unsigned long long>(fogMain),
        static_cast<unsigned long long>(fogGlow),
        static_cast<unsigned long long>(fogKeptOverride),
        static_cast<unsigned long long>(g_AnimLodSkipped),
        scrapText,
        scrapGlowText,
        scrapDrawText);

    if (g_FrustumCullCensusEnabled)
        DumpFrustumCullCensus();
}

enum class ScrapShadowOutcome
{
    NotScrap,
    Keep,
    Skip,
};

enum class ScrapDistance
{
    NotScrap,
    Unknown,
    Known,
};

// Squared distance from the viewing camera to a registered scrap Entity's node
// origin. In a shadow traversal the viewing camera is the viewport camera the
// shadow texture serves (main, target picture-in-picture or sniper view), else
// the main camera; in any other traversal it is the camera being rendered.
// Unknown on any missing piece or fault, so callers keep the submission.
static ScrapDistance TryGetScrapViewDistanceSquared(
    void* movableObject, const void* camera, bool shadowPass, float& distanceSquared)
{
    if (g_ScrapMeshes.Live() == 0 || !IsOgreEntityObject(movableObject))
        return ScrapDistance::NotScrap;
    if (!g_ScrapMeshes.Contains(TryGetEntityMesh(movableObject)))
        return ScrapDistance::NotScrap;
    // Signature-checked "RenderGlobals" row; cached after the first hit and
    // rate-limited on a miss, so this is an atomic load per call.
    const uintptr_t globalsSlot = shadowPass ? EngineGlobals::RenderGlobals() : 0;
    __try
    {
        const void* viewCamera = shadowPass ? nullptr : camera;
        if (shadowPass && g_OgreFn_CameraGetLodCamera && camera)
        {
            const void* lodCamera = g_OgreFn_CameraGetLodCamera(camera);
            if (lodCamera != camera)
                viewCamera = lodCamera;
        }
        if (!viewCamera && shadowPass)
        {
            if (!globalsSlot)
                return ScrapDistance::Unknown;
            const uintptr_t globals = *reinterpret_cast<const uintptr_t*>(globalsSlot);
            if (!globals)
                return ScrapDistance::Unknown;
            viewCamera = *reinterpret_cast<void* const*>(
                globals + kRenderGlobalsMainCameraOffset);
        }
        if (!viewCamera)
            return ScrapDistance::Unknown;
        const float* eye = g_OgreFn_CameraGetDerivedPosition(viewCamera);
        // Ogre::Matrix4 is row-major; the translation is m[0..2][3].
        const auto* transform =
            static_cast<const float*>(g_OgreFn_MovableGetFullTransform(movableObject));
        if (!eye || !transform)
            return ScrapDistance::Unknown;
        const float origin[3] = { transform[3], transform[7], transform[11] };
        distanceSquared = ScrapRender::DistanceSquared(eye, origin);
        return ScrapDistance::Known;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return ScrapDistance::Unknown;
    }
}

// Skip: the object is an Entity whose mesh is a registered scrap mesh, and its
// node origin lies farther than the threshold from the viewing camera. Every
// unknown or fault keeps the caster.
static ScrapShadowOutcome DecideScrapShadow(void* movableObject, const void* shadowCamera)
{
    float distanceSquared = 0.0f;
    switch (TryGetScrapViewDistanceSquared(movableObject, shadowCamera, true, distanceSquared))
    {
    case ScrapDistance::NotScrap:
        return ScrapShadowOutcome::NotScrap;
    case ScrapDistance::Unknown:
        return ScrapShadowOutcome::Keep;
    case ScrapDistance::Known:
        break;
    }
    return ScrapRender::ShouldSkipShadowCaster(distanceSquared, g_ScrapShadowDistanceMetres)
        ? ScrapShadowOutcome::Skip
        : ScrapShadowOutcome::Keep;
}

// [Fixes] ScrapDrawDistance: true only for a registered scrap Entity farther
// than the threshold from the viewing camera, in any traversal.
static bool IsScrapBeyondDrawDistance(void* movableObject, const void* camera, bool shadowPass)
{
    float distanceSquared = 0.0f;
    return TryGetScrapViewDistanceSquared(movableObject, camera, shadowPass, distanceSquared) ==
            ScrapDistance::Known &&
        ScrapRender::ShouldSkipScrapDraw(distanceSquared, g_ScrapDrawDistanceMetres);
}

// True only for a registered scrap Entity submitted to the glow pass (main
// camera, a viewport other than the main one, material scheme "glow"; the same
// identification DecideFogDistanceCull uses). The scrap test runs first: it is
// pointer compares only, so other objects never pay for the viewport reads.
// Every unknown or fault keeps the submission. Own function: __try with no
// unwinding.
static bool IsScrapGlowSubmission(void* movableObject, void* camera)
{
    if (g_ScrapMeshes.Live() == 0 || !IsOgreEntityObject(movableObject))
        return false;
    if (!g_ScrapMeshes.Contains(TryGetEntityMesh(movableObject)))
        return false;
    const uintptr_t globalsSlot = EngineGlobals::RenderGlobals();
    if (!globalsSlot)
        return false;
    __try
    {
        const uintptr_t record = *reinterpret_cast<const uintptr_t*>(globalsSlot);
        if (!record)
            return false;
        void* const sceneManager = *reinterpret_cast<void* const*>(record + 0x08);
        void* const mainCamera = *reinterpret_cast<void* const*>(record + 0x10);
        void* const mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
        if (!sceneManager || !mainCamera || !mainViewport || camera != mainCamera)
            return false;
        void* const viewport = g_OgreFn_SceneManagerGetCurrentViewport(sceneManager);
        if (!viewport || viewport == mainViewport)
            return false;
        const std::string& scheme = g_OgreFn_ViewportGetMaterialScheme(viewport);
        return ScrapRender::ShouldSkipGlowSubmission(
            g_ScrapGlowEnabled, true, ScrapRender::IsGlowPass(true, false, scheme.c_str()));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static void __fastcall ProcessVisibleObjectHook(
    void* renderQueue,
    void* /*unusedEdx*/,
    void* movableObject,
    void* camera,
    bool onlyShadowCasters,
    void* visibleBounds)
{
    const bool frustumActive = g_EntityFrustumCullEnabled && !g_EntityFrustumCullStoodDown;
    if (!frustumActive && !g_FogDistanceCullEnabled && !g_AnimationRateLodActive &&
        !g_CulledBoneSyncActive && !g_SkipDebrisShadowsActive && !g_SkipNonEmissiveGlowActive &&
        !g_ScrapDrawActive && !g_ScrapGlowActive && !g_ScrapShadowActive &&
        !g_PoolSubmitCensusEnabled)
    {
        if (g_OgreFn_ProcessVisibleObjectOriginal)
        {
            g_OgreFn_ProcessVisibleObjectOriginal(
                renderQueue, movableObject, camera, onlyShadowCasters, visibleBounds);
        }
        return;
    }

    bool cull = false;
    int extentKind = -1;
    bool recovered = false;
    int movableKindCached = -1;
    auto movableKind = [&]() -> OgreMovableKind {
        if (movableKindCached < 0)
            movableKindCached = static_cast<int>(ClassifyOgreMovableObject(movableObject));
        return static_cast<OgreMovableKind>(movableKindCached);
    };
    auto isEntity = [&]() -> bool {
        return movableKind() == OgreMovableKind::Entity;
    };

    if (frustumActive &&
        movableObject && camera &&
        g_OgreFn_CameraIsVisibleBox && g_OgreFn_MovableGetWorldBoundingBox)
    {
        if (onlyShadowCasters)
        {
            // Shadow-caster traversal. Deliberately untouched in this version so
            // every cascade, caster and cascade transition stays bit-identical.
            ++g_FrustumCullShadowSkipped;
        }
        else if (!isEntity())
        {
            // Not an Entity, so suppression could not take effect even if the
            // object were outside the frustum. Skip the test entirely.
            ++g_FrustumCullNonEntity;
        }
        else
        {
            switch (DecideFrustumCull(movableObject, camera, extentKind, recovered))
            {
            case FrustumCullOutcome::Cull:
                ++g_FrustumCullTested;
                ++g_FrustumCullCulled;
                cull = true;
                break;
            case FrustumCullOutcome::Submit:
                ++g_FrustumCullTested;
                break;
            case FrustumCullOutcome::Ineligible:
                ++g_FrustumCullUnrecoverable;
                break;
            }
            if (recovered)
                ++g_FrustumCullRecovered;
            if (g_FrustumCullCensusEnabled)
                RecordFrustumCullCensus(movableObject, extentKind, cull, recovered);
        }
    }

    // Fog-distance cull: main camera, non-shadow. Entities suppress via
    // Entity::_updateRenderQueue; pure-FX movables (ParticleSystem, BillboardSet,
    // RibbonTrail, BillboardChain) skip submission directly.
    bool hasCachedNearestDepth = false;
    float cachedNearestDepth = 0.0f;
    if (g_FogDistanceCullEnabled && !cull && !onlyShadowCasters &&
        movableObject && camera)
    {
        const OgreMovableKind kind = movableKind();
        if (kind == OgreMovableKind::Entity)
        {
            bool glowPass = false;
            const openshim::fogcull::Decision fog =
                DecideFogDistanceCull(
                    movableObject, camera, glowPass, hasCachedNearestDepth, cachedNearestDepth);
            if (fog == openshim::fogcull::Decision::Cull)
            {
                cull = true;
                ++(glowPass ? g_FogCullGlow : g_FogCullMain);
            }
            else if (fog == openshim::fogcull::Decision::KeepFogOverride)
            {
                ++g_FogCullKeptOverride;
            }
        }
        else if (kind == OgreMovableKind::FogCullableFx)
        {
            if (DecideFxFogDistanceCull(movableObject, camera) == openshim::fogcull::Decision::Cull)
            {
                ++g_FogCullFx;
                ReportFrustumCullIntervalIfDue();
                return;
            }
        }
    }

    // Scrap draw distance: every traversal (main, glow, shadow), only when
    // [Fixes] ScrapDrawDistance > 0 (g_ScrapDrawActive is never set at 0).
    if (g_ScrapDrawActive && !cull && movableObject && camera &&
        IsScrapBeyondDrawDistance(movableObject, camera, onlyShadowCasters))
    {
        cull = true;
        ++g_ScrapDrawSkipped;
    }

    // Scrap glow: only the glow-pass submission of scrap, only when [Fixes]
    // ScrapGlow=0 (g_ScrapGlowActive is never set at the default).
    if (g_ScrapGlowActive && !cull && !onlyShadowCasters && movableObject && camera &&
        IsScrapGlowSubmission(movableObject, camera))
    {
        cull = true;
        ++g_ScrapGlowSkipped;
    }

    // Skip non-emissive entities in the glow compositor pass ([Fixes] SkipNonEmissiveGlow).
    if (g_SkipNonEmissiveGlowActive && !cull && !onlyShadowCasters &&
        movableObject && camera && isEntity() &&
        IsNonEmissiveGlowSubmission(movableObject, camera))
    {
        cull = true;
        ++g_NonEmissiveGlowSkipped;
    }

    // Skip shadow casting on destruction chunks, gibs, and shell casings ([Fixes] SkipDebrisShadows).
    if (g_SkipDebrisShadowsActive && !cull && onlyShadowCasters &&
        movableObject && isEntity())
    {
        if (IsSkinnedGibEntity(movableObject) ||
            IsShellCasingEntity(movableObject) ||
            (g_DebrisMeshes.Live() > 0 && g_DebrisMeshes.Contains(TryGetEntityMesh(movableObject))))
        {
            // Also clear castShadows directly on the Ogre::MovableObject so
            // Ogre skips it before _findVisibleObjects on all subsequent frames.
            if (g_OgreFn_MovableSetCastShadows)
            {
                __try { g_OgreFn_MovableSetCastShadows(movableObject, false); }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            cull = true;
            ++g_DebrisShadowsSkipped;
        }
    }

    if (g_ScrapShadowActive && movableObject)
    {
        if (!onlyShadowCasters)
        {
            // Any main or glow traversal ends a run of shadow textures.
            g_ScrapShadowCameraOrder.Reset();
        }
        else if (!cull)
        {
            switch (DecideScrapShadow(movableObject, camera))
            {
            case ScrapShadowOutcome::Skip:
                ++g_ScrapShadowSkipped[g_ScrapShadowCameraOrder.IndexFor(camera)];
                cull = true;
                break;
            case ScrapShadowOutcome::Keep:
                ++g_ScrapShadowKept;
                break;
            case ScrapShadowOutcome::NotScrap:
                break;
            }
        }
    }

    // Record entity skeleton visibility for culled-entity Obj76::SyncNode
    // throttling (covers both visible passes and culled entities).
    if (g_CulledBoneSyncActive && movableObject && isEntity())
    {
        NoteEntitySkeletonVisibility(movableObject, !cull);
    }

    // Distance-based animation update-rate LOD: for visible hardware-skinned
    // entities, throttle Entity::updateAnimation on distant frames so cached
    // bone matrices are reused. Shadow-caster passes run first in a frame and
    // would otherwise do the full update, so they use the depth the main pass
    // last recorded for the entity.
    const bool skipAnim =
        g_AnimationRateLodActive && !cull &&
        movableObject && camera && isEntity() &&
        DecideAnimationRateLodSkip(
            movableObject, camera, onlyShadowCasters, hasCachedNearestDepth, cachedNearestDepth);

    // The original always runs, so _notifyCurrentCamera and the visibleBounds
    // bookkeeping that feeds PSSM cascade fitting are unchanged. Only
    // Entity::_updateRenderQueue is suppressed, and only for this object.
    const bool previous = t_EntityFrustumCullSuppress;
    void* const previousAnimSkip = t_EntityAnimLodSkip;
    t_EntityFrustumCullSuppress = cull;
    t_EntityAnimLodSkip = skipAnim ? movableObject : nullptr;
    const int previousPoolKind = t_PoolCensusTraversalKind;
    if (g_PoolSubmitCensusEnabled && movableObject)
    {
        const int kind = ClassifyPoolEntity(movableObject);
        if (kind)
            ++(onlyShadowCasters ? g_PoolCensusTraversalShadow : g_PoolCensusTraversalMain)[kind - 1];
        t_PoolCensusTraversalKind = kind;
    }
    if (g_OgreFn_ProcessVisibleObjectOriginal)
    {
        g_OgreFn_ProcessVisibleObjectOriginal(
            renderQueue, movableObject, camera, onlyShadowCasters, visibleBounds);
    }
    t_EntityFrustumCullSuppress = previous;
    t_EntityAnimLodSkip = previousAnimSkip;

    ReportFrustumCullIntervalIfDue();
    t_PoolCensusTraversalKind = previousPoolKind;
    if (g_PoolSubmitCensusEnabled)
        ReportPoolSubmitCensusIfDue();
}

// -------------------------------------------------------------- install -----

void InstallEntityFrustumCullingIfEnabled()
{
    if (g_EntityFrustumCullInstalled)
        return;

    // [Fixes] ScrapShadowDistance, read once and cached (this installer is
    // retried from the settle loop). The environment variable overrides the
    // INI for A/B benches.
    static bool s_scrapShadowSettingRead = false;
    if (!s_scrapShadowSettingRead)
    {
        s_scrapShadowSettingRead = true;
        long requested = 0;
        std::string text;
        if (TryGetUserConfigString("Fixes", "ScrapShadowDistance", text))
            requested = std::strtol(text.c_str(), nullptr, 10);
        if (const char* envText = std::getenv("OPENSHIM_SCRAP_SHADOW_DISTANCE"))
        {
            // Override only on a parsed number, so a stray non-numeric value
            // cannot silently switch off an INI setting.
            char* end = nullptr;
            const long envValue = std::strtol(envText, &end, 10);
            if (end != envText)
                requested = envValue;
        }
        g_ScrapShadowDistanceMetres = ScrapRender::ClampShadowDistanceMetres(requested);

        // [Fixes] ScrapGlow, same pattern: OPENSHIM_SCRAP_GLOW overrides the
        // INI only when it parses.
        std::string glowText;
        if (TryGetUserConfigString("Fixes", "ScrapGlow", glowText))
            ScrapRender::TryParseScrapGlowSetting(glowText.c_str(), g_ScrapGlowEnabled);
        ScrapRender::TryParseScrapGlowSetting(std::getenv("OPENSHIM_SCRAP_GLOW"), g_ScrapGlowEnabled);

        // [Fixes] ScrapDrawDistance, same pattern as ScrapShadowDistance.
        long drawRequested = 0;
        std::string drawText;
        if (TryGetUserConfigString("Fixes", "ScrapDrawDistance", drawText))
            drawRequested = std::strtol(drawText.c_str(), nullptr, 10);
        if (const char* envText = std::getenv("OPENSHIM_SCRAP_DRAW_DISTANCE"))
        {
            char* end = nullptr;
            const long envValue = std::strtol(envText, &end, 10);
            if (end != envText)
                drawRequested = envValue;
        }
        g_ScrapDrawDistanceMetres = ScrapRender::ClampDrawDistanceMetres(drawRequested);
    }

    if (!g_EntityFrustumCullEnabled && !g_RestoreCraftBoundsEnabled &&
        !g_FogDistanceCullEnabled && !g_AnimationRateLodEnabled &&
        !g_HalfRateFarShadowsEnabled && !g_SkipDebrisShadowsEnabled &&
        !g_SkipNonEmissiveGlowEnabled &&
        g_ScrapShadowDistanceMetres == 0 && g_ScrapGlowEnabled &&
        g_ScrapDrawDistanceMetres == 0)
        return;
    if (!GetModuleHandleA("OgreMain.dll"))
        return;
    g_EntityFrustumCullInstalled = true;

    if (const char* poolCensus = std::getenv("OPENSHIM_POOL_SUBMIT_CENSUS"))
        g_PoolSubmitCensusEnabled = poolCensus[0] == '1';

    if (const char* marginText = std::getenv("OPENSHIM_FRUSTUM_CULL_MARGIN"))
    {
        const double parsed = std::atof(marginText);
        if (parsed >= 0.0 && parsed <= 4.0)
            g_FrustumCullMargin = static_cast<float>(parsed);
    }
    if (const char* scaleText = std::getenv("OPENSHIM_RESTORE_CRAFT_BOUNDS_SCALE"))
    {
        // 1.0 is the asset's own box; 2.0 reproduces Redux's own scale(2,2,2).
        const double parsed = std::atof(scaleText);
        if (parsed >= 1.0 && parsed <= 8.0)
            g_RestoreCraftBoundsScale = static_cast<float>(parsed);
    }
    if (const char* scopeText = std::getenv("OPENSHIM_RESTORE_CRAFT_BOUNDS_SCOPE"))
    {
        // "shared" (default) leaves dedicated first-person models infinite;
        // "all" repairs every mesh whose serializer box was observed.
        g_RestoreCraftBoundsAllMeshes = (std::strcmp(scopeText, "all") == 0);
    }
    if (const char* modeText = std::getenv("OPENSHIM_RESTORE_CRAFT_BOUNDS_MODE"))
    {
        // "pin" (default) also clamps Redux's per-spawn doubling; "infinite"
        // touches nothing but the EXTENT_INFINITE write itself; "observe"
        // changes nothing at all and only traces.
        g_RestoreCraftBoundsObserveOnly = (std::strcmp(modeText, "observe") == 0);
        g_RestoreCraftBoundsPin =
            (std::strcmp(modeText, "infinite") != 0) && !g_RestoreCraftBoundsObserveOnly;
    }

    void* const processVisibleObjectBody = ResolveOgreExportBody(
        "?processVisibleObject@RenderQueue@Ogre@@QAEXPAVMovableObject@2@PAVCamera@2@_NPAUVisibleObjectsBoundsInfo@2@@Z");
    void* const entityUpdateRenderQueueBody = ResolveOgreExportBody(
        "?_updateRenderQueue@Entity@Ogre@@UAEXPAVRenderQueue@2@@Z");
    void* const meshSetBoundsBody = ResolveOgreExportBody(
        "?_setBounds@Mesh@Ogre@@QAEXABVAxisAlignedBox@2@_N@Z");
    void* const meshDestructorBody = ResolveOgreExportBody("??1Mesh@Ogre@@UAE@XZ");
    g_OgreFn_CameraIsVisibleBox = reinterpret_cast<FnOgreCameraIsVisibleBox>(
        ResolveOgreExportBody(
            "?isVisible@Camera@Ogre@@UBE_NABVAxisAlignedBox@2@PAW4FrustumPlane@2@@Z"));
    g_OgreFn_MovableGetWorldBoundingBox =
        reinterpret_cast<FnOgreMovableGetWorldBoundingBox>(ResolveOgreExportBody(
            "?getWorldBoundingBox@MovableObject@Ogre@@UBEABVAxisAlignedBox@2@_N@Z"));
    g_OgreFn_MovableGetFullTransform =
        reinterpret_cast<FnOgreMovableGetFullTransform>(ResolveOgreExportBody(
            "?_getParentNodeFullTransform@MovableObject@Ogre@@UBEABVMatrix4@2@XZ"));
    g_OgreFn_EntityGetMeshPtr = reinterpret_cast<FnOgreEntityGetMeshPtr>(
        ResolveOgreExportBody("?getMesh@Entity@Ogre@@QBEABV?$SharedPtr@VMesh@Ogre@@@2@XZ"));
    g_OgreFn_MeshGetBounds = reinterpret_cast<FnOgreMeshGetBoundsQuery>(
        ResolveOgreExportBody("?getBounds@Mesh@Ogre@@QBEABVAxisAlignedBox@2@XZ"));
    g_OgreFn_ResourceGetName = reinterpret_cast<FnOgreResourceGetName>(
        ResolveOgreExportBody(
            "?getName@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
    g_OgreFn_AabbCtor6 = reinterpret_cast<FnOgreAabbCtor6>(
        ResolveOgreExportBody("??0AxisAlignedBox@Ogre@@QAE@MMMMMM@Z"));
    g_OgreFn_MovableGetParentSceneNode =
        reinterpret_cast<FnOgreMovableGetParentSceneNode>(ResolveOgreExportBody(
            "?getParentSceneNode@MovableObject@Ogre@@UBEPAVSceneNode@2@XZ"));
    g_OgreFn_NodeGetParent = reinterpret_cast<FnOgreNodeGetParent>(
        ResolveOgreExportBody("?getParent@Node@Ogre@@UBEPAV12@XZ"));
    g_OgreFn_SceneNodeGetWorldAabb = reinterpret_cast<FnOgreSceneNodeGetWorldAabb>(
        ResolveOgreExportBody("?_getWorldAABB@SceneNode@Ogre@@UBEABVAxisAlignedBox@2@XZ"));
    if (g_ScrapShadowDistanceMetres > 0 || g_ScrapDrawDistanceMetres > 0)
    {
        g_OgreFn_CameraGetDerivedPosition = reinterpret_cast<FnOgreCameraGetDerivedPosition>(
            ResolveOgreExportBody("?getDerivedPosition@Camera@Ogre@@QBEABVVector3@2@XZ"));
        // Optional: without it the main camera is used.
        g_OgreFn_CameraGetLodCamera = reinterpret_cast<FnOgreCameraGetLodCamera>(
            ResolveOgreExportBody("?getLodCamera@Camera@Ogre@@UBEPBV12@XZ"));
        const bool scrapReady =
            processVisibleObjectBody && entityUpdateRenderQueueBody &&
            g_OgreFn_MovableGetFullTransform && g_OgreFn_EntityGetMeshPtr &&
            g_OgreFn_ResourceGetName && g_OgreFn_CameraGetDerivedPosition;
        if (!scrapReady)
        {
            LogShimA(
                LogLevel::Warn,
                "frustumcull",
                "[FRUSTUMCULL] scrap shadow/draw distance stood down: required Ogre exports "
                "unavailable (process=%s entityRq=%s transform=%s getMesh=%s "
                "resourceName=%s derivedPos=%s)",
                processVisibleObjectBody ? "yes" : "no",
                entityUpdateRenderQueueBody ? "yes" : "no",
                g_OgreFn_MovableGetFullTransform ? "yes" : "no",
                g_OgreFn_EntityGetMeshPtr ? "yes" : "no",
                g_OgreFn_ResourceGetName ? "yes" : "no",
                g_OgreFn_CameraGetDerivedPosition ? "yes" : "no");
            g_ScrapShadowDistanceMetres = 0;
            g_ScrapDrawDistanceMetres = 0;
        }
    }
    if (!g_ScrapGlowEnabled)
    {
        g_OgreFn_SceneManagerGetCurrentViewport =
            reinterpret_cast<FnOgreSceneManagerGetCurrentViewport>(ResolveOgreExportBody(
                "?getCurrentViewport@SceneManager@Ogre@@QBEPAVViewport@2@XZ"));
        g_OgreFn_ViewportGetMaterialScheme =
            reinterpret_cast<FnOgreViewportGetMaterialScheme>(ResolveOgreExportBody(
                "?getMaterialScheme@Viewport@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
        const bool scrapGlowReady =
            processVisibleObjectBody && entityUpdateRenderQueueBody &&
            g_OgreFn_EntityGetMeshPtr && g_OgreFn_ResourceGetName &&
            g_OgreFn_SceneManagerGetCurrentViewport && g_OgreFn_ViewportGetMaterialScheme;
        if (!scrapGlowReady)
        {
            LogShimA(
                LogLevel::Warn,
                "frustumcull",
                "[FRUSTUMCULL] scrap glow option stood down: required Ogre exports "
                "unavailable (process=%s entityRq=%s getMesh=%s resourceName=%s "
                "currentViewport=%s materialScheme=%s)",
                processVisibleObjectBody ? "yes" : "no",
                entityUpdateRenderQueueBody ? "yes" : "no",
                g_OgreFn_EntityGetMeshPtr ? "yes" : "no",
                g_OgreFn_ResourceGetName ? "yes" : "no",
                g_OgreFn_SceneManagerGetCurrentViewport ? "yes" : "no",
                g_OgreFn_ViewportGetMaterialScheme ? "yes" : "no");
            g_ScrapGlowEnabled = true;
        }
    }

    const bool cullExportsReady =
        processVisibleObjectBody && entityUpdateRenderQueueBody &&
        g_OgreFn_CameraIsVisibleBox && g_OgreFn_MovableGetWorldBoundingBox &&
        g_OgreFn_MovableGetFullTransform && g_OgreFn_EntityGetMeshPtr;
    const bool restoreExportsReady =
        meshSetBoundsBody && g_OgreFn_AabbCtor6 && g_OgreFn_ResourceGetName;

    if (g_RestoreCraftBoundsEnabled && !restoreExportsReady)
    {
        g_RestoreCraftBoundsEnabled = false;
        LogShimA(
            LogLevel::Warn,
            "frustumcull",
            "[RESTOREBOUNDS] required Ogre exports unavailable (setBounds=%s "
            "aabbCtor=%s resourceName=%s); bounds restoration stood down",
            meshSetBoundsBody ? "yes" : "no",
            g_OgreFn_AabbCtor6 ? "yes" : "no",
            g_OgreFn_ResourceGetName ? "yes" : "no");
    }
    if (g_FogDistanceCullEnabled)
    {
        g_OgreFn_SceneManagerGetFogMode = reinterpret_cast<FnOgreSceneManagerGetFogMode>(
            ResolveOgreExportBody("?getFogMode@SceneManager@Ogre@@UBE?AW4FogMode@2@XZ"));
        g_OgreFn_SceneManagerGetFogStart = reinterpret_cast<FnOgreSceneManagerGetFogFloat>(
            ResolveOgreExportBody("?getFogStart@SceneManager@Ogre@@UBEMXZ"));
        g_OgreFn_SceneManagerGetFogEnd = reinterpret_cast<FnOgreSceneManagerGetFogFloat>(
            ResolveOgreExportBody("?getFogEnd@SceneManager@Ogre@@UBEMXZ"));
        g_OgreFn_SceneManagerGetCurrentViewport =
            reinterpret_cast<FnOgreSceneManagerGetCurrentViewport>(ResolveOgreExportBody(
                "?getCurrentViewport@SceneManager@Ogre@@QBEPAVViewport@2@XZ"));
        g_OgreFn_ViewportGetMaterialScheme =
            reinterpret_cast<FnOgreViewportGetMaterialScheme>(ResolveOgreExportBody(
                "?getMaterialScheme@Viewport@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
        g_OgreFn_CameraGetViewMatrix = reinterpret_cast<FnOgreCameraGetViewMatrix>(
            ResolveOgreExportBody("?getViewMatrix@Camera@Ogre@@QBEABVMatrix4@2@_N@Z"));
        g_OgreFn_FrustumGetNearClip = reinterpret_cast<FnOgreFrustumGetFloat>(
            ResolveOgreExportBody("?getNearClipDistance@Frustum@Ogre@@UBEMXZ"));
        g_OgreFn_FrustumGetProjectionType =
            reinterpret_cast<FnOgreFrustumGetProjectionType>(ResolveOgreExportBody(
                "?getProjectionType@Frustum@Ogre@@UBE?AW4ProjectionType@2@XZ"));
        g_OgreFn_EntityGetNumSubEntities = reinterpret_cast<FnOgreEntityGetNumSubEntities>(
            ResolveOgreExportBody("?getNumSubEntities@Entity@Ogre@@QBEIXZ"));
        g_OgreFn_EntityGetSubEntity = reinterpret_cast<FnOgreEntityGetSubEntity>(
            ResolveOgreExportBody("?getSubEntity@Entity@Ogre@@QBEPAVSubEntity@2@I@Z"));
        g_OgreFn_SubEntityGetTechnique = reinterpret_cast<FnOgreSubEntityGetTechnique>(
            ResolveOgreExportBody("?getTechnique@SubEntity@Ogre@@UBEPAVTechnique@2@XZ"));
        g_OgreFn_TechniqueGetNumPasses = reinterpret_cast<FnOgreTechniqueGetNumPasses>(
            ResolveOgreExportBody("?getNumPasses@Technique@Ogre@@QBEGXZ"));
        g_OgreFn_TechniqueGetPass = reinterpret_cast<FnOgreTechniqueGetPass>(
            ResolveOgreExportBody("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z"));
        g_OgreFn_PassGetFogOverride = reinterpret_cast<FnOgrePassGetFogOverride>(
            ResolveOgreExportBody("?getFogOverride@Pass@Ogre@@QBE_NXZ"));
        g_FogCullRenderGlobalsSlot = EngineGlobals::RenderGlobals();
        g_FogCullViewRecord = ViewRecordAddr();

        const bool fogExportsReady =
            processVisibleObjectBody && entityUpdateRenderQueueBody &&
            g_OgreFn_MovableGetWorldBoundingBox &&
            g_OgreFn_SceneManagerGetFogMode && g_OgreFn_SceneManagerGetFogStart &&
            g_OgreFn_SceneManagerGetFogEnd && g_OgreFn_SceneManagerGetCurrentViewport &&
            g_OgreFn_ViewportGetMaterialScheme && g_OgreFn_CameraGetViewMatrix &&
            g_OgreFn_FrustumGetNearClip && g_OgreFn_FrustumGetProjectionType &&
            g_OgreFn_EntityGetNumSubEntities && g_OgreFn_EntityGetSubEntity &&
            g_OgreFn_SubEntityGetTechnique && g_OgreFn_TechniqueGetNumPasses &&
            g_OgreFn_TechniqueGetPass && g_OgreFn_PassGetFogOverride &&
            g_FogCullRenderGlobalsSlot && g_FogCullViewRecord;
        if (!fogExportsReady)
        {
            g_FogDistanceCullEnabled = false;
            LogShimA(
                LogLevel::Warn,
                "frustumcull",
                "[FOGCULL] required Ogre exports or render globals unavailable "
                "(renderGlobals=%s viewRecord=%s); fog-distance cull stood down",
                g_FogCullRenderGlobalsSlot ? "yes" : "no",
                g_FogCullViewRecord ? "yes" : "no");
        }
    }

    if (!g_EntityFrustumCullEnabled && !g_RestoreCraftBoundsEnabled &&
        !g_FogDistanceCullEnabled && !g_AnimationRateLodEnabled &&
        !g_HalfRateFarShadowsEnabled && !g_SkipDebrisShadowsEnabled &&
        !g_SkipNonEmissiveGlowEnabled &&
        g_ScrapShadowDistanceMetres == 0 && g_ScrapGlowEnabled &&
        g_ScrapDrawDistanceMetres == 0)
    {
        g_EntityFrustumCullStoodDown = true;
        return;
    }
    if (!meshSetBoundsBody || !meshDestructorBody ||
        (g_EntityFrustumCullEnabled && !cullExportsReady))
    {
        g_EntityFrustumCullStoodDown = true;
        g_FogDistanceCullEnabled = false;
        LogShimA(
            LogLevel::Warn,
            "frustumcull",
            "[FRUSTUMCULL] required Ogre exports unavailable (process=%s entityRq=%s "
            "setBounds=%s meshDtor=%s isVisible=%s worldAabb=%s transform=%s getMesh=%s); "
            "culling stood down",
            processVisibleObjectBody ? "yes" : "no",
            entityUpdateRenderQueueBody ? "yes" : "no",
            meshSetBoundsBody ? "yes" : "no",
            meshDestructorBody ? "yes" : "no",
            g_OgreFn_CameraIsVisibleBox ? "yes" : "no",
            g_OgreFn_MovableGetWorldBoundingBox ? "yes" : "no",
            g_OgreFn_MovableGetFullTransform ? "yes" : "no",
            g_OgreFn_EntityGetMeshPtr ? "yes" : "no");
        return;
    }

    // Byte guards anchor on whole instructions at the function body, not on an
    // operand, so a different OgreMain build stands the feature down instead of
    // corrupting a mid-instruction boundary.
    //
    // push ebp; mov ebp,esp; push esi; mov esi,[ebp+8]   -- 7 bytes
    static const uint8_t kExpectedProcessVisibleObject[] =
    {
        0x55, 0x8B, 0xEC, 0x56, 0x8B, 0x75, 0x08
    };
    // push ebp; mov ebp,esp; sub esp,0x10                -- 6 bytes
    static const uint8_t kExpectedEntityUpdateRenderQueue[] =
    {
        0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10
    };
    // push ebp; mov ebp,esp; mov edx,[ebp+8]             -- 6 bytes
    static const uint8_t kExpectedMeshSetBounds[] =
    {
        0x55, 0x8B, 0xEC, 0x8B, 0x55, 0x08
    };
    // push ebp; mov ebp,esp; push -1 (EH prologue start)  -- 5 bytes; the same
    // shape the scene-teardown detours guard on destroyAllMovableObjects.
    // Verified on the shipped OgreMain.dll (GOG and Steam carry the same file).
    static const uint8_t kExpectedMeshDestructor[] =
    {
        0x55, 0x8B, 0xEC, 0x6A, 0xFF
    };

    struct DetourRequest
    {
        const char* name;
        InlineDetour32* detour;
        void* body;
        void* hook;
        const uint8_t* expected;
        size_t expectedLength;
    };
    // Mesh::_setBounds and Mesh::~Mesh are needed by both features: one fills
    // the remembered-bounds table, the other empties it. The last two exist
    // only to suppress submissions, so with restoration alone they are not
    // patched and the render traversal keeps its stock instruction stream.
    const DetourRequest allRequests[] =
    {
        { "Mesh::_setBounds", &g_MeshSetBoundsDetour, meshSetBoundsBody,
          reinterpret_cast<void*>(MeshSetBoundsHook),
          kExpectedMeshSetBounds, sizeof(kExpectedMeshSetBounds) },
        { "Mesh::~Mesh", &g_MeshDestructorDetour, meshDestructorBody,
          reinterpret_cast<void*>(MeshDestructorHook),
          kExpectedMeshDestructor, sizeof(kExpectedMeshDestructor) },
        { "Entity::_updateRenderQueue", &g_EntityUpdateRenderQueueDetour,
          entityUpdateRenderQueueBody,
          reinterpret_cast<void*>(EntityUpdateRenderQueueHook),
          kExpectedEntityUpdateRenderQueue, sizeof(kExpectedEntityUpdateRenderQueue) },
        { "RenderQueue::processVisibleObject", &g_ProcessVisibleObjectDetour,
          processVisibleObjectBody,
          reinterpret_cast<void*>(ProcessVisibleObjectHook),
          kExpectedProcessVisibleObject, sizeof(kExpectedProcessVisibleObject) },
    };
    // The submission hooks are needed by the private cull, the fog cull,
    // animation-rate LOD, and the scrap shadow, draw and glow options.
    const bool needSubmissionHooks =
        g_EntityFrustumCullEnabled || g_FogDistanceCullEnabled ||
        g_AnimationRateLodEnabled || g_SkipDebrisShadowsEnabled ||
        g_SkipNonEmissiveGlowEnabled ||
        g_ScrapShadowDistanceMetres > 0 || !g_ScrapGlowEnabled || g_ScrapDrawDistanceMetres > 0;
    const size_t requestCount = needSubmissionHooks ? 4u : 2u;

    // A detour that never installed leaves its trampoline null, so this is
    // safe after a partial install too.
    const auto assignOriginals = []()
    {
        g_OgreFn_MeshSetBoundsOriginal = reinterpret_cast<FnOgreMeshSetBounds>(
            g_MeshSetBoundsDetour.trampoline);
        g_OgreFn_MeshDestructorOriginal = reinterpret_cast<FnOgreMeshDestructor>(
            g_MeshDestructorDetour.trampoline);
        g_OgreFn_EntityUpdateRenderQueueOriginal =
            reinterpret_cast<FnOgreEntityUpdateRenderQueueBody>(
                g_EntityUpdateRenderQueueDetour.trampoline);
        g_OgreFn_ProcessVisibleObjectOriginal =
            reinterpret_cast<FnOgreProcessVisibleObject>(
                g_ProcessVisibleObjectDetour.trampoline);
    };

    for (size_t index = 0; index < requestCount; ++index)
    {
        const DetourRequest& request = allRequests[index];
        if (InstallInlineDetour32(
                *request.detour,
                reinterpret_cast<uintptr_t>(request.body),
                request.hook,
                request.expectedLength,
                request.expected,
                request.expectedLength))
        {
            continue;
        }
        // Any hook that did install stays installed but is inert: with no
        // processVisibleObject hook nothing ever sets the suppression flag, and
        // remembering asset bounds has no effect on its own.
        g_EntityFrustumCullStoodDown = true;
        g_RestoreCraftBoundsEnabled = false;
        g_FogDistanceCullEnabled = false;
        g_ScrapShadowDistanceMetres = 0;
        g_ScrapGlowEnabled = true;
        g_ScrapDrawDistanceMetres = 0;
        // Earlier detours in this loop stay live and must still reach their
        // originals (a null original would drop Mesh::_setBounds or skip the
        // Mesh destructor body).
        assignOriginals();
        LogShimA(
            LogLevel::Warn,
            "frustumcull",
            "[FRUSTUMCULL] %s guard mismatch at 0x%p; culling stood down",
            request.name,
            request.body);
        return;
    }

    assignOriginals();

    // Optional AnimationRateLod detour on Entity::updateAnimation, the
    // protected core that Entity::_updateRenderQueue calls directly (the public
    // _updateAnimation wrapper is never on the render path). Fails closed
    // independently if OgreMain.dll's prologue or field layout doesn't match.
    if (g_AnimationRateLodEnabled)
    {
        void* const entityUpdateAnimBody =
            ResolveOgreExportBody("?updateAnimation@Entity@Ogre@@IAEXXZ");
        g_OgreFn_EntityIsHardwareAnimationEnabled = reinterpret_cast<FnAnimLodEntityBoolQuery>(
            ResolveOgreExportBody("?isHardwareAnimationEnabled@Entity@Ogre@@QAE_NXZ"));
        g_OgreFn_EntityHasVertexAnimation = reinterpret_cast<FnOgreEntityHasSkeleton>(
            ResolveOgreExportBody("?hasVertexAnimation@Entity@Ogre@@QBE_NXZ"));
        g_OgreFn_EntityGetSoftwareAnimationRequests = reinterpret_cast<FnAnimLodEntityIntQuery>(
            ResolveOgreExportBody("?getSoftwareAnimationRequests@Entity@Ogre@@QBEHXZ"));
        g_OgreFn_EntityHasSkeleton = reinterpret_cast<FnOgreEntityHasSkeleton>(
            ResolveOgreExportBody("?hasSkeleton@Entity@Ogre@@QBE_NXZ"));
        g_OgreFn_EntityGetNumBoneMatrices = reinterpret_cast<FnOgreEntityGetNumBoneMatrices>(
            ResolveOgreExportBody("?_getNumBoneMatrices@Entity@Ogre@@QBEGXZ"));
        g_OgreFn_RootGetSingletonPtr = reinterpret_cast<FnOgreRootGetSingletonPtr>(
            ResolveOgreExportBody("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
        g_OgreFn_RootGetNextFrameNumber = reinterpret_cast<FnOgreRootGetNextFrameNumber>(
            ResolveOgreExportBody("?getNextFrameNumber@Root@Ogre@@QBEKXZ"));
        if (!g_OgreFn_CameraGetViewMatrix)
        {
            g_OgreFn_CameraGetViewMatrix = reinterpret_cast<FnOgreCameraGetViewMatrix>(
                ResolveOgreExportBody("?getViewMatrix@Camera@Ogre@@QBEABVMatrix4@2@_N@Z"));
        }
        // push ebp; mov ebp,esp; sub esp,424h -- 9 bytes
        static const uint8_t expectedEntityUpdateAnim[9] =
            { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x24, 0x04, 0x00, 0x00 };
        // When the Ogre profiler already detoured the entry, its trampoline
        // starts with the same 9 original bytes: detour that instead, so a
        // profiled run chains profiler -> AnimationRateLod -> original and
        // measures what players get. The expected bytes still guard it.
        void* animDetourTarget = entityUpdateAnimBody;
        if (void* const profilerTrampoline = OgreAnimationProfilerUpdateAnimationCoreTrampoline())
        {
            animDetourTarget = profilerTrampoline;
            LogShimA(LogLevel::Info, "frustumcull",
                     "[FRUSTUMCULL] AnimationRateLod chains behind the Ogre profiler's updateAnimation detour");
        }
        if (animDetourTarget && g_OgreFn_EntityHasSkeleton &&
            g_OgreFn_EntityIsHardwareAnimationEnabled && g_OgreFn_EntityHasVertexAnimation &&
            g_OgreFn_EntityGetSoftwareAnimationRequests &&
            AnimationRateLodLayoutMatches(static_cast<const uint8_t*>(entityUpdateAnimBody)) &&
            g_OgreFn_EntityGetNumBoneMatrices && g_OgreFn_RootGetSingletonPtr &&
            g_OgreFn_RootGetNextFrameNumber && g_OgreFn_CameraGetViewMatrix &&
            InstallInlineDetour32(
                g_EntityUpdateAnimationDetour,
                reinterpret_cast<uintptr_t>(animDetourTarget),
                reinterpret_cast<void*>(EntityUpdateAnimationHook),
                sizeof(expectedEntityUpdateAnim),
                expectedEntityUpdateAnim,
                sizeof(expectedEntityUpdateAnim)))
        {
            g_OgreFn_EntityUpdateAnimationOriginal =
                reinterpret_cast<FnOgreEntityUpdateAnimation>(g_EntityUpdateAnimationDetour.trampoline);
            g_AnimationRateLodActive = true;
        }
        else
        {
            LogShimA(LogLevel::Warn, "frustumcull",
                     "[FRUSTUMCULL] AnimationRateLod stood down (Entity::updateAnimation guard/layout/export miss)");
        }

        // Optional culled-entity bone-pose sync throttling on Obj76::SyncNode
        // (0x00681A00). Fails closed unless Bone::mCreator (+0x124) is proved
        // from OgreMain.dll's Bone::getHandle / Bone::needUpdate bytes and
        // Obj76::SyncNode's 6-byte prologue matches.
        g_OgreFn_EntityGetSkeleton = reinterpret_cast<FnOgreEntityGetSkeletonPtr>(
            ResolveOgreExportBody("?getSkeleton@Entity@Ogre@@QBEPAVSkeletonInstance@2@XZ"));
        const auto* const boneGetHandle = static_cast<const uint8_t*>(
            ResolveOgreExportBody("?getHandle@Bone@Ogre@@QBEGXZ"));
        const auto* const boneNeedUpdate = static_cast<const uint8_t*>(
            ResolveOgreExportBody("?needUpdate@Bone@Ogre@@UAEX_N@Z"));
        // mov ax, [ecx+0x120]; ret  /  mov ecx, [esi+0x124]
        uint8_t expectedBoneGetHandle[8] = { 0x66, 0x8B, 0x81 };
        const uint32_t kBoneHandleOffset = 0x0120u;
        std::memcpy(expectedBoneGetHandle + 3, &kBoneHandleOffset, sizeof(uint32_t));
        expectedBoneGetHandle[7] = 0xC3;
        uint8_t expectedBoneNeedUpdateCreatorLoad[6] = { 0x8B, 0x8E };
        const uint32_t kBoneCreatorOffsetU32 = static_cast<uint32_t>(kOgreBoneCreatorOffset);
        std::memcpy(expectedBoneNeedUpdateCreatorLoad + 2, &kBoneCreatorOffsetU32, sizeof(uint32_t));
        const bool boneLayoutVerified =
            boneGetHandle && boneNeedUpdate &&
            std::memcmp(boneGetHandle, expectedBoneGetHandle, sizeof(expectedBoneGetHandle)) == 0 &&
            std::memcmp(
                boneNeedUpdate + 0x19,
                expectedBoneNeedUpdateCreatorLoad,
                sizeof(expectedBoneNeedUpdateCreatorLoad)) == 0;
        const uintptr_t syncNodeAddr = HookEngine::ResolveNamedAddress("Obj76::SyncNode");
        // push ebp; mov ebp,esp; sub esp,0x3C -- 6 bytes
        static const uint8_t kExpectedObj76SyncNode[] = {
            0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x3C
        };
        if (boneLayoutVerified && g_OgreFn_EntityGetSkeleton &&
            g_OgreFn_RootGetSingletonPtr && g_OgreFn_RootGetNextFrameNumber &&
            syncNodeAddr != 0 &&
            InstallInlineDetour32(
                g_Obj76SyncNodeDetour,
                syncNodeAddr,
                reinterpret_cast<void*>(Obj76SyncNodeHook),
                sizeof(kExpectedObj76SyncNode),
                kExpectedObj76SyncNode,
                sizeof(kExpectedObj76SyncNode)))
        {
            g_Fn_Obj76SyncNodeOriginal =
                reinterpret_cast<FnObj76SyncNode>(g_Obj76SyncNodeDetour.trampoline);
            g_CulledBoneSyncActive = true;
        }
        else
        {
            LogShimA(LogLevel::Warn, "frustumcull",
                     "[FRUSTUMCULL] CulledBoneSync stood down (boneLayout=%s syncNode=0x%08X)",
                     boneLayoutVerified ? "ok" : "miss",
                     static_cast<unsigned int>(syncNodeAddr));
        }
    }

    // Optional HalfRateFarShadows detours (PSSM cascades 1 & 2 on alternating
    // frames; fails closed independently on any export or prologue mismatch).
    if (g_HalfRateFarShadowsEnabled)
    {
        void* const prepareShadowBody = ResolveOgreExportBody(
            "?prepareShadowTextures@SceneManager@Ogre@@UAEXPAVCamera@2@PAVViewport@2@PBV?$HashedVector@PAVLight@Ogre@@@2@@Z");
        void* const pssmGetCamBody = ResolveOgreExportBody(
            "?getShadowCamera@PSSMShadowCameraSetup@Ogre@@UBEXPBVSceneManager@2@PBVCamera@2@PBVViewport@2@PBVLight@2@PAV42@I@Z");
        void* const rtUpdateBody = ResolveOgreExportBody("?update@RenderTarget@Ogre@@UAEX_N@Z");
        if (!g_OgreFn_RootGetSingletonPtr)
        {
            g_OgreFn_RootGetSingletonPtr = reinterpret_cast<FnOgreRootGetSingletonPtr>(
                ResolveOgreExportBody("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
        }
        if (!g_OgreFn_RootGetNextFrameNumber)
        {
            g_OgreFn_RootGetNextFrameNumber = reinterpret_cast<FnOgreRootGetNextFrameNumber>(
                ResolveOgreExportBody("?getNextFrameNumber@Root@Ogre@@QBEKXZ"));
        }
        if (!g_OgreFn_CameraGetDerivedPosition)
        {
            g_OgreFn_CameraGetDerivedPosition = reinterpret_cast<FnOgreCameraGetDerivedPosition>(
                ResolveOgreExportBody("?getDerivedPosition@Camera@Ogre@@QBEABVVector3@2@XZ"));
        }
        // push ebp; mov ebp,esp; push -1 -- 5 bytes
        static const uint8_t kExpectedPrepareShadow[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
        // push ebp; mov ebp,esp; sub esp,8 -- 6 bytes
        static const uint8_t kExpectedPssmGetCam[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
        // push ebp; mov ebp,esp; push esi; mov esi,ecx -- 6 bytes
        static const uint8_t kExpectedRtUpdate[] = { 0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1 };
        const bool shadowHooksOk =
            prepareShadowBody && pssmGetCamBody && rtUpdateBody &&
            g_OgreFn_RootGetSingletonPtr && g_OgreFn_RootGetNextFrameNumber &&
            g_OgreFn_CameraGetDerivedPosition &&
            InstallInlineDetour32(
                g_PrepareShadowTexturesDetour,
                reinterpret_cast<uintptr_t>(prepareShadowBody),
                reinterpret_cast<void*>(PrepareShadowTexturesHook),
                sizeof(kExpectedPrepareShadow),
                kExpectedPrepareShadow,
                sizeof(kExpectedPrepareShadow)) &&
            InstallInlineDetour32(
                g_PssmGetShadowCameraDetour,
                reinterpret_cast<uintptr_t>(pssmGetCamBody),
                reinterpret_cast<void*>(PssmGetShadowCameraHook),
                sizeof(kExpectedPssmGetCam),
                kExpectedPssmGetCam,
                sizeof(kExpectedPssmGetCam)) &&
            InstallInlineDetour32(
                g_RenderTargetUpdateDetour,
                reinterpret_cast<uintptr_t>(rtUpdateBody),
                reinterpret_cast<void*>(RenderTargetUpdateHook),
                sizeof(kExpectedRtUpdate),
                kExpectedRtUpdate,
                sizeof(kExpectedRtUpdate));
        g_OgreFn_PrepareShadowTexturesOriginal = reinterpret_cast<FnOgrePrepareShadowTextures>(
            g_PrepareShadowTexturesDetour.trampoline);
        g_OgreFn_PssmGetShadowCameraOriginal = reinterpret_cast<FnOgrePssmGetShadowCamera>(
            g_PssmGetShadowCameraDetour.trampoline);
        g_OgreFn_RenderTargetUpdateOriginal = reinterpret_cast<FnOgreRenderTargetUpdate>(
            g_RenderTargetUpdateDetour.trampoline);
        if (shadowHooksOk)
        {
            g_HalfRateFarShadowsActive = true;
        }
        else
        {
            LogShimA(LogLevel::Warn, "frustumcull",
                     "[FRUSTUMCULL] HalfRateFarShadows stood down (OgreMain guard/export miss)");
        }
    }

    // Optional SkipNonEmissiveGlow exports (fails closed if any export is missing).
    if (g_SkipNonEmissiveGlowEnabled)
    {
        if (!g_OgreFn_SceneManagerGetCurrentViewport)
        {
            g_OgreFn_SceneManagerGetCurrentViewport =
                reinterpret_cast<FnOgreSceneManagerGetCurrentViewport>(ResolveOgreExportBody(
                    "?getCurrentViewport@SceneManager@Ogre@@QBEPAVViewport@2@XZ"));
        }
        if (!g_OgreFn_ViewportGetMaterialScheme)
        {
            g_OgreFn_ViewportGetMaterialScheme =
                reinterpret_cast<FnOgreViewportGetMaterialScheme>(ResolveOgreExportBody(
                    "?getMaterialScheme@Viewport@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
        }
        if (!g_OgreFn_EntityGetNumSubEntities)
        {
            g_OgreFn_EntityGetNumSubEntities = reinterpret_cast<FnOgreEntityGetNumSubEntities>(
                ResolveOgreExportBody("?getNumSubEntities@Entity@Ogre@@QBEIXZ"));
        }
        if (!g_OgreFn_EntityGetSubEntity)
        {
            g_OgreFn_EntityGetSubEntity = reinterpret_cast<FnOgreEntityGetSubEntity>(
                ResolveOgreExportBody("?getSubEntity@Entity@Ogre@@QBEPAVSubEntity@2@I@Z"));
        }
        if (!g_OgreFn_TechniqueGetNumPasses)
        {
            g_OgreFn_TechniqueGetNumPasses = reinterpret_cast<FnOgreTechniqueGetNumPasses>(
                ResolveOgreExportBody("?getNumPasses@Technique@Ogre@@QBEGXZ"));
        }
        if (!g_OgreFn_TechniqueGetPass)
        {
            g_OgreFn_TechniqueGetPass = reinterpret_cast<FnOgreTechniqueGetPass>(
                ResolveOgreExportBody("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z"));
        }
        g_OgreFn_SubEntityGetMaterial = reinterpret_cast<FnOgreSubEntityGetMaterial>(
            ResolveOgreExportBody("?getMaterial@SubEntity@Ogre@@UBEABV?$SharedPtr@VMaterial@Ogre@@@2@XZ"));
        g_OgreFn_MaterialGetNumTechniques = reinterpret_cast<FnOgreMaterialGetNumTechniques>(
            ResolveOgreExportBody("?getNumTechniques@Material@Ogre@@QBEGXZ"));
        g_OgreFn_MaterialGetTechnique = reinterpret_cast<FnOgreMaterialGetTechnique>(
            ResolveOgreExportBody("?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z"));
        g_OgreFn_TechniqueGetSchemeName = reinterpret_cast<FnOgreTechniqueGetSchemeName>(
            ResolveOgreExportBody("?getSchemeName@Technique@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
        g_OgreFn_PassGetAmbient = reinterpret_cast<FnOgrePassGetColour>(
            ResolveOgreExportBody("?getAmbient@Pass@Ogre@@QBEABVColourValue@2@XZ"));
        g_OgreFn_PassGetDiffuse = reinterpret_cast<FnOgrePassGetColour>(
            ResolveOgreExportBody("?getDiffuse@Pass@Ogre@@QBEABVColourValue@2@XZ"));
        g_OgreFn_PassGetSelfIllumination = reinterpret_cast<FnOgrePassGetColour>(
            ResolveOgreExportBody("?getSelfIllumination@Pass@Ogre@@QBEABVColourValue@2@XZ"));
        g_OgreFn_PassGetNumTUs = reinterpret_cast<FnOgrePassGetNumTUs>(
            ResolveOgreExportBody("?getNumTextureUnitStates@Pass@Ogre@@QBEGXZ"));
        g_OgreFn_PassGetTU = reinterpret_cast<FnOgrePassGetTU>(
            ResolveOgreExportBody("?getTextureUnitState@Pass@Ogre@@QAEPAVTextureUnitState@2@G@Z"));
        g_OgreFn_TUGetTextureName = reinterpret_cast<FnOgreTUGetTextureName>(
            ResolveOgreExportBody("?getTextureName@TextureUnitState@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));

        if (g_OgreFn_SceneManagerGetCurrentViewport && g_OgreFn_ViewportGetMaterialScheme &&
            g_OgreFn_EntityGetNumSubEntities && g_OgreFn_EntityGetSubEntity &&
            g_OgreFn_SubEntityGetMaterial && g_OgreFn_MaterialGetNumTechniques &&
            g_OgreFn_MaterialGetTechnique && g_OgreFn_TechniqueGetSchemeName &&
            g_OgreFn_TechniqueGetNumPasses && g_OgreFn_TechniqueGetPass &&
            g_OgreFn_PassGetAmbient && g_OgreFn_PassGetDiffuse &&
            g_OgreFn_PassGetSelfIllumination && g_OgreFn_PassGetNumTUs &&
            g_OgreFn_PassGetTU && g_OgreFn_TUGetTextureName)
        {
            g_SkipNonEmissiveGlowActive = true;
            g_OgreFn_ViewportSetVisibilityMask = reinterpret_cast<FnOgreViewportSetVisibilityMask>(
                ResolveOgreExportBody("?setVisibilityMask@Viewport@Ogre@@QAEXI@Z"));
            g_OgreFn_MovableGetVisibilityFlags = reinterpret_cast<FnOgreMovableGetVisibilityFlags>(
                ResolveOgreExportBody("?getVisibilityFlags@MovableObject@Ogre@@UBEIXZ"));
            g_OgreFn_MovableSetVisibilityFlags = reinterpret_cast<FnOgreMovableSetVisibilityFlags>(
                ResolveOgreExportBody("?setVisibilityFlags@MovableObject@Ogre@@UAEXI@Z"));
            g_OgreFn_MovableRemoveVisibilityFlags = reinterpret_cast<FnOgreMovableRemoveVisibilityFlags>(
                ResolveOgreExportBody("?removeVisibilityFlags@MovableObject@Ogre@@UAEXI@Z"));
            if (g_RenderSyncGuardInstalled &&
                g_OgreFn_ViewportSetVisibilityMask && g_OgreFn_MovableGetVisibilityFlags &&
                g_OgreFn_MovableSetVisibilityFlags && g_OgreFn_MovableRemoveVisibilityFlags)
            {
                g_GlowVisibilityMaskActive = true;
            }
        }
        else
        {
            LogShimA(LogLevel::Warn, "frustumcull",
                     "[FRUSTUMCULL] SkipNonEmissiveGlow stood down (required Ogre exports unavailable)");
        }
    }

    // Armed last, once every detour it relies on is in place.
    if (g_SkipDebrisShadowsEnabled)
    {
        g_OgreFn_MovableSetCastShadows = reinterpret_cast<FnOgreMovableSetCastShadows>(
            ResolveOgreExportBody("?setCastShadows@MovableObject@Ogre@@QAEX_N@Z"));
    }
    g_SkipDebrisShadowsActive = g_SkipDebrisShadowsEnabled;
    g_ScrapShadowActive = g_ScrapShadowDistanceMetres > 0;
    g_ScrapGlowActive = !g_ScrapGlowEnabled;
    g_ScrapDrawActive = g_ScrapDrawDistanceMetres > 0;

    LogShimA(
        LogLevel::Info,
        "frustumcull",
        "[FRUSTUMCULL] installed privateCull=%s restoreBounds=%s fogCull=%s animRateLod=%s culledBoneSync=%s "
        "halfRateFarShadows=%s skipDebrisShadows=%s skipNonEmissiveGlow=%s scrapShadowDistance=%d "
        "scrapGlow=%s scrapDrawDistance=%d "
        "margin=%.2f restoreScale=%.2f restoreScope=%s restoreMode=%s trace=%s "
        "processVisibleObject=0x%p entityUpdateRenderQueue=0x%p meshSetBounds=0x%p "
        "meshDtor=0x%p optOut=OPENSHIM_DISABLE_ENTITY_FRUSTUM_CULLING",
        g_EntityFrustumCullEnabled ? "on" : "off",
        g_RestoreCraftBoundsEnabled ? "on" : "off",
        g_FogDistanceCullEnabled ? "on" : "off",
        g_AnimationRateLodActive ? "on" : "off",
        g_CulledBoneSyncActive ? "on" : "off",
        g_HalfRateFarShadowsActive ? "on" : "off",
        g_SkipDebrisShadowsActive ? "on" : "off",
        g_SkipNonEmissiveGlowActive ? "on" : "off",
        g_ScrapShadowDistanceMetres,
        g_ScrapGlowEnabled ? "on" : "off",
        g_ScrapDrawDistanceMetres,
        g_FrustumCullMargin,
        g_RestoreCraftBoundsScale,
        g_RestoreCraftBoundsAllMeshes ? "all" : "shared",
        g_RestoreCraftBoundsObserveOnly
            ? "observe"
            : (g_RestoreCraftBoundsPin ? "pin" : "infinite"),
        g_BoundsTraceEnabled ? "on" : "off",
        needSubmissionHooks ? processVisibleObjectBody : nullptr,
        needSubmissionHooks ? entityUpdateRenderQueueBody : nullptr,
        meshSetBoundsBody,
        meshDestructorBody);
}
    }
}
