// weapon_convergence_hooks.cpp
// BZR Open Shim - weapon convergence, player reticle convergence and the
// smart reticle range redirect (SinglePlayer tier), with their bridge
// accessors, split out of bzr_hooks.cpp.
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "memory_access.h"
#include "patcher.h"
#include "shim_log.h"
#include "log_rate_limit.h"
#include "os_version_handshake.h"
#include "weapon_convergence.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BZROpenShim
{
    using FnUpdateWeaponAim = void(__thiscall*)(void* craft, float dt);

    using FnRefreshWeaponTransform = void(__cdecl*)(void* weaponObject, void* transform);

    using FnObjRelParentMatrix = void* (__cdecl*)(void* outMatrix, void* object, void* parent);

    using FnGameObjectGetTarget = void* (__thiscall*)(void* craft);

    using FnDistributedGetPosition = const float* (__thiscall*)(void* distributedSubobject);

    namespace Hooks
    {
        // Global convergence improvements formerly owned by EXU. Each class
        // keeps its own stock UpdateWeaponAim implementation authoritative; the
        // wrappers below add only the shared exact-Walker hardpoint convergence
        // stage after native aiming has finished.
        //
        // UpdateWeaponAim is slot 38 (+0x98) of each class's primary vtable.
        // The vtables are engine_addresses rows checked by RTTI name; the slot
        // owner guard below verifies that a slot still holds the stock
        // function before replacing it, so derived consumers stay fail-closed.
        //
        // Redux RTTI/inventory identifies TurretCraftUpdateWeaponAim as
        // TurretCraft::UpdateWeaponAim, not HoverCraft::UpdateWeaponAim.
        // TurretCraftClass is the native implementation behind
        // classLabel="turret". TurretTank::UpdateWeaponAim has two released
        // consumers: TurretTank itself and Howitzer, which inherits it.
        constexpr size_t kUpdateWeaponAimVtableIndex = 0x98 / sizeof(void*);

        struct ConvergenceVtable
        {
            const char* row;
            const char* rttiName;
            uint32_t address;
        };

        // Every class whose slot 38 is the inherited HoverCraft::UpdateWeaponAim
        // (row WingmanUpdateWeaponAim). Wingman is required; the rest are bound
        // and RTTI-checked one by one, and a bad row skips only that class.
        static ConvergenceVtable g_HoverCraftVtables[] = {
            { "WingmanVtable", ".?AVWingman@@", 0 },
            { "HoverCraftVtable", ".?AVHoverCraft@@", 0 },
            { "APCVtable", ".?AVAPC@@", 0 },
            { "MinelayerVtable", ".?AVMinelayer@@", 0 },
            { "SAVVtable", ".?AVSAV@@", 0 },
            { "ScavengerVtable", ".?AVScavenger@@", 0 },
            { "TugVtable", ".?AVTug@@", 0 },
            { "ArmoryVtable", ".?AVArmory@@", 0 },
            { "ProducerVtable", ".?AVProducer@@", 0 },
            { "RecyclerVtable", ".?AVRecycler@@", 0 },
            { "FactoryVtable", ".?AVFactory@@", 0 },
            { "ConstructionRigVtable", ".?AVConstructionRig@@", 0 },
        };
        static ConvergenceVtable& g_WingmanVtable = g_HoverCraftVtables[0];

        static ConvergenceVtable g_TurretCraftVtable = { "TurretCraftVtable", ".?AVTurretCraft@@", 0 };

        static ConvergenceVtable g_TurretTankVtables[] = {
            { "HowitzerVtable", ".?AVHowitzer@@", 0 },
            { "TurretTankVtable", ".?AVTurretTank@@", 0 },
        };

        static uint32_t g_WingmanUpdateWeaponAimAddr = 0;

        static uint32_t g_TurretCraftUpdateWeaponAimAddr = 0;

        static uint32_t g_TurretTankUpdateWeaponAimAddr = 0;

        static uint32_t g_CarrierGetWeaponAddr = 0;

        static uint32_t g_RefreshWeaponTransformAddr = 0;

        // The global Reticle (row ReticleGlobal; its ctor is called with that
        // `this` from the startup code). Member offsets below come from the
        // class layout; nothing references them absolutely from inside Reticle
        // itself because member access goes through its own `this`.
        //
        // Reticle::Simulate resolves the crosshair in a strict
        // order, and convergence has to follow the same one:
        //   selectObj = FindReticleObject(...)      ; object under the crosshair
        //   if (selectObj == 0)                     ; ONLY THEN
        //       groundPos = FindGroundPos()         ; terrain hit, writes gPos
        //   else
        //       groundPos = 0
        // So gPos is stale whenever the crosshair is sitting on something, and
        // reading it unconditionally aims at wherever the ground last was.
        //
        // Reticle::FindGroundPos only writes gPos when its ray
        // actually hits terrain:
        //
        //   if (TerrainRaycast(...) != 0) {
        //       this->gPos = origin + t * direction;   ; +0xCC..+0xD4
        //   }
        //   return hit;                                ; stored to this->+0xA8
        //
        // So +0xA8 is the per-frame "the crosshair is on the ground" flag, and
        // gPos keeps the last hit forever once the crosshair leaves the
        // terrain. Convergence has to consult the flag, not just gPos, or
        // aiming at the sky keeps firing at wherever the ground last was.
        static uint32_t g_ReticleGlobalAddr = 0;

        constexpr size_t kReticleGroundHitOffset = 0xA8;

        constexpr size_t kReticleSelectObjectOffset = 0xAC;

        constexpr size_t kReticlePositionOffset = 0xCC; // gPos

        // The crosshair ray. Reticle::Simulate rewrites a MAT_3D at Reticle+0x28
        // every frame: vehicle matrix (0x005BA6B1-0x005BA6BB), eye position
        // doubles at +0x50/+0x58/+0x60 (0x005BA6C8-0x005BA6E8), then the
        // reticle pitch applied in place (0x005BA903-0x005BA946, position
        // unchanged), all before it looks for an object or the ground. FindGroundPos casts along exactly this
        // ray: origin = the matrix position (0x005BCCC3 -> 0x00447F73, doubles at
        // matrix+0x28) and direction = the matrix front (0x005BCD1D -> 0x004560C3,
        // floats at matrix+0x18), gPos = origin + t * front (0x005BCDA4-0x005BCE02).
        constexpr size_t kReticleRayFrontOffset = 0x28 + 0x18;   // 3 floats
        constexpr size_t kReticleRayOriginOffset = 0x28 + 0x28;  // 3 doubles

        // SmartReticlePooledRange is NOT a reticle range variable: it is a pooled read-only
        // 200.0f literal in .rdata that 112 unrelated .text sites also load
        // (comparisons, field initializers, arithmetic all over the game).
        // Writing it moves the reticle range and 107 other things with it, so
        // it is only ever read here as a byte guard, never written. The five
        // reticle loads are redirected to g_SmartReticleRangeCell instead:
        //
        //   Reticle::FindReticleObject
        //     SmartReticleRangeRadiusLoad  F3 0F 10 05 [pooled] movss  ; radius = range*0.5
        //     SmartReticleRangeCenterXMul  F3 0F 59 05 [pooled] mulss  ; search center x
        //     SmartReticleRangeCenterZMul  F3 0F 59 05 [pooled] mulss  ; search center z
        //     SmartReticleRangeDepthCull   0F 2F 05    [pooled] comiss ; depth cull
        //   Reticle::FindGroundPos
        //     SmartReticleRangeGroundRay   F3 0F 10 05 [pooled] movss  ; terrain ray length
        //
        // The last one is what player reticle convergence ultimately aims at,
        // since it caps how far down the sight gPos can land. The site rows
        // are bound into instructionAddr; the pooled literal is its own row.
        static uint32_t g_SmartReticleRangePooledLiteralAddr = 0;

        static SmartReticleRangeSite g_SmartReticleRangeSites[] = {
            { 0, { 0xF3, 0x0F, 0x10, 0x05 }, 4 },
            { 0, { 0xF3, 0x0F, 0x59, 0x05 }, 4 },
            { 0, { 0xF3, 0x0F, 0x59, 0x05 }, 4 },
            { 0, { 0x0F, 0x2F, 0x05, 0x00 }, 3 },
            { 0, { 0xF3, 0x0F, 0x10, 0x05 }, 4 },
        };

        static const char* const kSmartReticleRangeSiteRows[] = {
            "SmartReticleRangeRadiusLoad",
            "SmartReticleRangeCenterXMul",
            "SmartReticleRangeCenterZMul",
            "SmartReticleRangeDepthCull",
            "SmartReticleRangeGroundRay",
        };
        static_assert(std::size(kSmartReticleRangeSiteRows) == std::size(g_SmartReticleRangeSites));

        constexpr float kSmartReticleRangeMin = 1.0f;

        constexpr float kSmartReticleRangeMax = 10000.0f;

        // Craft layout taken from the stock aim updates themselves: all three
        // UpdateWeaponAim bodies load the Carrier* from +0x1A0 right before
        // calling Carrier::GetWeapon (each `mov ecx,[this+0x1A0]` /
        // `call CarrierGetWeapon`).
        constexpr size_t kCraftCarrierOffset = 0x1A0;

        constexpr size_t kWeaponObjectOffset = 0x10;

        constexpr size_t kWeaponHardpointOffset = 0x14;

        // Muzzle offset (3 floats) in the hardpoint frame; MountWorldMatrix
        // pushes it through that frame at 0x00611701.
        constexpr size_t kWeaponMuzzleOffsetOffset = 0x1C;

        // The weapon's _OBJ76 carries its MAT_3D at kObj76TransformOffset, not
        // at the object head. Stock pushes obj+0x20 into RefreshWeaponTransform
        // at 0x005F0A38.
        //
        // That MAT_3D is NOT a world transform. Weapon::Control (Redux
        // 0x00611610) recomputes, every frame:
        //
        //   this->M = MountWorldMatrix(this)            ; weapon+0x28
        //   this->I = Matrix_Inverse(this->M)           ; weapon+0x68
        //
        // where MountWorldMatrix (0x006116A0) is
        // obj_rel_parent_matrix(this->hard /*weapon+0x14*/, nullptr) with its
        // position replaced by the muzzle offset at weapon+0x1C pushed through
        // that matrix. So M is the muzzle frame in world space.
        //
        // Every firing site in the exe then spawns ordnance from
        //
        //   fireMatrix = Matrix_Multiply(weapon->obj->mat /*obj+0x20*/, M)
        //
        // (0x005B1E10, 0x005B2010, 0x005B8FF0, 0x005D6330, 0x005DFCB0,
        // 0x005E1EA0, 0x004F2210, 0x00582190, ... all share the shape
        // `FUN_0081fe60(out, *(weapon+0x10)+0x20, weapon+0x28)`), and
        // Matrix_Multiply (0x0081FE60) is row-vector `inner * outer`.
        //
        // The consequence for convergence: obj+0x20 is the weapon's transform
        // *in the mount frame*, so a world-space basis written there is wrong
        // by the whole mount transform, and its position field is a mount-local
        // offset that stock deliberately preserves (Hovercraft::UpdateWeaponAim
        // saves it at 0x005F0930 and restores it after RefreshWeaponTransform).
        constexpr int kConvergenceWeaponSlotCount = 5;

        // The Wingman wrapper is shared by both convergence features. Keep its
        // ownership state separate from the user-facing feature states so
        // enabling PlayerReticleConvergence alone does not make
        // WeaponConvergence report itself as active.
        static bool g_HoverCraftWeaponAimWrapperActive[std::size(g_HoverCraftVtables)] = {};
        static bool& g_WingmanWeaponAimWrapperActive = g_HoverCraftWeaponAimWrapperActive[0];

        static bool g_TurretCraftWeaponAimWrapperActive = false;

        static bool g_TurretTankWeaponAimWrapperActive[2] = { false, false };

        static bool g_PlayerReticleConvergenceLayoutFaultLogged = false;

        static bool g_PlayerReticleConvergenceSkyStandDownLogged = false;

        static constexpr int kPlayerReticleConvergenceLogLimit = 6;

        static constexpr ULONGLONG kPlayerReticleConvergenceLogIntervalMs = 10000;

        static int g_PlayerReticleConvergenceLogCount = 0;

        static ULONGLONG g_PlayerReticleConvergenceLastLogTick = 0;

        static bool g_ShotConvergencePatchActive = false;

        static bool g_PlayerReticleShotConvergencePatchActive = false;

        // The reticle reads its range straight out of this cell once the
        // redirect is installed, so it must live for the process lifetime --
        // its absolute address is written into the instruction stream. It
        // starts at the stock value, so installing the redirect on its own
        // changes nothing.
        static float g_SmartReticleRangeCell = kSmartReticleRangeStock;

        static bool g_SmartReticleRangeRedirectActive = false;

        static bool g_SmartReticleRangeRedirectFaultLogged = false;

        // The coordinate-space math lives in include/weapon_convergence.h so it
        // can be exercised on the host by tests/weapon_convergence_tests.cpp
        // without dragging in Windows or the live game layout.
        using ConvergenceVec3 = WeaponConvergence::Vec3;
        using ConvergenceMatrix = WeaponConvergence::Matrix;

        // One breadcrumb per session the first time the crosshair leaves the
        // terrain, proving the stale-gPos guard is live rather than silently
        // never taken.
        static void LogPlayerConvergenceSkyStandDownOnce()
        {
            if (g_PlayerReticleConvergenceSkyStandDownLogged)
                return;
            g_PlayerReticleConvergenceSkyStandDownLogged = true;
            Log(L"[CONVERGE] player reticle convergence stood down: no object and no ground hit "
                L"(Reticle+0xA8 == 0), so gPos is stale; stock aim retained\n");
        }

        // Cached PE section bounds of battlezone98redux.exe (read once, POD-only
        // so it can be called inside __try). Replaces two VirtualQuery syscalls
        // per craft per frame in TryGetWalkerGameObjectPosition while keeping
        // the exact same UAF guarantee: vtable must sit in a readable image
        // section and vtable[3] in an executable image section.
        struct MainImageSectionRange
        {
            uintptr_t start;
            uintptr_t end;
            bool readable;
            bool executable;
        };

        struct MainImageSectionCache
        {
            bool initialized;
            uintptr_t base;
            size_t count;
            MainImageSectionRange sections[32];
        };

        MainImageSectionCache g_MainImageSections = {};

        static void EnsureMainImageSectionsCached()
        {
            if (g_MainImageSections.initialized)
                return;
            g_MainImageSections.initialized = true;
            const uintptr_t mainBase = GetMainModuleBase();
            if (mainBase == 0)
                return;
            g_MainImageSections.base = mainBase;
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mainBase);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(mainBase + static_cast<size_t>(dos->e_lfanew));
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return;
            const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
            const size_t secCount = nt->FileHeader.NumberOfSections;
            size_t out = 0;
            for (size_t i = 0; i < secCount && out < _countof(g_MainImageSections.sections); ++i)
            {
                const DWORD size = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
                if (size == 0)
                    continue;
                const DWORD ch = sec[i].Characteristics;
                const bool exec = (ch & IMAGE_SCN_MEM_EXECUTE) != 0;
                const bool read = (ch & IMAGE_SCN_MEM_READ) != 0 || exec;
                const uintptr_t start = mainBase + sec[i].VirtualAddress;
                g_MainImageSections.sections[out++] = { start, start + size, read, exec };
            }
            g_MainImageSections.count = out;
        }

        static bool IsReadableMainImageAddress(const void* address, size_t bytes)
        {
            if (!address)
                return false;
            EnsureMainImageSectionsCached();
            const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
            const uintptr_t end = addr + bytes;
            if (end < addr)
                return false;
            for (size_t i = 0; i < g_MainImageSections.count; ++i)
            {
                const MainImageSectionRange& s = g_MainImageSections.sections[i];
                if (s.readable && addr >= s.start && end <= s.end)
                    return true;
            }
            return false;
        }

        static bool IsExecutableMainImageAddress(const void* address)
        {
            if (!address)
                return false;
            EnsureMainImageSectionsCached();
            const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
            for (size_t i = 0; i < g_MainImageSections.count; ++i)
            {
                const MainImageSectionRange& s = g_MainImageSections.sections[i];
                if (s.executable && addr >= s.start && addr < s.end)
                    return true;
            }
            return false;
        }

        // Exact position source used by Walker::UpdateWeaponAim:
        // GameObject+0x18 is the DistributedObject interface, and vtable slot
        // 3 (+0x0C) is GetPosition(). BZ1 1.5's imported signature confirms
        // this virtual returns VECTOR_3D*. Calling through the interface keeps
        // convergence range semantics aligned with stock instead of assuming
        // the root OBJ76 translation is always interchangeable.
        static bool TryGetWalkerGameObjectPosition(
            void* gameObject,
            float (&outPosition)[3])
        {
            outPosition[0] = 0.0f;
            outPosition[1] = 0.0f;
            outPosition[2] = 0.0f;
            if (!gameObject)
                return false;

            // Positive GameObject-family identification first: slot 1 must be
            // the known GameObject::GetTeam. Rejects abstract/_purecall tables
            // and foreign objects without invoking anything through them.
            if (!IsLikelyGameObjectEntry(gameObject))
                return false;

            __try
            {
                void* distributedSubobject =
                    reinterpret_cast<uint8_t*>(gameObject) +
                    kGameObjectDistributedObjectOffset;
                void** vtable =
                    *reinterpret_cast<void***>(distributedSubobject);
                if (!vtable)
                    return false;

                // Re-check the vtable mapping inside the guard against cached
                // main-image sections (zero syscalls): a recycled heap block
                // lies outside the exe's readable image sections and fails here.
                if (!IsReadableMainImageAddress(vtable, sizeof(void*) * 4))
                    return false;

                // Slot 1 re-verified against the rebased expectation, then
                // slot 3 must be executable exe code before the call.
                const uintptr_t expectedGetTeam = ExpectedGameObjectGetTeamAddr();
                if (reinterpret_cast<uintptr_t>(vtable[kGameObjectGetTeamVtableOffset / sizeof(void*)]) != expectedGetTeam)
                    return false;

                void* getPositionTarget = vtable[3];
                if (!getPositionTarget || !IsExecutableMainImageAddress(getPositionTarget))
                    return false;

                auto getPosition =
                    reinterpret_cast<FnDistributedGetPosition>(getPositionTarget);
                const float* position = getPosition(distributedSubobject);
                if (!position ||
                    !std::isfinite(position[0]) ||
                    !std::isfinite(position[1]) ||
                    !std::isfinite(position[2]))
                {
                    return false;
                }

                outPosition[0] = position[0];
                outPosition[1] = position[1];
                outPosition[2] = position[2];
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                outPosition[0] = 0.0f;
                outPosition[1] = 0.0f;
                outPosition[2] = 0.0f;
                return false;
            }
        }

        struct ConvergenceRangeSample
        {
            float range = 0.0f;
            ConvergenceVec3 reference = {};
            const char* source = "unknown";
        };

        static bool TryBuildConvergenceRangeSample(
            void* craft,
            const ConvergenceVec3& reference,
            const char* source,
            ConvergenceRangeSample& outSample)
        {
            if (!craft ||
                !std::isfinite(reference.x) ||
                !std::isfinite(reference.y) ||
                !std::isfinite(reference.z))
            {
                return false;
            }

            float shooterRaw[3] = {};
            if (!TryGetWalkerGameObjectPosition(craft, shooterRaw))
                return false;

            const float dx = reference.x - shooterRaw[0];
            const float dy = reference.y - shooterRaw[1];
            const float dz = reference.z - shooterRaw[2];
            const float distanceSquared = dx * dx + dy * dy + dz * dz;
            if (!std::isfinite(distanceSquared) || distanceSquared < 0.0f)
                return false;

            const float range = std::sqrt(distanceSquared);
            if (!std::isfinite(range))
                return false;

            outSample.range = range;
            outSample.reference = reference;
            outSample.source = source ? source : "unknown";
            return true;
        }

        static bool TryGetExplicitTargetConvergenceRange(
            void* craft,
            ConvergenceRangeSample& outSample)
        {
            if (!craft)
                return false;

            static FnGameObjectGetTarget gameObjectGetTarget = nullptr;
            if (!gameObjectGetTarget)
            {
                const uint32_t address =
                    HookEngine::ResolveNamedAddress("GameObject::GetTarget");
                if (address == 0)
                    return false;
                gameObjectGetTarget =
                    reinterpret_cast<FnGameObjectGetTarget>(address);
            }

            __try
            {
                void* target = gameObjectGetTarget(craft);
                if (!target)
                    return false;

                float targetPosition[3] = {};
                if (!TryGetWalkerGameObjectPosition(target, targetPosition))
                    return false;

                return TryBuildConvergenceRangeSample(
                    craft,
                    { targetPosition[0], targetPosition[1], targetPosition[2] },
                    "target",
                    outSample);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        static bool TryGetReticleConvergenceRange(
            void* craft,
            ConvergenceRangeSample& outSample)
        {
            if (!craft)
                return false;

            __try
            {
                auto* const userObjectSlot =
                    reinterpret_cast<void* const*>(EngineGlobals::UserObjectSlot());
                if (!userObjectSlot || *userObjectSlot != craft)
                    return false;

                void* selectObject =
                    *reinterpret_cast<void* const*>(g_ReticleGlobalAddr + kReticleSelectObjectOffset);
                if (selectObject)
                {
                    // The smart reticle picks an object NEAR the crosshair, not
                    // under it, so its centre is often off the crosshair line.
                    // BZ2/BZCC never aim at the object itself: the aim point is
                    // always reticlePos + reticleFront * |target - reticlePos|
                    // (BZCC 0x00541B0F-0x00541BCC). Do the same, so shots go
                    // where the crosshair points and only the range comes from
                    // the object.
                    float objectPosition[3] = {};
                    if (!TryGetWalkerGameObjectPosition(selectObject, objectPosition))
                        return false;

                    const auto* const rayFront = reinterpret_cast<const float*>(
                        g_ReticleGlobalAddr + kReticleRayFrontOffset);
                    const auto* const rayOrigin = reinterpret_cast<const double*>(
                        g_ReticleGlobalAddr + kReticleRayOriginOffset);

                    const double fx = rayFront[0], fy = rayFront[1], fz = rayFront[2];
                    const double frontLength = std::sqrt(fx * fx + fy * fy + fz * fz);
                    const double ox = objectPosition[0] - rayOrigin[0];
                    const double oy = objectPosition[1] - rayOrigin[1];
                    const double oz = objectPosition[2] - rayOrigin[2];
                    const double range = std::sqrt(ox * ox + oy * oy + oz * oz);
                    if (!std::isfinite(frontLength) || frontLength < 0.5 || frontLength > 1.5 ||
                        !std::isfinite(range) || !std::isfinite(rayOrigin[0]) ||
                        !std::isfinite(rayOrigin[1]) || !std::isfinite(rayOrigin[2]))
                    {
                        return false;
                    }

                    const double scale = range / frontLength;
                    return TryBuildConvergenceRangeSample(
                        craft,
                        { static_cast<float>(rayOrigin[0] + fx * scale),
                          static_cast<float>(rayOrigin[1] + fy * scale),
                          static_cast<float>(rayOrigin[2] + fz * scale) },
                        "reticle-object-ray",
                        outSample);
                }

                // No object under the crosshair and no ground hit this frame
                // means gPos is stale. Stand down rather than reuse an old range.
                if (*reinterpret_cast<const int*>(g_ReticleGlobalAddr + kReticleGroundHitOffset) == 0)
                {
                    LogPlayerConvergenceSkyStandDownOnce();
                    return false;
                }

                return TryBuildConvergenceRangeSample(
                    craft,
                    *reinterpret_cast<const ConvergenceVec3*>(
                        g_ReticleGlobalAddr + kReticlePositionOffset),
                    "reticle-ground",
                    outSample);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Hardpoint convergence post-pass shared by both public features.
        // Stock class-specific UpdateWeaponAim runs before this function.
        //
        //   Target Convergence  -> explicit GameObject target range, applied
        //                          with Walker's range-only yaw (stock, as-is)
        //   Reticle Convergence -> each barrel pointed from its muzzle at the
        //                          point on the crosshair ray (ground hit, or object distance)
        static int ApplyConvergencePostPass(
            void* craft,
            const ConvergenceRangeSample& sample,
            bool logReticleApplication)
        {
            if (!craft || !std::isfinite(sample.range))
                return 0;

            auto carrierGetWeapon =
                reinterpret_cast<FnCarrierGetWeapon>(g_CarrierGetWeaponAddr);
            auto refreshWeaponTransform =
                reinterpret_cast<FnRefreshWeaponTransform>(g_RefreshWeaponTransformAddr);

            static FnObjRelParentMatrix objRelParentMatrix = nullptr;
            if (!objRelParentMatrix)
            {
                const uint32_t address =
                    HookEngine::ResolveNamedAddress("obj_rel_parent_matrix");
                if (address == 0)
                    return 0;
                objRelParentMatrix =
                    reinterpret_cast<FnObjRelParentMatrix>(address);
            }

            // Counted before each write, and volatile so the __except path
            // reports barrels already rewritten: the caller's fallback must
            // never run the reticle pass on top of a partial target pass.
            volatile int converged = 0;
            float lastResidualDegrees = 0.0f;

            __try
            {
                void* carrier = *reinterpret_cast<void**>(
                    reinterpret_cast<uint8_t*>(craft) + kCraftCarrierOffset);
                void* craftObject = *reinterpret_cast<void**>(
                    reinterpret_cast<uint8_t*>(craft) + kGameObjectObjOffset);
                if (!carrier || !craftObject)
                    return 0;

                for (int slot = 0; slot < kConvergenceWeaponSlotCount; ++slot)
                {
                    void* weapon = carrierGetWeapon(carrier, slot);
                    if (!weapon)
                        continue;

                    void* weaponObject = *reinterpret_cast<void**>(
                        reinterpret_cast<uint8_t*>(weapon) + kWeaponObjectOffset);
                    void* hardpoint = *reinterpret_cast<void**>(
                        reinterpret_cast<uint8_t*>(weapon) + kWeaponHardpointOffset);
                    if (!weaponObject || !hardpoint)
                        continue;

                    ConvergenceMatrix hardpointRelative = {};
                    objRelParentMatrix(
                        &hardpointRelative,
                        hardpoint,
                        craftObject);

                    const float hardpointX =
                        static_cast<float>(hardpointRelative.positionX);
                    const float hardpointZ =
                        static_cast<float>(hardpointRelative.positionZ);
                    if (!std::isfinite(hardpointX) ||
                        !std::isfinite(hardpointZ))
                    {
                        continue;
                    }

                    auto* transform = reinterpret_cast<ConvergenceMatrix*>(
                        reinterpret_cast<uint8_t*>(weaponObject) +
                        kObj76TransformOffset);

                    WeaponConvergence::Solution solution = {};
                    WeaponConvergence::SolveResult result;
                    if (logReticleApplication)
                    {
                        // Reticle: turn each barrel so it fires from its
                        // muzzle through the aim point (minimal arc, stock
                        // roll kept). Same goal as BZ2's UpdateWeaponAim,
                        // which aims every hardpoint at one point on the
                        // reticle ray. Walker's range-only yaw assumes a
                        // level aim; pitched down at the ground it ignores
                        // the pitch and the hardpoint's height, and swung
                        // barrels and laser sights off to the side.
                        //
                        // The firing sites spawn from weaponObj->mat * M, and
                        // M is MountWorldMatrix (0x006116A0):
                        // obj_rel_parent_matrix(hard, nullptr) with the
                        // muzzle offset at weapon+0x1C pushed through it
                        // (0x00611701). Built the same way here so the aim
                        // origin is the muzzle.
                        ConvergenceMatrix hardpointWorld = {};
                        objRelParentMatrix(&hardpointWorld, hardpoint, nullptr);
                        const auto& muzzleOffset =
                            *reinterpret_cast<const ConvergenceVec3*>(
                                reinterpret_cast<const uint8_t*>(weapon) +
                                kWeaponMuzzleOffsetOffset);
                        const ConvergenceMatrix mountWorld =
                            WeaponConvergence::MuzzleWorld(hardpointWorld, muzzleOffset);
                        result = WeaponConvergence::Solve(
                            *transform, mountWorld, sample.reference, solution,
                            /*clampToDeviationLimit*/ true);
                        if (result == WeaponConvergence::SolveResult::Converged)
                            lastResidualDegrees = solution.residualDegrees;
                    }
                    else
                    {
                        // Locked target: stock Walker, unchanged.
                        result = WeaponConvergence::SolveWalkerStyleRange(
                            *transform,
                            hardpointX,
                            hardpointZ,
                            sample.range,
                            solution);
                    }
                    if (result != WeaponConvergence::SolveResult::Converged)
                        continue;

                    converged = converged + 1;
                    *transform = solution.mountLocal;
                    refreshWeaponTransform(weaponObject, transform);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (!g_PlayerReticleConvergenceLayoutFaultLogged)
                {
                    Log(L"[CONVERGE] convergence post-pass faulted while reading craft/carrier/weapon layout "
                        L"(craft=0x%p carrierOffset=0x%X)\n",
                        craft,
                        static_cast<uint32_t>(kCraftCarrierOffset));
                    g_PlayerReticleConvergenceLayoutFaultLogged = true;
                }
                return converged;
            }

            if (logReticleApplication &&
                converged > 0 &&
                g_PlayerReticleConvergenceLogCount <
                    kPlayerReticleConvergenceLogLimit)
            {
                const ULONGLONG now = GetTickCount64();
                if (g_PlayerReticleConvergenceLastLogTick == 0 ||
                    now - g_PlayerReticleConvergenceLastLogTick >=
                        kPlayerReticleConvergenceLogIntervalMs)
                {
                    g_PlayerReticleConvergenceLastLogTick = now;
                    ++g_PlayerReticleConvergenceLogCount;
                    Log(L"[CONVERGE] reticle point-at applied to %d hardpoint(s) "
                        L"source=%hs aimPoint=(%.1f, %.1f, %.1f) "
                        L"range=%.1f residualDeg=%.3f\n",
                        converged,
                        sample.source,
                        static_cast<double>(sample.reference.x),
                        static_cast<double>(sample.reference.y),
                        static_cast<double>(sample.reference.z),
                        static_cast<double>(sample.range),
                        static_cast<double>(lastResidualDegrees));
                }
            }

            return converged;
        }

        static void ApplyLocalPlayerReticleConvergence(void* craft)
        {
            ConvergenceRangeSample sample = {};
            if (!TryGetReticleConvergenceRange(craft, sample))
                return;
            ApplyConvergencePostPass(craft, sample, true);
        }

        // One convergence source per frame, never both. Each pass rebuilds the
        // barrel from the mount transform the previous pass already corrected,
        // so running the target pass and then the reticle pass stacked two
        // yaw corrections. Policy: with a locked target (and Weapon
        // Convergence on) converge on the target; otherwise Reticle
        // Convergence converges on what is under the crosshair. A locked
        // target no barrel can converge on (inside the hardpoint reach or
        // past the deviation stop) falls back to the reticle, which is safe
        // only because the target pass then wrote nothing.
        // Network-game opt-in by the running mission, as CR co-op once did with
        // exu.SetShotConvergence(true) (EXU's convergence ran online without
        // trouble; co-op test 2026-12-12). Online the call opts in; the player's
        // own reticle pass keeps the ini, the all-craft pass takes the mission's
        // value (same on every machine). Cleared by RevertShotConvergenceToBaseline
        // (mission end / mission-reset bridge).
        static bool g_WeaponAimNetworkOptIn = false;

        // Single player, the mission opt-in above, or MpGateLiftActive().
        // Decided in RefreshShotConvergencePatchState (MP-gate tick, bridge),
        // so the per-craft aim path reads one flag.
        static bool g_ConvergenceSessionAllowed = false;

        static void ApplySelectedConvergence(void* craft)
        {
            if (!g_ConvergenceSessionAllowed)
                return;

            if (g_ShotConvergenceEnabled)
            {
                ConvergenceRangeSample sample = {};
                if (TryGetExplicitTargetConvergenceRange(craft, sample) &&
                    ApplyConvergencePostPass(craft, sample, false) > 0)
                {
                    return;
                }
            }

            if (g_PlayerReticleShotConvergenceEnabled)
                ApplyLocalPlayerReticleConvergence(craft);
        }

        static void __fastcall TurretCraftUpdateWeaponAimWithConvergence(
            void* craft,
            void* /*edx*/,
            float dt)
        {
            // Work Order 4: TurretCraft owns classLabel="turret". Preserve its
            // native turret articulation / weapon transform construction, then
            // add only Walker's hardpoint convergence stage by range.
            reinterpret_cast<FnUpdateWeaponAim>(g_TurretCraftUpdateWeaponAimAddr)(craft, dt);

            ApplySelectedConvergence(craft);
        }

        static void __fastcall WingmanUpdateWeaponAimWithConvergence(
            void* craft,
            void* /*edx*/,
            float dt)
        {
            // Work Order 3: keep Wingman's class-specific stock aim setup, then
            // apply only Walker's convergence stage through the common post-pass.
            // The audit in PR #241 proved Wingman and Walker are identical up to
            // the point where Walker adds that stage.
            reinterpret_cast<FnUpdateWeaponAim>(g_WingmanUpdateWeaponAimAddr)(craft, dt);

            ApplySelectedConvergence(craft);
        }

        static void __fastcall TurretTankUpdateWeaponAimWithConvergence(
            void* craft,
            void* /*edx*/,
            float dt)
        {
            // Work Order 4: never substitute Walker::UpdateWeaponAim here.
            // TurretTank's own yaw/pitch mechanics and weapon transform setup
            // remain authoritative; convergence is strictly a post-pass.
            reinterpret_cast<FnUpdateWeaponAim>(g_TurretTankUpdateWeaponAimAddr)(craft, dt);

            ApplySelectedConvergence(craft);
        }

        static bool TryReadPointerValue(uintptr_t address, void*& outValue)
        {
            outValue = nullptr;
            __try
            {
                outValue = *reinterpret_cast<void**>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        static bool RefreshConvergenceVtableSlot(
            uintptr_t slotAddress,
            uintptr_t stockAddress,
            void* enabledValue,
            bool wantEnabled,
            bool& activeState,
            const wchar_t* label)
        {
            void* current = nullptr;
            if (!TryReadPointerValue(slotAddress, current))
            {
                activeState = false;
                return false;
            }

            void* stockValue = reinterpret_cast<void*>(stockAddress);
            void* desiredValue = wantEnabled ? enabledValue : stockValue;
            if (current == desiredValue)
            {
                activeState = wantEnabled;
                return true;
            }

            if (current != stockValue && current != enabledValue)
            {
                static std::unordered_set<uintptr_t> loggedSlots;
                if (loggedSlots.insert(slotAddress).second)
                {
                    Log(L"[CONVERGE] %ls vtable ownership mismatch slot=0x%08X current=0x%08X; left untouched\n",
                        label,
                        static_cast<uint32_t>(slotAddress),
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)));
                }
                activeState = false;
                return false;
            }

            if (!WritePointerValue(slotAddress, desiredValue))
            {
                activeState = false;
                return false;
            }

            activeState = wantEnabled;
            Log(L"[CONVERGE] %ls %ls slot=0x%08X target=0x%08X\n",
                label,
                wantEnabled ? L"enabled" : L"disabled",
                static_cast<uint32_t>(slotAddress),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(desiredValue)));
            return true;
        }

        static uintptr_t UpdateWeaponAimSlot(const ConvergenceVtable& vtable)
        {
            return vtable.address + kUpdateWeaponAimVtableIndex * sizeof(void*);
        }

        static bool ShotConvergenceAddressesBound()
        {
            static const bool bound = [] {
                const HookEngine::EngineRow rows[] = {
                    { g_WingmanVtable.row, &g_WingmanVtable.address },
                    { g_TurretCraftVtable.row, &g_TurretCraftVtable.address },
                    { g_TurretTankVtables[0].row, &g_TurretTankVtables[0].address },
                    { g_TurretTankVtables[1].row, &g_TurretTankVtables[1].address },
                    { "WingmanUpdateWeaponAim", &g_WingmanUpdateWeaponAimAddr },
                    { "TurretCraftUpdateWeaponAim", &g_TurretCraftUpdateWeaponAimAddr },
                    { "TurretTankUpdateWeaponAim", &g_TurretTankUpdateWeaponAimAddr },
                    { "CarrierGetWeapon", &g_CarrierGetWeaponAddr },
                    { "RefreshWeaponTransform", &g_RefreshWeaponTransformAddr },
                    { "ReticleGlobal", &g_ReticleGlobalAddr },
                };
                if (!HookEngine::BindEngineRows("Shot convergence", rows))
                {
                    MarkOptionHookFailed("WeaponConvergence", "Unavailable: Weapon convergence did not hook on this game build (see openshim.log).");
                    MarkOptionHookFailed("PlayerReticleConvergence", "Unavailable: Reticle convergence did not hook on this game build (see openshim.log).");
                    return false;
                }
                const ConvergenceVtable* vtables[] = {
                    &g_WingmanVtable, &g_TurretCraftVtable,
                    &g_TurretTankVtables[0], &g_TurretTankVtables[1],
                };
                for (const ConvergenceVtable* vtable : vtables)
                {
                    if (VtableTypeNameMatches(vtable->address, vtable->rttiName))
                        continue;
                    Log(L"[CONVERGE] %hs RTTI mismatch vtable=0x%08X; convergence stands down\n",
                        vtable->row, vtable->address);
                    MarkOptionHookFailed("WeaponConvergence", "Unavailable: Weapon convergence did not hook on this game build (see openshim.log).");
                    MarkOptionHookFailed("PlayerReticleConvergence", "Unavailable: Reticle convergence did not hook on this game build (see openshim.log).");
                    return false;
                }
                for (size_t i = 1; i < std::size(g_HoverCraftVtables); ++i)
                {
                    ConvergenceVtable& vtable = g_HoverCraftVtables[i];
                    const HookEngine::EngineRow row[] = { { vtable.row, &vtable.address } };
                    if (HookEngine::BindEngineRows("Shot convergence HoverCraft classes", row) &&
                        VtableTypeNameMatches(vtable.address, vtable.rttiName))
                        continue;
                    Log(L"[CONVERGE] %hs unbound or RTTI mismatch vtable=0x%08X; that class is skipped\n",
                        vtable.row, vtable.address);
                    vtable.address = 0;
                }
                return true;
            }();
            return bound;
        }

        void RefreshShotConvergencePatchState()
        {
            const bool sessionAllowed = IsSinglePlayerSession() || g_WeaponAimNetworkOptIn ||
                                        OsVersionHandshake::MpGateLiftActive();
            g_ConvergenceSessionAllowed = sessionAllowed;
            const bool wantConvergenceWrapper =
                sessionAllowed &&
                (g_ShotConvergenceEnabled || g_PlayerReticleShotConvergenceEnabled);

            // Nothing installed and nothing wanted: the slots are stock, and a
            // build without the rows has no reason to report a stand-down.
            bool anyWrapperActive = false;
            for (bool active : g_HoverCraftWeaponAimWrapperActive)
                anyWrapperActive |= active;
            anyWrapperActive = anyWrapperActive || g_TurretCraftWeaponAimWrapperActive ||
                g_TurretTankWeaponAimWrapperActive[0] || g_TurretTankWeaponAimWrapperActive[1];
            if ((!wantConvergenceWrapper && !anyWrapperActive) || !ShotConvergenceAddressesBound())
            {
                g_ShotConvergencePatchActive = false;
                g_PlayerReticleShotConvergencePatchActive = false;
                return;
            }

            for (size_t index = 0; index < std::size(g_HoverCraftVtables); ++index)
            {
                if (!g_HoverCraftVtables[index].address)
                    continue;
                wchar_t label[64];
                swprintf_s(label, L"%hs convergence dispatcher", g_HoverCraftVtables[index].row);
                RefreshConvergenceVtableSlot(
                    UpdateWeaponAimSlot(g_HoverCraftVtables[index]),
                    g_WingmanUpdateWeaponAimAddr,
                    reinterpret_cast<void*>(WingmanUpdateWeaponAimWithConvergence),
                    wantConvergenceWrapper,
                    g_HoverCraftWeaponAimWrapperActive[index],
                    label);
            }
            RefreshConvergenceVtableSlot(
                UpdateWeaponAimSlot(g_TurretCraftVtable),
                g_TurretCraftUpdateWeaponAimAddr,
                reinterpret_cast<void*>(TurretCraftUpdateWeaponAimWithConvergence),
                wantConvergenceWrapper,
                g_TurretCraftWeaponAimWrapperActive,
                L"turret convergence dispatcher");
            for (size_t index = 0;
                 index < std::size(g_TurretTankVtables);
                 ++index)
            {
                RefreshConvergenceVtableSlot(
                    UpdateWeaponAimSlot(g_TurretTankVtables[index]),
                    g_TurretTankUpdateWeaponAimAddr,
                    reinterpret_cast<void*>(TurretTankUpdateWeaponAimWithConvergence),
                    wantConvergenceWrapper,
                    g_TurretTankWeaponAimWrapperActive[index],
                    index == 0
                        ? L"turrettank convergence dispatcher A"
                        : L"turrettank convergence dispatcher B");
            }

            // Feature state is reported independently even though the Wingman
            // dispatcher is shared. For normal player craft, the Wingman slot
            // is the required dispatch path; the other HoverCraft-derived slots
            // only extend coverage to those classes.
            g_ShotConvergencePatchActive =
                g_ShotConvergenceEnabled &&
                sessionAllowed &&
                g_WingmanWeaponAimWrapperActive;
            g_PlayerReticleShotConvergencePatchActive =
                g_PlayerReticleShotConvergenceEnabled &&
                sessionAllowed &&
                g_WingmanWeaponAimWrapperActive;
        }

        float ClampSmartReticleRange(float range)
        {
            return (std::clamp)(range, kSmartReticleRangeMin, kSmartReticleRangeMax);
        }

        // Builds the full stock instruction (opcode + the pooled literal's
        // address as the disp32) so the guard anchors on the instruction rather
        // than on the operand alone.
        static void BuildSmartReticleRangeSiteBytes(
            const SmartReticleRangeSite& site,
            uint8_t (&outBytes)[8])
        {
            const uint32_t pooled = g_SmartReticleRangePooledLiteralAddr;
            std::memcpy(outBytes, site.opcode, site.opcodeLen);
            std::memcpy(outBytes + site.opcodeLen, &pooled, sizeof(pooled));
        }

        // Points all five reticle range loads at our own cell. Either every
        // site moves or none does -- a partial redirect would leave the reticle
        // taking its range from two different places.
        static bool SmartReticleRangeAddressesBound()
        {
            static const bool bound = [] {
                uint32_t sites[std::size(g_SmartReticleRangeSites)] = {};
                HookEngine::EngineRow rows[std::size(g_SmartReticleRangeSites) + 1] = {
                    { "SmartReticlePooledRange", &g_SmartReticleRangePooledLiteralAddr },
                };
                for (size_t index = 0; index < std::size(sites); ++index)
                    rows[index + 1] = { kSmartReticleRangeSiteRows[index], &sites[index] };
                if (!HookEngine::BindEngineRows("Smart-reticle range", rows))
                {
                    MarkOptionHookFailed("SmartReticleRange", "Unavailable: Smart reticle range did not hook on this game build (see openshim.log).");
                    return false;
                }
                for (size_t index = 0; index < std::size(sites); ++index)
                    g_SmartReticleRangeSites[index].instructionAddr = sites[index];
                return true;
            }();
            return bound;
        }

        static bool EnsureSmartReticleRangeRedirect()
        {
            if (g_SmartReticleRangeRedirectActive)
                return true;
            if (!SmartReticleRangeAddressesBound())
                return false;

            for (const auto& site : g_SmartReticleRangeSites)
            {
                uint8_t expected[8] = {};
                BuildSmartReticleRangeSiteBytes(site, expected);
                if (ExpectedBytesMatchAt(site.instructionAddr, expected, site.opcodeLen + 4u))
                    continue;

                if (!g_SmartReticleRangeRedirectFaultLogged)
                {
                    Log(L"[RETICLE] Smart-reticle range redirect stood down: site 0x%08X does not hold the stock load; leaving the shared 200.0 literal alone\n",
                        static_cast<uint32_t>(site.instructionAddr));
                    g_SmartReticleRangeRedirectFaultLogged = true;
                    MarkOptionHookFailed("SmartReticleRange", "Unavailable: Smart reticle range did not hook on this game build (see openshim.log).");
                }
                return false;
            }

            const uint32_t cellAddr =
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_SmartReticleRangeCell));
            size_t written = 0;
            for (const auto& site : g_SmartReticleRangeSites)
            {
                if (!WritePatchBytes(
                        site.instructionAddr + site.opcodeLen,
                        reinterpret_cast<const uint8_t*>(&cellAddr),
                        sizeof(cellAddr)))
                {
                    break;
                }
                ++written;
            }

            if (written != std::size(g_SmartReticleRangeSites))
            {
                // Put back whatever landed so the reticle stays wholly stock.
                for (size_t index = 0; index < written; ++index)
                {
                    const auto& site = g_SmartReticleRangeSites[index];
                    const uint32_t pooled = g_SmartReticleRangePooledLiteralAddr;
                    WritePatchBytes(
                        site.instructionAddr + site.opcodeLen,
                        reinterpret_cast<const uint8_t*>(&pooled),
                        sizeof(pooled));
                }
                if (!g_SmartReticleRangeRedirectFaultLogged)
                {
                    Log(L"[RETICLE] Smart-reticle range redirect failed to write (%zu of %zu sites); rolled back\n",
                        written,
                        std::size(g_SmartReticleRangeSites));
                    g_SmartReticleRangeRedirectFaultLogged = true;
                    MarkOptionHookFailed("SmartReticleRange", "Unavailable: Smart reticle range did not hook on this game build (see openshim.log).");
                }
                return false;
            }

            g_SmartReticleRangeRedirectActive = true;
            Log(L"[RETICLE] Smart-reticle range redirected to 0x%08X across %zu site(s); shared 200.0 literal at 0x%08X left untouched\n",
                cellAddr,
                std::size(g_SmartReticleRangeSites),
                g_SmartReticleRangePooledLiteralAddr);
            return true;
        }

        // Put the five loads back on the pooled 200.0 literal. Used when
        // OpenShim is not the authority for the range (network game with no
        // EXU/Lua setter, or an explicit stock request) so a mod that writes
        // the literal -- or simply wants Redux's own 200 -- is not stuck on
        // OpenShim's cell.
        static void RestoreSmartReticleRangeRedirect()
        {
            if (!g_SmartReticleRangeRedirectActive)
                return;

            const uint32_t pooled = g_SmartReticleRangePooledLiteralAddr;
            size_t restored = 0;
            for (const auto& site : g_SmartReticleRangeSites)
            {
                if (!WritePatchBytes(
                        site.instructionAddr + site.opcodeLen,
                        reinterpret_cast<const uint8_t*>(&pooled),
                        sizeof(pooled)))
                {
                    break;
                }
                ++restored;
            }

            if (restored != std::size(g_SmartReticleRangeSites))
            {
                if (!g_SmartReticleRangeRedirectFaultLogged)
                {
                    Log(L"[RETICLE] Smart-reticle range restore failed (%zu of %zu sites)\n",
                        restored,
                        std::size(g_SmartReticleRangeSites));
                    g_SmartReticleRangeRedirectFaultLogged = true;
                }
                return;
            }

            g_SmartReticleRangeRedirectActive = false;
            g_SmartReticleRangeCell = kSmartReticleRangeStock;
            Log(L"[RETICLE] Smart-reticle range redirect restored to shared 200.0 literal at 0x%08X\n",
                pooled);
        }

        static bool TryReadSmartReticleRange(float& outRange)
        {
            if (!g_SmartReticleRangeRedirectActive)
                return false;
            outRange = g_SmartReticleRangeCell;
            return std::isfinite(outRange);
        }

        // Set once this mission when something other than the OpenShim bridge
        // writes the pooled literal (an EXU build older than the bridge, as
        // BZP/BZP-T bundle, calls SetReticleRange by writing 0x00886B20
        // directly). That mod owns the range until the mission ends; staying
        // redirected would make the reticle ignore its value.
        static bool g_SmartReticleRangeOwnedByLiteralWriter = false;

        static bool PooledReticleLiteralWasRewritten()
        {
            if (!SmartReticleRangeAddressesBound() || g_SmartReticleRangePooledLiteralAddr == 0)
                return false;
            const float value =
                *reinterpret_cast<const volatile float*>(
                    static_cast<uintptr_t>(g_SmartReticleRangePooledLiteralAddr));
            return value != kSmartReticleRangeStock;
        }

        void RefreshSmartReticleRangeState()
        {
            const bool networkGame = !IsSinglePlayerSession();
            float desired = kSmartReticleRangeStock;
            bool claimRange = false;

            if (g_SmartReticleRangeOwnedByBridge)
            {
                // Matched-mod path (BZP/BZP-T, Reloaded, any EXU SetReticleRange
                // caller). The setter is the authority in SP and MP.
                desired = g_SmartReticleRange;
                claimRange = true;
            }
            else if (!networkGame || g_WeaponAimNetworkOptIn || OsVersionHandshake::MpGateLiftActive())
            {
                // Reticle range is local aim only, so the ini value applies
                // per-player once a co-op mission opts in (exu.SetShotConvergence;
                // coop test 2026-12-12, #13); other network games keep the stock
                // range unless a mission sets it through the bridge above.
                desired = g_SmartReticleRange;
                claimRange = desired != kSmartReticleRangeStock;
            }

            if (!claimRange)
            {
                RestoreSmartReticleRangeRedirect();
                return;
            }

            // Only reached when OpenShim would redirect, so stock settings never
            // bind or read the engine rows here. A newer EXU calling the bridge
            // always wins. Old EXU never puts 200 back, so the flag re-latches in
            // later missions of this process; that matches the game without
            // OpenShim (the leftover literal governs).
            if (!g_SmartReticleRangeOwnedByBridge)
            {
                if (!g_SmartReticleRangeOwnedByLiteralWriter && PooledReticleLiteralWasRewritten())
                {
                    g_SmartReticleRangeOwnedByLiteralWriter = true;
                    Log(L"[RETICLE] Shared reticle literal was set to %.3f by a mod outside the OpenShim bridge; leaving the range to it while it stays set\n",
                        static_cast<double>(*reinterpret_cast<const volatile float*>(
                            static_cast<uintptr_t>(g_SmartReticleRangePooledLiteralAddr))));
                }
                if (g_SmartReticleRangeOwnedByLiteralWriter)
                {
                    RestoreSmartReticleRangeRedirect();
                    return;
                }
            }

            // Without the redirect the only place left to put the value is the
            // shared literal, which is what this feature must not touch. Stand
            // down and leave the reticle at its stock range.
            if (!EnsureSmartReticleRangeRedirect())
                return;

            if (g_SmartReticleRangeCell == desired)
                return;

            g_SmartReticleRangeCell = desired;
            Log(L"[RETICLE] Smart-reticle range=%.3f (%hs)\n",
                static_cast<double>(desired),
                g_SmartReticleRangeOwnedByBridge
                    ? "exu/lua"
                    : (networkGame ? "co-op" : "single-player"));
        }

        void RevertShotConvergenceToBaseline()
        {
            g_ShotConvergenceEnabled = g_ShotConvergenceBaselineEnabled;
            g_PlayerReticleShotConvergenceEnabled =
                g_PlayerReticleShotConvergenceBaselineEnabled;
            g_WeaponAimNetworkOptIn = false;
            RefreshShotConvergencePatchState();
            RefreshSmartReticleRangeState();
        }

        void RevertSmartReticleRangeToBaseline()
        {
            g_SmartReticleRangeOwnedByBridge = false;
            g_SmartReticleRangeOwnedByLiteralWriter = false;
            g_SmartReticleRange = g_SmartReticleRangeBaseline;
            RefreshSmartReticleRangeState();
        }
    }

    using namespace Hooks;

    bool GetShotConvergenceFromBridge()
    {
        return g_ShotConvergenceEnabled;
    }

    // In a network game a mission's true is the co-op opt-in (see
    // g_WeaponAimNetworkOptIn). The player-reticle pass (own craft only)
    // keeps the player's ini choice; the all-craft pass takes the mission's.
    static bool RecordNetworkOptIn(bool enabled)
    {
        if (IsSinglePlayerSession())
            return false;
        if (enabled && !g_WeaponAimNetworkOptIn)
        {
            g_WeaponAimNetworkOptIn = true;
            Log(L"[MISSIONHOOK] weapon convergence / reticle range opted in for this network mission\n");
            RefreshSmartReticleRangeState();
        }
        return true;
    }

    void ClearWeaponAimNetworkOptIn()
    {
        if (!g_WeaponAimNetworkOptIn)
            return;
        g_WeaponAimNetworkOptIn = false;
        RefreshShotConvergencePatchState();
        RefreshSmartReticleRangeState();
    }

    bool SetShotConvergenceFromBridge(bool enabled)
    {
        // The all-craft pass changes AI and wingman aim, so online it must be
        // the same on every machine: the mission's value applies (as with EXU),
        // not each player's ini. RevertShotConvergenceToBaseline restores it.
        RecordNetworkOptIn(enabled);
        g_ShotConvergenceEnabled = enabled;
        RefreshShotConvergencePatchState();
        Log(L"[MISSIONHOOK] all-craft weapon convergence %hs patch=%hs\n",
            enabled ? "enabled" : "disabled",
            g_ShotConvergencePatchActive ? "active" : "inactive");
        return !enabled || g_ShotConvergencePatchActive;
    }

    bool GetPlayerReticleShotConvergenceFromBridge()
    {
        return g_PlayerReticleShotConvergenceEnabled;
    }

    bool SetPlayerReticleShotConvergenceFromBridge(bool enabled)
    {
        if (!RecordNetworkOptIn(enabled) || !enabled)
            g_PlayerReticleShotConvergenceEnabled = enabled;
        RefreshShotConvergencePatchState();
        Log(L"[MISSIONHOOK] player smart-reticle convergence %hs patch=%hs\n",
            enabled ? "enabled" : "disabled",
            g_PlayerReticleShotConvergencePatchActive ? "active" : "inactive");
        return !enabled || g_PlayerReticleShotConvergencePatchActive;
    }

    float GetSmartReticleRangeFromBridge()
    {
        float range = 0.0f;
        if (TryReadSmartReticleRange(range))
            return range;
        return g_SmartReticleRangeOwnedByBridge
            ? g_SmartReticleRange
            : kSmartReticleRangeStock;
    }

    bool SetSmartReticleRangeFromBridge(float range)
    {
        if (!std::isfinite(range))
            return false;

        const float clamped = ClampSmartReticleRange(range);
        g_SmartReticleRangeOwnedByBridge = true;
        g_SmartReticleRange = clamped;
        RefreshSmartReticleRangeState();
        static LogRateLimit s_RangeLog;
        unsigned dropped = 0;
        if (s_RangeLog.Allow(GetTickCount64(), 10000, dropped))
            Log(L"[MISSIONHOOK] smart-reticle range requested=%.3f applied=%.3f (exu/lua, mp-honored) (%u repeats suppressed)\n",
                static_cast<double>(range),
                static_cast<double>(clamped),
                dropped);
        float effective = 0.0f;
        return TryReadSmartReticleRange(effective) && effective == clamped;
    }
}
