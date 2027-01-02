// skinned_gibs.cpp
// BZR Open Shim - SkinnedGibs: when a person (pilot, soldier, zombie; RTTI
// .?AVPerson@@) is fully fragmented, replace its legacy body chunks with
// rigid per-limb gibs cut from the live skinned mesh, posed exactly where each
// limb was on the frame of death, and simulated here with the legacy chunk
// launch math tuned for flesh.
//
// Purely additive. The engine's ChunkEffect state and chunk objects are never
// written: the legacy chunks for the body still simulate (and smoke and pop)
// as before, the proxy renderer is only told not to draw the ones this death
// created. Vehicles, buildings and powerups never reach the gib path, the gib
// pool is separate from the chunk proxy slots, and [General] SkinnedGibs = 0
// leaves every entry point below a no-op.
//
// FractureOnePiece shares this pool, tick and render path: a craft or building
// (anything that is not a person) whose model is one piece is cut into capped
// pieces by NativeChunks::ExtractFracture (cached under fracture/v1/<hash>/)
// and thrown with the metal ground response. Own key, own producer.
//
// Split: NativeChunks::ExtractGibs (runtime, cached under
// openshim/cache/chunks/gibs/v6/<hash>/), or an authored gibs.txt payload from
// scripts/export_gib_payloads.py. Rendering: shim-owned entities on the chunk
// payload resource group, submitted from the world render-queue hook like the
// chunk proxies. Simulation: ChunkEffect::Simulate's dt.

#include "bzr_hooks_internal.h"
#include "fracture_interior_resources.h"
#include "game_state.h"
#include "gib_flesh_texture.h"
#include "hook_engine.h"
#include "odf_item_hooks.h"
#include "ogre_entity_liveness.h"
#include "own_death_pieces_policy.h"
#include "patcher.h"
#include "pool_draw_distance_policy.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            // ---- Tuning ----------------------------------------------------
            // Launch values are the legacy engine's own; the ground response
            // is new (legacy chunks explode on first terrain contact), tuned so
            // limbs thud, slide a little and lie still instead of bouncing.
            struct GibTuning
            {
                // ChunkEffect::CreateChunk (BZ 1.5 0x004BE555): each axis gets
                // Pseudo_Rand() * 10 plus the fragment velocity, and +5 up;
                // omega = Pseudo_Rand() * 5 rad/s per axis.
                float launchRandom = 10.0f;
                float launchUp = 5.0f;
                float spin = 5.0f;
                // ChunkEffect::FullFragmentObject (0x004BF08B): every piece is
                // kicked away from the fragment root's world position by
                // (p - origin) * (2, 1, 2).
                float kickHorizontal = 2.0f;
                float kickVertical = 1.0f;
                // ChunkEffect::Simulate: veloc.y -= dt * 9.8.
                float gravity = 9.8f;
                // Flesh ground response (not legacy).
                float restitution = 0.15f;  // normal speed kept per bounce
                float friction = 0.55f;     // tangential speed lost per bounce
                float spinDamp = 0.5f;      // omega kept per bounce
                float settleSpeed = 0.6f;   // below this after a bounce: at rest
                float contactRadius = 0.35f; // fraction of radius kept above ground
                float heavyRadius = 0.3f;   // larger pieces spin at half rate
                // Sink: the piece goes fully underground, depth from its own
                // bounding radius (centre to radius below a 45-degree slope),
                // never less than sinkDepth. It starts slowly (t squared).
                float sinkDepth = 0.4f;
                float sinkDepthRadii = 2.0f;
                float sinkSeconds = 2.0f;
                // Crumble: over the last half of the sink the piece shrinks
                // to crumbleMinScale (not 0: Ogre bounds stay non-degenerate).
                float crumbleFraction = 0.5f;
                float crumbleMinScale = 0.05f;
                // A piece that comes to rest without ever having been on
                // screen goes this long after settling, not after the linger.
                float neverSeenGrace = 1.5f;
                float maxLifetime = 20.0f;
                float maxStep = 0.1f;
            };
            constexpr GibTuning kTuning = {};
            // Fracture pieces (rigid metal): same launch values, heavier ground response.
            struct MetalTuning
            {
                float restitution = 0.25f;
                float friction = 0.4f;
                float spinDamp = 0.6f;
                float maxLifetime = 12.0f;
                float sinkSeconds = 3.0f; // bigger pieces: a slower sink reads as weight
                // Sink dust: soft camera-facing puffs around the piece's
                // footprint when its sink starts (dustBurst + 1 per metre of
                // radius, capped), then one every dustTrickleEvery seconds
                // over the first dustTrickleFor seconds of the sink. Each
                // rises, drifts outward, grows dustGrow times over its life
                // and fades out. Cosmetic and local; no engine calls.
                float dustBurst = 3.0f;
                int dustBurstMax = 6;
                float dustTrickleEvery = 0.5f;
                float dustTrickleFor = 1.5f;
                float dustLifeMin = 2.0f;
                float dustLifeMax = 3.0f;
                float dustRiseMin = 0.3f; // m/s
                float dustRiseMax = 0.8f;
                float dustSpread = 0.4f;  // outward drift, m/s, easing off with age
                float dustSizeRadii = 1.0f; // start size (metres across) per metre of radius
                float dustSizeMin = 0.8f;
                float dustSizeMax = 4.0f;
                float dustGrow = 2.5f;
                float dustAlpha = 0.6f;   // peak opacity
                float dustFadeIn = 0.12f; // fraction of the life spent fading in
                size_t dustMaxPuffs = 96; // live puffs at once; the oldest is reused
            };
            constexpr MetalTuning kMetalTuning = {};

            constexpr const char* kPersonRtti = ".?AVPerson@@";
            constexpr size_t kGameObjectRenderBridgeOffset = 0x0F0;
            constexpr size_t kRenderBridgeWorldEntityOffset = 0x094;
            constexpr size_t kRenderBridgeWorldNodeOffset = 0x098;
            constexpr uint16_t kMaxCapturedBones = 256;
            constexpr size_t kMaxSuppressedChunks = 4096;

            // ---- Config ----------------------------------------------------
            struct GibConfig
            {
                bool initialized = false;
                bool enabled = true;
                // [General] SkinnedGibsGore (default OFF; needs SkinnedGibs):
                // micro-giblets, arterial mist, blood trails, and ground splats/pools.
                bool goreEnabled = false;
                bool fractureEnabled = true;
                // [General] FracturePerPart (default OFF, forced off in MP):
                // a stock partial-fragment chunk is replaced by that part cut
                // on its own.
                bool perPart = false;
                bool trace = false;
                bool profile = false;
                // Lowered from 160 for the main-thread cost of big co-op
                // battles: a person death throws about a dozen limb gibs and a
                // fracture 4-8 pieces, so 96 still holds the last six or more
                // bodies, and a full pool recycles the oldest resting gib
                // first. [General] SkinnedGibsMax.
                size_t maxGibs = 96;
                // Lowered from 8 s, same reason: fewer resting gibs at once
                // outside saturated fights. [General] SkinnedGibsLinger.
                float linger = 6.0f;
                float force = 1.0f;
                // [General] SkinnedGibsDrawDistance (metres, 0 = off): see
                // pool_draw_distance_policy.h for the default.
                int drawDistance = PoolDrawDistance::kDefaultGibDrawDistanceMetres;
            };
            GibConfig g_Config;

            bool ReadEnvNumber(const char* name, double& out)
            {
                char buffer[64] = {};
                const DWORD length = GetEnvironmentVariableA(name, buffer, static_cast<DWORD>(sizeof(buffer)));
                if (length == 0 || length >= sizeof(buffer))
                    return false;
                char* end = nullptr;
                const double value = std::strtod(buffer, &end);
                while (end && (*end == ' ' || *end == '\t'))
                    ++end;
                if (!end || end == buffer || *end || !std::isfinite(value))
                    return false;
                out = value;
                return true;
            }

            void InitializeConfig()
            {
                if (g_Config.initialized)
                    return;
                g_Config.initialized = true;
                // [General] SkinnedGibs (default ON) arrives inverted through
                // the env mapping, like ChunkMeshes.
                g_Config.enabled = !EnvFlagEnabled("OPENSHIM_DISABLE_SKINNED_GIBS");
                g_Config.goreEnabled = EnvFlagEnabled("OPENSHIM_SKINNED_GIBS_GORE");
                // [General] FractureOnePiece (default ON), inverted the same way.
                g_Config.fractureEnabled = !EnvFlagEnabled("OPENSHIM_DISABLE_FRACTURE");
                g_Config.perPart = EnvFlagEnabled("OPENSHIM_FRACTURE_PER_PART");
                g_Config.trace = EnvFlagEnabled("OPENSHIM_TRACE_SKINNED_GIBS");
                g_Config.profile = EnvFlagEnabled("OPENSHIM_PROFILE_SKINNED_GIBS");
                double value = 0.0;
                if (ReadEnvNumber("OPENSHIM_SKINNED_GIBS_MAX", value))
                    g_Config.maxGibs = static_cast<size_t>(std::clamp(value, 12.0, 1024.0));
                if (ReadEnvNumber("OPENSHIM_SKINNED_GIBS_LINGER", value))
                    g_Config.linger = static_cast<float>(std::clamp(value, 0.0, 60.0));
                if (ReadEnvNumber("OPENSHIM_SKINNED_GIBS_FORCE", value))
                    g_Config.force = static_cast<float>(std::clamp(value, 0.0, 5.0));
                if (ReadEnvNumber("OPENSHIM_SKINNED_GIBS_DRAW_DISTANCE", value))
                    g_Config.drawDistance = PoolDrawDistance::ClampDrawDistanceMetres(value);
                LogChunkDiagnostic(
                    "skinnedgibs",
                    L"[SKINNEDGIBS] config enabled=%u gore=%u fracture=%u perPart=%u max=%zu linger=%.2f force=%.2f drawDistance=%d trace=%u profile=%u\n",
                    g_Config.enabled ? 1u : 0u,
                    g_Config.goreEnabled ? 1u : 0u,
                    g_Config.fractureEnabled ? 1u : 0u,
                    g_Config.perPart ? 1u : 0u,
                    g_Config.maxGibs,
                    static_cast<double>(g_Config.linger),
                    static_cast<double>(g_Config.force),
                    g_Config.drawDistance,
                    g_Config.trace ? 1u : 0u,
                    g_Config.profile ? 1u : 0u);
                if (g_Config.enabled && g_Config.goreEnabled)
                {
                    // Suppress the generic secondary fire explosion (xsecxpla) in
                    // Person::Damage when a Person ODF has no custom explosionName.
                    // Custom ODF explosions and pilot death screams remain intact.
                    const uintptr_t branchAddr = static_cast<uintptr_t>(
                        HookEngine::ResolveNamedAddress("Person::DefaultDeathExplosionBranch"));
                    if (branchAddr)
                    {
                        auto* bytes = reinterpret_cast<uint8_t*>(branchAddr);
                        DWORD oldProtect = 0;
                        if (bytes[0] == 0x74 && bytes[1] == 0x14 &&
                            VirtualProtect(bytes, 2, PAGE_EXECUTE_READWRITE, &oldProtect))
                        {
                            bytes[0] = 0xEB;
                            FlushInstructionCache(GetCurrentProcess(), bytes, 2);
                            VirtualProtect(bytes, 2, oldProtect, &oldProtect);
                            LogChunkDiagnostic(
                                "skinnedgibs",
                                L"[SKINNEDGIBS] suppressed stock Person::Damage default fire explosion (xsecxpla) at 0x%08X\n",
                                static_cast<uint32_t>(branchAddr));
                        }
                        else if (bytes[0] != 0xEB || bytes[1] != 0x14)
                        {
                            LogChunkDiagnostic(
                                "skinnedgibs",
                                L"[SKINNEDGIBS] skipped Person::Damage fire explosion suppress at 0x%08X (bytes=%02X %02X)\n",
                                static_cast<uint32_t>(branchAddr), bytes[0], bytes[1]);
                        }
                    }
                }
            }

            using GibProfileClock = std::chrono::steady_clock;
            struct GibProfileWindow
            {
                GibProfileClock::time_point started{};
                uint64_t calls = 0;
                double totalMicroseconds = 0.0;
                double maxMicroseconds = 0.0;
                uint64_t activeMax = 0;
                uint64_t poolMax = 0;
                uint64_t stepCalls = 0;
                uint64_t cameraTests = 0;
                uint64_t transformCalls = 0;
                uint64_t entityAttempts = 0;
                uint64_t manualCalls = 0;
                uint64_t autoCalls = 0;
            };
            GibProfileWindow g_TickProfileWindow;
            GibProfileWindow g_SubmitProfileWindow;

            class GibProfileScope
            {
            public:
                GibProfileScope(bool enabled, const wchar_t* phase, GibProfileWindow& window)
                    : m_enabled(enabled), m_phase(phase), m_window(window),
                      m_started(enabled ? GibProfileClock::now() : GibProfileClock::time_point{})
                {
                }

                ~GibProfileScope()
                {
                    if (!m_enabled)
                        return;
                    const GibProfileClock::time_point finished = GibProfileClock::now();
                    const double elapsedMicroseconds =
                        std::chrono::duration<double, std::micro>(finished - m_started).count();
                    if (!m_window.calls)
                        m_window.started = finished;
                    ++m_window.calls;
                    m_window.totalMicroseconds += elapsedMicroseconds;
                    m_window.maxMicroseconds = std::max(m_window.maxMicroseconds, elapsedMicroseconds);
                    m_window.activeMax = std::max<uint64_t>(m_window.activeMax, m_active);
                    m_window.poolMax = std::max<uint64_t>(m_window.poolMax, m_pool);
                    m_window.stepCalls += m_stepCalls;
                    m_window.cameraTests += m_cameraTests;
                    m_window.transformCalls += m_transformCalls;
                    m_window.entityAttempts += m_entityAttempts;
                    if (m_hasSubmitMode)
                    {
                        if (m_manualSubmit)
                            ++m_window.manualCalls;
                        else
                            ++m_window.autoCalls;
                    }

                    if (finished - m_window.started < std::chrono::seconds(1))
                        return;
                    const double windowMilliseconds =
                        std::chrono::duration<double, std::milli>(finished - m_window.started).count();
                    LogChunkDiagnostic(
                        "skinnedgibs",
                        L"[SKINNEDGIBS] profile phase=%ls windowMs=%.1f calls=%llu avgUs=%.1f maxUs=%.1f "
                        L"activeMax=%llu poolMax=%llu stepCalls=%llu cameraTests=%llu transformCalls=%llu "
                        L"entityAttempts=%llu manualCalls=%llu autoCalls=%llu\n",
                        m_phase, windowMilliseconds, static_cast<unsigned long long>(m_window.calls),
                        m_window.totalMicroseconds / static_cast<double>(m_window.calls), m_window.maxMicroseconds,
                        static_cast<unsigned long long>(m_window.activeMax),
                        static_cast<unsigned long long>(m_window.poolMax),
                        static_cast<unsigned long long>(m_window.stepCalls),
                        static_cast<unsigned long long>(m_window.cameraTests),
                        static_cast<unsigned long long>(m_window.transformCalls),
                        static_cast<unsigned long long>(m_window.entityAttempts),
                        static_cast<unsigned long long>(m_window.manualCalls),
                        static_cast<unsigned long long>(m_window.autoCalls));
                    m_window = GibProfileWindow{};
                }

                void SetPoolCounts(size_t active, size_t pool)
                {
                    m_active = active;
                    m_pool = pool;
                }

                void SetSubmitMode(bool manual)
                {
                    m_hasSubmitMode = true;
                    m_manualSubmit = manual;
                }

                void CountStep() { ++m_stepCalls; }
                void CountCameraTest() { ++m_cameraTests; }
                void CountTransform() { ++m_transformCalls; }
                void CountEntityAttempt() { ++m_entityAttempts; }

                bool Enabled() const { return m_enabled; }

            private:
                bool m_enabled = false;
                const wchar_t* m_phase;
                GibProfileWindow& m_window;
                GibProfileClock::time_point m_started;
                size_t m_active = 0;
                size_t m_pool = 0;
                uint64_t m_stepCalls = 0;
                uint64_t m_cameraTests = 0;
                uint64_t m_transformCalls = 0;
                uint64_t m_entityAttempts = 0;
                bool m_hasSubmitMode = false;
                bool m_manualSubmit = false;
            };

            // Budgeted: a battle can kill dozens of pilots.
            volatile LONG g_LogBudget = 96;
            bool AcquireGibLogSlot()
            {
                return g_Config.trace || InterlockedDecrement(&g_LogBudget) >= 0;
            }

            // ---- Small math (Ogre quaternions are w, x, y, z) ---------------
            struct Vec3
            {
                float x, y, z;
            };
            struct Quat
            {
                float w, x, y, z;
            };
            Vec3 Add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
            Vec3 Sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
            Vec3 Scale(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
            Vec3 Mul(Vec3 a, Vec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
            float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
            Vec3 Cross(Vec3 a, Vec3 b)
            {
                return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
            }
            float Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
            Quat QMul(Quat a, Quat b)
            {
                return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
            }
            Quat QNormalize(Quat q)
            {
                const float n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
                if (!(n > 1e-8f) || !std::isfinite(n))
                    return {1, 0, 0, 0};
                return {q.w / n, q.x / n, q.y / n, q.z / n};
            }
            Vec3 Rotate(Quat q, Vec3 v)
            {
                const Quat r = QMul(QMul(q, {0, v.x, v.y, v.z}), {q.w, -q.x, -q.y, -q.z});
                return {r.x, r.y, r.z};
            }
            bool Finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

            // Legacy Pseudo_Rand reads a 256-entry table of values in [-1, 1]
            // clustered around zero; the mean of two uniforms has that shape.
            struct GibRandom
            {
                uint32_t state = 1;
                float Uniform()
                {
                    state = state * 1664525u + 1013904223u;
                    return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
                }
                float Legacy() { return (Uniform() * 2.0f - 1.0f + Uniform() * 2.0f - 1.0f) * 0.5f; }
            };

            // ---- Death capture -----------------------------------------------
            struct BoneSample
            {
                char name[64];
                Vec3 position;
                Quat orientation;
                Vec3 bindInversePosition;
                Quat bindInverseOrientation;
                bool valid;
            };
            struct DeathCapture
            {
                bool active = false;
                bool fracture = false; // a non-person one-piece model
                bool withhold = false; // the unit's own ODF throws the pieces: draw none
                void* entity = nullptr;
                void* chunkEffect = nullptr;
                uint32_t chunkCountBefore = 0;
                char meshName[260] = {};
                char group[128] = {};
                Vec3 nodePosition = {};
                Quat nodeOrientation = {1, 0, 0, 0};
                Vec3 nodeScale = {1, 1, 1};
                Vec3 velocity = {};
                uint16_t boneCount = 0;
                BoneSample bones[kMaxCapturedBones] = {};
                SkinnedGibModelInfo model;
            };
            DeathCapture g_Capture;
            // FracturePerPart's own capture: a part cut inside a partial walk
            // never touches the full-fragment capture.
            DeathCapture g_PartCapture;

            // FracturePerPart: pieces one craft may throw across one death
            // walk (and any part shed within the window after it). Parts past
            // the budget keep their stock chunk, so a many-part craft cannot
            // flood the pool or stack up first-time cuts in one frame.
            struct PerPartKillBudget
            {
                const void* gameObject = nullptr;
                DWORD lastTick = 0;
                size_t pieces = 0;
            };
            PerPartKillBudget g_PerPartBudget;
            constexpr DWORD kPerPartBudgetWindowMs = 1500;

            size_t PerPartKillCap()
            {
                return std::max<size_t>(g_Config.maxGibs / 4, 8);
            }

            size_t& PerPartPiecesSpent(const void* gameObject)
            {
                const DWORD now = GetTickCount();
                if (g_PerPartBudget.gameObject != gameObject || now - g_PerPartBudget.lastTick > kPerPartBudgetWindowMs)
                    g_PerPartBudget = {gameObject, now, 0};
                g_PerPartBudget.lastTick = now;
                return g_PerPartBudget.pieces;
            }

            struct OgreDeathApi
            {
                FnOgreEntityGetSkeleton getSkeleton = nullptr;
                FnOgreEntityU16Query getNumBones = nullptr;
                FnOgreSkeletonGetBoneByIndex getBone = nullptr;
                const std::string*(__thiscall* getNodeName)(void*) = nullptr;
                const OgreVector3*(__thiscall* derivedPosition)(void*) = nullptr;
                const OgreQuaternion*(__thiscall* derivedOrientation)(void*) = nullptr;
                const OgreVector3*(__thiscall* derivedScale)(void*) = nullptr;
                const OgreVector3*(__thiscall* bindInversePosition)(void*) = nullptr;
                const OgreQuaternion*(__thiscall* bindInverseOrientation)(void*) = nullptr;
                void*(__thiscall* parentSceneNode)(void*) = nullptr;
                FnOgreSetVisible setVisible = nullptr;
                bool usable = false;
            };
            const OgreDeathApi& GetDeathApi()
            {
                static OgreDeathApi api;
                static bool resolved = false;
                if (resolved)
                    return api;
                resolved = true;
                api.getSkeleton = ResolveOgreProc<FnOgreEntityGetSkeleton>(
                    "?getSkeleton@Entity@Ogre@@QBEPAVSkeletonInstance@2@XZ");
                api.getNumBones = ResolveOgreProc<FnOgreEntityU16Query>("?getNumBones@Skeleton@Ogre@@UBEGXZ");
                api.getBone = ResolveOgreProc<FnOgreSkeletonGetBoneByIndex>("?getBone@Skeleton@Ogre@@UBEPAVBone@2@G@Z");
                api.getNodeName = ResolveOgreProc<decltype(api.getNodeName)>(
                    "?getName@Node@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                api.derivedPosition = ResolveOgreProc<decltype(api.derivedPosition)>(
                    "?_getDerivedPosition@Node@Ogre@@UBEABVVector3@2@XZ");
                api.derivedOrientation = ResolveOgreProc<decltype(api.derivedOrientation)>(
                    "?_getDerivedOrientation@Node@Ogre@@UBEABVQuaternion@2@XZ");
                api.derivedScale = ResolveOgreProc<decltype(api.derivedScale)>(
                    "?_getDerivedScale@Node@Ogre@@UBEABVVector3@2@XZ");
                api.bindInversePosition = ResolveOgreProc<decltype(api.bindInversePosition)>(
                    "?_getBindingPoseInversePosition@Bone@Ogre@@QBEABVVector3@2@XZ");
                api.bindInverseOrientation = ResolveOgreProc<decltype(api.bindInverseOrientation)>(
                    "?_getBindingPoseInverseOrientation@Bone@Ogre@@QBEABVQuaternion@2@XZ");
                api.parentSceneNode = ResolveOgreProc<decltype(api.parentSceneNode)>(
                    "?getParentSceneNode@MovableObject@Ogre@@UBEPAVSceneNode@2@XZ");
                api.setVisible = ResolveOgreProc<FnOgreSetVisible>("?setVisible@MovableObject@Ogre@@UAEX_N@Z");
                api.usable = api.getSkeleton && api.getNumBones && api.getBone && api.getNodeName &&
                             api.derivedPosition && api.derivedOrientation && api.bindInversePosition &&
                             api.bindInverseOrientation && api.setVisible;
                return api;
            }

            bool ReadPointerSafe(const void* base, size_t offset, void*& out)
            {
                out = nullptr;
                if (!base)
                    return false;
                __try
                {
                    out = *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(base) + offset);
                    return out != nullptr;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out = nullptr;
                    return false;
                }
            }

            bool ReadVelocitySafe(const float* velocity, Vec3& out)
            {
                out = {};
                if (!velocity)
                    return false;
                __try
                {
                    out = {velocity[0], velocity[1], velocity[2]};
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out = {};
                    return false;
                }
                if (!Finite(out) || Length(out) > 500.0f)
                {
                    out = {};
                    return false;
                }
                return true;
            }

            // Every raw Ogre read for the pose in one SEH frame, POD only. The
            // entity is never touched again after the fragment hook returns.
            bool CaptureNodeSafe(const OgreDeathApi& api, void* node, DeathCapture& capture)
            {
                __try
                {
                    const OgreVector3* position = api.derivedPosition(node);
                    const OgreQuaternion* orientation = api.derivedOrientation(node);
                    if (!position || !orientation)
                        return false;
                    capture.nodePosition = {position->x, position->y, position->z};
                    capture.nodeOrientation = QNormalize({orientation->w, orientation->x, orientation->y, orientation->z});
                    capture.nodeScale = {1, 1, 1};
                    if (api.derivedScale)
                    {
                        const OgreVector3* scale = api.derivedScale(node);
                        if (scale)
                            capture.nodeScale = {scale->x, scale->y, scale->z};
                    }
                    return Finite(capture.nodePosition) && Finite(capture.nodeScale);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool CaptureBoneSafe(const OgreDeathApi& api, void* skeleton, uint16_t index, BoneSample& out)
            {
                out.valid = false;
                out.name[0] = '\0';
                __try
                {
                    void* const bone = api.getBone(skeleton, index);
                    if (!bone)
                        return false;
                    const std::string* name = api.getNodeName(bone);
                    if (name)
                    {
                        const size_t length = name->size();
                        if (length < sizeof(out.name))
                        {
                            std::memcpy(out.name, name->c_str(), length);
                            out.name[length] = '\0';
                        }
                    }
                    const OgreVector3* position = api.derivedPosition(bone);
                    const OgreQuaternion* orientation = api.derivedOrientation(bone);
                    const OgreVector3* bindPosition = api.bindInversePosition(bone);
                    const OgreQuaternion* bindOrientation = api.bindInverseOrientation(bone);
                    if (!position || !orientation || !bindPosition || !bindOrientation)
                        return false;
                    out.position = {position->x, position->y, position->z};
                    out.orientation = {orientation->w, orientation->x, orientation->y, orientation->z};
                    out.bindInversePosition = {bindPosition->x, bindPosition->y, bindPosition->z};
                    out.bindInverseOrientation = {bindOrientation->w, bindOrientation->x, bindOrientation->y,
                                                  bindOrientation->z};
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                out.orientation = QNormalize(out.orientation);
                out.bindInverseOrientation = QNormalize(out.bindInverseOrientation);
                out.valid = Finite(out.position) && Finite(out.bindInversePosition);
                return out.valid;
            }

            bool CaptureSkeletonSafe(const OgreDeathApi& api, void* entity, void*& outSkeleton, uint16_t& outCount)
            {
                outSkeleton = nullptr;
                outCount = 0;
                __try
                {
                    outSkeleton = api.getSkeleton(entity);
                    if (!outSkeleton)
                        return false;
                    outCount = api.getNumBones(outSkeleton);
                    return outCount > 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    outSkeleton = nullptr;
                    outCount = 0;
                    return false;
                }
            }

            void* ParentSceneNodeSafe(const OgreDeathApi& api, void* entity)
            {
                if (!api.parentSceneNode)
                    return nullptr;
                __try
                {
                    return api.parentSceneNode(entity);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            void HideEntitySafe(const OgreDeathApi& api, void* entity)
            {
                // Captured before the stock fragment call, which may have
                // destroyed it: never write through one Ogre no longer owns.
                void* const sceneManager = GetOgreSceneManagerRuntime();
                if (!sceneManager || !OgreEntityLiveness::IsOgreEntityObject(entity) ||
                    !OgreEntityLiveness::EntityProvenLive(sceneManager, entity))
                    return;
                __try
                {
                    api.setVisible(entity, false);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // ---- Suppressed legacy chunks -------------------------------------
            struct SuppressedChunk
            {
                const uint8_t* object;
                const void* geom;
            };
            std::vector<SuppressedChunk> g_Suppressed;
            // ODF name -> its death explosion throws authored pieces.
            std::map<std::string, bool> g_OwnPieces;
            // Game objects whose death already threw stock partial chunks
            // (PartialFragmentObject: wings, body). Their FullFragment cut
            // leaves out the geos those chunks carry, or is skipped when
            // their names are unknown. Bounded; the oldest entry goes first.
            // Keyed by object and tree and expired after a few seconds, so a
            // craft removed without a FullFragment cannot hand its record to a
            // new craft that reuses the same addresses.
            constexpr size_t kMaxPartialFragmented = 64;
            constexpr DWORD kPartialFragmentedTtlMs = 15000;
            struct PartialFragmentedEntry
            {
                void* gameObject;
                void* obj76;
                DWORD tick;
                std::vector<std::string> shedGeoms; // geo names of the stock chunks thrown
                bool shedUnknown;                   // some walk threw chunks it could not name
            };
            std::vector<PartialFragmentedEntry> g_PartialFragmented;

            void ExpirePartialFragmented(DWORD now)
            {
                g_PartialFragmented.erase(
                    std::remove_if(g_PartialFragmented.begin(), g_PartialFragmented.end(),
                        [now](const PartialFragmentedEntry& e) { return now - e.tick > kPartialFragmentedTtlMs; }),
                    g_PartialFragmented.end());
            }

            // Consumes every record for this object; true only for a fresh
            // record of the same tree, whose shed geo names land in shedGeoms.
            bool TakePartialFragmented(void* gameObject, void* obj76, std::vector<std::string>& shedGeoms)
            {
                shedGeoms.clear();
                ExpirePartialFragmented(GetTickCount());
                bool matched = false;
                for (auto it = g_PartialFragmented.begin(); it != g_PartialFragmented.end();)
                {
                    if (it->gameObject == gameObject)
                    {
                        if (it->obj76 == obj76)
                        {
                            matched = true;
                            if (!it->shedUnknown)
                                shedGeoms = std::move(it->shedGeoms);
                        }
                        it = g_PartialFragmented.erase(it);
                    }
                    else
                        ++it;
                }
                return matched;
            }

            // Non-consuming look at the record for this object: the geo names
            // earlier walks of the same tree already threw. False when a
            // walk threw chunks it could not name.
            bool PeekPartialFragmented(void* gameObject, void* obj76, std::vector<std::string>& shedGeoms)
            {
                shedGeoms.clear();
                ExpirePartialFragmented(GetTickCount());
                for (const auto& entry : g_PartialFragmented)
                {
                    if (entry.gameObject != gameObject || entry.obj76 != obj76)
                        continue;
                    if (entry.shedUnknown)
                        return false;
                    for (const auto& name : entry.shedGeoms)
                        if (std::find(shedGeoms.begin(), shedGeoms.end(), name) == shedGeoms.end())
                            shedGeoms.push_back(name);
                }
                return true;
            }

            // ---- Gib pool -------------------------------------------------------
            struct GibSlot
            {
                void* sceneManager = nullptr;
                void* node = nullptr;
                void* entity = nullptr;
                std::string mesh;
                bool active = false;
                bool settled = false;
                bool sinking = false;
                bool impacted = false;
                bool hasGround = true;
                bool metal = false; // fracture piece: metal ground response
                bool dusted = false; // sink dust burst already thrown
                float dustClock = 0.0f; // seconds towards the next trickle puff
                float bloodClock = 0.0f; // seconds towards the next airborne blood trail drop
                float skidClock = 0.0f;  // seconds towards the next ground blood smear while sliding
                float bleedClock = 0.0f; // seconds towards the next settled arterial bleed-out pulse
                uint8_t bloodTrailCount = 0; // throttles mist wisps along fast arcs
                // Main-camera frustum test, refreshed every tick. Unknown (no
                // camera, test failed) counts as in view: the old behaviour.
                bool inView = true;
                bool seen = false; // in view at least once since spawn
                // Hidden by SkinnedGibsDrawDistance; only that cull sets it.
                bool distanceCulled = false;
                Vec3 position = {};
                Vec3 velocity = {};
                Vec3 omega = {};
                Quat orientation = {1, 0, 0, 0};
                Vec3 scale = {1, 1, 1};
                float radius = 0.0f;
                float age = 0.0f;
                float settledAge = 0.0f;
                float sinkElapsed = 0.0f;
                float sinkStartY = 0.0f;
                float sinkDistance = 0.0f;
                uint64_t serial = 0;
            };
            std::vector<GibSlot> g_Slots;
            // Meshes Ogre refused to instantiate this mission: not retried per
            // death, so a broken payload cannot leak a node every time.
            std::vector<std::string> g_FailedMeshes;
            uint64_t g_SpawnSerial = 0;
            size_t g_ActiveCount = 0;
            bool g_ResourcePrimeAttempted = false;

            void ForgetSlot(GibSlot& slot)
            {
                if (slot.active && g_ActiveCount)
                    --g_ActiveCount;
                slot = GibSlot{};
            }

            void ReleaseSlot(GibSlot& slot)
            {
                // Hidden, not destroyed: the entity is reused by the next gib
                // of the same mesh, or replaced between frames when recycled.
                if (slot.active && g_ActiveCount)
                    --g_ActiveCount;
                slot.active = false;
                slot.distanceCulled = false;
                HideShimOwnedObject(slot.node, slot.entity);
            }

            // The scene a slot was built in is the only one it may touch.
            bool SceneMatches(const GibSlot& slot, void* sceneManager)
            {
                return slot.sceneManager && slot.sceneManager == sceneManager;
            }

            // ---- Sink and crumble ---------------------------------------------
            // Why gibs leave, counted for the TraceSkinnedGibs summary.
            enum GibExit : int
            {
                kExitSunk,          // finished its in-view sink
                kExitHiddenSinking, // left the view mid-sink
                kExitHiddenLinger,  // linger over while off screen
                kExitNeverSeen,     // settled without ever being on screen
                kExitPressure,      // released off screen by pool pressure
                kExitLifetime,      // hard lifetime cap
                kExitAirborne,      // never landed
                kExitInvalid,       // position went non-finite
                kExitCount
            };
            constexpr const char* kExitNames[kExitCount] = {"sunk",     "hidden-sinking", "hidden-linger", "never-seen",
                                                            "pressure", "lifetime",       "airborne",      "invalid"};
            uint32_t g_ExitCounts[kExitCount] = {};
            uint32_t g_SinkStarts = 0;
            uint32_t g_DustEmitted = 0;
            GibExit g_LastExit = kExitLifetime;

            float SinkSeconds(const GibSlot& slot)
            {
                return slot.metal ? kMetalTuning.sinkSeconds : kTuning.sinkSeconds;
            }

            void StartSinking(GibSlot& slot)
            {
                if (slot.sinking)
                    return;
                const float scale = std::max({std::fabs(slot.scale.x), std::fabs(slot.scale.y), std::fabs(slot.scale.z)});
                slot.sinking = true;
                ++g_SinkStarts;
                slot.sinkElapsed = 0.0f;
                slot.sinkStartY = slot.position.y;
                slot.sinkDistance = std::max(kTuning.sinkDepth, slot.radius * scale * kTuning.sinkDepthRadii);
            }

            // 1 until the crumble starts, then down to crumbleMinScale at the
            // end of the sink (smoothstep).
            float CrumbleFactor(const GibSlot& slot)
            {
                if (!slot.sinking)
                    return 1.0f;
                const float seconds = SinkSeconds(slot);
                const float start = seconds * (1.0f - kTuning.crumbleFraction);
                const float t = std::clamp((slot.sinkElapsed - start) / (seconds - start), 0.0f, 1.0f);
                const float s = t * t * (3.0f - 2.0f * t);
                return 1.0f - s * (1.0f - kTuning.crumbleMinScale);
            }

            // Past three quarters of SkinnedGibsMax, clear one resting gib per
            // tick: the oldest off-screen one is released outright (nobody
            // sees it go); only when every resting gib is in view does the
            // oldest start its sink early. A full pool then rarely has to pop
            // a piece that is sitting in plain view.
            void SinkOldestWhenNearlyFull(void* sceneManager)
            {
                const size_t soft = std::max<size_t>(g_Config.maxGibs, 1) * 3 / 4;
                size_t standing = 0;
                GibSlot* oldestResting = nullptr;
                GibSlot* oldestHidden = nullptr;
                for (GibSlot& slot : g_Slots)
                {
                    // A slot from a torn-down scene is forgotten by the tick
                    // loop; never release or move it from here.
                    if (!slot.active || slot.sinking || !SceneMatches(slot, sceneManager))
                        continue;
                    ++standing;
                    if (!slot.settled)
                        continue;
                    if (!oldestResting || slot.serial < oldestResting->serial)
                        oldestResting = &slot;
                    if (!slot.inView && (!oldestHidden || slot.serial < oldestHidden->serial))
                        oldestHidden = &slot;
                }
                if (standing <= soft)
                    return;
                if (oldestHidden)
                {
                    ReleaseSlot(*oldestHidden);
                    ++g_ExitCounts[kExitPressure];
                }
                else if (oldestResting)
                    StartSinking(*oldestResting);
            }

            // ---- Sink dust state ------------------------------------------------
            // One shim-owned Ogre BillboardSet in the scene it was made in,
            // and the puffs it draws (render space, like the pool).
            struct DustPuff
            {
                Vec3 position = {};
                Vec3 drift = {};
                float rise = 0.0f;
                float age = 0.0f;
                float life = 1.0f;
                float size = 1.0f;
                float shade = 1.0f;
            };
            struct DustState
            {
                void* sceneManager = nullptr;
                void* set = nullptr;
                bool disabled = false; // something did not resolve or faulted: off for the process
                bool drawn = false;    // the set still holds billboards from the last push
                size_t count = 0;
                uint32_t seed = 0x2545F491u;
                DustPuff puffs[kMetalTuning.dustMaxPuffs];
            };
            DustState g_Dust;

            // Drops the set without touching it: its scene is gone or going.
            void ForgetDust()
            {
                g_Dust.sceneManager = nullptr;
                g_Dust.set = nullptr;
                g_Dust.drawn = false;
                g_Dust.count = 0;
            }

            void ForgetGore(); // defined with the gore subsystem below

            void ForgetAll(const wchar_t* reason)
            {
                ForgetDust();
                ForgetGore();
                size_t forgotten = 0;
                for (GibSlot& slot : g_Slots)
                    if (slot.node || slot.entity)
                        ++forgotten;
                g_Slots.clear();
                g_ActiveCount = 0;
                g_Suppressed.clear();
                g_OwnPieces.clear();
                g_PartialFragmented.clear();
                g_Capture.active = false;
                if (forgotten)
                {
                    LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] forgot %zu gib object(s) (%ls)\n", forgotten,
                                       reason ? reason : L"unspecified");
                }
            }

            // ---- Terrain ------------------------------------------------------
            using FnTerrainHeightAt = double(__cdecl*)(double x, double z);
            FnTerrainHeightAt ResolveTerrainHeight()
            {
                static FnTerrainHeightAt fn = nullptr;
                static bool attempted = false;
                if (!attempted)
                {
                    attempted = true;
                    fn = reinterpret_cast<FnTerrainHeightAt>(
                        static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Terrain::HeightAt")));
                    if (!fn)
                    {
                        LogChunkDiagnostic("skinnedgibs",
                            L"[SKINNEDGIBS] Terrain::HeightAt unresolved; gibs fall without ground contact\n");
                    }
                }
                return fn;
            }

            // Gibs live in Ogre render space (their start pose is read from the
            // scene node), but Terrain::HeightAt takes sim coordinates. Redux
            // draws around a per-map origin with Z mirrored: render = (x - ox,
            // y - oy, -z - oz). Sampling the raw render x/z read the wrong
            // place (often off the map), so gibs were snapped to an unrelated
            // ground height and ended up buried or floating out of view.
            bool TerrainHeightSafe(FnTerrainHeightAt fn, float x, float z, float& out)
            {
                const uintptr_t originAddr = WorldRenderOriginAddr();
                if (!fn || !originAddr)
                    return false;
                double height = 0.0;
                float origin[3] = {};
                __try
                {
                    const float* renderOrigin = reinterpret_cast<const float*>(originAddr);
                    origin[0] = renderOrigin[0];
                    origin[1] = renderOrigin[1];
                    origin[2] = renderOrigin[2];
                    height = fn(static_cast<double>(x) + origin[0], -(static_cast<double>(z) + origin[2]));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                if (!std::isfinite(height) || std::abs(height) > 1.0e6 || !std::isfinite(origin[1]))
                    return false;
                out = static_cast<float>(height - origin[1]);
                return true;
            }

            // ---- Sink dust ----------------------------------------------------
            // A fracture piece that starts to sink in view kicks up soft dust
            // puffs (kMetalTuning.dust*): billboards in one shim-owned Ogre
            // BillboardSet with the generated openshim_fracture_dust material.
            // Purely cosmetic and local: no engine call, no shared random
            // stream (stock ChunkEffect::CreateChunklet advances the engine's
            // Pseudo_Rand counter, so chunklets are not used here). Every tick
            // the set is cleared and refilled from g_Dust.puffs: clear() and
            // createBillboard() move billboards between the set's own pool
            // lists, so nothing is allocated. The shipped OgreMain exports no
            // Billboard::setPosition, hence the refill.
            using FnOgreBillboardSetVoid = void(__thiscall*)(void*);
            using FnOgreBillboardSetBool = void(__thiscall*)(void*, bool);
            using FnOgreBillboardSetDimensions = void(__thiscall*)(void*, float, float);
            struct DustOgreApi
            {
                FnOgreGetRootSceneNode getRootSceneNode = nullptr;
                FnOgreCreateBillboardSet createSet = nullptr;
                FnOgreAttachObject attachObject = nullptr;
                FnOgreSetBillboardsInWorldSpace setWorldSpace = nullptr;
                FnOgreSetDefaultDimensions setDefaultDimensions = nullptr;
                FnOgreSetBillboardMaterialName setMaterialName = nullptr;
                FnOgreBillboardSetBool setAutoextend = nullptr;
                FnOgreBillboardSetBool setCastShadows = nullptr;
                FnOgreCreateBillboard createBillboard = nullptr;
                FnOgreBillboardSetDimensions setDimensions = nullptr;
                FnOgreBillboardSetVoid clear = nullptr;
                FnOgreBillboardSetVoid updateBounds = nullptr;
                FnOgreDestroyBillboardSet destroySet = nullptr;
                void* (*getMaterialManager)() = nullptr;
                bool(__thiscall* resourceExists)(void*, const std::string&) = nullptr;
                bool ok = false;
            };

            const DustOgreApi& ResolveDustOgreApi()
            {
                static DustOgreApi api;
                static bool attempted = false;
                if (attempted)
                    return api;
                attempted = true;
                api.getRootSceneNode =
                    ResolveOgreProc<FnOgreGetRootSceneNode>("?getRootSceneNode@SceneManager@Ogre@@UAEPAVSceneNode@2@XZ");
                api.createSet = ResolveOgreProc<FnOgreCreateBillboardSet>(
                    "?createBillboardSet@SceneManager@Ogre@@UAEPAVBillboardSet@2@I@Z");
                api.attachObject =
                    ResolveOgreProc<FnOgreAttachObject>("?attachObject@SceneNode@Ogre@@UAEXPAVMovableObject@2@@Z");
                api.setWorldSpace = ResolveOgreProc<FnOgreSetBillboardsInWorldSpace>(
                    "?setBillboardsInWorldSpace@BillboardSet@Ogre@@UAEX_N@Z");
                api.setDefaultDimensions =
                    ResolveOgreProc<FnOgreSetDefaultDimensions>("?setDefaultDimensions@BillboardSet@Ogre@@UAEXMM@Z");
                api.setMaterialName = ResolveOgreProc<FnOgreSetBillboardMaterialName>(
                    "?setMaterialName@BillboardSet@Ogre@@UAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
                api.setAutoextend = ResolveOgreProc<FnOgreBillboardSetBool>("?setAutoextend@BillboardSet@Ogre@@UAEX_N@Z");
                api.setCastShadows = ResolveOgreProc<FnOgreBillboardSetBool>("?setCastShadows@MovableObject@Ogre@@QAEX_N@Z");
                api.createBillboard = ResolveOgreProc<FnOgreCreateBillboard>(
                    "?createBillboard@BillboardSet@Ogre@@QAEPAVBillboard@2@MMMABVColourValue@2@@Z");
                api.setDimensions = ResolveOgreProc<FnOgreBillboardSetDimensions>("?setDimensions@Billboard@Ogre@@QAEXMM@Z");
                api.clear = ResolveOgreProc<FnOgreBillboardSetVoid>("?clear@BillboardSet@Ogre@@UAEXXZ");
                api.updateBounds = ResolveOgreProc<FnOgreBillboardSetVoid>("?_updateBounds@BillboardSet@Ogre@@UAEXXZ");
                api.destroySet = ResolveOgreProc<FnOgreDestroyBillboardSet>(
                    "?destroyBillboardSet@SceneManager@Ogre@@UAEXPAVBillboardSet@2@@Z");
                api.getMaterialManager =
                    ResolveOgreProc<void* (*)()>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
                api.resourceExists = ResolveOgreProc<bool(__thiscall*)(void*, const std::string&)>(
                    "?resourceExists@ResourceManager@Ogre@@UAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                api.ok = api.getRootSceneNode && api.createSet && api.attachObject && api.setWorldSpace &&
                         api.setDefaultDimensions && api.setMaterialName && api.setAutoextend && api.setCastShadows &&
                         api.createBillboard && api.setDimensions && api.clear && api.updateBounds && api.destroySet &&
                         api.getMaterialManager && api.resourceExists;
                return api;
            }

            void DisableDust(const wchar_t* why)
            {
                g_Dust.disabled = true;
                ForgetDust();
                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] sink dust off: %ls\n", why);
            }

            // Ogre throws C++ exceptions (a missing material, for one): caught
            // here so the SEH callers below keep only hardware faults. The
            // lambda is its own function, so those __try frames stay free of
            // objects that need unwinding (C2712).
            template <typename Call>
            bool DustCatchThrow(Call&& call)
            {
                try
                {
                    call();
                    return true;
                }
                catch (...)
                {
                    return false;
                }
            }

            constexpr unsigned long kDustCppExceptionCode = 0xE06D7363UL;
            int DustSehFilter(unsigned long code)
            {
                return code == kDustCppExceptionCode ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
            }

            // setMaterialName falls back to BaseWhite (white squares) when the
            // material is missing, so its presence is checked first.
            bool DustMaterialExistsSeh(const DustOgreApi& api, const std::string* material)
            {
                bool exists = false;
                __try
                {
                    return DustCatchThrow([&] {
                        void* const manager = api.getMaterialManager();
                        exists = manager && api.resourceExists(manager, *material);
                    }) && exists;
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool CreateDustSetSeh(const DustOgreApi& api, void* sceneManager, const std::string* material,
                                  const std::string* group, void*& outSet)
            {
                outSet = nullptr;
                __try
                {
                    return DustCatchThrow([&] {
                        void* const root = api.getRootSceneNode(sceneManager);
                        if (!root)
                            return;
                        void* const set = api.createSet(sceneManager, static_cast<uint32_t>(kMetalTuning.dustMaxPuffs));
                        if (!set)
                            return;
                        // Owned by the scene from here: destroyAllMovableObjects frees it.
                        outSet = set;
                        api.setWorldSpace(set, true);
                        api.setAutoextend(set, false);
                        api.setCastShadows(set, false);
                        // _updateBounds pads by the default size: the largest puff.
                        const float largest = kMetalTuning.dustSizeMax * kMetalTuning.dustGrow * 1.2f;
                        api.setDefaultDimensions(set, largest, largest);
                        api.setMaterialName(set, *material, *group);
                        api.attachObject(root, set);
                    }) && outSet;
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool EnsureDustSet(void* sceneManager)
            {
                if (g_Dust.set && g_Dust.sceneManager == sceneManager)
                    return true;
                const DustOgreApi& api = ResolveDustOgreApi();
                if (!api.ok)
                {
                    DisableDust(L"Ogre billboard calls do not resolve");
                    return false;
                }
                // The material is generated into the chunk payload group.
                if (!EnsureSkinnedGibResourceLocations())
                {
                    DisableDust(L"chunk payload resource group unavailable");
                    return false;
                }
                const std::string material = NativeChunks::kFractureDustMaterialName;
                const std::string group = kChunkPayloadResourceRootName;
                if (!DustMaterialExistsSeh(api, &material))
                {
                    DisableDust(L"openshim_fracture_dust material not loaded");
                    return false;
                }
                void* set = nullptr;
                const bool ok = CreateDustSetSeh(api, sceneManager, &material, &group, set);
                if (!ok)
                {
                    // A half-built set stays with its scene (freed at teardown); never touched again.
                    DisableDust(L"BillboardSet setup failed (is openshim_fracture_dust.material loaded?)");
                    return false;
                }
                g_Dust.sceneManager = sceneManager;
                g_Dust.set = set;
                g_Dust.drawn = false;
                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] sink dust on: set=0x%08X material=%hs\n",
                                   static_cast<uint32_t>(reinterpret_cast<uintptr_t>(set)), material.c_str());
                return true;
            }

            float DustRandom()
            {
                g_Dust.seed = g_Dust.seed * 1664525u + 1013904223u;
                return static_cast<float>(g_Dust.seed >> 8) * (1.0f / 16777216.0f);
            }

            // Ages and moves the live puffs; the expired leave (order is not kept).
            void AdvanceDust(float dt)
            {
                for (size_t i = 0; i < g_Dust.count;)
                {
                    DustPuff& puff = g_Dust.puffs[i];
                    puff.age += dt;
                    if (puff.age >= puff.life)
                    {
                        puff = g_Dust.puffs[--g_Dust.count];
                        continue;
                    }
                    const float ease = 1.0f - puff.age / puff.life; // drift eases off
                    puff.position = Add(puff.position, Scale(puff.drift, dt * ease));
                    puff.position.y += puff.rise * dt;
                    ++i;
                }
            }

            void EmitDust(const GibSlot& slot, int puffs, FnTerrainHeightAt terrain)
            {
                if (g_Dust.disabled || puffs <= 0)
                    return;
                const MetalTuning& t = kMetalTuning;
                const float scale = std::max({std::fabs(slot.scale.x), std::fabs(slot.scale.y), std::fabs(slot.scale.z)});
                const float radius = std::max(slot.radius * scale, 0.1f);
                const float start = std::clamp(radius * t.dustSizeRadii, t.dustSizeMin, t.dustSizeMax);
                for (int i = 0; i < puffs; ++i)
                {
                    DustPuff* puff = nullptr;
                    if (g_Dust.count < t.dustMaxPuffs)
                        puff = &g_Dust.puffs[g_Dust.count++];
                    else
                    {
                        // Full: reuse the one furthest through its life.
                        puff = &g_Dust.puffs[0];
                        for (size_t k = 1; k < g_Dust.count; ++k)
                            if (g_Dust.puffs[k].age / g_Dust.puffs[k].life > puff->age / puff->life)
                                puff = &g_Dust.puffs[k];
                    }
                    const float angle = DustRandom() * 6.2831853f;
                    const float c = std::cos(angle), s = std::sin(angle);
                    const float reach = std::sqrt(DustRandom()) * radius * 0.8f;
                    const float x = slot.position.x + c * reach;
                    const float z = slot.position.z + s * reach;
                    float ground = slot.position.y;
                    TerrainHeightSafe(terrain, x, z, ground);
                    puff->size = start * (0.8f + 0.4f * DustRandom());
                    // Centre above the ground so the soft disc does not cut into it.
                    puff->position = {x, ground + puff->size * 0.35f, z};
                    const float spread = t.dustSpread * (0.5f + 0.5f * DustRandom());
                    puff->drift = {c * spread, 0.0f, s * spread};
                    puff->rise = t.dustRiseMin + (t.dustRiseMax - t.dustRiseMin) * DustRandom();
                    puff->life = t.dustLifeMin + (t.dustLifeMax - t.dustLifeMin) * DustRandom();
                    puff->age = 0.0f;
                    puff->shade = 0.85f + 0.15f * DustRandom();
                    ++g_DustEmitted;
                }
            }

            // Burst when the sink starts, then a trickle over its first part.
            void DustForSinkingPiece(GibSlot& slot, float dt, FnTerrainHeightAt terrain)
            {
                const MetalTuning& t = kMetalTuning;
                if (!slot.dusted)
                {
                    slot.dusted = true;
                    slot.dustClock = 0.0f;
                    const float scale = std::max({std::fabs(slot.scale.x), std::fabs(slot.scale.y), std::fabs(slot.scale.z)});
                    const int burst = std::clamp(static_cast<int>(t.dustBurst + slot.radius * scale), 1, t.dustBurstMax);
                    EmitDust(slot, burst, terrain);
                    return;
                }
                if (slot.sinkElapsed > t.dustTrickleFor)
                    return;
                slot.dustClock += dt;
                if (slot.dustClock >= t.dustTrickleEvery)
                {
                    slot.dustClock -= t.dustTrickleEvery;
                    EmitDust(slot, 1, terrain);
                }
            }

            bool PushDustSeh(const DustOgreApi& api, void* set)
            {
                __try
                {
                    return DustCatchThrow([&] {
                        const MetalTuning& t = kMetalTuning;
                        api.clear(set);
                        for (size_t i = 0; i < g_Dust.count; ++i)
                        {
                            const DustPuff& puff = g_Dust.puffs[i];
                            const float life = std::clamp(puff.age / puff.life, 0.0f, 1.0f);
                            const float fadeIn = std::min(life / t.dustFadeIn, 1.0f);
                            const float fadeOut = (1.0f - life) * (1.0f - life);
                            const float grow = 1.0f - (1.0f - life) * (1.0f - life); // fast early, then slow
                            const float size = puff.size * (1.0f + (t.dustGrow - 1.0f) * grow);
                            // Grey only (R = G = B): DX11's Effect program reads
                            // the packed colour .bgra; the tone is the material's.
                            const OgreColourValue colour = {puff.shade, puff.shade, puff.shade,
                                                            t.dustAlpha * fadeIn * fadeOut};
                            void* const billboard =
                                api.createBillboard(set, puff.position.x, puff.position.y, puff.position.z, colour);
                            if (billboard)
                                api.setDimensions(billboard, size, size);
                        }
                        api.updateBounds(set);
                    });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            // Mirrors g_Dust.puffs into the set, once per tick, after the pool walk.
            void PushDust(void* sceneManager)
            {
                if (g_Dust.disabled || !sceneManager)
                    return;
                // Another scene: the old set went with it; never touch it.
                if (g_Dust.set && g_Dust.sceneManager != sceneManager)
                    ForgetDust();
                if (!g_Dust.count && !g_Dust.drawn)
                    return;
                if (!EnsureDustSet(sceneManager))
                    return;
                if (!PushDustSeh(ResolveDustOgreApi(), g_Dust.set))
                {
                    DisableDust(L"BillboardSet update faulted");
                    return;
                }
                g_Dust.drawn = g_Dust.count != 0;
            }

            bool ClearDustSetSeh(const DustOgreApi& api, void* set)
            {
                __try
                {
                    return DustCatchThrow([&] {
                        api.clear(set);
                        api.updateBounds(set);
                    });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool DestroyDustSetSeh(const DustOgreApi& api, void* sceneManager, void* set)
            {
                __try
                {
                    return DustCatchThrow([&] { api.destroySet(sceneManager, set); });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            Vec3 GroundNormal(FnTerrainHeightAt fn, float x, float z)
            {
                constexpr float kStep = 0.25f;
                float hx0 = 0, hx1 = 0, hz0 = 0, hz1 = 0;
                if (!TerrainHeightSafe(fn, x - kStep, z, hx0) || !TerrainHeightSafe(fn, x + kStep, z, hx1) ||
                    !TerrainHeightSafe(fn, x, z - kStep, hz0) || !TerrainHeightSafe(fn, x, z + kStep, hz1))
                {
                    return {0, 1, 0};
                }
                Vec3 n = {hx0 - hx1, 2.0f * kStep, hz0 - hz1};
                const float length = Length(n);
                return length > 1e-6f ? Scale(n, 1.0f / length) : Vec3{0, 1, 0};
            }

            // ---- Rated-M Person Gore (micro-giblets, blood trails, splats & pools) ----
            // Purely cosmetic and local: zero engine calls, zero shared RNG
            // mutations. Batched into four single-draw Ogre objects:
            //   1. mistSet      (BillboardSet, openshim_gib_blood_mist)
            //   2. dropSet      (BillboardSet, openshim_gib_blood_drop)
            //   3. gibletsObj   (dynamic ManualObject, openshim_gib_flesh + _bone)
            //   4. poolsObj     (dynamic ManualObject, openshim_gib_blood_pool)
            struct GoreTuning
            {
                size_t maxMist = 96;
                size_t maxDrops = 256;
                size_t maxGiblets = 192;
                size_t maxPools = 128;

                float trailInterval = 0.022f;      // airborne limb blood trail cadence (s)
                float gibletTrailInterval = 0.065f; // airborne micro-giblet blood trail cadence (s)
                float skidInterval = 0.085f;       // sliding limb ground smear cadence (s)
                float bleedDuration = 2.2f;        // arterial bleed-out window after a large limb settles (s)
                float bleedInterval = 0.11f;       // pulsing droplet cadence during bleed-out (s)
                float poolGrowMin = 2.6f;          // resting pool ooze duration (s)
                float poolGrowMax = 4.2f;
                float poolCoagulateSeconds = 6.5f; // fresh arterial -> dark coagulated maroon (s)
                float poolFadeSeconds = 3.0f;
            };
            constexpr GoreTuning kGoreTuning = {};

            struct BloodMistPuff
            {
                Vec3 position = {};
                Vec3 velocity = {};
                float age = 0.0f;
                float life = 0.8f;
                float startSize = 0.4f;
                float endSize = 1.6f;
                float alpha = 0.72f;
                float shade = 1.0f;
            };

            struct BloodDrop
            {
                Vec3 position = {};
                Vec3 velocity = {};
                float age = 0.0f;
                float life = 2.0f;
                float size = 0.10f;
                float shade = 1.0f;
                bool splatOnHit = true;
            };

            struct MicroGiblet
            {
                Vec3 position = {};
                Vec3 velocity = {};
                Vec3 omega = {};
                Quat orientation = {1, 0, 0, 0};
                float radius = 0.07f;
                float age = 0.0f;
                float settledAge = 0.0f;
                float sinkElapsed = 0.0f;
                float sinkStartY = 0.0f;
                float trailClock = 0.0f;
                uint8_t shape = 0; // 0=meat lump, 1=viscera lobe, 2=muscle shred, 3=knobby bone
                uint8_t materialKind = 0; // 0=flesh, 1=clot/viscera, 2=bone
                bool impacted = false;
                bool settled = false;
                bool sinking = false;
                bool hasGround = true;
            };

            struct BloodPoolDecal
            {
                float x = 0.0f;
                float z = 0.0f;
                float angle = 0.0f;
                float stretch = 1.0f; // >1.0 stretches forward along angle for velocity streaks/smears
                float startRadius = 0.2f;
                float targetRadius = 0.8f;
                float currentRadius = 0.2f;
                float lastSampledRadius = -1.0f;
                float growDuration = 0.4f;
                float age = 0.0f;
                float life = 16.0f;
                float alpha = 0.88f;
                float shade = 0.9f;
                float layerBias = 0.028f;
                uint8_t quadrant = 0; // 0..1 impact splatters, 2..3 spreading pools
                float groundY[9] = {}; // [0]=center, [1..8]=ring
                bool valid = false;
            };

            using FnOgreDestroyManualObject = void(__thiscall*)(void*, void*);
            using FnOgreManualColour4 = void(__thiscall*)(void*, float, float, float, float);
            using FnOgreGetAmbientLight = const OgreColourValue*(__thiscall*)(void*);
            struct GoreOgreApi
            {
                FnOgreCreateManualObject createManualObject = nullptr;
                FnOgreDestroyManualObject destroyManualObject = nullptr;
                FnOgreManualObjectSetDynamic setDynamic = nullptr;
                FnOgreManualObjectEstimateCount estimateVertices = nullptr;
                FnOgreManualObjectEstimateCount estimateIndices = nullptr;
                FnOgreManualObjectBegin begin = nullptr;
                FnOgreManualObjectBeginUpdate beginUpdate = nullptr;
                FnOgreManualObjectVertex3 position = nullptr;
                FnOgreManualObjectVertex3 normal = nullptr;
                FnOgreManualObjectTexture2 textureCoord = nullptr;
                FnOgreManualColour4 colour = nullptr;
                FnOgreManualObjectIndex index = nullptr;
                FnOgreManualObjectEnd end = nullptr;
                FnOgreSetVisible setVisible = nullptr;
                FnOgreGetAmbientLight getAmbientLight = nullptr;
                bool ok = false;
            };

            const GoreOgreApi& ResolveGoreOgreApi()
            {
                static GoreOgreApi api;
                static bool attempted = false;
                if (attempted)
                    return api;
                attempted = true;
                api.createManualObject = ResolveOgreProc<FnOgreCreateManualObject>(
                    "?createManualObject@SceneManager@Ogre@@UAEPAVManualObject@2@XZ");
                api.destroyManualObject = ResolveOgreProc<FnOgreDestroyManualObject>(
                    "?destroyManualObject@SceneManager@Ogre@@UAEXPAVManualObject@2@@Z");
                api.setDynamic = ResolveOgreProc<FnOgreManualObjectSetDynamic>(
                    "?setDynamic@ManualObject@Ogre@@UAEX_N@Z");
                api.estimateVertices = ResolveOgreProc<FnOgreManualObjectEstimateCount>(
                    "?estimateVertexCount@ManualObject@Ogre@@UAEXI@Z");
                api.estimateIndices = ResolveOgreProc<FnOgreManualObjectEstimateCount>(
                    "?estimateIndexCount@ManualObject@Ogre@@UAEXI@Z");
                api.begin = ResolveOgreProc<FnOgreManualObjectBegin>(
                    "?begin@ManualObject@Ogre@@UAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@"
                    "W4OperationType@RenderOperation@2@0@Z");
                api.beginUpdate = ResolveOgreProc<FnOgreManualObjectBeginUpdate>(
                    "?beginUpdate@ManualObject@Ogre@@UAEXI@Z");
                api.position = ResolveOgreProc<FnOgreManualObjectVertex3>(
                    "?position@ManualObject@Ogre@@UAEXMMM@Z");
                api.normal = ResolveOgreProc<FnOgreManualObjectVertex3>(
                    "?normal@ManualObject@Ogre@@UAEXMMM@Z");
                api.textureCoord = ResolveOgreProc<FnOgreManualObjectTexture2>(
                    "?textureCoord@ManualObject@Ogre@@UAEXMM@Z");
                api.colour = ResolveOgreProc<FnOgreManualColour4>(
                    "?colour@ManualObject@Ogre@@UAEXMMMM@Z");
                api.index = ResolveOgreProc<FnOgreManualObjectIndex>(
                    "?index@ManualObject@Ogre@@UAEXI@Z");
                api.end = ResolveOgreProc<FnOgreManualObjectEnd>(
                    "?end@ManualObject@Ogre@@UAEPAVManualObjectSection@12@XZ");
                api.setVisible = ResolveOgreProc<FnOgreSetVisible>(
                    "?setVisible@MovableObject@Ogre@@UAEX_N@Z");
                api.getAmbientLight = ResolveOgreProc<FnOgreGetAmbientLight>(
                    "?getAmbientLight@SceneManager@Ogre@@QBEABVColourValue@2@XZ");
                api.ok = api.createManualObject && api.destroyManualObject && api.setDynamic &&
                         api.estimateVertices && api.estimateIndices && api.begin && api.beginUpdate &&
                         api.position && api.normal && api.textureCoord && api.colour && api.index &&
                         api.end && api.setVisible;
                return api;
            }

            struct GoreState
            {
                void* sceneManager = nullptr;
                void* mistSet = nullptr;
                void* dropSet = nullptr;
                void* gibletsObj = nullptr;
                void* poolsObj = nullptr;
                bool mistDisabled = false;
                bool dropDisabled = false;
                bool gibletsDisabled = false;
                bool poolsDisabled = false;
                bool mistDrawn = false;
                bool dropDrawn = false;
                bool gibletsBuilt = false;
                bool gibletsVisible = false;
                bool gibletsDirty = false;
                bool poolsBuilt = false;
                bool poolsVisible = false;
                bool poolsDirty = false;
                float poolsRefreshClock = 0.0f;
                bool lastCullActive = false;
                float lastCullCamX = 0.0f, lastCullCamY = 0.0f, lastCullCamZ = 0.0f;
                float lastCullMaxDistSq = 0.0f;
                float lastAmbientScale = 1.0f;
                uint32_t seed = 0x7A3B9C1Du;
                uint32_t poolSerial = 0;

                size_t mistCount = 0;
                size_t dropCount = 0;
                size_t gibletCount = 0;
                size_t poolCount = 0;
                BloodMistPuff mist[kGoreTuning.maxMist];
                BloodDrop drops[kGoreTuning.maxDrops];
                MicroGiblet giblets[kGoreTuning.maxGiblets];
                BloodPoolDecal pools[kGoreTuning.maxPools];
            };
            GoreState g_Gore;

            float GoreRandom()
            {
                g_Gore.seed = g_Gore.seed * 1664525u + 1013904223u;
                return static_cast<float>(g_Gore.seed >> 8) * (1.0f / 16777216.0f);
            }

            float GoreRange(float lo, float hi)
            {
                return lo + (hi - lo) * GoreRandom();
            }

            void ForgetGore()
            {
                g_Gore.sceneManager = nullptr;
                g_Gore.mistSet = nullptr;
                g_Gore.dropSet = nullptr;
                g_Gore.gibletsObj = nullptr;
                g_Gore.poolsObj = nullptr;
                g_Gore.mistDrawn = false;
                g_Gore.dropDrawn = false;
                g_Gore.gibletsBuilt = false;
                g_Gore.gibletsVisible = false;
                g_Gore.gibletsDirty = false;
                g_Gore.poolsBuilt = false;
                g_Gore.poolsVisible = false;
                g_Gore.poolsDirty = false;
                g_Gore.poolsRefreshClock = 0.0f;
                g_Gore.lastCullActive = false;
                g_Gore.mistCount = 0;
                g_Gore.dropCount = 0;
                g_Gore.gibletCount = 0;
                g_Gore.poolCount = 0;
            }

            bool HasLiveGore()
            {
                return g_Gore.mistCount || g_Gore.dropCount || g_Gore.gibletCount || g_Gore.poolCount ||
                       g_Gore.mistDrawn || g_Gore.dropDrawn || g_Gore.gibletsVisible || g_Gore.poolsVisible;
            }

            bool CreateGoreBillboardSetSeh(const DustOgreApi& api, void* sceneManager, const std::string* material,
                                           const std::string* group, uint32_t poolSize, float defaultDim,
                                           void*& outSet)
            {
                outSet = nullptr;
                __try
                {
                    return DustCatchThrow([&] {
                        void* const root = api.getRootSceneNode(sceneManager);
                        if (!root)
                            return;
                        void* const set = api.createSet(sceneManager, poolSize);
                        if (!set)
                            return;
                        outSet = set;
                        api.setWorldSpace(set, true);
                        api.setAutoextend(set, false);
                        api.setCastShadows(set, false);
                        api.setDefaultDimensions(set, defaultDim, defaultDim);
                        api.setMaterialName(set, *material, *group);
                        api.attachObject(root, set);
                    }) && outSet;
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool CreateGoreManualObjectSeh(const DustOgreApi& dustApi, const GoreOgreApi& goreApi, void* sceneManager,
                                           uint32_t estVerts, uint32_t estIndices, void*& outObj)
            {
                outObj = nullptr;
                __try
                {
                    return DustCatchThrow([&] {
                        void* const root = dustApi.getRootSceneNode(sceneManager);
                        if (!root)
                            return;
                        void* const obj = goreApi.createManualObject(sceneManager);
                        if (!obj)
                            return;
                        outObj = obj;
                        goreApi.setDynamic(obj, true);
                        goreApi.estimateVertices(obj, estVerts);
                        goreApi.estimateIndices(obj, estIndices);
                        dustApi.setCastShadows(obj, false);
                        goreApi.setVisible(obj, false);
                        dustApi.attachObject(root, obj);
                    }) && outObj;
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool DestroyGoreManualObjectSeh(const GoreOgreApi& api, void* sceneManager, void* obj)
            {
                __try
                {
                    return DustCatchThrow([&] { api.destroyManualObject(sceneManager, obj); });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool SetGoreVisibleSeh(const GoreOgreApi& api, void* obj, bool visible)
            {
                __try
                {
                    return DustCatchThrow([&] { api.setVisible(obj, visible); });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            void EmitBloodMist(const Vec3& pos, const Vec3& vel, float startSize, float endSize, float life,
                               float alpha)
            {
                if (!g_Config.goreEnabled || g_Gore.mistDisabled)
                    return;
                BloodMistPuff* p = nullptr;
                if (g_Gore.mistCount < kGoreTuning.maxMist)
                    p = &g_Gore.mist[g_Gore.mistCount++];
                else
                {
                    p = &g_Gore.mist[0];
                    for (size_t i = 1; i < g_Gore.mistCount; ++i)
                        if (g_Gore.mist[i].age / g_Gore.mist[i].life > p->age / p->life)
                            p = &g_Gore.mist[i];
                }
                p->position = pos;
                p->velocity = vel;
                p->age = 0.0f;
                p->life = std::max(life, 0.15f);
                p->startSize = startSize;
                p->endSize = endSize;
                p->alpha = alpha;
                p->shade = GoreRange(0.80f, 1.0f);
            }

            void EmitBloodDrop(const Vec3& pos, const Vec3& vel, float size, bool splatOnHit)
            {
                if (!g_Config.goreEnabled || g_Gore.dropDisabled)
                    return;
                BloodDrop* d = nullptr;
                if (g_Gore.dropCount < kGoreTuning.maxDrops)
                    d = &g_Gore.drops[g_Gore.dropCount++];
                else
                {
                    d = &g_Gore.drops[0];
                    for (size_t i = 1; i < g_Gore.dropCount; ++i)
                        if (g_Gore.drops[i].age > d->age)
                            d = &g_Gore.drops[i];
                }
                d->position = pos;
                d->velocity = vel;
                d->age = 0.0f;
                d->life = GoreRange(1.2f, 2.4f);
                d->size = size;
                d->shade = GoreRange(0.75f, 1.0f);
                d->splatOnHit = splatOnHit;
            }

            void SamplePoolHeights(BloodPoolDecal& pool, FnTerrainHeightAt terrain)
            {
                float centerY = 0.0f;
                if (!TerrainHeightSafe(terrain, pool.x, pool.z, centerY))
                {
                    pool.valid = false;
                    return;
                }
                pool.groundY[0] = centerY + pool.layerBias;
                constexpr float kTwoPi = 6.2831853f;
                const float ca = std::cos(pool.angle), sa = std::sin(pool.angle);
                const float rx = pool.currentRadius * pool.stretch;
                const float rz = pool.currentRadius;
                for (int k = 0; k < 8; ++k)
                {
                    const float localTheta = k * (kTwoPi / 8.0f);
                    const float lx = std::cos(localTheta) * rx;
                    const float lz = std::sin(localTheta) * rz;
                    const float px = pool.x + lx * ca - lz * sa;
                    const float pz = pool.z + lx * sa + lz * ca;
                    float hy = centerY;
                    TerrainHeightSafe(terrain, px, pz, hy);
                    pool.groundY[k + 1] = hy + pool.layerBias;
                }
                pool.lastSampledRadius = pool.currentRadius;
                pool.valid = true;
            }

            void EmitBloodPool(float x, float z, float startRadius, float targetRadius, float growDuration,
                               bool isPool, float alpha, FnTerrainHeightAt terrain,
                               float dirVx = 0.0f, float dirVz = 0.0f, float maxStretch = 1.0f)
            {
                if (!g_Config.goreEnabled || g_Gore.poolsDisabled || !terrain)
                    return;
                float probeY = 0.0f;
                if (!TerrainHeightSafe(terrain, x, z, probeY))
                    return;

                BloodPoolDecal* slot = nullptr;
                if (g_Gore.poolCount < kGoreTuning.maxPools)
                    slot = &g_Gore.pools[g_Gore.poolCount++];
                else
                {
                    slot = &g_Gore.pools[0];
                    for (size_t i = 1; i < g_Gore.poolCount; ++i)
                        if (g_Gore.pools[i].age / g_Gore.pools[i].life > slot->age / slot->life)
                            slot = &g_Gore.pools[i];
                }
                const uint32_t serial = ++g_Gore.poolSerial;
                slot->x = x;
                slot->z = z;
                const float hSpeed = std::sqrt(dirVx * dirVx + dirVz * dirVz);
                if (!isPool && maxStretch > 1.0f && hSpeed > 1.2f)
                {
                    slot->angle = std::atan2(dirVz, dirVx);
                    slot->stretch = std::clamp(1.0f + (hSpeed - 1.2f) * 0.14f, 1.0f, maxStretch);
                }
                else
                {
                    slot->angle = GoreRange(0.0f, 6.2831853f);
                    slot->stretch = 1.0f;
                }
                slot->startRadius = startRadius;
                slot->targetRadius = std::max(targetRadius, startRadius);
                slot->currentRadius = startRadius;
                slot->lastSampledRadius = -1.0f;
                slot->growDuration = std::max(growDuration, 0.05f);
                slot->age = 0.0f;
                slot->life = std::clamp(g_Config.linger * 2.5f, 10.0f, 45.0f) * GoreRange(0.85f, 1.15f);
                slot->alpha = alpha;
                slot->shade = GoreRange(0.76f, 1.0f);
                // Tiny per-slot vertical stagger prevents coplanar overlapping pools from Z-fighting.
                slot->layerBias = 0.025f + 0.0008f * static_cast<float>(serial & 15u);
                slot->quadrant = isPool ? static_cast<uint8_t>(2u + (serial & 1u)) : static_cast<uint8_t>(serial & 1u);
                SamplePoolHeights(*slot, terrain);
                if (!slot->valid && g_Gore.poolCount > 0 && slot == &g_Gore.pools[g_Gore.poolCount - 1])
                    --g_Gore.poolCount;
                else if (slot->valid)
                    g_Gore.poolsDirty = true;
            }

            void EmitMicroGiblet(const Vec3& pos, const Vec3& vel, float radius, uint8_t materialKind)
            {
                if (!g_Config.goreEnabled || g_Gore.gibletsDisabled)
                    return;
                MicroGiblet* g = nullptr;
                if (g_Gore.gibletCount < kGoreTuning.maxGiblets)
                    g = &g_Gore.giblets[g_Gore.gibletCount++];
                else
                {
                    // Recycle oldest settled/sinking micro-giblet first.
                    g = &g_Gore.giblets[0];
                    for (size_t i = 1; i < g_Gore.gibletCount; ++i)
                    {
                        const MicroGiblet& cand = g_Gore.giblets[i];
                        if ((cand.sinking && !g->sinking) || (cand.settled && !g->settled) || cand.age > g->age)
                            g = &g_Gore.giblets[i];
                    }
                }
                g->position = pos;
                g->velocity = vel;
                g->omega = {GoreRange(-14.0f, 14.0f), GoreRange(-14.0f, 14.0f), GoreRange(-14.0f, 14.0f)};
                g->orientation = QNormalize({GoreRange(-1.0f, 1.0f), GoreRange(-1.0f, 1.0f), GoreRange(-1.0f, 1.0f),
                                             GoreRange(-1.0f, 1.0f)});
                g->radius = radius;
                g->age = 0.0f;
                g->settledAge = 0.0f;
                g->sinkElapsed = 0.0f;
                g->sinkStartY = 0.0f;
                g->trailClock = GoreRange(0.0f, kGoreTuning.gibletTrailInterval);
                g->materialKind = materialKind;
                g->shape = (materialKind == 2u) ? 3u : static_cast<uint8_t>(g_Gore.seed % 3u);
                g->impacted = false;
                g->settled = false;
                g->sinking = false;
                g->hasGround = true;
                g_Gore.gibletsDirty = true;
            }

            void EmitPersonDeathGore(const Vec3& origin, const Vec3& bodyVelocity, FnTerrainHeightAt terrain)
            {
                if (!g_Config.goreEnabled)
                    return;
                const float force = std::max(g_Config.force, 0.25f);
                const Vec3 torso = {origin.x, origin.y + 0.95f, origin.z};

                // 1. Large ragged ground splatter directly beneath the pilot.
                EmitBloodPool(origin.x, origin.z, 0.70f, GoreRange(1.45f, 2.25f), 0.35f, false, 0.96f, terrain);
                // Secondary offset splatters for a wider, brutal blast footprint.
                for (int s = 0; s < 2; ++s)
                {
                    EmitBloodPool(origin.x + GoreRange(-0.95f, 0.95f), origin.z + GoreRange(-0.95f, 0.95f), 0.35f,
                                  GoreRange(0.75f, 1.35f), 0.45f, false, 0.88f, terrain);
                }

                // 2. Arterial mist burst from torso/head ("pink mist" cloud).
                const int mistCount = 14;
                for (int i = 0; i < mistCount; ++i)
                {
                    const float a = GoreRange(0.0f, 6.2831853f);
                    const float spd = GoreRange(1.4f, 5.2f) * force;
                    const Vec3 pos = {torso.x + GoreRange(-0.32f, 0.32f), torso.y + GoreRange(-0.35f, 0.60f),
                                      torso.z + GoreRange(-0.32f, 0.32f)};
                    const Vec3 vel = Add(bodyVelocity, {std::cos(a) * spd, GoreRange(0.8f, 3.6f) * force,
                                                        std::sin(a) * spd});
                    EmitBloodMist(pos, vel, GoreRange(0.55f, 0.95f), GoreRange(1.85f, 2.95f), GoreRange(0.75f, 1.55f),
                                  GoreRange(0.76f, 0.94f));
                }

                // 3. High-velocity radial arterial droplet shower.
                const int dropCount = 40;
                for (int i = 0; i < dropCount; ++i)
                {
                    const float a = GoreRange(0.0f, 6.2831853f);
                    const float spd = GoreRange(2.5f, 12.5f) * force;
                    const Vec3 pos = {torso.x + GoreRange(-0.28f, 0.28f), torso.y + GoreRange(-0.35f, 0.60f),
                                      torso.z + GoreRange(-0.28f, 0.28f)};
                    const Vec3 vel = Add(bodyVelocity, {std::cos(a) * spd, GoreRange(2.0f, 9.0f) * force,
                                                        std::sin(a) * spd});
                    EmitBloodDrop(pos, vel, GoreRange(0.11f, 0.24f), (i % 3) == 0);
                }

                // 4. 3D Micro-giblets: smooth organic meat chunks, dark clotted viscera, and bone fragments.
                const int gibletCount = 28;
                for (int i = 0; i < gibletCount; ++i)
                {
                    const uint8_t matKind = (i % 7 == 0) ? 2u : ((i % 2 == 0) ? 0u : 1u);
                    const float a = GoreRange(0.0f, 6.2831853f);
                    const float spd = GoreRange(2.8f, 11.0f) * force;
                    const Vec3 pos = {torso.x + GoreRange(-0.32f, 0.32f), torso.y + GoreRange(-0.45f, 0.65f),
                                      torso.z + GoreRange(-0.32f, 0.32f)};
                    const Vec3 vel = Add(bodyVelocity, {std::cos(a) * spd, GoreRange(2.5f, 9.5f) * force,
                                                        std::sin(a) * spd});
                    const float radius = (matKind == 2u) ? GoreRange(0.045f, 0.085f) : GoreRange(0.055f, 0.115f);
                    EmitMicroGiblet(pos, vel, radius, matKind);
                }
            }

            void OnGibFirstImpact(const Vec3& position, const Vec3& impactVelocity, float radius, bool metal,
                                  FnTerrainHeightAt terrain)
            {
                if (metal || !g_Config.goreEnabled)
                    return;
                const float r = std::clamp(radius, 0.14f, 0.70f);
                // Directional impact splatter stretched along the limb's horizontal velocity.
                EmitBloodPool(position.x, position.z, r * 0.90f + 0.12f, r * GoreRange(2.2f, 3.2f) + 0.30f, 0.28f,
                              false, 0.92f, terrain, impactVelocity.x, impactVelocity.z, 2.35f);
                // Small burst of arterial mist puffs.
                for (int i = 0; i < 3; ++i)
                {
                    const float a = GoreRange(0.0f, 6.2831853f);
                    const float spd = GoreRange(0.6f, 2.2f);
                    EmitBloodMist({position.x, position.y + 0.10f, position.z},
                                  {std::cos(a) * spd, GoreRange(0.7f, 2.0f), std::sin(a) * spd},
                                  GoreRange(0.28f, 0.48f), GoreRange(0.95f, 1.55f), GoreRange(0.45f, 0.85f), 0.78f);
                }
                // Splash droplets bouncing outward from impact.
                for (int i = 0; i < 6; ++i)
                {
                    const float a = GoreRange(0.0f, 6.2831853f);
                    const float spd = GoreRange(1.4f, 4.8f);
                    EmitBloodDrop({position.x, position.y + 0.08f, position.z},
                                  {std::cos(a) * spd, GoreRange(1.8f, 5.0f), std::sin(a) * spd},
                                  GoreRange(0.08f, 0.16f), (i % 2) == 0);
                }
            }

            void OnGibSettled(const Vec3& position, float radius, bool metal, FnTerrainHeightAt terrain)
            {
                if (metal || !g_Config.goreEnabled)
                    return;
                const float r = std::clamp(radius, 0.16f, 0.70f);
                // Slowly oozing blood pool spreading underneath the resting limb.
                EmitBloodPool(position.x, position.z, r * 0.80f + 0.14f, r * GoreRange(2.6f, 3.8f) + 0.45f,
                              GoreRange(kGoreTuning.poolGrowMin, kGoreTuning.poolGrowMax), true, 0.94f, terrain);
            }

            void TrailBloodFromGib(GibSlot& slot, float dt, FnTerrainHeightAt terrain)
            {
                if (slot.metal || slot.sinking || !g_Config.goreEnabled)
                    return;
                // Settled large limbs: brief pulsing arterial bleed-out while the pool spreads.
                if (slot.settled)
                {
                    if (slot.radius < 0.14f || slot.settledAge >= kGoreTuning.bleedDuration)
                        return;
                    slot.bleedClock += dt;
                    if (slot.bleedClock >= kGoreTuning.bleedInterval)
                    {
                        slot.bleedClock -= kGoreTuning.bleedInterval;
                        if (std::sin(slot.settledAge * 11.0f) > 0.25f)
                        {
                            const float a = GoreRange(0.0f, 6.2831853f);
                            const float spd = GoreRange(0.35f, 1.35f);
                            const Vec3 pos = {slot.position.x + std::cos(a) * slot.radius * 0.35f,
                                              slot.position.y + 0.06f,
                                              slot.position.z + std::sin(a) * slot.radius * 0.35f};
                            EmitBloodDrop(pos, {std::cos(a) * spd, GoreRange(0.7f, 1.8f), std::sin(a) * spd},
                                          GoreRange(0.055f, 0.105f), false);
                        }
                    }
                    return;
                }
                // Sliding limbs after first impact: drop directional skid smears on the ground.
                if (slot.impacted && terrain)
                {
                    const float hSpeed = std::sqrt(slot.velocity.x * slot.velocity.x + slot.velocity.z * slot.velocity.z);
                    if (hSpeed > 0.8f)
                    {
                        slot.skidClock += dt;
                        if (slot.skidClock >= kGoreTuning.skidInterval)
                        {
                            slot.skidClock -= kGoreTuning.skidInterval;
                            float ground = 0.0f;
                            if (TerrainHeightSafe(terrain, slot.position.x, slot.position.z, ground) &&
                                slot.position.y - ground < slot.radius * 0.85f + 0.12f)
                            {
                                const float r = std::clamp(slot.radius, 0.12f, 0.55f);
                                EmitBloodPool(slot.position.x, slot.position.z, r * 0.55f, r * 1.15f + 0.12f, 0.15f,
                                              false, 0.82f, terrain, slot.velocity.x, slot.velocity.z, 2.2f);
                            }
                        }
                    }
                }
                slot.bloodClock += dt;
                while (slot.bloodClock >= kGoreTuning.trailInterval)
                {
                    slot.bloodClock -= kGoreTuning.trailInterval;
                    const Vec3 dropVel = {slot.velocity.x * 0.55f + GoreRange(-1.2f, 1.2f),
                                          slot.velocity.y * 0.50f + GoreRange(-0.8f, 0.9f),
                                          slot.velocity.z * 0.55f + GoreRange(-1.2f, 1.2f)};
                    const bool makeSplat = (slot.bloodTrailCount % 2) == 0;
                    EmitBloodDrop(slot.position, dropVel, GoreRange(0.10f, 0.20f), makeSplat);
                    // Fast-moving limbs also shed crimson mist wisps along their arc.
                    if ((slot.bloodTrailCount % 2) == 0 && Length(slot.velocity) > 3.0f)
                    {
                        EmitBloodMist(slot.position, Scale(slot.velocity, 0.16f), 0.24f, GoreRange(0.68f, 1.15f),
                                      GoreRange(0.40f, 0.72f), 0.62f);
                    }
                    ++slot.bloodTrailCount;
                }
            }

            void AdvanceGore(float dt, FnTerrainHeightAt terrain)
            {
                // 1. Blood mist puffs: expand, slow via air drag, sag slightly.
                for (size_t i = 0; i < g_Gore.mistCount;)
                {
                    BloodMistPuff& p = g_Gore.mist[i];
                    p.age += dt;
                    if (p.age >= p.life)
                    {
                        p = g_Gore.mist[--g_Gore.mistCount];
                        continue;
                    }
                    const float drag = std::max(0.0f, 1.0f - 2.6f * dt);
                    p.velocity = Scale(p.velocity, drag);
                    p.velocity.y -= 1.4f * dt;
                    p.position = Add(p.position, Scale(p.velocity, dt));
                    ++i;
                }

                // 2. Ballistic blood droplets: fly under gravity, splatter on terrain contact.
                for (size_t i = 0; i < g_Gore.dropCount;)
                {
                    BloodDrop& d = g_Gore.drops[i];
                    d.age += dt;
                    if (d.age >= d.life)
                    {
                        d = g_Gore.drops[--g_Gore.dropCount];
                        continue;
                    }
                    d.velocity.y -= kTuning.gravity * dt;
                    d.position = Add(d.position, Scale(d.velocity, dt));
                    float ground = 0.0f;
                    if (terrain && TerrainHeightSafe(terrain, d.position.x, d.position.z, ground) &&
                        d.position.y <= ground + 0.03f)
                    {
                        if (d.splatOnHit)
                        {
                            EmitBloodPool(d.position.x, d.position.z, 0.12f, GoreRange(0.24f, 0.44f), 0.16f, false,
                                          0.84f, terrain, d.velocity.x, d.velocity.z, 2.0f);
                        }
                        d = g_Gore.drops[--g_Gore.dropCount];
                        continue;
                    }
                    ++i;
                }

                // 3. 3D Micro-giblets: tumble, bounce, leave splats & trail drops, linger, sink.
                const float linger = std::max(g_Config.linger, 1.5f);
                for (size_t i = 0; i < g_Gore.gibletCount;)
                {
                    MicroGiblet& g = g_Gore.giblets[i];
                    g.age += dt;
                    if (g.sinking)
                    {
                        g_Gore.gibletsDirty = true;
                        g.sinkElapsed += dt;
                        const float t = std::min(g.sinkElapsed / 1.5f, 1.0f);
                        g.position.y = g.sinkStartY - std::max(g.radius * 2.5f, 0.2f) * t * t;
                        if (g.sinkElapsed >= 1.5f)
                        {
                            g = g_Gore.giblets[--g_Gore.gibletCount];
                            continue;
                        }
                        ++i;
                        continue;
                    }
                    if (g.settled)
                    {
                        g.settledAge += dt;
                        if (g.settledAge >= linger || g.age >= kTuning.maxLifetime)
                        {
                            g.sinking = true;
                            g.sinkElapsed = 0.0f;
                            g.sinkStartY = g.position.y;
                            g_Gore.gibletsDirty = true;
                        }
                        ++i;
                        continue;
                    }
                    if (g.age >= kTuning.maxLifetime)
                    {
                        g = g_Gore.giblets[--g_Gore.gibletCount];
                        g_Gore.gibletsDirty = true;
                        continue;
                    }
                    g_Gore.gibletsDirty = true;
                    g.velocity.y -= kTuning.gravity * dt;
                    g.position = Add(g.position, Scale(g.velocity, dt));
                    const Quat spin = {0, g.omega.x, g.omega.y, g.omega.z};
                    const Quat delta = QMul(spin, g.orientation);
                    g.orientation = QNormalize({g.orientation.w + 0.5f * dt * delta.w,
                                                g.orientation.x + 0.5f * dt * delta.x,
                                                g.orientation.y + 0.5f * dt * delta.y,
                                                g.orientation.z + 0.5f * dt * delta.z});

                    // Occasional blood trail drop from flying meat/viscera micro-giblets.
                    if (g.materialKind != 2u)
                    {
                        g.trailClock += dt;
                        if (g.trailClock >= kGoreTuning.gibletTrailInterval)
                        {
                            g.trailClock -= kGoreTuning.gibletTrailInterval;
                            EmitBloodDrop(g.position, Scale(g.velocity, 0.45f), GoreRange(0.045f, 0.085f), false);
                        }
                    }

                    float ground = 0.0f;
                    if (!g.hasGround || !TerrainHeightSafe(terrain, g.position.x, g.position.z, ground))
                    {
                        g.hasGround = false;
                        ++i;
                        continue;
                    }
                    const float lift = g.radius * 0.45f;
                    if (g.position.y - lift < ground)
                    {
                        g.position.y = ground + lift;
                        const Vec3 normal = GroundNormal(terrain, g.position.x, g.position.z);
                        const float normalSpeed = Dot(g.velocity, normal);
                        if (normalSpeed < 0.0f)
                        {
                            const Vec3 normalPart = Scale(normal, normalSpeed);
                            const Vec3 tangentPart = Sub(g.velocity, normalPart);
                            g.velocity = Sub(Scale(tangentPart, 1.0f - kTuning.friction),
                                             Scale(normalPart, kTuning.restitution));
                            g.omega = Scale(g.omega, kTuning.spinDamp);
                            if (!g.impacted)
                            {
                                g.impacted = true;
                                EmitBloodPool(g.position.x, g.position.z, g.radius * 1.1f,
                                              g.radius * GoreRange(2.8f, 4.2f) + 0.14f, 0.25f, false, 0.86f, terrain,
                                              g.velocity.x, g.velocity.z, 2.1f);
                            }
                            if (Length(g.velocity) < kTuning.settleSpeed)
                            {
                                g.settled = true;
                                g.velocity = {};
                                g.omega = {};
                            }
                        }
                    }
                    ++i;
                }

                // 4. Ground blood splats & pools: expand smoothly, conform to terrain, fade out.
                bool anyPoolShading = false;
                for (size_t i = 0; i < g_Gore.poolCount;)
                {
                    BloodPoolDecal& pool = g_Gore.pools[i];
                    pool.age += dt;
                    if (pool.age >= pool.life || !pool.valid)
                    {
                        pool = g_Gore.pools[--g_Gore.poolCount];
                        g_Gore.poolsDirty = true;
                        continue;
                    }
                    if (pool.age <= pool.growDuration + dt)
                    {
                        const float gt = std::clamp(pool.age / pool.growDuration, 0.0f, 1.0f);
                        // Ease-out growth: fast initial splash/spread, slowing as blood thickens.
                        const float eased = 1.0f - (1.0f - gt) * (1.0f - gt);
                        pool.currentRadius = pool.startRadius + (pool.targetRadius - pool.startRadius) * eased;
                        if (std::fabs(pool.currentRadius - pool.lastSampledRadius) > 0.06f)
                            SamplePoolHeights(pool, terrain);
                        g_Gore.poolsDirty = true;
                    }
                    if (pool.age <= kGoreTuning.poolCoagulateSeconds + 0.1f ||
                        (pool.life - pool.age) <= kGoreTuning.poolFadeSeconds + 0.1f)
                    {
                        anyPoolShading = true;
                    }
                    ++i;
                }
                if (anyPoolShading && !g_Gore.poolsDirty)
                {
                    g_Gore.poolsRefreshClock += dt;
                    if (g_Gore.poolsRefreshClock >= 0.10f)
                    {
                        g_Gore.poolsRefreshClock = 0.0f;
                        g_Gore.poolsDirty = true;
                    }
                }
                else if (g_Gore.poolsDirty)
                {
                    g_Gore.poolsRefreshClock = 0.0f;
                }
            }

            float ReadAmbientBrightnessSeh(const GoreOgreApi& api, void* sceneManager)
            {
                if (!api.getAmbientLight || !sceneManager)
                    return 1.0f;
                float lum = 0.65f;
                __try
                {
                    const OgreColourValue* c = api.getAmbientLight(sceneManager);
                    if (c && std::isfinite(c->r) && std::isfinite(c->g) && std::isfinite(c->b))
                        lum = 0.2126f * c->r + 0.7152f * c->g + 0.0722f * c->b;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 1.0f;
                }
                return std::clamp(0.45f + 0.85f * lum, 0.50f, 1.15f);
            }

            struct GoreCullContext
            {
                bool active = false;
                float camX = 0.0f, camY = 0.0f, camZ = 0.0f;
                float maxDistSq = 0.0f; // pre-divided by zoom^2
                float ambientScale = 1.0f;

                bool Outside(float x, float y, float z) const
                {
                    if (!active)
                        return false;
                    const float dx = x - camX, dy = y - camY, dz = z - camZ;
                    return dx * dx + dy * dy + dz * dz > maxDistSq;
                }
            };

            bool PushBloodMistSeh(const DustOgreApi& api, void* set, const GoreCullContext& cull)
            {
                __try
                {
                    return DustCatchThrow([&] {
                        api.clear(set);
                        for (size_t i = 0; i < g_Gore.mistCount; ++i)
                        {
                            const BloodMistPuff& p = g_Gore.mist[i];
                            if (cull.Outside(p.position.x, p.position.y, p.position.z))
                                continue;
                            const float t = std::clamp(p.age / p.life, 0.0f, 1.0f);
                            const float fadeIn = std::min(t / 0.10f, 1.0f);
                            const float fadeOut = (1.0f - t) * (1.0f - t);
                            const float grow = 1.0f - (1.0f - t) * (1.0f - t);
                            const float size = p.startSize + (p.endSize - p.startSize) * grow;
                            const float shade = std::clamp(p.shade * cull.ambientScale, 0.0f, 1.0f);
                            const OgreColourValue colour = {shade, shade, shade, p.alpha * fadeIn * fadeOut};
                            void* const bb = api.createBillboard(set, p.position.x, p.position.y, p.position.z, colour);
                            if (bb)
                                api.setDimensions(bb, size, size);
                        }
                        api.updateBounds(set);
                    });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool PushBloodDropsSeh(const DustOgreApi& api, void* set, const GoreCullContext& cull)
            {
                __try
                {
                    return DustCatchThrow([&] {
                        api.clear(set);
                        for (size_t i = 0; i < g_Gore.dropCount; ++i)
                        {
                            const BloodDrop& d = g_Gore.drops[i];
                            if (cull.Outside(d.position.x, d.position.y, d.position.z))
                                continue;
                            const float t = std::clamp(d.age / d.life, 0.0f, 1.0f);
                            const float alpha = 0.92f * (1.0f - t * t);
                            const float size = d.size * (1.0f - 0.25f * t);
                            const float shade = std::clamp(d.shade * cull.ambientScale, 0.0f, 1.0f);
                            const OgreColourValue colour = {shade, shade, shade, alpha};
                            void* const bb = api.createBillboard(set, d.position.x, d.position.y, d.position.z, colour);
                            if (bb)
                                api.setDimensions(bb, size, size);
                        }
                        api.updateBounds(set);
                    });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            // Four smooth-shaded organic 3D micro-giblet templates (14 indexed
            // vertices, 24 triangles each: 2 latitude rings x 6 longitude segments
            // + 2 poles). Smooth averaged outward normals and 2x-tiled UVs make
            // BZBase's wet specular roll across curved fleshy contours while
            // keeping vertex/index bandwidth minimal.
            struct OrganicGibletMesh
            {
                static constexpr int kRings = 2;
                static constexpr int kSegs = 6;
                static constexpr int kVertCount = 2 + kRings * kSegs;       // 14
                static constexpr int kTriCount = kSegs * 2 + (kRings - 1) * kSegs * 2; // 24
                Vec3 pos[kVertCount];
                Vec3 norm[kVertCount];
                float u[kVertCount];
                float v[kVertCount];
                uint8_t idx[kTriCount * 3];
            };

            const OrganicGibletMesh& GetOrganicGibletMesh(uint8_t shape)
            {
                static OrganicGibletMesh meshes[4];
                static bool built = false;
                if (!built)
                {
                    built = true;
                    constexpr float kPi = 3.14159265f;
                    constexpr float kTwoPi = 6.2831853f;
                    constexpr int R = OrganicGibletMesh::kRings;
                    constexpr int S = OrganicGibletMesh::kSegs;
                    constexpr int V = OrganicGibletMesh::kVertCount;
                    for (int sIdx = 0; sIdx < 4; ++sIdx)
                    {
                        OrganicGibletMesh& m = meshes[sIdx];
                        auto evalPoint = [sIdx](float theta, float phi) -> Vec3 {
                            const float st = std::sin(theta), ct = std::cos(theta);
                            const float cp = std::cos(phi), sp = std::sin(phi);
                            // Unit sphere direction (elongated along X by swapping axes).
                            float x = ct;
                            float y = st * sp;
                            float z = st * cp;
                            if (sIdx == 0)
                            {
                                // 0: gnarly, bulbous meat chunk with irregular organic lobes
                                const float bump = 1.0f + 0.30f * std::sin(phi * 2.0f + theta * 3.0f) +
                                                   0.22f * std::cos(phi * 3.0f - theta * 2.2f);
                                return {x * 1.15f * bump, y * 0.84f * bump, z * 0.92f * bump};
                            }
                            if (sIdx == 1)
                            {
                                // 1: curved kidney/viscera lobe with bumpy surface
                                const float bump = 1.0f + 0.24f * std::sin(phi * 2.0f - theta * 2.5f) +
                                                   0.14f * std::cos(phi * 3.0f + x * 3.0f);
                                const float bend = 0.36f * (1.0f - x * x);
                                return {x * 1.40f * bump, (y * 0.72f + bend) * bump, z * 0.76f * bump};
                            }
                            if (sIdx == 2)
                            {
                                // 2: torn, undulating muscle shred (flattened, wavy)
                                const float wave = 0.26f * std::sin(x * 3.4f + phi);
                                const float bump = 1.0f + 0.25f * std::cos(phi * 3.0f + x * 2.6f);
                                return {x * 1.55f * bump, (y * 0.44f + wave) * bump, z * 0.84f * bump};
                            }
                            // 3: knobby broken bone shaft (slender waist, flared rounded ends)
                            const float flare = 0.28f + 0.30f * (x * x);
                            const float curve = 0.14f * (1.0f - x * x);
                            return {x * 1.80f, y * flare + curve, z * flare * 0.90f};
                        };

                        // Poles + rings (tile UVs 2x so muscle fibres and clots read crisply)
                        m.pos[0] = evalPoint(0.0f, 0.0f);
                        m.u[0] = 1.0f;
                        m.v[0] = 0.0f;
                        m.pos[V - 1] = evalPoint(kPi, 0.0f);
                        m.u[V - 1] = 1.0f;
                        m.v[V - 1] = 2.0f;
                        for (int r = 0; r < R; ++r)
                        {
                            const float theta = kPi * static_cast<float>(r + 1) / static_cast<float>(R + 1);
                            for (int s = 0; s < S; ++s)
                            {
                                const float phi = kTwoPi * static_cast<float>(s) / static_cast<float>(S);
                                const int vi = 1 + r * S + s;
                                m.pos[vi] = evalPoint(theta, phi);
                                m.u[vi] = 2.0f * static_cast<float>(s) / static_cast<float>(S);
                                m.v[vi] = 2.0f * static_cast<float>(r + 1) / static_cast<float>(R + 1);
                            }
                        }

                        // Build triangle indices with outward CCW winding
                        // (dP/dtheta x dP/dphi points inward, so reverse winding to point outward)
                        int ti = 0;
                        auto addTri = [&](int a, int b, int c) {
                            m.idx[ti++] = static_cast<uint8_t>(a);
                            m.idx[ti++] = static_cast<uint8_t>(b);
                            m.idx[ti++] = static_cast<uint8_t>(c);
                        };
                        for (int s = 0; s < S; ++s)
                        {
                            const int sNext = (s + 1) % S;
                            addTri(0, 1 + sNext, 1 + s);
                            addTri(V - 1, 1 + (R - 1) * S + s, 1 + (R - 1) * S + sNext);
                        }
                        for (int r = 0; r < R - 1; ++r)
                        {
                            for (int s = 0; s < S; ++s)
                            {
                                const int sNext = (s + 1) % S;
                                const int a = 1 + r * S + s;
                                const int b = 1 + r * S + sNext;
                                const int c = 1 + (r + 1) * S + s;
                                const int d = 1 + (r + 1) * S + sNext;
                                addTri(a, d, c);
                                addTri(a, b, d);
                            }
                        }

                        // Smooth averaged vertex normals
                        for (int i = 0; i < V; ++i)
                            m.norm[i] = {0, 0, 0};
                        for (int t = 0; t < OrganicGibletMesh::kTriCount; ++t)
                        {
                            const int i0 = m.idx[t * 3 + 0];
                            const int i1 = m.idx[t * 3 + 1];
                            const int i2 = m.idx[t * 3 + 2];
                            const Vec3 fn = Cross(Sub(m.pos[i1], m.pos[i0]), Sub(m.pos[i2], m.pos[i0]));
                            m.norm[i0] = Add(m.norm[i0], fn);
                            m.norm[i1] = Add(m.norm[i1], fn);
                            m.norm[i2] = Add(m.norm[i2], fn);
                        }
                        for (int i = 0; i < V; ++i)
                        {
                            const float len = Length(m.norm[i]);
                            m.norm[i] = len > 1e-6f ? Scale(m.norm[i], 1.0f / len) : Vec3{0, 1, 0};
                        }
                    }
                }
                return meshes[shape & 3u];
            }

            bool PushMicroGibletsSeh(const GoreOgreApi& api, void* obj, bool& built, const std::string* fleshMat,
                                     const std::string* clotMat, const std::string* boneMat, const std::string* group,
                                     const GoreCullContext& cull)
            {
                __try
                {
                    return DustCatchThrow([&] {
                        const Vec3 fallbackPos = g_Gore.gibletCount ? g_Gore.giblets[0].position : Vec3{0, 0, 0};
                        const auto emitSection = [&](uint32_t sectionIdx, const std::string* mat, uint8_t wantKind) {
                            constexpr uint32_t kTriangleList = 4;
                            if (!built)
                                api.begin(obj, *mat, kTriangleList, *group);
                            else
                                api.beginUpdate(obj, sectionIdx);
                            uint32_t baseVert = 0;
                            for (size_t i = 0; i < g_Gore.gibletCount; ++i)
                            {
                                const MicroGiblet& g = g_Gore.giblets[i];
                                if (g.materialKind != wantKind || cull.Outside(g.position.x, g.position.y, g.position.z))
                                    continue;
                                float shrink = 1.0f;
                                if (g.sinking)
                                {
                                    const float t = std::clamp(g.sinkElapsed / 1.5f, 0.0f, 1.0f);
                                    shrink = 1.0f - t * 0.92f;
                                }
                                const float s = g.radius * shrink;
                                const OrganicGibletMesh& mesh = GetOrganicGibletMesh(g.shape);
                                // Convert quaternion to 3x3 rotation matrix once per giblet (~5x faster than per-vertex QMul).
                                const float qw = g.orientation.w, qx = g.orientation.x, qy = g.orientation.y, qz = g.orientation.z;
                                const float xx = qx * qx, yy = qy * qy, zz = qz * qz;
                                const float xy = qx * qy, xz = qx * qz, yz = qy * qz;
                                const float wx = qw * qx, wy = qw * qy, wz = qw * qz;
                                const float m00 = 1.0f - 2.0f * (yy + zz), m01 = 2.0f * (xy - wz), m02 = 2.0f * (xz + wy);
                                const float m10 = 2.0f * (xy + wz), m11 = 1.0f - 2.0f * (xx + zz), m12 = 2.0f * (yz - wx);
                                const float m20 = 2.0f * (xz - wy), m21 = 2.0f * (yz + wx), m22 = 1.0f - 2.0f * (xx + yy);
                                const float px0 = g.position.x, py0 = g.position.y, pz0 = g.position.z;
                                for (int v = 0; v < OrganicGibletMesh::kVertCount; ++v)
                                {
                                    const Vec3& lp = mesh.pos[v];
                                    const Vec3& ln = mesh.norm[v];
                                    const float sx = lp.x * s, sy = lp.y * s, sz = lp.z * s;
                                    api.position(obj, px0 + m00 * sx + m01 * sy + m02 * sz,
                                                 py0 + m10 * sx + m11 * sy + m12 * sz,
                                                 pz0 + m20 * sx + m21 * sy + m22 * sz);
                                    api.normal(obj, m00 * ln.x + m01 * ln.y + m02 * ln.z,
                                               m10 * ln.x + m11 * ln.y + m12 * ln.z,
                                               m20 * ln.x + m21 * ln.y + m22 * ln.z);
                                    api.textureCoord(obj, mesh.u[v], mesh.v[v]);
                                }
                                for (int k = 0; k < OrganicGibletMesh::kTriCount * 3; ++k)
                                    api.index(obj, baseVert + mesh.idx[k]);
                                baseVert += OrganicGibletMesh::kVertCount;
                            }
                            if (baseVert == 0)
                            {
                                // Keep every ManualObject section non-empty for DX11.
                                for (int k = 0; k < 3; ++k)
                                {
                                    api.position(obj, fallbackPos.x, fallbackPos.y, fallbackPos.z);
                                    api.normal(obj, 0.0f, 1.0f, 0.0f);
                                    api.textureCoord(obj, 0.0f, 0.0f);
                                }
                                api.index(obj, 0);
                                api.index(obj, 1);
                                api.index(obj, 2);
                            }
                            api.end(obj);
                        };
                        emitSection(0, fleshMat, 0u);
                        emitSection(1, clotMat, 1u);
                        emitSection(2, boneMat, 2u);
                        built = true;
                        api.setVisible(obj, true);
                    });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            bool PushBloodPoolsSeh(const GoreOgreApi& api, void* obj, bool& built, const std::string* material,
                                   const std::string* group, const GoreCullContext& cull)
            {
                __try
                {
                    return DustCatchThrow([&] {
                        constexpr uint32_t kTriangleList = 4;
                        constexpr float kTwoPi = 6.2831853f;
                        if (!built)
                            api.begin(obj, *material, kTriangleList, *group);
                        else
                            api.beginUpdate(obj, 0);
                        uint32_t baseVertex = 0;
                        for (size_t i = 0; i < g_Gore.poolCount; ++i)
                        {
                            const BloodPoolDecal& pool = g_Gore.pools[i];
                            if (!pool.valid || cull.Outside(pool.x, pool.groundY[0], pool.z))
                                continue;
                            const float remaining = pool.life - pool.age;
                            const float fadeOut = std::clamp(remaining / kGoreTuning.poolFadeSeconds, 0.0f, 1.0f);
                            const float fadeIn = std::clamp(pool.age / 0.08f, 0.0f, 1.0f);
                            const float alpha = pool.alpha * fadeIn * fadeOut;
                            // Coagulation: fresh arterial red darkens smoothly to dried venous maroon.
                            const float coag = std::clamp(pool.age / kGoreTuning.poolCoagulateSeconds, 0.0f, 1.0f);
                            const float dryFactor = 1.0f - 0.45f * (coag * coag * (3.0f - 2.0f * coag));
                            const float shade = std::clamp(pool.shade * dryFactor * cull.ambientScale, 0.0f, 1.0f);
                            const float qx = static_cast<float>(pool.quadrant & 1u) * 0.5f + 0.25f;
                            const float qy = static_cast<float>((pool.quadrant >> 1) & 1u) * 0.5f + 0.25f;
                            const float ca = std::cos(pool.angle), sa = std::sin(pool.angle);
                            const float rx = pool.currentRadius * pool.stretch;
                            const float rz = pool.currentRadius;
                            // Center vertex (index 0)
                            api.position(obj, pool.x, pool.groundY[0], pool.z);
                            api.colour(obj, shade, shade, shade, alpha);
                            api.textureCoord(obj, qx, qy);
                            // 8 terrain-conforming perimeter vertices (stretched along pool.angle)
                            for (int k = 0; k < 8; ++k)
                            {
                                const float localTheta = k * (kTwoPi / 8.0f);
                                const float lx = std::cos(localTheta) * rx;
                                const float lz = std::sin(localTheta) * rz;
                                const float px = pool.x + lx * ca - lz * sa;
                                const float pz = pool.z + lx * sa + lz * ca;
                                api.position(obj, px, pool.groundY[k + 1], pz);
                                api.colour(obj, shade, shade, shade, alpha);
                                api.textureCoord(obj, qx + 0.24f * std::cos(localTheta),
                                                 qy + 0.24f * std::sin(localTheta));
                            }
                            for (int k = 0; k < 8; ++k)
                            {
                                api.index(obj, baseVertex);
                                api.index(obj, baseVertex + 1u + static_cast<uint32_t>(k));
                                api.index(obj, baseVertex + 1u + static_cast<uint32_t>((k + 1) & 7));
                            }
                            baseVertex += 9;
                        }
                        if (baseVertex == 0)
                        {
                            for (int k = 0; k < 3; ++k)
                            {
                                api.position(obj, 0.0f, -99999.0f, 0.0f);
                                api.colour(obj, 0.0f, 0.0f, 0.0f, 0.0f);
                                api.textureCoord(obj, 0.0f, 0.0f);
                            }
                            api.index(obj, 0);
                            api.index(obj, 1);
                            api.index(obj, 2);
                        }
                        api.end(obj);
                        built = true;
                        api.setVisible(obj, baseVertex > 0);
                    });
                }
                __except (DustSehFilter(GetExceptionCode()))
                {
                    return false;
                }
            }

            void PushGore(void* sceneManager, bool cameraKnown, const float* camera, float zoom)
            {
                if (!sceneManager || !g_Config.goreEnabled)
                    return;
                if (g_Gore.sceneManager && g_Gore.sceneManager != sceneManager)
                    ForgetGore();
                if (!HasLiveGore())
                    return;

                const DustOgreApi& dustApi = ResolveDustOgreApi();
                if (!dustApi.ok || !EnsureSkinnedGibResourceLocations())
                    return;
                const GoreOgreApi& goreApi = ResolveGoreOgreApi();
                const std::string group = kChunkPayloadResourceRootName;
                g_Gore.sceneManager = sceneManager;

                GoreCullContext cull;
                cull.ambientScale = ReadAmbientBrightnessSeh(goreApi, sceneManager);
                if (cameraKnown && camera && g_Config.drawDistance > 0 && zoom > 1e-4f)
                {
                    const float effDist = static_cast<float>(g_Config.drawDistance) / zoom;
                    cull.active = true;
                    cull.camX = camera[0];
                    cull.camY = camera[1];
                    cull.camZ = camera[2];
                    cull.maxDistSq = effDist * effDist;
                }
                // If camera cull sphere or ambient light shifted significantly, mark static batches dirty.
                const bool cullChanged =
                    (cull.active != g_Gore.lastCullActive) ||
                    (cull.active &&
                     ((cull.camX - g_Gore.lastCullCamX) * (cull.camX - g_Gore.lastCullCamX) +
                          (cull.camY - g_Gore.lastCullCamY) * (cull.camY - g_Gore.lastCullCamY) +
                          (cull.camZ - g_Gore.lastCullCamZ) * (cull.camZ - g_Gore.lastCullCamZ) > 100.0f ||
                      std::fabs(cull.maxDistSq - g_Gore.lastCullMaxDistSq) > cull.maxDistSq * 0.05f));
                if (cullChanged)
                {
                    g_Gore.lastCullActive = cull.active;
                    g_Gore.lastCullCamX = cull.camX;
                    g_Gore.lastCullCamY = cull.camY;
                    g_Gore.lastCullCamZ = cull.camZ;
                    g_Gore.lastCullMaxDistSq = cull.maxDistSq;
                    g_Gore.gibletsDirty = true;
                    g_Gore.poolsDirty = true;
                }
                if (std::fabs(cull.ambientScale - g_Gore.lastAmbientScale) > 0.02f)
                {
                    g_Gore.lastAmbientScale = cull.ambientScale;
                    g_Gore.poolsDirty = true;
                }

                // 1. Blood mist BillboardSet
                if (!g_Gore.mistDisabled && (g_Gore.mistCount || g_Gore.mistDrawn))
                {
                    if (!g_Gore.mistSet)
                    {
                        const std::string mat = NativeChunks::kGibBloodMistMaterialName;
                        if (!DustMaterialExistsSeh(dustApi, &mat) ||
                            !CreateGoreBillboardSetSeh(dustApi, sceneManager, &mat, &group,
                                                       static_cast<uint32_t>(kGoreTuning.maxMist), 2.5f,
                                                       g_Gore.mistSet))
                        {
                            g_Gore.mistDisabled = true;
                            LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] blood mist off: setup failed\n");
                        }
                    }
                    if (g_Gore.mistSet)
                    {
                        if (PushBloodMistSeh(dustApi, g_Gore.mistSet, cull))
                            g_Gore.mistDrawn = g_Gore.mistCount != 0;
                        else
                        {
                            g_Gore.mistDisabled = true;
                            g_Gore.mistSet = nullptr;
                            g_Gore.mistDrawn = false;
                        }
                    }
                }

                // 2. Blood droplets/trails BillboardSet
                if (!g_Gore.dropDisabled && (g_Gore.dropCount || g_Gore.dropDrawn))
                {
                    if (!g_Gore.dropSet)
                    {
                        const std::string mat = NativeChunks::kGibBloodDropMaterialName;
                        if (!DustMaterialExistsSeh(dustApi, &mat) ||
                            !CreateGoreBillboardSetSeh(dustApi, sceneManager, &mat, &group,
                                                       static_cast<uint32_t>(kGoreTuning.maxDrops), 0.25f,
                                                       g_Gore.dropSet))
                        {
                            g_Gore.dropDisabled = true;
                            LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] blood drops off: setup failed\n");
                        }
                    }
                    if (g_Gore.dropSet)
                    {
                        if (PushBloodDropsSeh(dustApi, g_Gore.dropSet, cull))
                            g_Gore.dropDrawn = g_Gore.dropCount != 0;
                        else
                        {
                            g_Gore.dropDisabled = true;
                            g_Gore.dropSet = nullptr;
                            g_Gore.dropDrawn = false;
                        }
                    }
                }

                if (!goreApi.ok)
                    return;

                // 3. 3D Micro-giblets ManualObject (skip GPU upload when all live giblets are resting)
                if (!g_Gore.gibletsDisabled && (g_Gore.gibletCount || g_Gore.gibletsVisible))
                {
                    if (g_Gore.gibletCount == 0)
                    {
                        if (g_Gore.gibletsObj)
                            SetGoreVisibleSeh(goreApi, g_Gore.gibletsObj, false);
                        g_Gore.gibletsVisible = false;
                        g_Gore.gibletsDirty = false;
                    }
                    else if (g_Gore.gibletsDirty || !g_Gore.gibletsVisible)
                    {
                        const std::string fleshMat = NativeChunks::kGibFleshMaterialName;
                        const std::string clotMat = "openshim_gib_flesh_clot";
                        const std::string boneMat = "openshim_gib_flesh_bone";
                        if (!g_Gore.gibletsObj)
                        {
                            if (!DustMaterialExistsSeh(dustApi, &fleshMat) ||
                                !DustMaterialExistsSeh(dustApi, &clotMat) ||
                                !DustMaterialExistsSeh(dustApi, &boneMat) ||
                                !CreateGoreManualObjectSeh(dustApi, goreApi, sceneManager,
                                                           static_cast<uint32_t>(kGoreTuning.maxGiblets * OrganicGibletMesh::kVertCount),
                                                           static_cast<uint32_t>(kGoreTuning.maxGiblets * OrganicGibletMesh::kTriCount * 3),
                                                           g_Gore.gibletsObj))
                            {
                                g_Gore.gibletsDisabled = true;
                                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] micro-giblets off: setup failed\n");
                            }
                        }
                        if (g_Gore.gibletsObj)
                        {
                            if (PushMicroGibletsSeh(goreApi, g_Gore.gibletsObj, g_Gore.gibletsBuilt, &fleshMat,
                                                    &clotMat, &boneMat, &group, cull))
                            {
                                g_Gore.gibletsVisible = true;
                                g_Gore.gibletsDirty = false;
                            }
                            else
                            {
                                g_Gore.gibletsDisabled = true;
                                g_Gore.gibletsObj = nullptr;
                                g_Gore.gibletsVisible = false;
                                g_Gore.gibletsDirty = false;
                            }
                        }
                    }
                }

                // 4. Terrain-conforming blood splats & pools ManualObject (skip GPU upload when static)
                if (!g_Gore.poolsDisabled && (g_Gore.poolCount || g_Gore.poolsVisible))
                {
                    if (g_Gore.poolCount == 0)
                    {
                        if (g_Gore.poolsObj)
                            SetGoreVisibleSeh(goreApi, g_Gore.poolsObj, false);
                        g_Gore.poolsVisible = false;
                        g_Gore.poolsDirty = false;
                    }
                    else if (g_Gore.poolsDirty || !g_Gore.poolsVisible)
                    {
                        const std::string poolMat = NativeChunks::kGibBloodPoolMaterialName;
                        if (!g_Gore.poolsObj)
                        {
                            if (!DustMaterialExistsSeh(dustApi, &poolMat) ||
                                !CreateGoreManualObjectSeh(dustApi, goreApi, sceneManager,
                                                           static_cast<uint32_t>(kGoreTuning.maxPools * 9),
                                                           static_cast<uint32_t>(kGoreTuning.maxPools * 24),
                                                           g_Gore.poolsObj))
                            {
                                g_Gore.poolsDisabled = true;
                                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] blood pools off: setup failed\n");
                            }
                        }
                        if (g_Gore.poolsObj)
                        {
                            if (PushBloodPoolsSeh(goreApi, g_Gore.poolsObj, g_Gore.poolsBuilt, &poolMat, &group, cull))
                            {
                                g_Gore.poolsVisible = true;
                                g_Gore.poolsDirty = false;
                            }
                            else
                            {
                                g_Gore.poolsDisabled = true;
                                g_Gore.poolsObj = nullptr;
                                g_Gore.poolsVisible = false;
                                g_Gore.poolsDirty = false;
                            }
                        }
                    }
                }
            }

            void ClearGoreOnDeactivate(void* sceneManager)
            {
                g_Gore.mistCount = 0;
                g_Gore.dropCount = 0;
                g_Gore.gibletCount = 0;
                g_Gore.poolCount = 0;
                if (!sceneManager || g_Gore.sceneManager != sceneManager)
                    return;
                const DustOgreApi& dustApi = ResolveDustOgreApi();
                if (g_Gore.mistSet && g_Gore.mistDrawn)
                {
                    if (ClearDustSetSeh(dustApi, g_Gore.mistSet))
                        g_Gore.mistDrawn = false;
                    else
                        g_Gore.mistDisabled = true;
                }
                if (g_Gore.dropSet && g_Gore.dropDrawn)
                {
                    if (ClearDustSetSeh(dustApi, g_Gore.dropSet))
                        g_Gore.dropDrawn = false;
                    else
                        g_Gore.dropDisabled = true;
                }
                const GoreOgreApi& goreApi = ResolveGoreOgreApi();
                if (g_Gore.gibletsObj && g_Gore.gibletsVisible)
                {
                    SetGoreVisibleSeh(goreApi, g_Gore.gibletsObj, false);
                    g_Gore.gibletsVisible = false;
                }
                if (g_Gore.poolsObj && g_Gore.poolsVisible)
                {
                    SetGoreVisibleSeh(goreApi, g_Gore.poolsObj, false);
                    g_Gore.poolsVisible = false;
                }
            }

            void DestroyGoreSceneObjects(void* sceneManager)
            {
                if (!sceneManager || g_Gore.sceneManager != sceneManager)
                    return;
                const DustOgreApi& dustApi = ResolveDustOgreApi();
                if (g_Gore.mistSet)
                    DestroyDustSetSeh(dustApi, sceneManager, g_Gore.mistSet);
                if (g_Gore.dropSet)
                    DestroyDustSetSeh(dustApi, sceneManager, g_Gore.dropSet);
                const GoreOgreApi& goreApi = ResolveGoreOgreApi();
                if (g_Gore.gibletsObj)
                    DestroyGoreManualObjectSeh(goreApi, sceneManager, g_Gore.gibletsObj);
                if (g_Gore.poolsObj)
                    DestroyGoreManualObjectSeh(goreApi, sceneManager, g_Gore.poolsObj);
                ForgetGore();
            }

            // ---- Spawning -----------------------------------------------------
            int FindBone(const DeathCapture& capture, const SkinnedGibPieceInfo& piece)
            {
                if (piece.bone < capture.boneCount && capture.bones[piece.bone].valid &&
                    (piece.boneName.empty() || _stricmp(capture.bones[piece.bone].name, piece.boneName.c_str()) == 0))
                {
                    return piece.bone;
                }
                if (piece.boneName.empty())
                    return -1;
                for (uint16_t i = 0; i < capture.boneCount; ++i)
                    if (capture.bones[i].valid && _stricmp(capture.bones[i].name, piece.boneName.c_str()) == 0)
                        return i;
                return -1;
            }

            GibSlot* AcquireSlot(const std::string& mesh, void* sceneManager)
            {
                const size_t limit = std::max<size_t>(g_Config.maxGibs, 1);
                GibSlot* sameMesh = nullptr;
                GibSlot* anyFree = nullptr;
                for (GibSlot& slot : g_Slots)
                {
                    if (slot.active || !SceneMatches(slot, sceneManager))
                        continue;
                    if (slot.mesh == mesh && slot.entity)
                    {
                        sameMesh = &slot;
                        break;
                    }
                    if (!anyFree)
                        anyFree = &slot;
                }
                if (sameMesh)
                    return sameMesh;
                if (g_Slots.size() < limit)
                {
                    g_Slots.emplace_back();
                    return &g_Slots.back();
                }
                if (anyFree)
                    return anyFree;
                // Full: recycle the oldest gib off screen, else the one furthest
                // through its sink (mostly gone already), else the oldest at
                // rest, else the oldest.
                GibSlot* oldestHidden = nullptr;
                GibSlot* furthestSinking = nullptr;
                GibSlot* oldestSettled = nullptr;
                GibSlot* oldest = nullptr;
                for (GibSlot& slot : g_Slots)
                {
                    if (!slot.active)
                        continue;
                    if (!slot.inView && (!oldestHidden || slot.serial < oldestHidden->serial))
                        oldestHidden = &slot;
                    if (slot.sinking &&
                        (!furthestSinking || slot.sinkElapsed / SinkSeconds(slot) >
                                                 furthestSinking->sinkElapsed / SinkSeconds(*furthestSinking)))
                        furthestSinking = &slot;
                    if (slot.settled && (!oldestSettled || slot.serial < oldestSettled->serial))
                        oldestSettled = &slot;
                    if (!oldest || slot.serial < oldest->serial)
                        oldest = &slot;
                }
                GibSlot* victim = oldestHidden      ? oldestHidden
                                  : furthestSinking ? furthestSinking
                                  : oldestSettled   ? oldestSettled
                                                    : oldest;
                if (victim)
                    ReleaseSlot(*victim);
                return victim;
            }

            bool PrepareSlotEntity(GibSlot& slot, const std::string& mesh, void* sceneManager)
            {
                if (slot.entity && slot.mesh == mesh && SceneMatches(slot, sceneManager))
                    return true;
                if (slot.node && SceneMatches(slot, sceneManager))
                {
                    void* entity = slot.entity;
                    if (ReplaceShimOwnedMeshEntity(sceneManager, slot.node, entity, mesh.c_str()))
                    {
                        slot.entity = entity;
                        slot.mesh = mesh;
                        return true;
                    }
                    // The node stays attached and empty; Ogre owns it.
                    slot = GibSlot{};
                }
                void* createdScene = nullptr;
                void* node = nullptr;
                void* entity = nullptr;
                if (!CreateShimOwnedMeshObject(mesh.c_str(), createdScene, node, entity))
                    return false;
                slot.sceneManager = createdScene;
                slot.node = node;
                slot.entity = entity;
                slot.mesh = mesh;
                return true;
            }

            size_t SpawnFromCapture(const DeathCapture& capture)
            {
                void* const sceneManager = GetOgreSceneManagerRuntime();
                if (!sceneManager)
                    return 0;
                if (!g_Slots.empty() && g_Slots.front().sceneManager && g_Slots.front().sceneManager != sceneManager)
                {
                    // Gore objects may already live in the current scene manager
                    // even though the gib slots belong to the old one: destroy
                    // those instead of only forgetting them.
                    DestroyGoreSceneObjects(sceneManager);
                    ForgetAll(L"scene manager changed");
                }

                GibRandom random;
                random.state = static_cast<uint32_t>(GetTickCount()) ^
                               static_cast<uint32_t>(reinterpret_cast<uintptr_t>(capture.entity)) ^
                               static_cast<uint32_t>(g_SpawnSerial * 2654435761ull);
                const Vec3 origin = capture.nodePosition;
                size_t spawned = 0;
                size_t failed = 0;
                for (const SkinnedGibPieceInfo& piece : capture.model.pieces)
                {
                    const int boneIndex = FindBone(capture, piece);
                    // A fracture piece of a skeleton-less model sits in mesh
                    // space: the entity node is its whole frame.
                    const bool meshSpace = boneIndex < 0 && capture.fracture && piece.boneName.empty();
                    if (boneIndex < 0 && !meshSpace)
                    {
                        ++failed;
                        continue;
                    }
                    static const BoneSample kNoBone = {};
                    const BoneSample& bone = meshSpace ? kNoBone : capture.bones[boneIndex];
                    const Vec3 offset = {piece.offset[0], piece.offset[1], piece.offset[2]};
                    Vec3 local;
                    Quat localOrientation;
                    if (meshSpace)
                    {
                        localOrientation = {1, 0, 0, 0};
                        local = offset;
                    }
                    else if (capture.model.authored)
                    {
                        // Model-space piece: the bone's skinning transform,
                        // derived * inverse(bind), applied to the pivot.
                        localOrientation = QNormalize(QMul(bone.orientation, bone.bindInverseOrientation));
                        const Vec3 skinPosition =
                            Add(bone.position, Rotate(localOrientation, bone.bindInversePosition));
                        local = Add(skinPosition, Rotate(localOrientation, offset));
                    }
                    else
                    {
                        // Bone-frame piece: the bone's current derived pose.
                        localOrientation = bone.orientation;
                        local = Add(bone.position, Rotate(bone.orientation, offset));
                    }
                    const Vec3 world =
                        Add(capture.nodePosition, Rotate(capture.nodeOrientation, Mul(capture.nodeScale, local)));
                    const Quat orientation = QNormalize(QMul(capture.nodeOrientation, localOrientation));
                    if (!Finite(world))
                    {
                        ++failed;
                        continue;
                    }

                    if (std::find(g_FailedMeshes.begin(), g_FailedMeshes.end(), piece.resource) !=
                        g_FailedMeshes.end())
                    {
                        ++failed;
                        continue;
                    }
                    GibSlot* slot = AcquireSlot(piece.resource, sceneManager);
                    if (!slot || !PrepareSlotEntity(*slot, piece.resource, sceneManager))
                    {
                        if (slot && !slot->node)
                        {
                            // A fresh slot that never got objects: drop it again.
                            for (auto it = g_Slots.begin(); it != g_Slots.end(); ++it)
                                if (&*it == slot)
                                {
                                    g_Slots.erase(it);
                                    break;
                                }
                        }
                        if (g_FailedMeshes.size() < 256)
                            g_FailedMeshes.push_back(piece.resource);
                        LogChunkDiagnostic("skinnedgibs",
                                           L"[SKINNEDGIBS] entity creation failed mesh=%hs (not retried)\n",
                                           piece.resource.c_str());
                        ++failed;
                        continue;
                    }

                    const float radius = std::max(piece.radius, 0.02f);
                    const float spinScale = radius > kTuning.heavyRadius ? 0.5f : 1.0f;
                    const Vec3 kick = Mul(Sub(world, origin),
                                          {kTuning.kickHorizontal, kTuning.kickVertical, kTuning.kickHorizontal});
                    Vec3 velocity = {random.Legacy() * kTuning.launchRandom * g_Config.force,
                                     random.Legacy() * kTuning.launchRandom * g_Config.force + kTuning.launchUp,
                                     random.Legacy() * kTuning.launchRandom * g_Config.force};
                    velocity = Add(Add(velocity, kick), capture.velocity);
                    const Vec3 omega = {random.Legacy() * kTuning.spin * spinScale,
                                        random.Legacy() * kTuning.spin * spinScale,
                                        random.Legacy() * kTuning.spin * spinScale};

                    slot->position = world;
                    slot->orientation = orientation;
                    slot->velocity = Finite(velocity) ? velocity : Vec3{0, kTuning.launchUp, 0};
                    slot->omega = omega;
                    slot->scale = capture.nodeScale;
                    slot->radius = radius;
                    slot->age = 0.0f;
                    slot->settledAge = 0.0f;
                    slot->sinkElapsed = 0.0f;
                    slot->sinkStartY = 0.0f;
                    slot->sinkDistance = 0.0f;
                    slot->dusted = false;
                    slot->bloodClock = 0.0f;
                    slot->skidClock = 0.0f;
                    slot->bleedClock = 0.0f;
                    slot->bloodTrailCount = 0;
                    slot->inView = true;
                    slot->seen = false;
                    slot->settled = false;
                    slot->sinking = false;
                    slot->impacted = false;
                    slot->hasGround = true;
                    slot->metal = capture.fracture;
                    slot->distanceCulled = false; // the transform below shows it
                    slot->serial = ++g_SpawnSerial;
                    const float position[3] = {world.x, world.y, world.z};
                    const float quat[4] = {orientation.w, orientation.x, orientation.y, orientation.z};
                    const float scale[3] = {slot->scale.x, slot->scale.y, slot->scale.z};
                    if (!SetShimOwnedObjectTransform(slot->node, slot->entity, position, quat, scale))
                    {
                        // The objects faulted: never touch them again.
                        *slot = GibSlot{};
                        ++failed;
                        continue;
                    }
                    slot->active = true;
                    ++g_ActiveCount;
                    ++spawned;
                    if (g_Config.trace)
                    {
                        LogChunkDiagnostic(
                            "skinnedgibs",
                            L"[SKINNEDGIBS]   gib mesh=%hs bone=%hs pos=(%.2f, %.2f, %.2f) vel=(%.2f, %.2f, %.2f) r=%.3f\n",
                            piece.resource.c_str(), meshSpace ? "(mesh)" : bone.name, static_cast<double>(world.x),
                            static_cast<double>(world.y), static_cast<double>(world.z),
                            static_cast<double>(slot->velocity.x), static_cast<double>(slot->velocity.y),
                            static_cast<double>(slot->velocity.z), static_cast<double>(radius));
                    }
                }
                if (!capture.fracture && spawned > 0 && g_Config.goreEnabled)
                    EmitPersonDeathGore(origin, capture.velocity, ResolveTerrainHeight());
                if (capture.fracture)
                {
                    // One line per fracture spawn.
                    if (AcquireGibLogSlot())
                    {
                        LogChunkDiagnostic(
                            "skinnedgibs",
                            L"[FRACTURE] mesh=%hs pieces=%zu spawned=%zu failed=%zu capLoops=%d openLoops=%d active=%zu pool=%zu at (%.1f, %.1f, %.1f)\n",
                            capture.meshName, capture.model.pieces.size(), spawned, failed, capture.model.capLoops,
                            capture.model.openLoops, g_ActiveCount, g_Slots.size(), static_cast<double>(origin.x),
                            static_cast<double>(origin.y), static_cast<double>(origin.z));
                    }
                }
                else if (AcquireGibLogSlot())
                {
                    LogChunkDiagnostic(
                        "skinnedgibs",
                        L"[SKINNEDGIBS] person mesh=%hs %hs spawned=%zu failed=%zu bones=%u active=%zu pool=%zu at (%.1f, %.1f, %.1f)\n",
                        capture.meshName, capture.model.authored ? "authored" : "runtime", spawned, failed,
                        static_cast<unsigned>(capture.boneCount), g_ActiveCount, g_Slots.size(),
                        static_cast<double>(origin.x), static_cast<double>(origin.y), static_cast<double>(origin.z));
                }
                return spawned;
            }

            // ---- Simulation ---------------------------------------------------
            // Returns false when the gib is finished and should be released.
            bool StepGib(GibSlot& slot, float dt, FnTerrainHeightAt terrain)
            {
                slot.age += dt;
                const float maxLifetime = slot.metal ? kMetalTuning.maxLifetime : kTuning.maxLifetime;
                const float restitution = slot.metal ? kMetalTuning.restitution : kTuning.restitution;
                const float friction = slot.metal ? kMetalTuning.friction : kTuning.friction;
                const float spinDamp = slot.metal ? kMetalTuning.spinDamp : kTuning.spinDamp;
                const float sinkSeconds = SinkSeconds(slot);
                auto exit = [](GibExit why) {
                    g_LastExit = why;
                    return false;
                };
                if (slot.age >= maxLifetime + sinkSeconds)
                    return exit(kExitLifetime);

                // Off screen, leaving is invisible: no sink, no dust.
                if (slot.sinking)
                {
                    if (!slot.inView)
                        return exit(kExitHiddenSinking);
                    slot.sinkElapsed += dt;
                    const float t = std::min(slot.sinkElapsed / sinkSeconds, 1.0f);
                    slot.position.y = slot.sinkStartY - slot.sinkDistance * t * t;
                    return slot.sinkElapsed < sinkSeconds || exit(kExitSunk);
                }
                if (slot.settled)
                {
                    slot.settledAge += dt;
                    if (!slot.seen && slot.settledAge >= kTuning.neverSeenGrace)
                        return exit(kExitNeverSeen);
                    if (slot.settledAge >= g_Config.linger || slot.age >= maxLifetime - sinkSeconds)
                    {
                        if (!slot.inView)
                            return exit(kExitHiddenLinger);
                        StartSinking(slot);
                    }
                    return true;
                }
                if (slot.age >= maxLifetime)
                    return exit(kExitAirborne); // still airborne (no ground below): just retire

                slot.velocity.y -= kTuning.gravity * dt;
                slot.position = Add(slot.position, Scale(slot.velocity, dt));
                const Quat spin = {0, slot.omega.x, slot.omega.y, slot.omega.z};
                const Quat delta = QMul(spin, slot.orientation);
                slot.orientation = QNormalize({slot.orientation.w + 0.5f * dt * delta.w,
                                               slot.orientation.x + 0.5f * dt * delta.x,
                                               slot.orientation.y + 0.5f * dt * delta.y,
                                               slot.orientation.z + 0.5f * dt * delta.z});

                float ground = 0.0f;
                if (!slot.hasGround || !TerrainHeightSafe(terrain, slot.position.x, slot.position.z, ground))
                {
                    // No terrain: the ground is -infinity; fall, then expire.
                    slot.hasGround = false;
                    return Finite(slot.position) || exit(kExitInvalid);
                }
                const float lift = slot.radius * kTuning.contactRadius;
                if (slot.position.y - lift < ground)
                {
                    slot.position.y = ground + lift;
                    const Vec3 normal = GroundNormal(terrain, slot.position.x, slot.position.z);
                    const float normalSpeed = Dot(slot.velocity, normal);
                    if (normalSpeed < 0.0f)
                    {
                        const Vec3 impactVel = slot.velocity;
                        const Vec3 normalPart = Scale(normal, normalSpeed);
                        const Vec3 tangentPart = Sub(slot.velocity, normalPart);
                        slot.velocity = Sub(Scale(tangentPart, 1.0f - friction), Scale(normalPart, restitution));
                        slot.omega = Scale(slot.omega, spinDamp);
                        if (!slot.impacted)
                        {
                            slot.impacted = true;
                            OnGibFirstImpact(slot.position, impactVel, slot.radius, slot.metal, terrain);
                        }
                        if (Length(slot.velocity) < kTuning.settleSpeed)
                        {
                            slot.settled = true;
                            slot.velocity = {};
                            slot.omega = {};
                            OnGibSettled(slot.position, slot.radius, slot.metal, terrain);
                        }
                    }
                }
                return Finite(slot.position) || exit(kExitInvalid);
            }

            // Drops entries whose chunk has retired, or whose address now holds
            // a different geometry (the object pool recycled it), so a later
            // vehicle chunk at the same address is never withheld.
            void PruneSuppressed(void* chunkEffect)
            {
                if (g_Suppressed.empty() || !chunkEffect)
                    return;
                const auto* bytes = reinterpret_cast<const uint8_t*>(chunkEffect);
                uint32_t count = 0;
                if (!TryReadChunkEffectCount(bytes, count) || count > 0x400)
                    return;
                static std::vector<const uint8_t*> live;
                live.clear();
                for (uint32_t index = 0; index < count; ++index)
                {
                    ChunkEffectActiveEntry entry = {};
                    if (TryReadChunkEffectEntry(bytes, index, entry) && entry.objectBytes)
                        live.push_back(entry.objectBytes);
                }
                std::sort(live.begin(), live.end());
                g_Suppressed.erase(
                    std::remove_if(g_Suppressed.begin(), g_Suppressed.end(),
                                   [&](const SuppressedChunk& chunk) {
                                       if (!std::binary_search(live.begin(), live.end(), chunk.object))
                                           return true;
                                       const void* geom = nullptr;
                                       return !TryReadChunkGeomIdentity(chunk.object, geom, nullptr, 0) ||
                                              geom != chunk.geom;
                                   }),
                    g_Suppressed.end());
            }

            // ---- First-use prewarm (FractureOnePiece) ------------------------
            // The first fracture of a model type cost a 112-188 ms frame:
            // PrepareFracturePayloads reads the mesh and its gib cache, then
            // the first createEntity of each piece loads the piece mesh and
            // its materials, whose texture lookup probes every archive
            // (combat_hitch_and_sim_breakdown_20261021.md, "114 ms at
            // +51.4 s"). Mesh and material loads persist in Ogre's resource
            // managers after the entity is destroyed, so doing the same
            // preparation and a detached create/destroy per piece early in
            // the mission moves that cost out of combat. No scene node, never
            // rendered, no sim state or RNG touched. A failure here only
            // leaves the original first-use path in place.
            // Env OPENSHIM_DISABLE_FRACTURE_PREWARM=1 turns it off.
            struct FracturePrewarmState
            {
                bool running = false;
                DWORD firstTick = 0;
                DWORD lastPeriodicTick = 0;
                bool periodicAborted = false;
                size_t nextPass = 0;
                std::vector<std::string> seen;
                // Per Part: models whose part cuts are not all warmed yet, and
                // the next part index to warm.
                std::vector<std::pair<std::string, size_t>> partsNext;
                // Queued piece mesh resources waiting to be prewarmed one-by-one
                // under the per-frame time budget so a multi-piece model never
                // stacks several synchronous createEntity/D3D11 texture loads
                // into a single frame.
                std::vector<std::string> pendingPieces;
                // The queued pieces' files were read on a background thread
                // already (StartChunkPieceWarm), or that could not be started.
                bool piecesWarmed = false;
                // Accumulators for the active time-sliced pass.
                size_t passSlices = 0;
                size_t passModels = 0;
                size_t passParts = 0;
                size_t passPieces = 0;
                size_t passFailed = 0;
                size_t passCutFailed = 0;
                double passTotalMs = 0.0;
                double passMaxSliceMs = 0.0;
                // Slow single calls named in the log so far this mission.
                size_t slowCallsLogged = 0;

                void ResetPassStats()
                {
                    passSlices = 0;
                    passModels = 0;
                    passParts = 0;
                    passPieces = 0;
                    passFailed = 0;
                    passCutFailed = 0;
                    passTotalMs = 0.0;
                    passMaxSliceMs = 0.0;
                }
            };
            FracturePrewarmState g_Prewarm;
            // Measured from the mission's first sim tick. Pass 0 waits briefly
            // so it never stacks with frame 1's first D3D11 render warm-up;
            // later passes catch craft a mission script spawns in its first
            // seconds.
            constexpr DWORD kPrewarmPassDelayMs[] = {150, 2000, 8000};
            // Time-sliced per-tick budget so prewarm spreads across early
            // frames instead of causing a ~500-1000 ms single-frame hitch on
            // mission start.
            constexpr double kPrewarmSliceBudgetMs = 2.0;
            // Tighter budget for periodic mid-mission scans (e.g. newly built
            // craft or ejected pilots) so prewarm never causes a frame hitch.
            constexpr double kPrewarmPeriodicBudgetMs = 1.0;
            constexpr DWORD kPrewarmPeriodicIntervalMs = 3000;
            constexpr size_t kPrewarmMaxSlicesPerPass = 240;
            // The slice budget is only checked between calls, so one call
            // that runs long is a long slice whatever the budget says
            // (#1465: 2.5 s in one slice of a cold first pass). A call at or
            // over this is logged by name, at most this many per mission.
            constexpr double kPrewarmSlowCallMs = 50.0;
            constexpr size_t kPrewarmSlowCallLogCap = 16;

            // A model with a turret part (GEO class 65: avtank, gun towers,
            // howitzers) keeps its stock GEO chunks; every other craft or
            // building fractures as one hull. Walks the object's own part tree
            // (the root and its descendants, never the root's siblings),
            // bounded, through the SEH-guarded readers.
            constexpr uint32_t kTurretGeomClassId = 65;
            bool HasTurretPart(void* obj76)
            {
                constexpr size_t kMaxNodes = 64;
                const uint8_t* stack[kMaxNodes] = {};
                size_t depth = 0, visited = 0;
                stack[depth++] = static_cast<const uint8_t*>(obj76);
                bool isRoot = true;
                while (depth > 0 && visited < kMaxNodes)
                {
                    const uint8_t* const node = stack[--depth];
                    ++visited;
                    uint32_t classId = 0, flags = 0;
                    void* geomRef = nullptr;
                    void* owner = nullptr;
                    if (!TryReadChunkObjectSummary(node, classId, flags, geomRef, nullptr, 0, owner))
                        continue;
                    if (classId == kTurretGeomClassId)
                        return true;
                    const uint8_t *parent = nullptr, *sibling = nullptr, *child = nullptr;
                    if (!TryReadChunkObjectLinks(node, parent, sibling, child))
                        continue;
                    if (!isRoot && sibling && sibling != node && depth < kMaxNodes)
                        stack[depth++] = sibling;
                    if (child && child != node && depth < kMaxNodes)
                        stack[depth++] = child;
                    isRoot = false;
                }
                return false;
            }

            // One part of an object's GEO tree: its name and its parent's index
            // in the same list (-1 for the root).
            struct PartNode
            {
                std::string name;
                int parent = -1;
            };

            // The object's own part tree (root and descendants), bounded, in
            // walk order. Nodes with no readable name are kept so parent
            // indices stay right.
            std::vector<PartNode> CollectPartTree(void* obj76)
            {
                constexpr size_t kMaxNodes = 64;
                struct Pending
                {
                    const uint8_t* node;
                    int parent;
                    bool root;
                };
                Pending stack[kMaxNodes] = {};
                size_t depth = 0;
                std::vector<PartNode> tree;
                stack[depth++] = {static_cast<const uint8_t*>(obj76), -1, true};
                while (depth > 0 && tree.size() < kMaxNodes)
                {
                    const Pending entry = stack[--depth];
                    uint32_t classId = 0, flags = 0;
                    void* geomRef = nullptr;
                    void* owner = nullptr;
                    char name[64] = {};
                    if (!TryReadChunkObjectSummary(entry.node, classId, flags, geomRef, name, sizeof(name), owner))
                        continue;
                    const int self = static_cast<int>(tree.size());
                    tree.push_back({name, entry.parent});
                    const uint8_t *parent = nullptr, *sibling = nullptr, *child = nullptr;
                    if (!TryReadChunkObjectLinks(entry.node, parent, sibling, child))
                        continue;
                    if (!entry.root && sibling && sibling != entry.node && depth < kMaxNodes)
                        stack[depth++] = {sibling, entry.parent, false};
                    if (child && child != entry.node && depth < kMaxNodes)
                        stack[depth++] = {child, self, false};
                }
                return tree;
            }

            // Part trees seen intact at mission start, per model. The death
            // path prefers these: by then thrown parts may have left the live
            // tree.
            std::vector<std::pair<std::string, std::vector<PartNode>>> g_PartTrees;

            bool IsNetGameSession();

            // Keeps the largest tree seen per model: the first object seen may
            // already have lost parts.
            void RememberPartTree(const std::string& mesh, std::vector<PartNode> tree)
            {
                for (auto& entry : g_PartTrees)
                {
                    if (entry.first == mesh)
                    {
                        if (tree.size() > entry.second.size())
                            entry.second = std::move(tree);
                        return;
                    }
                }
                g_PartTrees.emplace_back(mesh, std::move(tree));
            }

            const std::vector<PartNode>* FindPartTree(const std::string& mesh)
            {
                for (const auto& entry : g_PartTrees)
                {
                    if (entry.first == mesh)
                        return &entry.second;
                }
                return nullptr;
            }

            int FindPart(const std::vector<PartNode>& tree, const char* name)
            {
                for (size_t index = 0; index < tree.size(); ++index)
                {
                    if (_stricmp(tree[index].name.c_str(), name) == 0)
                        return static_cast<int>(index);
                }
                return -1;
            }

            bool IsPartDescendant(const std::vector<PartNode>& tree, int node, int ancestor)
            {
                for (size_t guard = 0; node >= 0 && guard < tree.size(); ++guard)
                {
                    node = tree[static_cast<size_t>(node)].parent;
                    if (node == ancestor)
                        return true;
                }
                return false;
            }

            // A part's cut only reaches its own subtree, so only excluded parts
            // inside that subtree change it. Dropping the rest keeps leaf parts
            // on the empty exclude key the mission-start prewarm fills. A name
            // the tree does not hold is kept (fails toward the old key).
            void KeepSubtreeExcludes(const std::vector<PartNode>& tree, const char* geomName,
                                     std::vector<std::string>& excludes)
            {
                const int part = FindPart(tree, geomName);
                if (part < 0)
                    return;
                excludes.erase(std::remove_if(excludes.begin(), excludes.end(),
                                              [&](const std::string& name) {
                                                  const int node = FindPart(tree, name.c_str());
                                                  return node >= 0 && !IsPartDescendant(tree, node, part);
                                              }),
                               excludes.end());
            }

            // Logs a turret skip once per model.
            void LogTurretSkipOnce(const char* meshName)
            {
                static std::vector<std::string> logged;
                if (std::find(logged.begin(), logged.end(), meshName) != logged.end() || logged.size() >= 256)
                    return;
                logged.emplace_back(meshName);
                LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] skip mesh=%hs reason=turret part\n", meshName);
            }

            // Logs a partial-fragment skip once per model.
            void LogPartialSkipOnce(const char* meshName)
            {
                static std::vector<std::string> logged;
                if (std::find(logged.begin(), logged.end(), meshName) != logged.end() || logged.size() >= 256)
                    return;
                logged.emplace_back(meshName);
                LogChunkDiagnostic("skinnedgibs",
                                   L"[FRACTURE] skip mesh=%hs reason=partial fragment, shed geos unknown (stock chunks kept)\n",
                                   meshName);
            }

            // Logs a cut that leaves shed geos out, once per model and geo set.
            void LogPartialCutOnce(const char* meshName, const std::vector<std::string>& shedGeoms)
            {
                static std::vector<std::string> logged;
                std::string names;
                for (const std::string& geom : shedGeoms)
                    names += (names.empty() ? "" : ",") + geom;
                const std::string key = std::string(meshName) + '|' + names;
                if (std::find(logged.begin(), logged.end(), key) != logged.end() || logged.size() >= 256)
                    return;
                logged.push_back(key);
                LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] cut mesh=%hs excluding %zu shed geos: %hs\n", meshName,
                                   shedGeoms.size(), names.c_str());
            }

            bool RunFracturePrewarmSlice(size_t pass, bool periodic)
            {
                static void* s_objects[kGameObjectArenaSlotCapacity];
                const size_t count = CollectLiveGameObjectsFromArena(s_objects, kGameObjectArenaSlotCapacity);
                const auto began = std::chrono::steady_clock::now();
                const auto elapsedMs = [&] {
                    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began)
                        .count();
                };
                const double budgetMs = periodic ? kPrewarmPeriodicBudgetMs : kPrewarmSliceBudgetMs;
                const size_t maxPiecesThisSlice = periodic ? 1u : 2u;
                size_t models = 0, parts = 0, pieces = 0, failed = 0, cutFailed = 0, deferred = 0;

                // Times one call the budget cannot split and names it when it
                // is slow; the pass summary alone cannot say which call a long
                // slice was. kind: piece (createEntity of one piece mesh, with
                // its materials and textures), model (cache-only read of a
                // whole-model fracture), part (a per-part cut: memory, disk,
                // then the cutter), person (gib payloads). groupReadyBefore=0
                // on a piece means that call also had to register the payload
                // resource group.
                const auto timedCall = [&](const char* kind, const std::string& name, const char* part,
                                           auto&& call) {
                    const bool groupReadyBefore = g_ChunkPayloadResourceLocationsReady;
                    const double before = elapsedMs();
                    const bool ok = call();
                    const double callMs = elapsedMs() - before;
                    if (callMs >= kPrewarmSlowCallMs && g_Prewarm.slowCallsLogged < kPrewarmSlowCallLogCap)
                    {
                        ++g_Prewarm.slowCallsLogged;
                        LogChunkDiagnostic(
                            "skinnedgibs",
                            L"[SKINNEDGIBS] fracture prewarm slow call pass=%zu%hs kind=%hs name=%hs part=%hs ok=%u "
                            L"groupReadyBefore=%u ms=%.1f\n",
                            pass, periodic ? "(periodic)" : "", kind, name.c_str(), part, ok ? 1u : 0u,
                            groupReadyBefore ? 1u : 0u, callMs);
                    }
                    return ok;
                };

                // Drain queued piece meshes first, strictly bounded so a single
                // frame never stacks multiple synchronous D3D11 texture prepares.
                size_t piecesAttempted = 0;
                while (!g_Prewarm.pendingPieces.empty() &&
                       piecesAttempted < maxPiecesThisSlice &&
                       (piecesAttempted == 0 || elapsedMs() < budgetMs))
                {
                    std::string resource = std::move(g_Prewarm.pendingPieces.back());
                    g_Prewarm.pendingPieces.pop_back();
                    ++piecesAttempted;
                    if (timedCall("piece", resource, "", [&] { return PrewarmShimOwnedMesh(resource.c_str()); }))
                        ++pieces;
                    else
                        ++failed;
                }
                if (!g_Prewarm.pendingPieces.empty())
                {
                    deferred += g_Prewarm.pendingPieces.size();
                }
                else
                {
                    g_Prewarm.piecesWarmed = false; // the next model's pieces are a new batch
                }

                char className[64] = {};
                char meshName[256] = {};
                char group[128] = {};
                bool cutPending = false;
                for (size_t index = 0; index < count && g_Prewarm.pendingPieces.empty() && !cutPending; ++index)
                {
                    if (elapsedMs() >= budgetMs)
                    {
                        ++deferred;
                        break;
                    }
                    void* const gameObject = s_objects[index];
                    const bool isPerson =
                        std::strcmp(TryGetRttiClassName(gameObject, className, sizeof(className)), kPersonRtti) == 0;
                    if (isPerson ? !g_Config.enabled : !IsFractureEnabled())
                        continue;
                    void* bridge = nullptr;
                    void* entity = nullptr;
                    if (!ReadPointerSafe(gameObject, kGameObjectRenderBridgeOffset, bridge) ||
                        !ReadPointerSafe(bridge, kRenderBridgeWorldEntityOffset, entity) ||
                        !LooksLikeOgreObject(entity) ||
                        !TryCaptureEntityMeshIdentity(entity, meshName, sizeof(meshName), group, sizeof(group)))
                    {
                        continue;
                    }
                    const std::string mesh = meshName;
                    if (std::find(g_Prewarm.seen.begin(), g_Prewarm.seen.end(), mesh) != g_Prewarm.seen.end())
                        continue;
                    const auto warmPieces = [&](const SkinnedGibModelInfo& model) {
                        for (const SkinnedGibPieceInfo& piece : model.pieces)
                        {
                            if (!piece.resource.empty() &&
                                std::find(g_Prewarm.pendingPieces.begin(), g_Prewarm.pendingPieces.end(),
                                          piece.resource) == g_Prewarm.pendingPieces.end())
                            {
                                g_Prewarm.pendingPieces.push_back(piece.resource);
                            }
                        }
                    };
                    if (isPerson)
                    {
                        SkinnedGibModelInfo model;
                        if (timedCall("person", mesh, "",
                                      [&] { return PrepareSkinnedGibPayloads(mesh, group, model); }) &&
                            !model.pieces.empty())
                        {
                            ++models;
                            warmPieces(model);
                        }
                        g_Prewarm.seen.push_back(mesh);
                        continue;
                    }
                    void* obj76 = nullptr;
                    if (!TryGetGameObjectObj76(gameObject, obj76) || !obj76 || HasTurretPart(obj76))
                    {
                        g_Prewarm.seen.push_back(mesh);
                        continue;
                    }
                    size_t progress = 0;
                    while (progress < g_Prewarm.partsNext.size() && g_Prewarm.partsNext[progress].first != mesh)
                        ++progress;
                    if (progress == g_Prewarm.partsNext.size())
                    {
                        // Cache only: a model with no fracture cache yet would
                        // run the cutter here, a cost the first death still
                        // pays (once per install, not per mission). A cached
                        // negative needs nothing: the death path does nothing
                        // either.
                        SkinnedGibModelInfo model;
                        if (timedCall("model", mesh, "",
                                      [&] { return PrepareFracturePayloads(mesh, group, model, true); }) &&
                            !model.pieces.empty())
                        {
                            ++models;
                            warmPieces(model);
                        }
                        if (!g_Config.perPart || IsNetGameSession())
                        {
                            g_Prewarm.seen.push_back(mesh);
                            continue;
                        }
                        RememberPartTree(mesh, CollectPartTree(obj76));
                        g_Prewarm.partsNext.emplace_back(mesh, 1); // index 0 is the hull root
                    }
                    // Per Part cuts each part for real (memory, then disk, then
                    // the cutter, on its own thread), so a kill's first throw of that part finds
                    // it ready. Excludes are left empty: a thrown leaf part
                    // drops the excludes outside its subtree and lands on this
                    // same key.
                    const std::vector<PartNode>& tree = *FindPartTree(mesh);
                    size_t& next = g_Prewarm.partsNext[progress].second;
                    while (next < tree.size() && elapsedMs() < budgetMs)
                    {
                        const std::string& part = tree[next++].name;
                        if (part.empty())
                            continue;
                        SkinnedGibModelInfo cut;
                        const bool ready = timedCall("part", mesh, part.c_str(), [&] {
                            return PrepareFracturePayloads(mesh, group, cut, false, {}, {part}, &cutPending);
                        });
                        if (cutPending)
                        {
                            --next; // same part again once the background cut is done
                            break;
                        }
                        if (!ready)
                            ++cutFailed;
                        else if (!cut.pieces.empty())
                        {
                            ++parts;
                            warmPieces(cut);
                        }
                    }
                    if (next >= tree.size())
                        g_Prewarm.seen.push_back(mesh);
                    else
                        ++deferred;
                }
                const double sliceMs = elapsedMs();
                ++g_Prewarm.passSlices;
                g_Prewarm.passModels += models;
                g_Prewarm.passParts += parts;
                g_Prewarm.passPieces += pieces;
                g_Prewarm.passFailed += failed;
                g_Prewarm.passCutFailed += cutFailed;
                g_Prewarm.passTotalMs += sliceMs;
                if (sliceMs > g_Prewarm.passMaxSliceMs)
                    g_Prewarm.passMaxSliceMs = sliceMs;

                const bool done =
                    (g_Prewarm.pendingPieces.empty() && deferred == 0) ||
                    (g_Prewarm.passSlices >= kPrewarmMaxSlicesPerPass);
                if (done)
                {
                    if (!periodic || g_Prewarm.passModels > 0 || g_Prewarm.passParts > 0 || g_Prewarm.passPieces > 0)
                    {
                        LogChunkDiagnostic(
                            "skinnedgibs",
                            L"[SKINNEDGIBS] fracture prewarm pass=%zu%hs slices=%zu objects=%zu models=%zu parts=%zu "
                            L"pieces=%zu failed=%zu cutFailed=%zu deferredObjects=%zu ms=%.1f maxSliceMs=%.1f\n",
                            pass, periodic ? "(periodic)" : "", g_Prewarm.passSlices, count, g_Prewarm.passModels,
                            g_Prewarm.passParts, g_Prewarm.passPieces, g_Prewarm.passFailed, g_Prewarm.passCutFailed,
                            deferred, g_Prewarm.passTotalMs, g_Prewarm.passMaxSliceMs);
                    }
                    g_Prewarm.ResetPassStats();
                }
                return done;
            }

            void TickFracturePrewarm()
            {
                static const bool disabled = EnvFlagEnabled("OPENSHIM_DISABLE_FRACTURE_PREWARM");
                if (disabled || !g_Prewarm.running || g_Prewarm.periodicAborted ||
                    (!IsFractureEnabled() && !g_Config.enabled))
                {
                    return;
                }
                const DWORD now = GetTickCount();
                if (!g_Prewarm.firstTick)
                    g_Prewarm.firstTick = now ? now : 1;
                if (IsFractureCutRunning())
                    return; // resumes on the part being cut; not counted as a slice
                if (!g_Prewarm.pendingPieces.empty() && !g_Prewarm.piecesWarmed)
                {
                    // False (no thread) loads them directly, as before.
                    g_Prewarm.piecesWarmed = true;
                    if (StartChunkPieceWarm(g_Prewarm.pendingPieces))
                        return;
                }
                if (IsChunkPieceWarmRunning())
                    return; // not counted as a slice
                const bool periodic = (g_Prewarm.nextPass >= std::size(kPrewarmPassDelayMs));
                if (periodic)
                {
                    if (g_Prewarm.passSlices == 0 &&
                        g_Prewarm.lastPeriodicTick != 0 &&
                        (now - g_Prewarm.lastPeriodicTick) < kPrewarmPeriodicIntervalMs)
                    {
                        return;
                    }
                }
                else if (g_Prewarm.passSlices == 0 &&
                         (now - g_Prewarm.firstTick) < kPrewarmPassDelayMs[g_Prewarm.nextPass])
                {
                    return;
                }
                const size_t pass = g_Prewarm.nextPass;
                try
                {
                    if (RunFracturePrewarmSlice(pass, periodic))
                    {
                        ++g_Prewarm.nextPass;
                        if (periodic || g_Prewarm.nextPass >= std::size(kPrewarmPassDelayMs))
                            g_Prewarm.lastPeriodicTick = now ? now : 1;
                    }
                }
                catch (...)
                {
                    // Allocation failure: stand down for this mission.
                    g_Prewarm.ResetPassStats();
                    g_Prewarm.periodicAborted = true;
                }
            }

            // Scene node pose, then the skeleton's bones, into capture. With
            // needSkeleton (a person) no bones fails; a fracture model may
            // have none.
            bool CaptureNodeAndBones(const OgreDeathApi& api, void* bridge, void* entity, DeathCapture& capture,
                                     bool needSkeleton)
            {
                void* node = ParentSceneNodeSafe(api, entity);
                if (!LooksLikeOgreObject(node))
                {
                    node = nullptr;
                    ReadPointerSafe(bridge, kRenderBridgeWorldNodeOffset, node);
                }
                if (!LooksLikeOgreObject(node) || !CaptureNodeSafe(api, node, capture))
                    return false;

                void* skeleton = nullptr;
                uint16_t boneCount = 0;
                const bool hasSkeleton = CaptureSkeletonSafe(api, entity, skeleton, boneCount);
                if (!hasSkeleton && needSkeleton)
                    return false;
                if (hasSkeleton)
                {
                    capture.boneCount = std::min<uint16_t>(boneCount, kMaxCapturedBones);
                    uint16_t valid = 0;
                    for (uint16_t index = 0; index < capture.boneCount; ++index)
                        if (CaptureBoneSafe(api, skeleton, index, capture.bones[index]))
                            ++valid;
                    if (!valid && needSkeleton)
                        return false;
                }
                return true;
            }

            // ---- FracturePerPart ------------------------------------------
            // Read live: the same process hosts SP and MP missions. An
            // unresolved flag reads as MP, so the feature stays off.
            bool ReadNetGameFlagSafe(uintptr_t flag)
            {
                __try
                {
                    return *reinterpret_cast<volatile const uint8_t*>(flag) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return true;
                }
            }

            bool IsNetGameSession()
            {
                static const uintptr_t flag = HookEngine::EngineAddress("IsNetGameFlag");
                return !flag || ReadNetGameFlagSafe(flag);
            }

            // A captured bone with this name, matched like the cutter does:
            // exact, else case-insensitive.
            bool CapturedBoneNamed(const DeathCapture& capture, const char* name)
            {
                for (uint16_t index = 0; index < capture.boneCount; ++index)
                    if (capture.bones[index].valid && std::strcmp(capture.bones[index].name, name) == 0)
                        return true;
                for (uint16_t index = 0; index < capture.boneCount; ++index)
                    if (capture.bones[index].valid && _stricmp(capture.bones[index].name, name) == 0)
                        return true;
                return false;
            }

            // One line per mesh and part, then again only when its outcome
            // changes. Bounded.
            void LogPerPartOutcome(const char* meshName, const char* geomName, const char* outcome)
            {
                struct Logged
                {
                    std::string key;
                    std::string outcome;
                };
                static std::vector<Logged> logged;
                const std::string key = std::string(meshName) + '|' + geomName;
                for (Logged& entry : logged)
                {
                    if (entry.key != key)
                        continue;
                    if (entry.outcome == outcome)
                        return;
                    entry.outcome = outcome;
                    LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] per-part geo=%hs mesh=%hs %hs\n", geomName,
                                       meshName, outcome);
                    return;
                }
                if (logged.size() >= 256)
                    return;
                logged.push_back({key, outcome});
                LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] per-part geo=%hs mesh=%hs %hs\n", geomName, meshName,
                                   outcome);
            }
        } // namespace

        void NotifyFracturePrewarmMissionRunState(bool running)
        {
            g_Prewarm.running = running;
            g_OwnPieces.clear(); // the next mission can bring other ODFs
            g_Prewarm.firstTick = 0;
            g_Prewarm.lastPeriodicTick = 0;
            g_Prewarm.periodicAborted = false;
            g_Prewarm.nextPass = 0;
            g_Prewarm.seen.clear();
            g_Prewarm.partsNext.clear();
            g_Prewarm.ResetPassStats();
            g_Prewarm.slowCallsLogged = 0;
            g_PartTrees.clear(); // a mission load can swap a mesh's part tree
        }

        // destroyAllEntities. On an in-mission load the run state is already
        // RUN_STARTED before the old world is torn down, so passes may have run
        // against meshes of the world that is ending; start them over.
        void NotifyFracturePrewarmSceneEntitiesDestroyed()
        {
            NotifyFracturePrewarmMissionRunState(g_Prewarm.running);
        }

        bool IsSkinnedGibsEnabled()
        {
            InitializeConfig();
            return g_Config.enabled;
        }

        bool IsFractureEnabled()
        {
            InitializeConfig();
            return g_Config.fractureEnabled;
        }

        bool IsSkinnedGibSuppressedChunk(const uint8_t* objectBytes, const void* geomRef)
        {
            if (!objectBytes || g_Suppressed.empty())
                return false;
            for (const SuppressedChunk& chunk : g_Suppressed)
                if (chunk.object == objectBytes && chunk.geom == geomRef)
                    return true;
            return false;
        }

        // Called only when stock chunks were thrown; shedCount 0 means their
        // geo names are unknown, which stays sticky for this craft.
        void SkinnedGibsNotePartialFragment(void* obj76, const char* const* shedGeoms, size_t shedCount)
        {
            if (!obj76 || (!IsSkinnedGibsEnabled() && !IsFractureEnabled()))
                return;
            void* gameObject = nullptr;
            if (!TryGetGameObjectFromObj76(obj76, gameObject) || !gameObject)
                return;
            const DWORD now = GetTickCount();
            ExpirePartialFragmented(now);
            const auto addShed = [&](std::vector<std::string>& into) {
                for (size_t index = 0; shedGeoms && index < shedCount; ++index)
                    if (shedGeoms[index] && shedGeoms[index][0] &&
                        std::find(into.begin(), into.end(), shedGeoms[index]) == into.end())
                        into.emplace_back(shedGeoms[index]);
            };
            for (PartialFragmentedEntry& e : g_PartialFragmented)
            {
                if (e.gameObject == gameObject && e.obj76 == obj76)
                {
                    e.tick = now;  // a later partial walk of the same craft
                    e.shedUnknown = e.shedUnknown || shedCount == 0;
                    addShed(e.shedGeoms);
                    return;
                }
            }
            if (g_PartialFragmented.size() >= kMaxPartialFragmented)
                g_PartialFragmented.erase(g_PartialFragmented.begin());
            g_PartialFragmented.push_back({gameObject, obj76, now, {}, shedCount == 0});
            addShed(g_PartialFragmented.back().shedGeoms);
            if ((g_TraceChunkRender || g_TraceChunkEffectRuntime) && AcquireChunkLogSlot())
                LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] partial fragment noted obj=%p go=%p\n", obj76, gameObject);
        }

        namespace
        {
            // Asked once per death, cached per ODF name until the mission ends.
            bool UnitThrowsOwnPieces(void* obj76)
            {
                static const bool s_disabled = EnvFlagEnabled("OPENSHIM_DISABLE_OWN_DEATH_PIECES");
                void* gameObject = nullptr;
                char odf[16] = {};
                if (s_disabled || !TryGetGameObjectFromObj76(obj76, gameObject) || !gameObject ||
                    !TryGetCraftOdfName(gameObject, odf, sizeof(odf)))
                {
                    return false;
                }
                const std::string name(odf);
                const auto known = g_OwnPieces.find(name);
                if (known != g_OwnPieces.end())
                    return known->second;
                const bool own = OwnDeathPieces::UnitThrowsPieces(name, [](const std::string& item, std::string& text) {
                    return OdfReadItemText((item + ".odf").c_str(), text);
                });
                g_OwnPieces.emplace(name, own);
                if (own)
                    Log(L"[CHUNKMESH] %hs.odf throws its own death pieces; OpenShim's are left out for it\n", odf);
                return own;
            }
        }

        bool SkinnedGibsBeginFullFragment(void* chunkEffect, void* obj76, const float* velocity)
        {
            g_Capture.active = false;
            g_Capture.withhold = false;
            if (!obj76 || !chunkEffect)
                return false;
            if (UnitThrowsOwnPieces(obj76))
            {
                // The dead body is hidden as for a cut; only the pieces differ.
                void* gameObject = nullptr;
                void* bridge = nullptr;
                void* entity = nullptr;
                char className[64] = {};
                if (GetDeathApi().usable && TryGetGameObjectFromObj76(obj76, gameObject) && gameObject &&
                    ReadPointerSafe(gameObject, kGameObjectRenderBridgeOffset, bridge))
                {
                    ReadPointerSafe(bridge, kRenderBridgeWorldEntityOffset, entity);
                }
                g_Capture.fracture =
                    !gameObject ||
                    std::strcmp(TryGetRttiClassName(gameObject, className, sizeof(className)), kPersonRtti) != 0;
                g_Capture.withhold = true;
                g_Capture.entity = LooksLikeOgreObject(entity) ? entity : nullptr;
                g_Capture.chunkEffect = chunkEffect;
                g_Capture.chunkCountBefore = 0;
                TryReadChunkEffectCount(reinterpret_cast<const uint8_t*>(chunkEffect), g_Capture.chunkCountBefore);
                g_Capture.active = true;
                return true;
            }
            const bool gibsOn = IsSkinnedGibsEnabled(), fractureOn = IsFractureEnabled();
            if (!gibsOn && !fractureOn)
                return false;

            // Only a whole body: the root handed to FullFragmentObject must be
            // the object's own tree. Persons become limb gibs; anything else
            // is a fracture candidate (a craft or building without a turret part).
            void* gameObject = nullptr;
            if (!TryGetGameObjectFromObj76(obj76, gameObject) || !gameObject)
                return false;
            // Taken first so the record never outlives this death.
            std::vector<std::string> shedGeoms;
            const bool partialFragmented = TakePartialFragmented(gameObject, obj76, shedGeoms);
            char className[64] = {};
            const bool person = std::strcmp(TryGetRttiClassName(gameObject, className, sizeof(className)), kPersonRtti) == 0;
            if (person ? !gibsOn : !fractureOn)
                return false;
            void* liveObj76 = nullptr;
            if (!TryGetGameObjectObj76(gameObject, liveObj76) || liveObj76 != obj76)
                return false;

            const OgreDeathApi& api = GetDeathApi();
            void* bridge = nullptr;
            void* entity = nullptr;
            if (!api.usable || !ReadPointerSafe(gameObject, kGameObjectRenderBridgeOffset, bridge) ||
                !ReadPointerSafe(bridge, kRenderBridgeWorldEntityOffset, entity) || !LooksLikeOgreObject(entity))
            {
                return false;
            }

            DeathCapture& capture = g_Capture;
            capture.entity = entity;
            capture.chunkEffect = chunkEffect;
            capture.fracture = !person;
            capture.boneCount = 0;
            capture.model = {};
            if (!TryCaptureEntityMeshIdentity(entity, capture.meshName, sizeof(capture.meshName), capture.group,
                                              sizeof(capture.group)))
            {
                return false;
            }
            if (!person && HasTurretPart(obj76))
            {
                LogTurretSkipOnce(capture.meshName);
                return false;
            }
            // Without the shed names a cut would throw those parts twice.
            if (!person && partialFragmented && shedGeoms.empty())
            {
                LogPartialSkipOnce(capture.meshName);
                return false;
            }
            if (!person && partialFragmented)
                LogPartialCutOnce(capture.meshName, shedGeoms);

            // A person needs its skeleton; a fracture model may have none.
            if (!CaptureNodeAndBones(api, bridge, entity, capture, person))
                return false;
            ReadVelocitySafe(velocity, capture.velocity);

            // The split is cached per model; the first death of a new model
            // pays for it here, once. A fracture model too small to cut
            // is a cached negative: nothing more happens on its deaths.
            const bool prepared = person ? PrepareSkinnedGibPayloads(capture.meshName, capture.group, capture.model)
                                         : PrepareFracturePayloads(capture.meshName, capture.group, capture.model,
                                                                   false, shedGeoms);
            if (!prepared || capture.model.pieces.empty())
                return false;

            capture.chunkCountBefore = 0;
            TryReadChunkEffectCount(reinterpret_cast<const uint8_t*>(chunkEffect), capture.chunkCountBefore);
            capture.active = true;
            return true;
        }

        namespace
        {
            void SilenceSuppressedPersonChunkSafe(const uint8_t* objectBytes)
            {
                if (!objectBytes)
                    return;
                __try
                {
                    auto* mutableBytes = const_cast<uint8_t*>(objectBytes);
                    // Clear smoke-trail flag (+0x14 bit 0x08) so invisible person chunks
                    // do not emit grey/black vehicle smoke puffs while flying.
                    *reinterpret_cast<uint32_t*>(mutableBytes + 0x14) &= ~0x08u;
                    // Zero radius (+0xAC) so ChunkEffect::Simulate does not spawn a
                    // phantom xsecxpla fireball when the invisible chunk settles.
                    *reinterpret_cast<float*>(mutableBytes + 0xAC) = 0.0f;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }
        }

        void SkinnedGibsEndFullFragment(void* chunkEffect)
        {
            DeathCapture& capture = g_Capture;
            if (!capture.active || chunkEffect != capture.chunkEffect)
            {
                capture.active = false;
                return;
            }
            capture.active = false;

            const size_t spawned = capture.withhold ? 0 : SpawnFromCapture(capture);
            if (!spawned && !capture.withhold)
                return;

            // The legacy chunks this call created for the body keep running in
            // the engine; only their proxy rendering is withheld.
            const auto* bytes = reinterpret_cast<const uint8_t*>(chunkEffect);
            uint32_t countAfter = capture.chunkCountBefore;
            size_t suppressed = 0;
            if (TryReadChunkEffectCount(bytes, countAfter) && countAfter > capture.chunkCountBefore &&
                countAfter <= 0x400)
            {
                for (uint32_t index = capture.chunkCountBefore; index < countAfter; ++index)
                {
                    ChunkEffectActiveEntry entry = {};
                    if (!TryReadChunkEffectEntry(bytes, index, entry) || !entry.objectBytes)
                        continue;
                    const void* geom = nullptr;
                    TryReadChunkGeomIdentity(entry.objectBytes, geom, nullptr, 0);
                    if (!capture.fracture && g_Config.goreEnabled)
                        SilenceSuppressedPersonChunkSafe(entry.objectBytes);
                    if (g_Suppressed.size() < kMaxSuppressedChunks)
                    {
                        g_Suppressed.push_back({entry.objectBytes, geom});
                        ++suppressed;
                    }
                }
            }
            HideEntitySafe(GetDeathApi(), capture.entity);
            capture.entity = nullptr;
            if (g_Config.trace)
            {
                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS]   body hidden, %zu legacy chunk(s) left undrawn\n",
                                   suppressed);
            }
        }

        bool SkinnedGibsReplacePartialChunk(void* chunkEffect, void* obj76, const char* geomName,
                                            uint32_t createdIndex, const float* velocity,
                                            const char* const* shedGeoms, size_t shedCount, bool shedIncomplete)
        {
            InitializeConfig();
            if (!chunkEffect || !obj76 || !geomName || !geomName[0])
                return false;
            if (UnitThrowsOwnPieces(obj76))
            {
                // The unit's ODF brings this part too: draw neither a cut of it
                // nor the engine's fragment.
                ChunkEffectActiveEntry own = {};
                if (TryReadChunkEffectEntry(reinterpret_cast<const uint8_t*>(chunkEffect), createdIndex, own) &&
                    own.objectBytes && g_Suppressed.size() < kMaxSuppressedChunks)
                {
                    const void* geom = nullptr;
                    TryReadChunkGeomIdentity(own.objectBytes, geom, nullptr, 0);
                    g_Suppressed.push_back({own.objectBytes, geom});
                }
                return true;
            }
            if (!g_Config.perPart)
                return false;
            if (IsNetGameSession())
            {
                LogPerPartOutcome("?", geomName, "skipped=mp");
                return false;
            }
            if (!g_Config.fractureEnabled)
            {
                LogPerPartOutcome("?", geomName, "skipped=off");
                return false;
            }
            void* gameObject = nullptr;
            void* liveObj76 = nullptr;
            if (!TryGetGameObjectFromObj76(obj76, gameObject) || !gameObject ||
                !TryGetGameObjectObj76(gameObject, liveObj76) || liveObj76 != obj76)
            {
                LogPerPartOutcome("?", geomName, "skipped=nocapture");
                return false;
            }
            char className[64] = {};
            if (std::strcmp(TryGetRttiClassName(gameObject, className, sizeof(className)), kPersonRtti) == 0)
            {
                LogPerPartOutcome("?", geomName, "skipped=person");
                return false;
            }

            const OgreDeathApi& api = GetDeathApi();
            void* bridge = nullptr;
            void* entity = nullptr;
            DeathCapture& capture = g_PartCapture;
            capture.active = false;
            capture.entity = nullptr;
            capture.chunkEffect = chunkEffect;
            capture.fracture = true;
            capture.boneCount = 0;
            capture.model = {};
            capture.chunkCountBefore = createdIndex;
            capture.velocity = {};
            if (!api.usable || !ReadPointerSafe(gameObject, kGameObjectRenderBridgeOffset, bridge) ||
                !ReadPointerSafe(bridge, kRenderBridgeWorldEntityOffset, entity) || !LooksLikeOgreObject(entity) ||
                !TryCaptureEntityMeshIdentity(entity, capture.meshName, sizeof(capture.meshName), capture.group,
                                              sizeof(capture.group)))
            {
                LogPerPartOutcome("?", geomName, "skipped=nocapture");
                return false;
            }
            capture.entity = entity;
            if (HasTurretPart(obj76))
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=turret");
                return false;
            }
            if (!CaptureNodeAndBones(api, bridge, entity, capture, false))
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=nocapture");
                return false;
            }
            // Parts thrown earlier in this walk stay out of the cut; one that
            // could not be named, or a name with no bone, fails closed.
            // Earlier walks (an earlier partial kill of the same craft) count
            // too, since their parts are already gone from the hull.
            std::vector<std::string> excludes;
            if (!PeekPartialFragmented(gameObject, obj76, excludes))
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=unknownshed");
                return false;
            }
            bool matched = !shedIncomplete && CapturedBoneNamed(capture, geomName);
            for (size_t index = 0; matched && index < excludes.size(); ++index)
                matched = CapturedBoneNamed(capture, excludes[index].c_str());
            for (size_t index = 0; matched && shedGeoms && index < shedCount; ++index)
            {
                if (!shedGeoms[index] || !shedGeoms[index][0])
                    continue;
                matched = CapturedBoneNamed(capture, shedGeoms[index]);
                if (std::find(excludes.begin(), excludes.end(), shedGeoms[index]) == excludes.end())
                    excludes.emplace_back(shedGeoms[index]);
            }
            if (!matched)
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=unmatched");
                return false;
            }
            if (const std::vector<PartNode>* tree = FindPartTree(capture.meshName))
                KeepSubtreeExcludes(*tree, geomName, excludes);
            else
                KeepSubtreeExcludes(CollectPartTree(obj76), geomName, excludes);
            ReadVelocitySafe(velocity, capture.velocity);

            size_t& spent = PerPartPiecesSpent(gameObject);
            const size_t cap = PerPartKillCap();
            if (spent >= cap)
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=cap");
                return false;
            }

            // Cached per model and part; a part too small to cut is a cached
            // negative and its stock chunk is left alone. A cache miss cuts
            // synchronously, so at most one cold cut runs per 30 ms: a burst of
            // cold parts in one frame keeps its stock chunks instead of
            // stacking cuts into a hitch.
            const std::vector<std::string> includes = {std::string(geomName)};
            bool prepared = PrepareFracturePayloads(capture.meshName, capture.group, capture.model, true,
                                                    excludes, includes);
            if (!prepared)
            {
                static std::chrono::steady_clock::time_point lastColdCut{};
                const auto now = std::chrono::steady_clock::now();
                if (lastColdCut != std::chrono::steady_clock::time_point{} &&
                    now - lastColdCut < std::chrono::milliseconds(30))
                {
                    LogPerPartOutcome(capture.meshName, geomName, "skipped=cold");
                    return false;
                }
                prepared = PrepareFracturePayloads(capture.meshName, capture.group, capture.model, false,
                                                   excludes, includes);
                // A cached negative also misses the cachedOnly probe; only a
                // call that actually cut (took real time) starts the window.
                const auto done = std::chrono::steady_clock::now();
                if (done - now >= std::chrono::milliseconds(1))
                    lastColdCut = done;
            }
            if (!prepared || capture.model.pieces.empty())
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=small");
                return false;
            }
            if (spent + capture.model.pieces.size() > cap)
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=cap");
                return false;
            }
            // Only this part's stock chunk is withheld from drawing; the hull
            // keeps rendering. Check it can be withheld before spawning, or
            // both the pieces and the stock chunk would draw.
            const auto* bytes = reinterpret_cast<const uint8_t*>(chunkEffect);
            ChunkEffectActiveEntry entry = {};
            if (!TryReadChunkEffectEntry(bytes, createdIndex, entry) || !entry.objectBytes ||
                g_Suppressed.size() >= kMaxSuppressedChunks)
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=nosuppress");
                return false;
            }
            const size_t spawned = SpawnFromCapture(capture);
            if (!spawned)
            {
                LogPerPartOutcome(capture.meshName, geomName, "skipped=spawn");
                return false;
            }
            const void* geom = nullptr;
            TryReadChunkGeomIdentity(entry.objectBytes, geom, nullptr, 0);
            g_Suppressed.push_back({entry.objectBytes, geom});
            spent += spawned;
            char outcome[32] = {};
            _snprintf_s(outcome, _TRUNCATE, "pieces=%zu", spawned);
            LogPerPartOutcome(capture.meshName, geomName, outcome);
            return true;
        }

        namespace
        {
            void ProbeReleasedGibSlots(); // trace only; defined with the render probe
        }

        void TickSkinnedGibs(void* chunkEffect, float dt)
        {
            // Before the gate: units that throw their own pieces fill the list
            // with gibs and fracture both off. Returns at once when it is empty.
            PruneSuppressed(chunkEffect);
            if (!IsSkinnedGibsEnabled() && !IsFractureEnabled())
                return;
            GibProfileScope profile(g_Config.profile, L"tick", g_TickProfileWindow);
            // Same thread and context as the fracture spawn it prepares for.
            TickFracturePrewarm();
            profile.SetPoolCounts(g_ActiveCount, g_Slots.size());
            // Dust and blood gore outlive the piece that threw them: keep ticking until gone.
            if (!g_ActiveCount && !g_Dust.count && !g_Dust.drawn && !HasLiveGore())
                return;
            if (IsPauseMenuOpen())
                return;
            if (!std::isfinite(dt))
                return;
            dt = std::clamp(dt, 0.0f, kTuning.maxStep);
            if (dt <= 0.0f)
                return;

            void* const sceneManager = GetOgreSceneManagerRuntime();
            const FnTerrainHeightAt terrain = ResolveTerrainHeight();
            // Draw distance: one camera read per tick, only when the cull is on.
            float camera[3] = {};
            float fovY = 0.0f;
            const bool cameraKnown = g_Config.drawDistance > 0 && TryGetMainViewCamera(camera, &fovY);
            const float zoom = PoolDrawDistance::ZoomDistanceScale(fovY);
            SinkOldestWhenNearlyFull(sceneManager);
            AdvanceDust(dt);
            AdvanceGore(dt, terrain);
            void* const viewCamera = GetMainViewCameraObject();
            for (GibSlot& slot : g_Slots)
            {
                if (!slot.active)
                    continue;
                if (!SceneMatches(slot, sceneManager))
                {
                    ForgetSlot(slot);
                    continue;
                }
                // Last tick's frustum (planes from the last render). A piece
                // hidden by the draw-distance cull is out of view.
                bool visible = true;
                if (slot.distanceCulled)
                    visible = false;
                else if (viewCamera)
                {
                    const float center[3] = {slot.position.x, slot.position.y, slot.position.z};
                    const float scale = std::max({std::fabs(slot.scale.x), std::fabs(slot.scale.y), std::fabs(slot.scale.z)});
                    // Padded: a piece at the screen edge, or one whose mesh
                    // sits off its node origin, still counts as in view.
                    const float padded = std::max(slot.radius * scale, 0.05f) * 1.5f + 1.0f;
                    if (profile.Enabled())
                        profile.CountCameraTest();
                    if (!IsSphereInCameraView(viewCamera, center, padded, visible))
                        visible = true;
                }
                slot.inView = visible;
                slot.seen = slot.seen || visible;
                const bool wasResting = slot.settled && !slot.sinking;
                if (profile.Enabled())
                    profile.CountStep();
                if (!StepGib(slot, dt, terrain))
                {
                    ++g_ExitCounts[g_LastExit];
                    if (g_Config.trace)
                        LogChunkDiagnostic("skinnedgibs",
                                           L"[SKINNEDGIBS] release serial=%llu mesh=%hs why=%hs pos=(%.2f, %.2f, %.2f)\n",
                                           static_cast<unsigned long long>(slot.serial), slot.mesh.c_str(),
                                           kExitNames[g_LastExit], static_cast<double>(slot.position.x),
                                           static_cast<double>(slot.position.y), static_cast<double>(slot.position.z));
                    ReleaseSlot(slot);
                    continue;
                }
                if (slot.sinking && slot.metal)
                    DustForSinkingPiece(slot, dt, terrain);
                TrailBloodFromGib(slot, dt, terrain);
                const float at[3] = {slot.position.x, slot.position.y, slot.position.z};
                const PoolDrawDistance::Transition cull = PoolDrawDistance::Decide(
                    slot.distanceCulled, cameraKnown, cameraKnown ? PoolDrawDistance::DistanceSquared(at, camera) * zoom * zoom : 0.0f,
                    g_Config.drawDistance);
                if (cull == PoolDrawDistance::Transition::Hide)
                {
                    HideShimOwnedEntity(slot.entity);
                    slot.distanceCulled = true;
                }
                if (slot.distanceCulled && cull != PoolDrawDistance::Transition::Show)
                    continue; // hidden: the transform is pushed when it is shown
                const bool show = cull == PoolDrawDistance::Transition::Show;
                if (!show && wasResting && slot.settled && !slot.sinking)
                    continue; // nothing moved
                const float position[3] = {slot.position.x, slot.position.y, slot.position.z};
                const float quat[4] = {slot.orientation.w, slot.orientation.x, slot.orientation.y, slot.orientation.z};
                // Only a sinking piece changes scale; others keep the spawn scale.
                const float crumble = CrumbleFactor(slot);
                const float scale[3] = {slot.scale.x * crumble, slot.scale.y * crumble, slot.scale.z * crumble};
                if (profile.Enabled())
                    profile.CountTransform();
                if (!SetShimOwnedObjectTransform(slot.node, slot.entity, position, quat, slot.sinking ? scale : nullptr))
                    ForgetSlot(slot);
                else if (show)
                    slot.distanceCulled = false;
            }
            // One push of every live puff into the dust BillboardSet, and all gore layers.
            PushDust(sceneManager);
            PushGore(sceneManager, cameraKnown, camera, zoom);

            // Cumulative exit summary, once a second of sim time, trace only.
            static float s_summaryClock = 0.0f;
            s_summaryClock += dt;
            if (g_Config.trace && s_summaryClock >= 1.0f)
            {
                s_summaryClock = 0.0f;
                wchar_t exits[256] = {};
                size_t used = 0;
                for (int i = 0; i < kExitCount && used < _countof(exits); ++i)
                {
                    const int n = _snwprintf_s(exits + used, _countof(exits) - used, _TRUNCATE, L" %hs=%u", kExitNames[i],
                                               g_ExitCounts[i]);
                    if (n < 0)
                        break;
                    used += static_cast<size_t>(n);
                }
                LogChunkDiagnostic("skinnedgibs",
                                   L"[SKINNEDGIBS] leave: active=%zu sinkStarts=%u dust=%u live=%zu camera=%u exits:%ls\n",
                                   g_ActiveCount, g_SinkStarts, g_DustEmitted, g_Dust.count, viewCamera ? 1u : 0u,
                                   exits);
                ProbeReleasedGibSlots();
            }
        }

        namespace
        {
            // ---- Render probe (TraceSkinnedGibs only) -------------------------
            // Once a second, report what Ogre itself thinks of one live gib:
            // visibility, scene membership, queue group, and per sub-entity
            // whether its material has a technique for the active scheme. Read
            // only; every call is SEH-guarded.
            struct GibProbeApi
            {
                bool(__thiscall* isVisible)(void*) = nullptr;
                bool(__thiscall* isInScene)(void*) = nullptr;
                uint8_t(__thiscall* queueGroup)(void*) = nullptr;
                uint32_t(__thiscall* visibilityFlags)(void*) = nullptr;
                void*(__thiscall* parentNode)(void*) = nullptr;
                const OgreVector3*(__thiscall* derivedPosition)(void*) = nullptr;
                const OgreVector3*(__thiscall* derivedScale)(void*) = nullptr;
                unsigned(__thiscall* numSubEntities)(void*) = nullptr;
                void*(__thiscall* subEntity)(void*, unsigned) = nullptr;
                bool(__thiscall* subVisible)(void*) = nullptr;
                const std::string*(__thiscall* subMaterialName)(void*) = nullptr;
                void* const*(__thiscall* subMaterial)(void*) = nullptr; // SharedPtr: rep first
                bool(__thiscall* resourceLoaded)(void*) = nullptr;
                void*(__thiscall* bestTechnique)(void*, unsigned short, const void*) = nullptr;
            };

            const GibProbeApi& GetGibProbeApi()
            {
                static GibProbeApi api;
                static bool resolved = false;
                if (resolved)
                    return api;
                resolved = true;
                api.isVisible = ResolveOgreProc<decltype(api.isVisible)>("?isVisible@MovableObject@Ogre@@UBE_NXZ");
                api.isInScene = ResolveOgreProc<decltype(api.isInScene)>("?isInScene@MovableObject@Ogre@@UBE_NXZ");
                api.queueGroup =
                    ResolveOgreProc<decltype(api.queueGroup)>("?getRenderQueueGroup@MovableObject@Ogre@@UBEEXZ");
                api.visibilityFlags =
                    ResolveOgreProc<decltype(api.visibilityFlags)>("?getVisibilityFlags@MovableObject@Ogre@@UBEIXZ");
                api.parentNode = ResolveOgreProc<decltype(api.parentNode)>(
                    "?getParentSceneNode@MovableObject@Ogre@@UBEPAVSceneNode@2@XZ");
                api.derivedPosition =
                    ResolveOgreProc<decltype(api.derivedPosition)>("?_getDerivedPosition@Node@Ogre@@UBEABVVector3@2@XZ");
                api.derivedScale =
                    ResolveOgreProc<decltype(api.derivedScale)>("?_getDerivedScale@Node@Ogre@@UBEABVVector3@2@XZ");
                api.numSubEntities =
                    ResolveOgreProc<decltype(api.numSubEntities)>("?getNumSubEntities@Entity@Ogre@@QBEIXZ");
                api.subEntity =
                    ResolveOgreProc<decltype(api.subEntity)>("?getSubEntity@Entity@Ogre@@QBEPAVSubEntity@2@I@Z");
                api.subVisible = ResolveOgreProc<decltype(api.subVisible)>("?isVisible@SubEntity@Ogre@@UBE_NXZ");
                api.subMaterialName = ResolveOgreProc<decltype(api.subMaterialName)>(
                    "?getMaterialName@SubEntity@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                api.subMaterial = ResolveOgreProc<decltype(api.subMaterial)>(
                    "?getMaterial@SubEntity@Ogre@@UBEABV?$SharedPtr@VMaterial@Ogre@@@2@XZ");
                api.resourceLoaded = ResolveOgreProc<decltype(api.resourceLoaded)>("?isLoaded@Resource@Ogre@@UBE_NXZ");
                api.bestTechnique = ResolveOgreProc<decltype(api.bestTechnique)>(
                    "?getBestTechnique@Material@Ogre@@QAEPAVTechnique@2@GPBVRenderable@2@@Z");
                return api;
            }

            struct GibProbeSub
            {
                char material[64] = {};
                int visible = -1;
                int hasMaterial = -1;
                int loaded = -1;
                int hasTechnique = -1;
            };

            struct GibProbeResult
            {
                int visible = -1;
                int inScene = -1;
                int queueGroup = -1;
                uint32_t flags = 0;
                int hasNode = -1;
                float position[3] = {};
                float scale[3] = {};
                unsigned subCount = 0;
                GibProbeSub subs[4];
                bool faulted = false;
            };

            void ProbeGibEntitySeh(void* entity, const GibProbeApi& api, GibProbeResult& out)
            {
                __try
                {
                    if (api.isVisible)
                        out.visible = api.isVisible(entity) ? 1 : 0;
                    if (api.isInScene)
                        out.inScene = api.isInScene(entity) ? 1 : 0;
                    if (api.queueGroup)
                        out.queueGroup = api.queueGroup(entity);
                    if (api.visibilityFlags)
                        out.flags = api.visibilityFlags(entity);
                    void* node = api.parentNode ? api.parentNode(entity) : nullptr;
                    out.hasNode = node ? 1 : 0;
                    if (node && api.derivedPosition)
                    {
                        const OgreVector3* p = api.derivedPosition(node);
                        out.position[0] = p->x;
                        out.position[1] = p->y;
                        out.position[2] = p->z;
                    }
                    if (node && api.derivedScale)
                    {
                        const OgreVector3* v = api.derivedScale(node);
                        out.scale[0] = v->x;
                        out.scale[1] = v->y;
                        out.scale[2] = v->z;
                    }
                    if (!api.numSubEntities || !api.subEntity)
                        return;
                    out.subCount = api.numSubEntities(entity);
                    for (unsigned i = 0; i < out.subCount && i < 4; ++i)
                    {
                        void* sub = api.subEntity(entity, i);
                        GibProbeSub& r = out.subs[i];
                        if (!sub)
                            continue;
                        if (api.subVisible)
                            r.visible = api.subVisible(sub) ? 1 : 0;
                        if (api.subMaterialName)
                            strncpy_s(r.material, api.subMaterialName(sub)->c_str(), _TRUNCATE);
                        void* material = nullptr;
                        if (api.subMaterial)
                        {
                            void* const* ptr = api.subMaterial(sub);
                            material = ptr ? *ptr : nullptr;
                            r.hasMaterial = material ? 1 : 0;
                        }
                        if (material && api.resourceLoaded)
                            r.loaded = api.resourceLoaded(material) ? 1 : 0;
                        if (material && api.bestTechnique)
                            r.hasTechnique = api.bestTechnique(material, 0, sub) ? 1 : 0;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out.faulted = true;
                }
            }

            uint32_t g_LastProbeTick = 0;
            uint32_t g_SubmitCalls = 0;
            uint32_t g_SubmitEntities = 0;

            void MaybeProbeGibRendering(const GibSlot& slot)
            {
                const uint32_t now = GetTickCount();
                if (now - g_LastProbeTick < 1000)
                    return;
                g_LastProbeTick = now;
                GibProbeResult r;
                ProbeGibEntitySeh(slot.entity, GetGibProbeApi(), r);
                LogChunkDiagnostic(
                    "skinnedgibs",
                    L"[SKINNEDGIBS] probe mesh=%hs visible=%d inScene=%d group=%d flags=0x%08X node=%d "
                    L"nodePos=(%.2f, %.2f, %.2f) nodeScale=(%.2f, %.2f, %.2f) subs=%u submits/s=%u entities/s=%u fault=%u\n",
                    slot.mesh.c_str(), r.visible, r.inScene, r.queueGroup, r.flags, r.hasNode,
                    static_cast<double>(r.position[0]), static_cast<double>(r.position[1]),
                    static_cast<double>(r.position[2]), static_cast<double>(r.scale[0]),
                    static_cast<double>(r.scale[1]), static_cast<double>(r.scale[2]), r.subCount, g_SubmitCalls,
                    g_SubmitEntities, r.faulted ? 1u : 0u);
                for (unsigned i = 0; i < r.subCount && i < 4; ++i)
                {
                    const GibProbeSub& sub = r.subs[i];
                    LogChunkDiagnostic("skinnedgibs",
                                       L"[SKINNEDGIBS] probe   sub%u material=%hs visible=%d hasMaterial=%d loaded=%d "
                                       L"bestTechnique=%d\n",
                                       i, sub.material, sub.visible, sub.hasMaterial, sub.loaded, sub.hasTechnique);
                }
                g_SubmitCalls = 0;
                g_SubmitEntities = 0;
            }

            // A released slot must be hidden and parked far below the world.
            // Report any that Ogre still draws, or that sits anywhere else.
            void ProbeReleasedGibSlots()
            {
                unsigned reported = 0;
                for (const GibSlot& slot : g_Slots)
                {
                    if (slot.active || !slot.entity || reported >= 4)
                        continue;
                    GibProbeResult r;
                    ProbeGibEntitySeh(slot.entity, GetGibProbeApi(), r);
                    if (r.visible != 1 && r.position[1] < -50000.0f && !r.faulted)
                        continue;
                    ++reported;
                    LogChunkDiagnostic(
                        "skinnedgibs",
                        L"[SKINNEDGIBS] released slot still live: serial=%llu mesh=%hs visible=%d inScene=%d "
                        L"nodePos=(%.2f, %.2f, %.2f) nodeScale=(%.3f, %.3f, %.3f) fault=%u\n",
                        static_cast<unsigned long long>(slot.serial), slot.mesh.c_str(), r.visible, r.inScene,
                        static_cast<double>(r.position[0]), static_cast<double>(r.position[1]),
                        static_cast<double>(r.position[2]), static_cast<double>(r.scale[0]),
                        static_cast<double>(r.scale[1]), static_cast<double>(r.scale[2]), r.faulted ? 1u : 0u);
                }
            }
        }

        bool IsSkinnedGibEntity(const void* entity)
        {
            if (!entity)
                return false;
            for (const GibSlot& slot : g_Slots)
            {
                if (slot.active && slot.entity == entity)
                    return true;
            }
            return false;
        }

        void SubmitSkinnedGibsToRenderQueue(void* renderQueue)
        {
            if (!renderQueue || (!IsSkinnedGibsEnabled() && !IsFractureEnabled()))
                return;
            GibProfileScope profile(g_Config.profile, L"submit", g_SubmitProfileWindow);
            profile.SetPoolCounts(g_ActiveCount, g_Slots.size());
            if (!g_ResourcePrimeAttempted)
            {
                // Register the payload group before the first death so that
                // death does not also pay for resource-group initialisation.
                g_ResourcePrimeAttempted = true;
                const bool ready = EnsureSkinnedGibResourceLocations();
                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] payload resources ready=%u\n", ready ? 1u : 0u);
            }
            const bool manualSubmit = ShimPoolManualSubmitEnabled();
            profile.SetSubmitMode(manualSubmit);
            if (!manualSubmit)
                return; // Ogre's scene traversal already queues every active gib.
            if (!g_ActiveCount)
                return;
            void* const sceneManager = GetOgreSceneManagerRuntime();
            ++g_SubmitCalls;
            bool probed = false;
            for (GibSlot& slot : g_Slots)
            {
                if (!slot.active || !slot.entity || slot.distanceCulled || !SceneMatches(slot, sceneManager))
                    continue;
                if (g_PoolSubmitCensusEnabled)
                    NotePoolManualSubmit(false);
                ++g_SubmitEntities;
                if (profile.Enabled())
                    profile.CountEntityAttempt();
                if (g_Config.trace && !probed)
                {
                    probed = true;
                    MaybeProbeGibRendering(slot);
                }
                if (!SubmitShimOwnedEntityToRenderQueue(slot.sceneManager, slot.entity, renderQueue))
                {
                    if (AcquireGibLogSlot())
                    {
                        LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] dropped faulting gib entity=0x%08X mesh=%hs\n",
                                           static_cast<uint32_t>(reinterpret_cast<uintptr_t>(slot.entity)),
                                           slot.mesh.c_str());
                    }
                    ForgetSlot(slot);
                }
            }
        }

        void ForgetSkinnedGibSceneResources(const wchar_t* reason)
        {
            ForgetAll(reason);
        }

        void DestroySkinnedGibSceneObjects(void* sceneManager, const wchar_t* reason)
        {
            // Every mission end runs SceneManager::destroyAllEntities, which
            // frees the hidden pool entities DeactivateSkinnedGibs kept for
            // reuse. Destroy them with their nodes first, then forget them.
            // Another scene manager's teardown leaves the pool alone.
            // destroyAllEntities spares billboard sets, so the dust set would
            // outlive the mission in a live scene: destroy it here as well.
            if (g_Dust.set && g_Dust.sceneManager == sceneManager)
            {
                if (!DestroyDustSetSeh(ResolveDustOgreApi(), sceneManager, g_Dust.set))
                    DisableDust(L"BillboardSet destroy faulted");
                ForgetDust();
            }
            DestroyGoreSceneObjects(sceneManager);
            bool matched = false;
            for (GibSlot& slot : g_Slots)
            {
                if (SceneMatches(slot, sceneManager))
                {
                    DestroyShimOwnedMeshObject(slot.sceneManager, slot.node, slot.entity);
                    matched = true;
                }
            }
            if (matched)
                ForgetAll(reason);
        }

        void DeactivateSkinnedGibs(const wchar_t* reason)
        {
            // Mission left simulation: destroy every shim-owned entity and node
            // instead of retaining them as hidden pool slots. Keeping slots
            // across maps retains generated Ogre mesh resources and is a source
            // of monotonic mission-to-mission private-memory growth.
            size_t forgotten = 0;
            void* sceneManager = GetOgreSceneManagerRuntime();
            for (GibSlot& slot : g_Slots)
            {
                if (slot.sceneManager && slot.sceneManager == sceneManager)
                    DestroyShimOwnedMeshObject(slot.sceneManager, slot.node, slot.entity);
                if (slot.node || slot.entity)
                    ++forgotten;
            }
            g_ActiveCount = 0;
            g_Suppressed.clear();
            g_PartialFragmented.clear();
            g_Capture.active = false;
            g_FailedMeshes.clear();
            g_Slots.clear();
            // Dust too; the set stays for reuse, like the hidden gibs.
            g_Dust.count = 0;
            if (g_Dust.set && g_Dust.drawn && g_Dust.sceneManager == GetOgreSceneManagerRuntime())
            {
                if (ClearDustSetSeh(ResolveDustOgreApi(), g_Dust.set))
                    g_Dust.drawn = false;
                else
                    DisableDust(L"BillboardSet clear faulted");
            }
            ClearGoreOnDeactivate(sceneManager);
            ResetSkinnedGibPayloads();
            if (forgotten)
            {
                LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] forgot %zu gib(s) (%ls)\n", forgotten,
                                   reason ? reason : L"unspecified");
            }
        }

        void EnsureSkinnedGibFleshMaterial(
            const std::filesystem::path& cacheRoot,
            const std::vector<std::filesystem::path>& payloadDirectories)
        {
            if ((!IsSkinnedGibsEnabled() && !IsFractureEnabled() && !g_EnableChunkMeshProxy) || cacheRoot.empty())
                return;
            try
            {
                namespace NC = BZROpenShim::NativeChunks;
                std::error_code ec;
                const auto readHead = [](const std::filesystem::path& path) {
                    std::vector<uint8_t> head(64);
                    std::ifstream in(path, std::ios::binary);
                    in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
                    head.resize(static_cast<size_t>(in.gcount()));
                    return head;
                };
                // Generated material files, each with the same rules. A pack
                // overrides one by shipping the same file name at the top of
                // any chunk payload directory; ours then steps aside (and is
                // removed if an earlier run wrote it), because both in the one
                // resource group would be a duplicate definition. A file in
                // the cache root without our marker is the user's: untouched.
                // Ours is rewritten whenever its version line is stale, so a
                // changed default never lingers behind an old "do not edit" copy.
                // Returns true when the file is overridden or foreign.
                const auto ensureFile = [&](const char* file, const char* marker, const std::string& header,
                                            const std::string& script, bool& wrote) {
                    wrote = false;
                    const auto ours = cacheRoot / file;
                    for (const auto& directory : payloadDirectories)
                    {
                        if (std::filesystem::equivalent(directory, cacheRoot, ec) && !ec)
                            continue;
                        ec.clear();
                        if (std::filesystem::is_regular_file(directory / file, ec) && !ec)
                        {
                            std::ifstream existing(ours);
                            std::string first;
                            if (existing && std::getline(existing, first) && first.rfind(marker, 0) == 0)
                            {
                                existing.close();
                                std::filesystem::remove(ours, ec);
                            }
                            LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] flesh material %hs overridden by %hs\n",
                                               file, (directory / file).string().c_str());
                            return true;
                        }
                        ec.clear();
                    }
                    bool current = false;
                    if (std::filesystem::exists(ours, ec))
                    {
                        std::ifstream existing(ours);
                        std::string first;
                        std::getline(existing, first);
                        while (!first.empty() && (first.back() == '\r' || first.back() == '\n'))
                            first.pop_back();
                        if (first.rfind(marker, 0) != 0)
                            return true;
                        current = first == header;
                    }
                    ec.clear();
                    if (current)
                        return false;
                    std::filesystem::create_directories(cacheRoot, ec);
                    std::ofstream output(ours, std::ios::binary | std::ios::trunc);
                    output << script;
                    output.close();
                    wrote = true;
                    LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] wrote generated material %hs ok=%u\n",
                                       ours.string().c_str(), output ? 1u : 0u);
                    return false;
                };
                // The interior material: FractureOnePiece's cut caps and the open-loop caps of
                // native chunk pieces (any model with native chunk meshes active).
                if (IsFractureEnabled() || g_EnableChunkMeshProxy)
                {
                    bool wroteInterior = false;
                    const bool interiorForeign =
                        ensureFile(NC::kFractureInteriorMaterialFile, NC::kFractureInteriorMaterialMarker,
                                   NC::FractureInteriorMaterialHeader(), NC::FractureInteriorMaterialScript(),
                                   wroteInterior);
                    // The maps are DDS files embedded in this DLL (fracture_interior_textures.rc):
                    // written when missing or different, removed (when byte-identical to ours) once
                    // a pack or the user supplies the material. To change the look, override the
                    // material (with its own textures), not these files: a differing copy is rewritten.
                    HMODULE self = nullptr;
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(&EnsureSkinnedGibFleshMaterial), &self);
                    const struct { int id; const char* file; } maps[] = {
                        {IDR_FRACTURE_INTERIOR_DIFFUSE, NC::kFractureInteriorTextureFile},
                        {IDR_FRACTURE_INTERIOR_NORMAL, NC::kFractureInteriorNormalFile},
                        {IDR_FRACTURE_INTERIOR_SPECULAR, NC::kFractureInteriorSpecularFile},
                        {IDR_FRACTURE_INTERIOR_EMISSIVE, NC::kFractureInteriorEmissiveFile}};
                    for (const auto& map : maps)
                    {
                        const HRSRC info = self ? FindResourceA(self, MAKEINTRESOURCEA(map.id), RT_RCDATA) : nullptr;
                        const HGLOBAL handle = info ? LoadResource(self, info) : nullptr;
                        const auto* bytes = handle ? static_cast<const char*>(LockResource(handle)) : nullptr;
                        const DWORD size = info ? SizeofResource(self, info) : 0;
                        if (!bytes || size == 0)
                        {
                            LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] interior texture %hs missing from module\n",
                                               map.file);
                            continue;
                        }
                        const auto path = cacheRoot / map.file;
                        bool same = false;
                        if (std::filesystem::file_size(path, ec) == size && !ec)
                        {
                            std::ifstream in(path, std::ios::binary);
                            std::string existing(size, '\0');
                            in.read(existing.data(), static_cast<std::streamsize>(size));
                            same = in.gcount() == static_cast<std::streamsize>(size) &&
                                   std::memcmp(existing.data(), bytes, size) == 0;
                        }
                        ec.clear();
                        if (interiorForeign)
                        {
                            if (same)
                                std::filesystem::remove(path, ec);
                            ec.clear();
                            continue;
                        }
                        if (same)
                            continue;
                        std::filesystem::create_directories(cacheRoot, ec);
                        ec.clear();
                        std::ofstream out(path, std::ios::binary | std::ios::trunc);
                        out.write(bytes, static_cast<std::streamsize>(size));
                        out.close();
                        LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] wrote interior texture %hs ok=%u\n",
                                           path.string().c_str(), out ? 1u : 0u);
                    }
                    // The procedural TGA of earlier versions.
                    const auto legacy = cacheRoot / NC::kFractureInteriorLegacyTextureFile;
                    if (NC::IsGeneratedGibFleshTga(readHead(legacy)))
                        std::filesystem::remove(legacy, ec);
                    ec.clear();
                }
                // The sink dust material and its generated texture: written
                // when missing or different, the texture removed (when ours)
                // once a pack or the user supplies the material.
                if (IsFractureEnabled())
                {
                    bool wroteDust = false;
                    const bool dustForeign =
                        ensureFile(NC::kFractureDustMaterialFile, NC::kFractureDustMaterialMarker,
                                   NC::FractureDustMaterialHeader(), NC::FractureDustMaterialScript(), wroteDust);
                    const std::vector<uint8_t> tga = NC::FractureDustTextureTga();
                    const auto path = cacheRoot / NC::kFractureDustTextureFile;
                    bool same = false;
                    if (std::filesystem::file_size(path, ec) == tga.size() && !ec)
                    {
                        std::ifstream in(path, std::ios::binary);
                        std::vector<char> existing(tga.size());
                        in.read(existing.data(), static_cast<std::streamsize>(existing.size()));
                        same = in.gcount() == static_cast<std::streamsize>(tga.size()) &&
                               std::memcmp(existing.data(), tga.data(), tga.size()) == 0;
                    }
                    ec.clear();
                    if (dustForeign)
                    {
                        if (same)
                            std::filesystem::remove(path, ec);
                        ec.clear();
                    }
                    else if (!same)
                    {
                        std::filesystem::create_directories(cacheRoot, ec);
                        ec.clear();
                        std::ofstream out(path, std::ios::binary | std::ios::trunc);
                        out.write(reinterpret_cast<const char*>(tga.data()), static_cast<std::streamsize>(tga.size()));
                        out.close();
                        LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] wrote sink dust texture %hs ok=%u\n",
                                           path.string().c_str(), out ? 1u : 0u);
                    }
                }
                if (!IsSkinnedGibsEnabled())
                    return;
                // Person gore materials and textures (blood mist, droplets, ground pools):
                // same override rules as openshim_fracture_dust.
                if (g_Config.goreEnabled)
                {
                    const auto ensureGoreAsset = [&](const char* matFile, const char* marker,
                                                     const std::string& header, const std::string& script,
                                                     const char* texFile, const std::vector<uint8_t>& tga) {
                        bool wroteMat = false;
                        const bool foreign = ensureFile(matFile, marker, header, script, wroteMat);
                        const auto path = cacheRoot / texFile;
                        bool same = false;
                        if (std::filesystem::file_size(path, ec) == tga.size() && !ec)
                        {
                            std::ifstream in(path, std::ios::binary);
                            std::vector<char> existing(tga.size());
                            in.read(existing.data(), static_cast<std::streamsize>(existing.size()));
                            same = in.gcount() == static_cast<std::streamsize>(tga.size()) &&
                                   std::memcmp(existing.data(), tga.data(), tga.size()) == 0;
                        }
                        ec.clear();
                        if (foreign)
                        {
                            if (same)
                                std::filesystem::remove(path, ec);
                            ec.clear();
                        }
                        else if (!same)
                        {
                            std::filesystem::create_directories(cacheRoot, ec);
                            ec.clear();
                            std::ofstream out(path, std::ios::binary | std::ios::trunc);
                            out.write(reinterpret_cast<const char*>(tga.data()),
                                      static_cast<std::streamsize>(tga.size()));
                            out.close();
                            LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] wrote gore texture %hs ok=%u\n",
                                               path.string().c_str(), out ? 1u : 0u);
                        }
                    };
                    ensureGoreAsset(NC::kGibBloodMistMaterialFile, NC::kGibBloodMistMaterialMarker,
                                    NC::GibBloodMistMaterialHeader(), NC::GibBloodMistMaterialScript(),
                                    NC::kGibBloodMistTextureFile, NC::GibBloodMistTextureTga());
                    ensureGoreAsset(NC::kGibBloodDropMaterialFile, NC::kGibBloodDropMaterialMarker,
                                    NC::GibBloodDropMaterialHeader(), NC::GibBloodDropMaterialScript(),
                                    NC::kGibBloodDropTextureFile, NC::GibBloodDropTextureTga());
                    ensureGoreAsset(NC::kGibBloodPoolMaterialFile, NC::kGibBloodPoolMaterialMarker,
                                    NC::GibBloodPoolMaterialHeader(), NC::GibBloodPoolMaterialScript(),
                                    NC::kGibBloodPoolTextureFile, NC::GibBloodPoolTextureTga());
                }
                bool wroteMain = false, wroteZones = false;
                const bool mainForeign = ensureFile(NC::kGibFleshMaterialFile, NC::kGibFleshMaterialMarker,
                                                    NC::GibFleshMaterialHeader(), NC::GibFleshMaterialScript(),
                                                    wroteMain);
                const bool zonesForeign = ensureFile(NC::kGibFleshZoneMaterialFile, NC::kGibFleshZoneMaterialMarker,
                                                     NC::GibFleshZoneMaterialHeader(), NC::GibFleshZoneMaterialScript(),
                                                     wroteZones);
                // The textures belong to our materials: written when missing
                // or stale, removed (if ours) when a pack or the user supplies
                // the material that uses them.
                for (const auto& image : NC::GibFleshTextures())
                {
                    const auto path = cacheRoot / image.file;
                    const auto head = readHead(path);
                    if (image.zone ? zonesForeign : mainForeign)
                    {
                        if (NC::IsGeneratedGibFleshTga(head))
                            std::filesystem::remove(path, ec);
                    }
                    else if (!NC::IsCurrentGibFleshTga(head))
                    {
                        std::ofstream out(path, std::ios::binary | std::ios::trunc);
                        out.write(reinterpret_cast<const char*>(image.tga.data()),
                                  static_cast<std::streamsize>(image.tga.size()));
                        out.close();
                        LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] wrote flesh texture %hs ok=%u\n",
                                           path.string().c_str(), out ? 1u : 0u);
                    }
                }
            }
            catch (...)
            {
                // Optional: a missing material renders as BaseWhite.
            }
        }
    }
}
