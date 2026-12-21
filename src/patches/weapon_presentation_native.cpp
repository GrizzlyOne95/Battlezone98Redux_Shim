#include "weapon_presentation_native.h"
#include "weapon_presentation_call_bridges.h"
#include "weapon_presentation_native_policy.h"
#include "pilot_fp_motion_policy.h"
#include "pilot_fp_presentation_policy.h"
#include "bzr_object_layout.h"
#include "odf_flash_bridge.h"
#include "weapon_presentation_hooks.h"
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "memory_access.h"
#include "ogre_runtime.h"
#include "openshim_preset_migration.h"
#include "os_version_handshake.h"
#include "shim_log.h"

#include <Windows.h>
#include "reference_build.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <unordered_map>

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace WP = WeaponPresentation;
        namespace Policy = WP::NativePolicy;
        namespace PilotPolicy = PilotFpPresentationPolicy;
        namespace Bridges = WP::NativeBridges;

        // Static instructions/ABI are qualified against the reference build's
        // hashes (reference_build.h).
        // Static analysis cannot qualify engine thread ordering, Ogre/native
        // lifetime, renderer visibility or model reload. This broader/legacy
        // activation gate stays closed; settings allow the bounded authored
        // ODF experimental path below, still exact-image (GOG or Steam)/SP and byte guarded.
        constexpr bool kNativePresentationLiveQualified = false;

        // Released-layout contracts; instruction sites are catalogued in
        // scripts/patches.json, never used as addresses here.
        constexpr size_t kWeaponClass = 8;
        constexpr size_t kWeaponObject = 0x10;
        constexpr size_t kWeaponHardpoint = 0x14; // "hard" OBJ76, MountWorldMatrix 0x006116A0
        constexpr size_t kWeaponRoot = 0x18;
        constexpr size_t kWeaponMountWorld = 0x28;
        constexpr size_t kClassParent = 8;
        constexpr size_t kWeaponClassName = 0x18;
        constexpr size_t kObjectClassName = 0x30;
        constexpr size_t kCarrier = 0x1a0;
        constexpr size_t kCarrierSlots = 0x18;
        constexpr size_t kCarrierMask = 0x2c; // Carrier::GetWeapon tests bit slot here
        constexpr size_t kCarrierSelectedMask = 0x30; // Carrier selected weapon bitmask
        constexpr size_t kGameObjectAmmoRatio = 0x20c; // GameObject::SetCurAmmo float cur/max (HUD bar)
        constexpr size_t kGameObjectCurAmmoObfuscated = 0x210; // GameObject::GetCurAmmo XOR 0x33333333
        constexpr size_t kGameObjectVelocityX = 0x128;
        constexpr size_t kGameObjectVelocityY = 0x12c;
        constexpr size_t kGameObjectVelocityZ = 0x130;
        constexpr size_t kPersonAnimState = 0x228; // 0 = standing
        constexpr size_t kPersonVehiclePtr = 0x230;
        constexpr size_t kVehicleGroundFlags = 0x114;
        constexpr uint32_t kVehicleGroundedBit = 0x80;
        constexpr size_t kMatrix = 0x20;
        constexpr size_t kNodeParent = 0x78; // obj_rel_parent_matrix parent walk
        constexpr size_t kFlags = 0x14;
        constexpr uint32_t kDeadFlag = 0x200;
        constexpr size_t kRenderBackReference = 0x68;
        constexpr size_t kMaxValueBytes = 128;

        using RawGet = const char* (__thiscall*)(void*, uint32_t, uint32_t);
        using RenderFind = void* (__cdecl*)(const char*);
        using RenderBuild = void* (__thiscall*)(void*, void**, const WP::Matrix*);
        using RenderUpdate = void (__thiscall*)(void**, const WP::Matrix*);
        using RenderDetach = void (__thiscall*)(void**, const WP::Matrix*, float);
        using WeaponCtor = void* (__thiscall*)(void*, void*, void*);
        using WeaponDtor = void (__thiscall*)(void*);
        using Simulate = void (__cdecl*)(float);
        using SetWeapon = void (__thiscall*)(void*, int, void*);
        using ModelPose = void (__cdecl*)(void*, const WP::Matrix*);

        RawGet g_RawGet = nullptr;
        RenderFind g_RenderFind = nullptr;
        RenderUpdate g_RenderUpdate = nullptr;
        RenderDetach g_RenderDetach = nullptr;
        WeaponCtor g_WeaponCtor = nullptr;
        WeaponDtor g_WeaponDtor = nullptr;
        Simulate g_Simulate = nullptr;
        SetWeapon g_SetWeapon = nullptr;
        ModelPose g_ModelPose = nullptr;
        InlineDetour32 g_CtorDetour, g_DtorDetour, g_SimDetour, g_SlotDetour, g_ModelDetour;
        std::atomic<bool> g_Ready{ false };
        bool g_InstallAttempted = false;
        std::atomic<bool> g_ClassReady{ false };
        uint32_t g_WeaponScopeSite = 0;
        uint32_t g_CraftScopeSite = 0;
        std::atomic<bool> g_ThreadMismatchLogged{ false };
        volatile LONG g_EngineThread = 0;
        size_t g_SceneDepth = 0;
        uint64_t g_LifetimeSerial = 0;
        uint64_t g_SimulationSerial = 0;
        WP::Settings g_Settings;
        bool g_AuthoredOdfOnly = true;
        bool g_MeshFlashUnavailableLogged = false;
        bool g_RenderUnavailableLogged = false;
        unsigned g_RenderCreates = 0, g_RenderDetaches = 0;

        template<class T> bool Read(const void* pointer, size_t offset, T& out) noexcept
        {
            if (!pointer) return false;
            __try
            {
                std::memcpy(&out, static_cast<const unsigned char*>(pointer) + offset, sizeof(T));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        template<class T> bool Write(void* pointer, size_t offset, const T& value) noexcept
        {
            if (!pointer) return false;
            __try
            {
                std::memcpy(static_cast<unsigned char*>(pointer) + offset, &value, sizeof(T));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        int WriteMuzzlePoint(float* out, const WP::Matrix& pose) noexcept
        {
            __try
            {
                out[0] = static_cast<float>(pose.positionX);
                out[1] = static_cast<float>(pose.positionY);
                out[2] = static_cast<float>(pose.positionZ);
                return 1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        uint64_t NextLifetime() noexcept
        {
            return g_LifetimeSerial == std::numeric_limits<uint64_t>::max()
                ? 0 : ++g_LifetimeSerial;
        }

        bool EngineThread() noexcept
        {
            const DWORD current = GetCurrentThreadId();
            const LONG owner = InterlockedCompareExchange(&g_EngineThread, static_cast<LONG>(current), 0);
            if (!owner || current == static_cast<DWORD>(owner)) return true;
            if (!g_ThreadMismatchLogged.exchange(true))
            {
                LogShimA(LogLevel::Warn, "WEAPONFX", "producer thread differs; presentation stood down");
            }
            return false;
        }

        bool EnsureRuntime() noexcept;

        WP::Runtime* ActiveRuntime() noexcept
        {
            return g_Ready && EngineThread() && g_SceneDepth == 0 && EnsureRuntime()
                ? TryGetSingleplayerWeaponPresentationRuntime() : nullptr;
        }

        void WaitForInstallation()
        {
            if (!g_Ready)
            {
                // Install holds the outer code lock through trampoline pointer
                // publication. A thread resumed after an individual code write
                // must not call a not-yet-published original pointer.
                HookEngine::CodePatchLock lock;
            }
        }

        struct ClassFlash
        {
            uint64_t name = 0;
            WP::FlashConfig config;
            bool renderOffsetDefaulted = false; // render offset came from the mesh offset, not muzzleRenderOffset
            float kick = 0; // [WeaponClass] recoilKick, inherited; 0 = no recoil
        };
        struct RecoilSlot
        {
            std::optional<WP::MeshId> node;
            bool animationPresent = false;
            WP::AnimationBinding animation;
            bool playbackRatePresent = false;
            float distance = WP::kRecoilKick;
            float returnSpeed = WP::kRecoilReturnSpeed;
            std::optional<WeaponConvergence::Vec3> flashOffset; // craft override, valid only
            std::optional<WeaponConvergence::Vec3> cockpitFlashOffset; // player cockpit view, valid only
            std::optional<WeaponConvergence::Vec3> casingOffset;
            std::optional<WeaponConvergence::Vec3> casingDirection;
            bool casingPresent = false;
            std::optional<float> kick; // craft recoilKick<N> override, valid only
            bool cockpit = true; // recoilCockpit<N>; malformed = off
        };
        struct CraftConfig
        {
            uint64_t name = 0;
            std::array<RecoilSlot, 5> slots;
            PilotPolicy::PilotPresentationConfig pilot;
            PilotFpMotionPolicy::Config motion;
        };
        struct WeaponState
        {
            uint64_t lifetime = 0;
            uint64_t shot = 0;
            WP::BindingToken token;
            WP::Identity owner;
            WP::Identity node;
            void* root = nullptr;
            void* object = nullptr;
            WP::Matrix correction = WeaponConvergence::Identity();
            bool cockpitFlash = false; // bound with cockpitFlashOffset placement
        };
        struct NodeState
        {
            void* root = nullptr;
            WP::MeshId id = {};
            WP::Matrix rest = WeaponConvergence::Identity();
            bool supported = true;
            bool cockpit = true; // drive the first-person band-2 twin
        };
        using NodeKey = std::pair<WP::Identity, WP::Identity>;
        std::unordered_map<void*, ClassFlash> g_FlashClasses;
        std::unordered_map<void*, CraftConfig> g_CraftClasses;
        std::set<std::pair<uint64_t, int>> g_FlashSkipLogged; // once per craft class and slot
        std::set<std::pair<uint64_t, size_t>> g_CockpitOffsetRejectLogged; // once per craft class and slot
        std::unordered_map<void*, WeaponState> g_Weapons;
        std::map<NodeKey, NodeState> g_Nodes;
        std::unordered_map<uintptr_t, NodeKey> g_NodeByAddress;
        PilotPolicy::PilotFpPresentationController g_PilotFpController;
        PilotPolicy::PilotAmmoPoolController g_PilotAmmoController;
        PilotPolicy::PilotSoundCueController g_PilotSoundCues; // points into g_CraftClasses configs
        PilotFpMotionPolicy::Controller g_PilotMotion;
        bool g_PilotMotionDirty = true; // the bone may hold a pose the controller forgot
        uint16_t g_WeaponInspectVk = 0;
        bool g_WeaponInspectWasDown = false;
        uint16_t g_WeaponReloadVk = 0;
        bool g_WeaponReloadWasDown = false;
        uint32_t g_LocalPilotShotHandle = 0;

        enum class ValueStatus { Missing, Present, Invalid };

        // EXU owns Ogre animation/FPS target resolution. Resolve per operation
        // while holding a module reference; never retain a callback across an
        // EXU mission unload. No LoadLibrary or hard-coded content paths.
        int ExuAnimation(const WP::Identity& owner, const std::string& clip,
            bool cockpit, int mode, float time, float* length = nullptr) noexcept
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(0, L"exu.dll", &module)) return mode == 2 ? 1 : 0;
            using Call = int (__cdecl*)(uint32_t, const char*, int, int, float, float*);
            auto call = reinterpret_cast<Call>(GetProcAddress(module, "EXU_OdfRecoilAnimation"));
            if (!call) call = reinterpret_cast<Call>(GetProcAddress(module, "_EXU_OdfRecoilAnimation"));
            const int result = call ? call(static_cast<uint32_t>(owner.lifetime), clip.c_str(),
                cockpit ? 1 : 0, mode, time, length) : (mode == 2 ? 1 : 0);
            FreeLibrary(module);
            return result;
        }
        // Values ReadValue gave up on because the text ran into memory that
        // cannot be read (short) or the read faulted all the same (#1603).
        // Engine thread only; ValueReadWatch turns a change into a log line.
        unsigned g_ValueReadShort = 0, g_ValueReadFaults = 0;
        std::set<uint64_t> g_ValueReadLogged; // once per class name

        // How far ReadValue may look for the terminator. The look-ahead is
        // kMaxValueBytes whatever the value's length, so a short value near
        // the end of its page used to be safe only by luck of what followed.
        // Holds no objects with destructors: called inside ReadValue's __try.
        size_t ValueReadLimit(const char* value) noexcept
        {
            const size_t own = Policy::ValueBytesOnOwnPage(reinterpret_cast<uintptr_t>(value), kMaxValueBytes);
            if (own == kMaxValueBytes) return kMaxValueBytes;
            return own + MemoryAccess::ReadableBytes(value + own, kMaxValueBytes - own);
        }

        // Copy while Redux's own scope is alive. No parser string escapes it.
        ValueStatus ReadValue(void* scope, uint32_t section, uint32_t key,
            char (&out)[kMaxValueBytes]) noexcept
        {
            size_t limit = kMaxValueBytes;
            bool faulted = false;
            __try
            {
                const char* value = g_RawGet(scope, section, key);
                if (!value) return ValueStatus::Missing;
                limit = ValueReadLimit(value);
                for (size_t i = 0; i < limit; ++i)
                {
                    out[i] = value[i];
                    if (!out[i]) return ValueStatus::Present;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { faulted = true; }
            out[0] = 0;
            // A value of kMaxValueBytes or more is merely too long; only the
            // other two cases mean the game handed over a bad pointer.
            if (faulted) ++g_ValueReadFaults;
            else if (limit < kMaxValueBytes) ++g_ValueReadShort;
            return ValueStatus::Invalid;
        }

        // Names the class whose values ReadValue could not read. The read
        // itself stays silent (it knows hashes, not names) and the value is
        // treated as malformed either way; without this line the only trace
        // was a first-chance access violation in the crash log.
        struct ValueReadWatch
        {
            uint64_t name;
            unsigned shortBefore = g_ValueReadShort, faultsBefore = g_ValueReadFaults;
            explicit ValueReadWatch(uint64_t className) noexcept : name(className) {}
            ValueReadWatch(const ValueReadWatch&) = delete;
            ValueReadWatch& operator=(const ValueReadWatch&) = delete;
            ~ValueReadWatch()
            {
                const unsigned shortReads = g_ValueReadShort - shortBefore;
                const unsigned faults = g_ValueReadFaults - faultsBefore;
                if (!shortReads && !faults) return;
                try
                {
                    if (!g_ValueReadLogged.insert(name).second) return;
                    char odf[9] = {}; std::memcpy(odf, &name, 8);
                    LogShimA(LogLevel::Warn, "WEAPONFX",
                        "ODF=%s %u value(s) ran into unreadable memory, %u read(s) faulted; treated as malformed",
                        odf, shortReads, faults);
                }
                catch (...) {}
            }
        };

        void __cdecl ObserveWeaponClass(void* scope, void* objectClass) noexcept
        {
            if (!g_ClassReady) { HookEngine::CodePatchLock lock; }
            if (!g_ClassReady || !EngineThread() || !scope || !objectClass) return;
            uint64_t watchedName = 0;
            Read(objectClass, kWeaponClassName, watchedName);
            const ValueReadWatch valueReads(watchedName);
            char casing[kMaxValueBytes] = {};
            const auto casingStatus = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash("casingType"), casing);
            char casingMesh[kMaxValueBytes] = {};
            const auto meshStatus = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash("casingMesh"), casingMesh);
            char casingLength[kMaxValueBytes] = {};
            const auto lengthStatus = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash("casingLength"), casingLength);
            ObserveShellCasingClass(objectClass, casingStatus == ValueStatus::Missing ? nullptr : casing,
                meshStatus == ValueStatus::Missing ? nullptr : meshStatus == ValueStatus::Present ? casingMesh : "\"",
                lengthStatus == ValueStatus::Present ? casingLength : nullptr);
            if (!g_Ready) return;
            g_FlashClasses.erase(objectClass); // failed/reloaded read cannot retain stale configuration
            try
            {
                ClassFlash result;
                void* parent = nullptr;
                if (!Read(objectClass, kWeaponClassName, result.name) ||
                    !Read(objectClass, kClassParent, parent)) return;
                WP::FlashConfig inherited;
                bool inheritedRenderDefaulted = false;
                float inheritedKick = 0;
                auto found = g_FlashClasses.find(parent);
                uint64_t parentName = 0;
                if (found != g_FlashClasses.end() && Read(parent, kWeaponClassName, parentName) &&
                    parentName == found->second.name)
                {
                    inherited = found->second.config;
                    inheritedRenderDefaulted = found->second.renderOffsetDefaulted;
                    inheritedKick = found->second.kick;
                }
                result.kick = inheritedKick;
                {
                    char raw[kMaxValueBytes] = {};
                    const auto status = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash("recoilKick"), raw);
                    if (status != ValueStatus::Missing)
                    {
                        const auto kick = status == ValueStatus::Present ? Policy::Kick(raw) : std::nullopt;
                        if (kick) result.kick = *kick;
                        else
                        {
                            char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                            LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s recoilKick rejected; expected 0..%.0f; treated as absent", odf, Policy::kMaxRecoilKick);
                        }
                    }
                }
                char name[kMaxValueBytes] = {}, duration[kMaxValueBytes] = {};
                const auto ns = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash("flashName"), name);
                const auto ds = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash("flashDuration"), duration);
                const auto parsedName = Policy::Name(name);
                std::optional<std::string_view> nameValue;
                std::optional<float> durationValue;
                if (ns != ValueStatus::Missing)
                    nameValue = ns == ValueStatus::Present && parsedName && parsedName->size() < 64
                        ? *parsedName : std::string_view{};
                if (ds != ValueStatus::Missing)
                    durationValue = ds == ValueStatus::Present ? Policy::Duration(duration)
                        : std::numeric_limits<float>::quiet_NaN();
                result.config = WP::ResolveFlashConfig(inherited, nameValue, durationValue);
                constexpr std::array<std::string_view, 7> meshKeys = {
                    "flashMesh", "flashMaterial", "flashDuration", "flashScale", "flashEndScale", "flashOffset", "flashRoll"};
                std::array<std::array<char, kMaxValueBytes>, 7> meshValues{};
                std::array<std::optional<std::string_view>, 7> meshFields;
                for (size_t i = 0; i < meshKeys.size(); ++i)
                {
                    // ReadValue takes a fixed native buffer; its owned copy is
                    // kept alive through the complete policy parse below.
                    char raw[kMaxValueBytes] = {};
                    const auto status = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash(meshKeys[i]), raw);
                    if (status == ValueStatus::Missing) continue;
                    std::memcpy(meshValues[i].data(), raw, sizeof(raw));
                    meshFields[i] = status == ValueStatus::Present ? std::string_view(meshValues[i].data()) : std::string_view("\"");
                }
                if (inherited.IsMesh() || meshFields[0])
                {
                    result.config = Policy::ResolveMeshFlashConfig(inherited, {meshFields[0], meshFields[1], meshFields[2],
                        meshFields[3], meshFields[4], meshFields[5], meshFields[6]});
                    const auto requestedName = meshFields[0] ? Policy::Name(*meshFields[0]) : std::nullopt;
                    const bool explicitOff = requestedName && requestedName->empty();
                    char odf[9] = {};
                    std::memcpy(odf, &result.name, 8);
                    if (result.config.IsMesh())
                        LogShimA(LogLevel::Info, "WEAPONFX", "ODF=%s flashMesh=%s duration=%.3f scale=%.2f->%.2f",
                            odf, result.config.mesh.c_str(), result.config.duration, result.config.startScale, result.config.finishScale);
                    else if (!explicitOff)
                        LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s mesh flash settings rejected; check resource names, duration, scale, offset and roll", odf);
                }
                if (g_AuthoredOdfOnly && !result.config.IsMesh()) result.config = {};
                // Explicit weapon ODF render effects are independent of the
                // mesh channel. Never reinterpret legacy flashName as opt-in.
                constexpr std::array<std::string_view, 3> renderKeys = {
                    "muzzleRender", "muzzleRenderDuration", "muzzleRenderOffset"};
                std::array<std::array<char, kMaxValueBytes>, 3> renderValues{};
                std::array<std::optional<std::string_view>, 3> renderFields;
                for (size_t i = 0; i < renderKeys.size(); ++i)
                {
                    char raw[kMaxValueBytes] = {};
                    const auto status = ReadValue(scope, Policy::Hash("WeaponClass"), Policy::Hash(renderKeys[i]), raw);
                    if (status == ValueStatus::Missing) continue;
                    std::memcpy(renderValues[i].data(), raw, sizeof(raw));
                    renderFields[i] = status == ValueStatus::Present ? std::string_view(renderValues[i].data()) : std::string_view("\"");
                }
                result.config.muzzleRender = Policy::ResolveMuzzleRenderConfig(inherited.muzzleRender,
                    {renderFields[0], renderFields[1], renderFields[2]}, result.config.offset);
                result.renderOffsetDefaulted = result.config.muzzleRender.Valid() && !renderFields[2] &&
                    (!inherited.muzzleRender.Valid() || inheritedRenderDefaulted);
                if (result.config.muzzleRender.Valid())
                {
                    char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                    const auto& render = result.config.muzzleRender;
                    LogShimA(LogLevel::Info, "WEAPONFX", "ODF=%s muzzleRender=%s duration=%.3f offset=%.2f,%.2f,%.2f",
                        odf, render.effect.c_str(), render.duration, render.offset.x, render.offset.y, render.offset.z);
                }
                else if (renderFields[0] || renderFields[1] || renderFields[2])
                {
                    const auto requestedRender = renderFields[0] ? Policy::Name(*renderFields[0]) : std::nullopt;
                    if (!requestedRender || !requestedRender->empty())
                        LogShimA(LogLevel::Warn, "WEAPONFX", "weapon muzzleRender rejected; check name, duration and offset; mesh/recoil remain independent");
                }
                if (g_FlashClasses.size() < WP::kMaxBindings || g_FlashClasses.count(objectClass))
                    g_FlashClasses.insert_or_assign(objectClass, std::move(result));
            }
            catch (...) {} // ODF extension allocation must never abort stock loading
        }

        void __cdecl ObserveCraftClass(void* scope, void* objectClass) noexcept
        {
            if (!(g_Ready || g_ClassReady) || !EngineThread() || !scope || !objectClass) return;
            g_PilotSoundCues.Clear(); // it may point into the config erased here
            g_CraftClasses.erase(objectClass);
            try
            {
                CraftConfig result;
                if (!Read(objectClass, kObjectClassName, result.name)) return;
                const ValueReadWatch valueReads(result.name);
                char odfName[9] = {}; std::memcpy(odfName, &result.name, 8);
                // Stock ODFs (player.odf) only name their model ODF; slots with no
                // own presentation key and the same weaponHardN use the base's.
                Policy::OdfValues base;
                unsigned inheritMask = 0;
                std::string baseOdf;
                {
                    char raw[kMaxValueBytes] = {};
                    if (ReadValue(scope, Policy::Hash("GameObjectClass"), Policy::Hash("baseName"), raw) == ValueStatus::Present)
                        baseOdf = Policy::BaseOdfName(raw, odfName);
                }
                auto readScopeKey = [&](const std::string& key, char (&out)[kMaxValueBytes]) {
                    const uint32_t keyHash = Policy::Hash(key);
                    const auto status = ReadValue(scope, Policy::Hash("CraftClass"), keyHash, out);
                    if (status != ValueStatus::Missing) return status;
                    return ReadValue(scope, Policy::Hash("PersonClass"), keyHash, out);
                };
                auto readSounds = [&](const std::string& key, ValueStatus status, const char* raw,
                    std::vector<PilotPolicy::SoundCue>& out) {
                    if (status == ValueStatus::Missing) return;
                    auto cues = status == ValueStatus::Present ? PilotPolicy::ParseSoundCues(raw) : std::nullopt;
                    if (cues) { out = std::move(*cues); return; }
                    char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                    LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s %s rejected; expected up to 4 of \"name.wav seconds\", comma-separated, names up to 15 characters", odf, key.c_str());
                };
                auto rejectMotion = [&](const std::string& key, const char* expected) {
                    char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                    LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s %s rejected; expected %s", odf, key.c_str(), expected);
                };
                if (!baseOdf.empty())
                {
                    std::string text;
                    if (ReadOdfTextForToken(baseOdf.c_str(), text))
                    {
                        base = Policy::ParseOdfText(text);
                        unsigned ownMask = 0;
                        std::array<std::string, Policy::kCraftSlots> ownHard;
                        for (size_t i = 0; i < Policy::kCraftSlots; ++i)
                        {
                            char raw[kMaxValueBytes] = {};
                            for (const auto key : Policy::kCraftSlotKeys)
                                if (readScopeKey(std::string(key) + std::to_string(i + 1), raw) !=
                                    ValueStatus::Missing) ownMask |= 1u << i;
                            raw[0] = 0;
                            if (ReadValue(scope, Policy::Hash("GameObjectClass"), Policy::Hash("weaponHard" + std::to_string(i + 1)), raw) ==
                                ValueStatus::Present) ownHard[i] = raw;
                        }
                        inheritMask = Policy::InheritedCraftSlots(ownMask, ownHard, base);
                    }
                    else
                        // The usual case: baseName mostly names just the model.
                        LogShimA(LogLevel::Debug, "WEAPONFX", "ODF=%s baseName %s not found; no presentation keys inherited",
                            odfName, baseOdf.c_str());
                }
                if (inheritMask)
                {
                    std::string list;
                    for (size_t i = 0; i < Policy::kCraftSlots; ++i)
                        if (inheritMask & (1u << i)) list += (list.empty() ? "" : ",") + std::to_string(i + 1);
                    LogShimA(LogLevel::Info, "WEAPONFX", "ODF=%s slot(s) %s presentation keys from baseName %s",
                        odfName, list.c_str(), baseOdf.c_str());
                }
                for (size_t i = 0; i < result.slots.size(); ++i)
                {
                    auto& slot = result.slots[i];
                    const auto suffix = std::to_string(i + 1);
                    const bool inherit = (inheritMask & (1u << i)) != 0;
                    // Inherited slots read the base ODF's [CraftClass] (or [PersonClass]
                    // for pilots) with the same Missing/Present/Invalid contract as the
                    // native parameter DB.
                    auto readKey = [&](const std::string& key, char (&out)[kMaxValueBytes]) {
                        if (!inherit) return readScopeKey(key, out);
                        const auto* v = Policy::OdfCraftOrPersonValue(base, key);
                        if (!v) return ValueStatus::Missing;
                        if (v->size() >= kMaxValueBytes) { out[0] = 0; return ValueStatus::Invalid; }
                        std::memcpy(out, v->c_str(), v->size() + 1);
                        return ValueStatus::Present;
                    };
                    auto readNumber = [&](const char* prefix, float fallback) {
                        char raw[kMaxValueBytes] = {};
                        const auto status = readKey(std::string(prefix) + suffix, raw);
                        return status == ValueStatus::Missing ? fallback : Policy::Duration(raw);
                    };
                    slot.distance = readNumber("recoilDistance", WP::kRecoilKick);
                    slot.returnSpeed = readNumber("recoilReturn", WP::kRecoilReturnSpeed);
                    char value[kMaxValueBytes] = {};
                    const auto playbackRateStatus = readKey("recoilPlaybackRate" + suffix, value);
                    slot.playbackRatePresent = playbackRateStatus != ValueStatus::Missing;
                    slot.animation.playbackRate = playbackRateStatus == ValueStatus::Missing
                        ? 1.0f : Policy::Duration(value);
                    slot.animation.hold = readNumber("recoilHold", 0.15f);
                    if (readKey("recoilSpin" + suffix, value) != ValueStatus::Missing)
                    {
                        const auto flag = Policy::CockpitFlag(Policy::Trim(value));
                        if (!flag) slot.animation.playbackRate = 0;
                        else slot.animation.spin = *flag;
                    }
                    if (readKey("casingOffset" + suffix, value) != ValueStatus::Missing)
                    { slot.casingPresent = true; slot.casingOffset = Policy::Offset(value); }
                    if (readKey("casingDirection" + suffix, value) != ValueStatus::Missing)
                    { slot.casingPresent = true; slot.casingDirection = Policy::Offset(value); }
                    if (readKey("recoilName" + suffix, value) == ValueStatus::Present)
                    {
                        const auto name = Policy::Name(value);
                        if (name) slot.node = WP::ParseMeshId(*name);
                    }
                    if (readKey("flashOffset" + suffix, value) != ValueStatus::Missing)
                    {
                        slot.flashOffset = Policy::Offset(value);
                        if (!slot.flashOffset)
                        {
                            char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                            LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s flashOffset%s rejected; expected \"right up forward\" within -20..20; weapon flashOffset kept", odf, suffix.c_str());
                        }
                    }
                    if (readKey("cockpitFlashOffset" + suffix, value) != ValueStatus::Missing)
                    {
                        slot.cockpitFlashOffset = Policy::Offset(value);
                        if (!slot.cockpitFlashOffset && g_CockpitOffsetRejectLogged.insert({ result.name, i }).second)
                        {
                            char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                            LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s cockpitFlashOffset%s rejected; expected \"right up forward\" within -20..20; flashOffset%s used in cockpit view", odf, suffix.c_str(), suffix.c_str());
                        }
                    }
                    if (readKey("recoilKick" + suffix, value) != ValueStatus::Missing)
                    {
                        slot.kick = Policy::Kick(value);
                        if (!slot.kick)
                        {
                            char odf[9] = {}; std::memcpy(odf, &result.name, 8);
                            LogShimA(LogLevel::Warn, "WEAPONFX", "ODF=%s recoilKick%s rejected; expected 0..%.0f; weapon recoilKick kept", odf, suffix.c_str(), Policy::kMaxRecoilKick);
                        }
                    }
                    const auto animStatus = readKey("recoilAnimation" + suffix, value);
                    slot.animationPresent = animStatus != ValueStatus::Missing;
                    if (animStatus == ValueStatus::Present)
                    {
                        const auto name = Policy::Name(value);
                        if (name) slot.animation.clip = *name;
                    }
                    if (readKey("recoilCockpit" + suffix, value) != ValueStatus::Missing)
                    {
                        const auto flag = Policy::Trim(value);
                        slot.cockpit = Policy::CockpitFlag(flag).value_or(false);
                        if (flag == "0" || flag == "false") slot.animation.cockpit = false;
                        else if (flag != "1" && flag != "true") slot.animation.playbackRate = 0;
                    }
                    auto& pilotSlot = result.pilot.slots[i];
                    if (readKey("emptyAnimation" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto clip = PilotPolicy::ParseClipName(value)) pilotSlot.emptyAnimation = *clip;
                    }
                    if (readKey("reloadAnimation" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto clip = PilotPolicy::ParseClipName(value)) pilotSlot.reloadAnimation = *clip;
                    }
                    if (readKey("drawAnimation" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto clip = PilotPolicy::ParseClipName(value)) pilotSlot.drawAnimation = *clip;
                    }
                    if (readKey("kickMotion" + suffix, value) != ValueStatus::Missing)
                    {
                        auto kick = PilotFpMotionPolicy::ParseKick(value);
                        if (!kick) rejectMotion("kickMotion" + suffix, "\"back up pitch yaw roll\"");
                        else if (readKey("kickSpeed" + suffix, value) != ValueStatus::Missing)
                        {
                            if (const auto speed = PilotFpMotionPolicy::ParseKickSpeed(value)) kick->speed = *speed;
                            else rejectMotion("kickSpeed" + suffix, "4..80");
                        }
                        result.motion.kicks[i] = kick;
                    }
                    readSounds("recoilSound" + suffix, readKey("recoilSound" + suffix, value), value, pilotSlot.recoilSound);
                    readSounds("reloadSound" + suffix, readKey("reloadSound" + suffix, value), value, pilotSlot.reloadSound);
                    readSounds("drawSound" + suffix, readKey("drawSound" + suffix, value), value, pilotSlot.drawSound);
                    if (readKey("weaponMaxAmmo" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto v = PilotPolicy::ParseBoundedInt(value, 0, PilotPolicy::kMaxWeaponAmmo))
                            pilotSlot.maxAmmo = *v;
                    }
                    if (readKey("weaponAmmoCost" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto v = PilotPolicy::ParseBoundedInt(value, 1, PilotPolicy::kMaxWeaponAmmo))
                            pilotSlot.ammoCost = *v;
                    }
                    if (readKey("weaponReloadTime" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto v = PilotPolicy::ParseBoundedFloat(value, 0.0f, PilotPolicy::kMaxReloadTimeSeconds))
                            pilotSlot.reloadTime = *v;
                    }
                    if (readKey("weaponAmmoRegen" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto v = PilotPolicy::ParseBoundedFloat(value, 0.0f, PilotPolicy::kMaxAmmoRegenPerSecond))
                            pilotSlot.ammoRegen = *v;
                    }
                    if (readKey("weaponReloadMode" + suffix, value) == ValueStatus::Present)
                    {
                        if (const auto mode = PilotPolicy::ParseReloadMode(value))
                            pilotSlot.reloadMode = *mode;
                    }
                }
                {
                    char value[kMaxValueBytes] = {};
                    const auto inspectStatus = readScopeKey("inspectAnimation", value);
                    if (inspectStatus == ValueStatus::Present)
                    {
                        if (const auto clip = PilotPolicy::ParseClipName(value))
                            result.pilot.inspectAnimation = *clip;
                    }
                    else if (inspectStatus == ValueStatus::Missing && !base.empty())
                    {
                        if (const auto* baseInspect = Policy::OdfCraftOrPersonValue(base, "inspectAnimation"))
                        {
                            if (const auto clip = PilotPolicy::ParseClipName(*baseInspect))
                                result.pilot.inspectAnimation = *clip;
                        }
                    }
                    const auto soundStatus = readScopeKey("inspectSound", value);
                    if (soundStatus != ValueStatus::Missing)
                        readSounds("inspectSound", soundStatus, value, result.pilot.inspectSound);
                    else if (!base.empty())
                    {
                        if (const auto* baseSound = Policy::OdfCraftOrPersonValue(base, "inspectSound"))
                            readSounds("inspectSound", ValueStatus::Present, baseSound->c_str(), result.pilot.inspectSound);
                    }
                }
                {
                    char value[kMaxValueBytes] = {};
                    auto readClassKey = [&](const char* key) {
                        const auto status = readScopeKey(key, value);
                        if (status != ValueStatus::Missing || base.empty()) return status;
                        const auto* v = Policy::OdfCraftOrPersonValue(base, key);
                        if (!v) return ValueStatus::Missing;
                        if (v->size() >= kMaxValueBytes) { value[0] = 0; return ValueStatus::Invalid; }
                        std::memcpy(value, v->c_str(), v->size() + 1);
                        return ValueStatus::Present;
                    };
                    if (readClassKey("motionBone") != ValueStatus::Missing)
                    {
                        if (auto bone = PilotFpMotionPolicy::ParseBone(value)) result.motion.bone = std::move(*bone);
                        else rejectMotion("motionBone", "a bone name");
                    }
                    if (readClassKey("moveOffset") != ValueStatus::Missing)
                    {
                        if (const auto v = PilotFpMotionPolicy::ParseVec3(value, PilotFpMotionPolicy::kMaxOffset)) result.motion.moveOffset = *v;
                        else rejectMotion("moveOffset", "\"left up forward\" within -0.5..0.5");
                    }
                    if (readClassKey("moveRotation") != ValueStatus::Missing)
                    {
                        if (const auto v = PilotFpMotionPolicy::ParseVec3(value, PilotFpMotionPolicy::kMaxDegrees)) result.motion.moveRotation = *v;
                        else rejectMotion("moveRotation", "\"pitch yaw roll\" within -45..45");
                    }
                }
                if (g_CraftClasses.size() < WP::kMaxBindings || g_CraftClasses.count(objectClass))
                    g_CraftClasses.insert_or_assign(objectClass, std::move(result));
            }
            catch (...) {}
        }

        bool ReadMesh(uintptr_t address, WP::MeshNodeView& node, void*)
        {
            void* ptr = reinterpret_cast<void*>(address);
            uint32_t flags = 0;
            return Read(ptr, kFlags, flags) && !(flags & kDeadFlag) &&
                Read(ptr, 8, node.id) && Read(ptr, 0x80, node.child) && Read(ptr, 0x7c, node.sibling);
        }

        // Same node fields as ReadMesh, name folded to lower case so a Lua
        // caller's spelling of a model part name matches either way.
        bool ReadMeshFolded(uintptr_t address, WP::MeshNodeView& node, void* user)
        {
            if (!ReadMesh(address, node, user)) return false;
            for (auto& ch : node.id)
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            return true;
        }

        // Local MAT_3D and parent edge, the two fields obj_rel_parent_matrix
        // (0x0062E070) walks: node+0x20 and node+0x78.
        bool ReadNodeFrame(uintptr_t address, WP::NodeFrameView& frame, void*)
        {
            void* ptr = reinterpret_cast<void*>(address);
            uint32_t flags = 0;
            return Read(ptr, kFlags, flags) && !(flags & kDeadFlag) &&
                Read(ptr, kMatrix, frame.local) && Read(ptr, kNodeParent, frame.parent);
        }

        // Handle -> live object and its root OBJ76; null on a stale or reused
        // handle (the arena reuses slots), a missing root or a dead root.
        void* LiveObjectRoot(uint32_t handle, void*& root) noexcept
        {
            root = nullptr;
            void* object = GameObjectFromHandleGog(static_cast<int>(handle));
            uint32_t flags = 0;
            if (!object || !TryGetGameObjectObj76(object, root) || !root ||
                !Read(root, kFlags, flags) || (flags & kDeadFlag)) { root = nullptr; return nullptr; }
            return object;
        }

        // Lower-cased copy of a caller's C string; false past 8 characters
        // (a longer name can never match a native node) or on a bad pointer.
        bool FoldNodeName(const char* name, char (&folded)[WP::kMeshIdBytes + 1], size_t& length) noexcept
        {
            __try { return WP::FoldNodeName(name, folded, length); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        int WriteTransform(void* out, const WP::Matrix& pose) noexcept
        {
            __try { std::memcpy(out, &pose, sizeof(pose)); return 1; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        bool LiveOwner(const WP::Identity& owner, void* root) noexcept
        {
            void* object = reinterpret_cast<void*>(owner.address);
            int handle = 0;
            void* currentRoot = nullptr;
            uint32_t flags = 0;
            return owner.Valid() && TryGetGameObjectHandleValue(object, handle) &&
                static_cast<uint32_t>(handle) == owner.lifetime &&
                GameObjectFromHandleGog(handle) == object &&
                TryGetGameObjectObj76(object, currentRoot) && currentRoot == root &&
                Read(root, kFlags, flags) && !(flags & kDeadFlag);
        }

        bool CurrentWeaponPose(void* weapon, const WeaponState& state, WP::Matrix& pose) noexcept
        {
            void* root = nullptr;
            void* object = nullptr;
            WP::Matrix local, mount;
            if (!LiveOwner(state.owner, state.root) || !Read(weapon, kWeaponRoot, root) ||
                root != state.root || !Read(weapon, kWeaponObject, object) || object != state.object ||
                !Read(object, kMatrix, local) || !Read(weapon, kWeaponMountWorld, mount) ||
                !WP::ValidPose(local) || !WP::ValidPose(mount)) return false;
            pose = WeaponConvergence::Multiply(local, mount);
            return WP::ValidPose(pose);
        }

        void ReleaseWeapon(WeaponState& state) noexcept
        {
            if (auto* runtime = TryGetSingleplayerWeaponPresentationRuntime())
                runtime->Release(state.token);
            state.token = {};
            state.cockpitFlash = false;
            state.shot = 0;
            state.node = {};
        }

        // Per shot: the firing object is the local player's and the view is the
        // cockpit. A missing CurrentViewMode row or failed read keeps flashOffset.
        bool CockpitPlacement(const WP::Identity& owner) noexcept
        {
            void* user = nullptr;
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            const bool localPlayer = slot && Read(reinterpret_cast<void*>(slot), 0, user) &&
                user && reinterpret_cast<uintptr_t>(user) == owner.address;
            std::optional<int> view;
            if (localPlayer)
            {
                int mode = 0;
                const uint32_t address = HookEngine::EngineAddress("CurrentViewMode");
                if (address && Read(reinterpret_cast<void*>(static_cast<uintptr_t>(address)), 0, mode)) view = mode;
            }
            return Policy::UseCockpitFlashOffset(localPlayer, view, true);
        }

        bool ReadObjectClass(void* object, void*& objectClass) noexcept
        {
            __try
            {
                void* sub = static_cast<unsigned char*>(object) + kGameObjectClassSubObjOffset;
                using GetClass = void* (__thiscall*)(void*);
                auto vtable = *reinterpret_cast<void***>(sub);
                objectClass = reinterpret_cast<GetClass>(vtable[0])(sub);
                return objectClass != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // Whether the firing object is a person/pilot. Persons have no fitted
        // craft section. Uses the object's RTTI class name containing "Person"
        // (same test as pilot_flashlight). Unknown identity counts as a vehicle,
        // so the flash fails closed.
        bool IsPersonObject(void* object) noexcept
        {
            char className[128] = {};
            const char* name = TryGetRttiClassName(object, className, sizeof(className));
            return name && std::strstr(name, "Person") != nullptr;
        }

        struct BindDiagnostics
        {
            float kick = 0;
            bool flashAllowed = true;
            int cockpitSlot = -1; // 0-based slot bound with cockpitFlashOffset placement
        };

        void BindRecoil(void* weapon, WeaponState& state, WP::BindRequest& request,
            bool renderOffsetDefaulted, float weaponKick, BindDiagnostics& diag)
        {
            diag.kick = 0;
            diag.flashAllowed = true;
            diag.cockpitSlot = -1;
            request.cockpitFlash.reset();
            if (!g_Settings.meshRecoil && !g_Settings.muzzleFlash) return;
            void* owner = reinterpret_cast<void*>(state.owner.address);
            const bool person = IsPersonObject(owner);
            const RecoilSlot* slotPtr = nullptr;
            uint64_t craftName = 0;
            int selected = -1;
            {
                void* carrier = nullptr;
                void* objectClass = nullptr;
                if (Read(owner, kCarrier, carrier) && ReadObjectClass(owner, objectClass))
                {
                    const auto config = g_CraftClasses.find(objectClass);
                    uint64_t name = 0;
                    if (config != g_CraftClasses.end() && Read(objectClass, kObjectClassName, name) &&
                        name == config->second.name)
                    {
                        bool ambiguous = false;
                        for (int slot = 0; slot < 5; ++slot)
                        {
                            void* candidate = nullptr;
                            if (!Read(carrier, kCarrierSlots + slot * sizeof(void*), candidate)) { ambiguous = true; break; }
                            if (candidate == weapon)
                            {
                                if (selected != -1) { ambiguous = true; break; } // ambiguous native slot identity
                                selected = slot;
                            }
                        }
                        if (!ambiguous && selected >= 0)
                        {
                            slotPtr = &config->second.slots[selected];
                            craftName = config->second.name;
                        }
                    }
                }
            }
            if (g_Settings.muzzleFlash)
            {
                const bool hasOffset = slotPtr && slotPtr->flashOffset;
                if (hasOffset)
                    WP::NativePolicy::ApplyCraftFlashOffset(request.flash, renderOffsetDefaulted, *slotPtr->flashOffset);
                diag.flashAllowed = Policy::FlashAllowed(person, hasOffset);
                if (!diag.flashAllowed)
                {
                    if (slotPtr && (request.flash.IsMesh() || request.flash.muzzleRender.Valid()) &&
                        g_FlashSkipLogged.insert({ craftName, selected }).second)
                    {
                        char odf[9] = {}; std::memcpy(odf, &craftName, 8);
                        LogShimA(LogLevel::Info, "WEAPONFX", "ODF=%s slot %d flash skipped: no flashOffset%d",
                            odf, selected + 1, selected + 1);
                    }
                    Policy::StripMeshAndRenderFlash(request.flash);
                }
                // Cockpit placement never enables a flash: only an allowed one moves.
                else if (slotPtr && slotPtr->cockpitFlashOffset &&
                    (request.flash.IsMesh() || request.flash.muzzleRender.Valid()))
                {
                    const auto cockpit = Policy::CockpitFlashOffsets(request.flash, renderOffsetDefaulted,
                        *slotPtr->cockpitFlashOffset);
                    // Bind only when it moves something (an explicit muzzleRenderOffset
                    // on a render-only weapon leaves nothing to move).
                    const auto& m = cockpit.mesh; const auto& r = cockpit.render;
                    const auto& m0 = request.flash.offset; const auto& r0 = request.flash.muzzleRender.offset;
                    if (m.x != m0.x || m.y != m0.y || m.z != m0.z || r.x != r0.x || r.y != r0.y || r.z != r0.z)
                    {
                        request.cockpitFlash = cockpit;
                        diag.cockpitSlot = selected;
                    }
                }
            }
            if (!g_Settings.meshRecoil || !slotPtr) return;
            const auto& slot = *slotPtr;
            // Effective kick comes from the weapon actually fired in this slot.
            const float kick = Policy::EffectiveKick(slot.kick, weaponKick);
            diag.kick = kick;
            if (kick <= 0) return;
            if (slot.animationPresent)
            {
                auto animation = slot.animation;
                // An explicit clip wins even if unavailable: never silently
                // slide a barrel that an authored animation was meant to own.
                animation.length = 1;
                if (!animation.Valid()) return;
                const bool worldOk = ExuAnimation(state.owner, animation.clip, false, 0, 0, &animation.length) != 0;
                const bool cockpitOk = !worldOk && animation.cockpit &&
                    ExuAnimation(state.owner, animation.clip, true, 0, 0, &animation.length) != 0;
                if (!worldOk && !cockpitOk) return;
                if (person)
                {
                    if (const auto stock = Policy::HardcodedPersonAnimationProfile(animation.clip))
                    {
                        animation.completionLimit = stock->completionLimit;
                        animation.holdAtEnd = stock->holdAtEnd;
                        if (!slot.playbackRatePresent) animation.playbackRate = stock->playbackRate;
                    }
                }
                if (animation.Valid()) request.animation = std::move(animation);
                return;
            }
            if (!slot.node) return;
            const float distance = Policy::ScaledRecoilDistance(slot.distance, kick);
            if (!std::isfinite(slot.distance) || slot.distance <= 0 || slot.distance > 10 ||
                !std::isfinite(distance) || distance <= 0 || distance > 10 ||
                !std::isfinite(slot.returnSpeed) || slot.returnSpeed <= 0 || slot.returnSpeed > 100) return;
            const auto id = *slot.node;
            const auto found = WP::FindMeshNode(reinterpret_cast<uintptr_t>(state.root), id, ReadMesh, nullptr);
            WP::Matrix rest;
            if (found.status != WP::MeshLookupStatus::Found ||
                !Read(reinterpret_cast<void*>(found.node), kMatrix, rest) || !WP::ValidPose(rest)) return;
            auto index = g_NodeByAddress.find(found.node);
            if (index != g_NodeByAddress.end())
            {
                auto old = g_Nodes.find(index->second);
                if (index->second.first == state.owner && old != g_Nodes.end() &&
                    old->second.root == state.root && old->second.id == id && old->second.supported)
                    state.node = index->second.second;
                else return; // lifetime/reload disagreement must be qualified, never guessed
            }
            else
            {
                if (g_Nodes.size() >= WP::kMaxBindings) return;
                const auto generation = NextLifetime();
                if (!generation) return;
                state.node = { found.node, generation };
                const NodeKey key = { state.owner, state.node };
                g_Nodes.emplace(key, NodeState{ state.root, id, rest, true, slot.cockpit });
                try { g_NodeByAddress.emplace(found.node, key); }
                catch (...) { g_Nodes.erase(key); state.node = {}; throw; }
            }
            request.recoil = WP::RecoilBinding{ state.node, rest, distance, slot.returnSpeed };
        }

        void __cdecl ObserveShot(void* weapon, const WP::Matrix* finalPose,
            void* ownerRoot, void* ordnance) noexcept
        {
            auto* runtime = ActiveRuntime();
            if (!runtime || !ordnance || !weapon || !finalPose) return;
            try
            {
                // Every local-pilot shot counts toward pool ammoCost, bound
                // presentation or not (no recoil/flash = no token below).
                {
                    void* root = nullptr;
                    void* shooter = nullptr;
                    void* user = nullptr;
                    int handle = 0;
                    const uintptr_t userSlot = EngineGlobals::UserObjectSlot();
                    if (userSlot && Read(reinterpret_cast<void*>(userSlot), 0, user) && user &&
                        Read(weapon, kWeaponRoot, root) && root && TryGetGameObjectFromObj76(root, shooter) &&
                        shooter == user && TryGetGameObjectHandleValue(shooter, handle) && handle != 0)
                        g_LocalPilotShotHandle = static_cast<uint32_t>(handle);
                }
                auto found = g_Weapons.find(weapon);
                if (found == g_Weapons.end()) return; // constructor/lifetime seam was missed
                auto& state = found->second;
                WP::Matrix committed;
                if (!Read(finalPose, 0, committed) || !WP::ValidPose(committed)) return;
                if (!state.token.Valid())
                {
                    void* object = nullptr;
                    int handle = 0;
                    if (!Read(weapon, kWeaponRoot, state.root) || state.root != ownerRoot ||
                        !Read(weapon, kWeaponObject, state.object) ||
                        !TryGetGameObjectFromObj76(state.root, object) ||
                        !TryGetGameObjectHandleValue(object, handle)) return;
                    state.owner = { reinterpret_cast<uintptr_t>(object), static_cast<uint32_t>(handle) };
                    if (!LiveOwner(state.owner, state.root)) return;
                    WP::BindRequest request;
                    request.owner = state.owner;
                    request.weapon = { reinterpret_cast<uintptr_t>(weapon), state.lifetime };
                    void* objectClass = nullptr;
                    uint64_t name = 0;
                    bool renderDefaulted = false;
                    float weaponKick = 0;
                    if (Read(weapon, kWeaponClass, objectClass))
                    {
                        const auto config = g_FlashClasses.find(objectClass);
                        if (config != g_FlashClasses.end() && Read(objectClass, kWeaponClassName, name) &&
                            name == config->second.name)
                        {
                            request.flash = config->second.config;
                            renderDefaulted = config->second.renderOffsetDefaulted;
                            weaponKick = config->second.kick;
                        }
                    }
                    BindDiagnostics diag;
                    BindRecoil(weapon, state, request, renderDefaulted, weaponKick, diag);
                    const auto token = runtime->Bind(request);
                    if (!token) return;
                    state.token = *token;
                    state.cockpitFlash = request.cockpitFlash.has_value();
                    LogShimA(LogLevel::Info, "WEAPONFX", "presentation bound handle=%u recoil=%s clip=%s flashMesh=%s flashOffset=%.2f,%.2f,%.2f kick=%.2f flash=%s",
                        static_cast<unsigned>(state.owner.lifetime), request.animation ? "animation" : request.recoil ? "node" : "none",
                        request.animation ? request.animation->clip.c_str() : "", request.flash.mesh.c_str(),
                        request.flash.offset.x, request.flash.offset.y, request.flash.offset.z,
                        diag.kick, diag.flashAllowed ? "on" : "off(no craft offset)");
                    if (state.cockpitFlash)
                        LogShimA(LogLevel::Info, "WEAPONFX", "presentation bound handle=%u slot %d cockpitFlashOffset mesh=%.2f,%.2f,%.2f render=%.2f,%.2f,%.2f (player cockpit view only)",
                            static_cast<unsigned>(state.owner.lifetime), diag.cockpitSlot + 1,
                            request.cockpitFlash->mesh.x, request.cockpitFlash->mesh.y, request.cockpitFlash->mesh.z,
                            request.cockpitFlash->render.x, request.cockpitFlash->render.y, request.cockpitFlash->render.z);
                }
                WP::Matrix current;
                if (!CurrentWeaponPose(weapon, state, current) || state.root != ownerRoot)
                { ReleaseWeapon(state); return; }
                state.correction = WeaponConvergence::Multiply(committed, WeaponConvergence::Invert(current));
                if (!WP::ValidPose(state.correction) || state.shot == std::numeric_limits<uint64_t>::max())
                { ReleaseWeapon(state); return; }
                const auto shot = runtime->Fire(state.token, ++state.shot, committed,
                    state.cockpitFlash && CockpitPlacement(state.owner));
                if (!shot.observed) ReleaseWeapon(state); // session/scene epoch changed
            }
            catch (...) {} // native shot was already built; cosmetics cannot undo it
        }

        // Native calls are isolated from C++ objects requiring unwinding.
        bool CreateNativeFlash(const char* name, const WP::Matrix* pose, void** storage) noexcept
        {
            __try
            {
                void* objectClass = g_RenderFind(name);
                if (!objectClass) return false;
                const auto table = *reinterpret_cast<void***>(objectClass);
                reinterpret_cast<RenderBuild>(table[2])(objectClass, storage, pose);
                return *storage != nullptr &&
                    *reinterpret_cast<void***>(static_cast<unsigned char*>(*storage) + kRenderBackReference) == storage;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool UpdateNativeFlash(void** storage, const WP::Matrix* pose) noexcept
        {
            __try
            {
                if (!*storage) return true;
                if (*reinterpret_cast<void***>(static_cast<unsigned char*>(*storage) + kRenderBackReference) != storage)
                    return false;
                g_RenderUpdate(storage, pose); // exact same slot, never a stack-local back-reference
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool DetachNativeFlash(void** storage) noexcept
        {
            __try
            {
                if (!*storage) return true;
                if (*reinterpret_cast<void***>(static_cast<unsigned char*>(*storage) + kRenderBackReference) != storage)
                    return false;
                g_RenderDetach(storage, nullptr, 0.0f); // native list retains ownership
                return *storage == nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool WriteModelPose(void* node, const WP::Matrix* pose) noexcept
        {
            __try { g_ModelPose(node, pose); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // ---- First-person cockpit twin --------------------------------------
        // ModelPose drives OBJ+0xC8 (world bone) and OBJ+0xCC (the same-named
        // bone in the cockpit skeleton, bound by FUN_0067e430). When the
        // cockpit reuses the world mesh, that CC bone is a hidden band-1 bone
        // and the visible gun is its band-2 twin, which nothing binds. Drive the
        // twin with the same slide, for the local player only. Every Ogre call
        // is an exact OgreMain export; nothing is cached across frames except
        // the rest pose of a twin in mid-kick, re-validated each apply.
        constexpr size_t kObjCockpitBone = 0xCC;          // FUN_0067e430
        constexpr size_t kGameObjectRenderOwner = 0xF0;    // walker_cockpit_trace
        constexpr size_t kRenderOwnerCockpitSkeleton = 0xCC; // FUN_006802b0
        constexpr unsigned kMaxCockpitBones = 512;

        struct OgreVec { float x, y, z; };
        struct OgreQuat { float w, x, y, z; };
        using FnNumBones = unsigned short (__thiscall*)(void*);
        using FnGetBone = void* (__thiscall*)(void*, unsigned short);
        using FnGetName = const std::string& (__thiscall*)(void*);
        using FnGetVec = const OgreVec& (__thiscall*)(void*);
        using FnGetQuat = const OgreQuat& (__thiscall*)(void*);
        using FnSetPos = void (__thiscall*)(void*, float, float, float);
        using FnSetManual = void (__thiscall*)(void*, bool);
        using FnIsManual = bool (__thiscall*)(void*);
        struct CockpitOgre
        {
            FnNumBones numBones = nullptr; FnGetBone getBone = nullptr; FnGetName getName = nullptr;
            FnGetVec getPosition = nullptr; FnGetQuat getOrientation = nullptr; FnSetPos setPosition = nullptr;
            FnSetManual setManual = nullptr; FnIsManual isManual = nullptr;
        } g_CockpitOgre;
        int g_CockpitOgreState = 0; // 0 unresolved, 1 ready, -1 failed (latched)

        struct CockpitTwin
        {
            void* skeleton = nullptr;
            void* bone = nullptr;
            OgreVec rest{};
            OgreQuat orientation{};
            bool wasManual = false;
        };
        std::map<NodeKey, CockpitTwin> g_CockpitTwins;
        std::set<uint64_t> g_CockpitLogged;

        void* UniqueOgreExport(const char* name)
        {
            const auto matches = OgreRuntime::FindExportsContaining(name);
            for (const auto& match : matches) if (match.name == name) return match.address;
            return nullptr;
        }

        bool CockpitOgreReady() noexcept
        {
            if (g_CockpitOgreState) return g_CockpitOgreState > 0;
            if (!OgreRuntime::IsLoaded()) return false;
            try
            {
                auto& o = g_CockpitOgre;
                o.numBones = reinterpret_cast<FnNumBones>(UniqueOgreExport("?getNumBones@Skeleton@Ogre@@UBEGXZ"));
                o.getBone = reinterpret_cast<FnGetBone>(UniqueOgreExport("?getBone@Skeleton@Ogre@@UBEPAVBone@2@G@Z"));
                o.getName = reinterpret_cast<FnGetName>(UniqueOgreExport(
                    "?getName@Node@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
                o.getPosition = reinterpret_cast<FnGetVec>(UniqueOgreExport("?getPosition@Node@Ogre@@UBEABVVector3@2@XZ"));
                o.getOrientation = reinterpret_cast<FnGetQuat>(UniqueOgreExport("?getOrientation@Node@Ogre@@UBEABVQuaternion@2@XZ"));
                o.setPosition = reinterpret_cast<FnSetPos>(UniqueOgreExport("?setPosition@Node@Ogre@@UAEXMMM@Z"));
                o.setManual = reinterpret_cast<FnSetManual>(UniqueOgreExport("?setManuallyControlled@Bone@Ogre@@QAEX_N@Z"));
                o.isManual = reinterpret_cast<FnIsManual>(UniqueOgreExport("?isManuallyControlled@Bone@Ogre@@QBE_NXZ"));
                const bool ready = o.numBones && o.getBone && o.getName && o.getPosition && o.getOrientation &&
                    o.setPosition && o.setManual && o.isManual;
                g_CockpitOgreState = ready ? 1 : -1;
                LogShimA(ready ? LogLevel::Info : LogLevel::Warn, "WEAPONFX", "cockpit recoil Ogre exports %s",
                    ready ? "resolved" : "missing; cockpit recoil stays off");
            }
            catch (...) { g_CockpitOgreState = -1; }
            return g_CockpitOgreState > 0;
        }

        bool OgreObject(const void* object) noexcept
        {
            void* vptr = nullptr;
            return object && Read(object, 0, vptr) && OgreRuntime::ContainsAddress(vptr);
        }

        // Finds the band-2 twin of `bound` in `skeleton`; fails unless the
        // skeleton also holds `bound` itself (proves it is this craft's cockpit).
        void* FindCockpitTwinRaw(void* skeleton, void* bound, const WP::MeshId* id) noexcept
        {
            __try
            {
                const auto& o = g_CockpitOgre;
                const unsigned count = o.numBones(skeleton);
                if (!count || count > kMaxCockpitBones) return nullptr;
                void* twin = nullptr;
                bool owns = false;
                for (unsigned i = 0; i < count; ++i)
                {
                    void* bone = o.getBone(skeleton, static_cast<unsigned short>(i));
                    if (!bone) continue;
                    if (bone == bound) { owns = true; continue; }
                    const std::string& name = o.getName(bone);
                    if (Policy::CockpitTwinMatches(std::string_view(name.data(), name.size()), *id))
                    {
                        if (twin) return nullptr; // ambiguous twin
                        twin = bone;
                    }
                }
                return owns ? twin : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        bool ReadBoneRaw(void* bone, OgreVec& position, OgreQuat& orientation, bool& manual) noexcept
        {
            __try
            {
                position = g_CockpitOgre.getPosition(bone);
                orientation = g_CockpitOgre.getOrientation(bone);
                manual = g_CockpitOgre.isManual(bone);
                return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
                    std::isfinite(orientation.w) && std::isfinite(orientation.x) &&
                    std::isfinite(orientation.y) && std::isfinite(orientation.z);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool WriteBoneRaw(void* bone, const OgreVec& position, bool manual) noexcept
        {
            __try
            {
                if (manual) g_CockpitOgre.setManual(bone, true);
                g_CockpitOgre.setPosition(bone, position.x, position.y, position.z);
                if (!manual) g_CockpitOgre.setManual(bone, false);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // Live, player-owned cockpit skeleton and the twin of this node, or null.
        void* ResolveCockpitTwin(const NodeKey& key, const NodeState& record, void*& skeleton, bool& playerOwned) noexcept
        {
            skeleton = nullptr;
            playerOwned = false;
            const auto& owner = key.first;
            void* user = nullptr;
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            if (!slot || !Read(reinterpret_cast<void*>(slot), 0, user) ||
                reinterpret_cast<uintptr_t>(user) != owner.address) return nullptr;
            playerOwned = true;
            if (!CockpitOgreReady()) return nullptr;
            void* renderOwner = nullptr;
            void* bound = nullptr;
            if (!Read(user, kGameObjectRenderOwner, renderOwner) || !renderOwner ||
                !Read(renderOwner, kRenderOwnerCockpitSkeleton, skeleton) || !OgreObject(skeleton) ||
                !Read(reinterpret_cast<void*>(key.second.address), kObjCockpitBone, bound) || !OgreObject(bound))
            { skeleton = nullptr; return nullptr; }
            void* twin = FindCockpitTwinRaw(skeleton, bound, &record.id);
            if (!twin) skeleton = nullptr;
            return twin;
        }

        void LogCockpitOnce(const NodeKey& key, const NodeState& record, const char* outcome)
        {
            if (!g_CockpitLogged.insert(key.second.lifetime).second) return;
            char node[9] = {}; std::memcpy(node, record.id.data(), 8);
            LogShimA(LogLevel::Info, "WEAPONFX", "cockpit recoil node=%s %s", node, outcome);
        }

        // Called with every staged world pose; displacement 0 restores rest.
        void ApplyCockpitTwin(const NodeKey& key, const NodeState& record, float displacement) noexcept
        {
            try
            {
                auto existing = g_CockpitTwins.find(key);
                if (!record.cockpit)
                {
                    if (existing == g_CockpitTwins.end()) return;
                    displacement = 0;
                }
                void* skeleton = nullptr;
                bool playerOwned = false;
                void* twin = ResolveCockpitTwin(key, record, skeleton, playerOwned);
                if (existing != g_CockpitTwins.end() &&
                    (existing->second.skeleton != skeleton || existing->second.bone != twin))
                {
                    // Possession or cockpit rebuild: the old bone cannot be
                    // proven live, so it is forgotten, never written.
                    g_CockpitTwins.erase(existing);
                    existing = g_CockpitTwins.end();
                }
                if (!twin)
                {
                    if (playerOwned && record.cockpit && displacement != 0) LogCockpitOnce(key, record, "skipped: no band-2 twin in player cockpit");
                    return;
                }
                if (existing == g_CockpitTwins.end())
                {
                    if (displacement == 0) return; // never touched; nothing to restore
                    CockpitTwin state;
                    state.skeleton = skeleton; state.bone = twin;
                    if (!ReadBoneRaw(twin, state.rest, state.orientation, state.wasManual)) return;
                    existing = g_CockpitTwins.emplace(key, state).first;
                    if (g_CockpitLogged.insert(key.second.lifetime).second)
                    {
                        char node[9] = {}; std::memcpy(node, record.id.data(), 8);
                        const auto f = Policy::BoneForward({ state.orientation.w, state.orientation.x,
                            state.orientation.y, state.orientation.z });
                        LogShimA(LogLevel::Info, "WEAPONFX", "cockpit recoil node=%s driving band-2 twin rest=%.3f,%.3f,%.3f forward=%.3f,%.3f,%.3f kick=%.3f",
                            node, state.rest.x, state.rest.y, state.rest.z, f.x, f.y, f.z, displacement);
                    }
                }
                const auto& state = existing->second;
                if (displacement == 0)
                {
                    WriteBoneRaw(twin, state.rest, state.wasManual);
                    g_CockpitTwins.erase(existing);
                    return;
                }
                const auto p = Policy::CockpitRecoilPosition({ state.rest.x, state.rest.y, state.rest.z },
                    { state.orientation.w, state.orientation.x, state.orientation.y, state.orientation.z }, displacement);
                if (!WriteBoneRaw(twin, { p.x, p.y, p.z }, true)) g_CockpitTwins.erase(existing);
            }
            catch (...) {}
        }

        class NativeBackend final : public WP::Backend
        {
        public:
            bool CreateMeshFlash(const WP::FlashConfig& config, const WP::Identity& owner,
                const WP::Matrix& pose, float remaining, WP::MeshFlashToken& token) noexcept override
            {
                if (token || !config.IsMesh() || !config.Valid() || !WP::ValidPose(pose) || remaining < 0.005f) return false;
                BzrOdfFlashBridge::Spec spec;
                spec.cookie = NextLifetime();
                if (!spec.cookie) return false;
                spec.owner = static_cast<uint32_t>(owner.lifetime);
                spec.mesh = config.mesh.c_str(); spec.material = config.material.c_str();
                const float values[12] = {pose.rightX, pose.rightY, pose.rightZ, pose.upX, pose.upY, pose.upZ,
                    pose.frontX, pose.frontY, pose.frontZ, static_cast<float>(pose.positionX),
                    static_cast<float>(pose.positionY), static_cast<float>(pose.positionZ)};
                std::copy(std::begin(values), std::end(values), spec.pose);
                spec.duration = remaining; spec.startScale = config.startScale; spec.finishScale = config.finishScale;
                spec.rollRadians = config.rollDegrees * 0.01745329251994329577f;
                HMODULE module = nullptr;
                if (!GetModuleHandleExW(0, L"exu.dll", &module))
                {
                    if (!g_MeshFlashUnavailableLogged)
                        LogShimA(LogLevel::Warn, "WEAPONFX", "mesh flashes need the companion EXU loaded by this mission; recoil remains independent");
                    g_MeshFlashUnavailableLogged = true;
                    return false;
                }
                using Spawn = uint32_t (__cdecl*)(const BzrOdfFlashBridge::Spec*);
                auto spawn = reinterpret_cast<Spawn>(GetProcAddress(module, "EXU_SpawnOdfFlash"));
                if (!spawn) spawn = reinterpret_cast<Spawn>(GetProcAddress(module, "_EXU_SpawnOdfFlash"));
                if (spawn) token.id = spawn(&spec);
                if (token.id) token.cookie = spec.cookie;
                FreeLibrary(module);
                if (!token && !g_MeshFlashUnavailableLogged)
                    LogShimA(LogLevel::Warn, "WEAPONFX", "EXU mesh flash declined mesh=%s; verify companion export, assets and exu.log", config.mesh.c_str());
                if (!token) g_MeshFlashUnavailableLogged = true;
                return static_cast<bool>(token);
            }
            bool CancelMeshFlash(WP::MeshFlashToken& token) noexcept override
            {
                HMODULE module = nullptr;
                if (!token || !GetModuleHandleExW(0, L"exu.dll", &module)) { token = {}; return true; }
                using Cancel = int (__cdecl*)(uint32_t, uint64_t);
                auto cancel = reinterpret_cast<Cancel>(GetProcAddress(module, "EXU_CancelOdfFlash"));
                if (!cancel) cancel = reinterpret_cast<Cancel>(GetProcAddress(module, "_EXU_CancelOdfFlash"));
                const bool done = cancel && cancel(token.id, token.cookie);
                FreeLibrary(module);
                if (done) token = {};
                return done;
            }
            bool ApplyAnimation(const WP::Identity& owner, const WP::AnimationBinding& animation,
                float time, bool active) noexcept override
            {
                const bool cockpitOk = animation.cockpit &&
                    ExuAnimation(owner, animation.clip, true, active ? 1 : 2, time) != 0;
                const bool worldOk = ExuAnimation(owner, animation.clip, false, active ? 1 : 2, time) != 0;
                return Policy::AnimationApplySucceeded(active, animation.cockpit, worldOk, cockpitOk);
            }
            bool CreateFlash(std::string_view effect, const WP::Matrix& pose, void*& storage) noexcept override
            {
                if (storage || effect.empty() || effect.size() >= 64 || !WP::ValidPose(pose)) return false;
                char name[64] = {};
                std::memcpy(name, effect.data(), effect.size());
                const bool created = CreateNativeFlash(name, &pose, &storage);
                if (created && ++g_RenderCreates <= 3)
                    LogShimA(LogLevel::Info, "WEAPONFX", "muzzle render created effect=%s count=%u", name, g_RenderCreates);
                else if (!created && !g_RenderUnavailableLogged)
                {
                    LogShimA(LogLevel::Warn, "WEAPONFX", "muzzle render declined effect=%s; check mod ODF render resource; mesh/recoil remain independent", name);
                    g_RenderUnavailableLogged = true;
                }
                return created;
            }
            bool UpdateFlash(void*& storage, const WP::Matrix& pose) noexcept override
            { return WP::ValidPose(pose) && UpdateNativeFlash(&storage, &pose); }
            bool DetachFlash(void*& storage) noexcept override
            {
                const bool detached = DetachNativeFlash(&storage);
                if (detached && ++g_RenderDetaches <= 3)
                    LogShimA(LogLevel::Info, "WEAPONFX", "muzzle render detached count=%u", g_RenderDetaches);
                return detached;
            }
            bool ApplyRecoil(const WP::Identity& owner, const WP::Identity& node,
                const WP::Matrix& visual) noexcept override
            {
                try
                {
                    const auto found = g_Nodes.find({ owner, node });
                    if (found == g_Nodes.end() || !LiveOwner(owner, found->second.root)) return true;
                    const auto match = WP::FindMeshNode(reinterpret_cast<uintptr_t>(found->second.root),
                        found->second.id, ReadMesh, nullptr);
                    if (match.status != WP::MeshLookupStatus::Found || match.node != node.address) return true;
                    WP::Matrix current;
                    if (!Read(reinterpret_cast<void*>(node.address), kMatrix, current) || !WP::ValidPose(current))
                        return false;
                    const auto& rest = found->second.rest;
                    if (!found->second.supported || current.positionX != rest.positionX ||
                        current.positionY != rest.positionY || current.positionZ != rest.positionZ)
                    {
                        found->second.supported = false;
                        ApplyCockpitTwin(found->first, found->second, 0);
                        return WriteModelPose(reinterpret_cast<void*>(node.address), &current);
                    }
                    if (!WP::ValidPose(visual) || !WriteModelPose(reinterpret_cast<void*>(node.address), &visual))
                        return false;
                    ApplyCockpitTwin(found->first, found->second, Policy::RecoilDisplacement(rest, visual));
                    return true;
                }
                catch (...) { return false; }
            }
        };
        NativeBackend g_Backend; // must survive outstanding native back-references until process exit

        bool EnsureRuntime() noexcept
        {
            static bool registered = false;
            if (!registered)
            {
                try { registered = RegisterQualifiedWeaponPresentationBackend(g_Backend, g_Settings); }
                catch (...) { return false; }
            }
            return registered;
        }

        void* __fastcall WeaponCtorHook(void* weapon, void*, void* object, void* objectClass)
        {
            WaitForInstallation();
            if (g_Ready && EngineThread())
            {
                const auto previous = g_Weapons.find(weapon);
                if (previous != g_Weapons.end())
                {
                    ReleaseWeapon(previous->second);
                    g_Weapons.erase(previous);
                    RefreshWeaponPresentationState();
                }
            }
            void* result = g_WeaponCtor(weapon, object, objectClass);
            if (g_Ready && EngineThread() && result)
            {
                try
                {
                    const auto lifetime = NextLifetime();
                    if (lifetime && g_Weapons.size() < WP::kMaxBindings)
                    {
                        WeaponState state; state.lifetime = lifetime;
                        g_Weapons.insert_or_assign(result, state);
                    }
                }
                catch (...) {}
            }
            return result;
        }

        void __fastcall WeaponDtorHook(void* weapon, void*)
        {
            WaitForInstallation();
            if (g_Ready && EngineThread())
            {
                auto found = g_Weapons.find(weapon);
                if (found != g_Weapons.end()) { ReleaseWeapon(found->second); g_Weapons.erase(found); }
                RefreshWeaponPresentationState(); // detach before original native object destruction
            }
            g_WeaponDtor(weapon);
        }

        bool GameWindowFocused() noexcept
        {
            const HWND fg = GetForegroundWindow();
            if (!fg) return false;
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            return pid == GetCurrentProcessId();
        }

        // Chat, console or text entry suppresses game input (the flag the BZ2
        // control scheme reads at HudFadeCommandInputs + 0x88). Unresolved or
        // unreadable counts as suppressed, so a typed letter never fires a key.
        bool GameInputSuppressed() noexcept
        {
            const uint32_t inputs = HookEngine::EngineAddress("HudFadeCommandInputs");
            uint32_t suppressed = 1;
            if (!inputs || !HookEngine::ReadMemory(inputs + 0x88, &suppressed, sizeof(suppressed)))
                return true;
            return suppressed != 0;
        }

        int PlayPilotSound(const char* file) noexcept
        {
            if (!g_BzrFn_PlayGlobalSound) return 0;
            __try { return g_BzrFn_PlayGlobalSound(file, 0, 0, 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        // ---- Procedural pilot motion (pilot_fp_motion_policy.h) -------------
        // The bone rests at identity by contract and no clip keys it, so the
        // pose is written outright. The skeleton is looked up again on every
        // write and nothing is kept, so a rebuilt viewmodel is never touched
        // through an old pointer.
        using FnSetOrientation = void (__thiscall*)(void*, float, float, float, float);

        int WriteMotionBoneRaw(void* skeleton, const std::string& name, const PilotFpMotionPolicy::Vec3& offset,
            const PilotFpMotionPolicy::Quat& turn, FnSetOrientation setOrientation) noexcept
        {
            __try
            {
                const auto& o = g_CockpitOgre;
                const unsigned count = o.numBones(skeleton);
                if (!count || count > kMaxCockpitBones) return 0;
                for (unsigned i = 0; i < count; ++i)
                {
                    void* bone = o.getBone(skeleton, static_cast<unsigned short>(i));
                    if (!bone) continue;
                    const std::string& found = o.getName(bone);
                    if (found.size() != name.size() || std::memcmp(found.data(), name.data(), name.size()) != 0) continue;
                    o.setManual(bone, true); // keeps Ogre's per-frame pose reset off it
                    o.setPosition(bone, offset.x, offset.y, offset.z);
                    setOrientation(bone, turn.w, turn.x, turn.y, turn.z);
                    return 1;
                }
                return -1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        // False when the viewmodel could not be reached this step; a bone the
        // skeleton does not have counts as done, so it is not searched for again.
        bool ApplyPilotMotion(void* user, uint64_t className, const PilotFpMotionPolicy::Config& config,
            const PilotFpMotionPolicy::Pose& pose) noexcept
        {
            try
            {
                static FnSetOrientation setOrientation = nullptr;
                static bool resolved = false;
                if (!CockpitOgreReady()) return false;
                if (!resolved)
                {
                    resolved = true;
                    setOrientation = reinterpret_cast<FnSetOrientation>(UniqueOgreExport("?setOrientation@Node@Ogre@@UAEXMMMM@Z"));
                    if (!setOrientation) LogShimA(LogLevel::Warn, "WEAPONFX", "pilot motion off: Ogre setOrientation export missing");
                }
                void* renderOwner = nullptr;
                void* skeleton = nullptr;
                if (!setOrientation || !Read(user, kGameObjectRenderOwner, renderOwner) || !renderOwner ||
                    !Read(renderOwner, kRenderOwnerCockpitSkeleton, skeleton) || !OgreObject(skeleton)) return false;
                const int result = WriteMotionBoneRaw(skeleton, config.bone, pose.offset, pose.Orientation(), setOrientation);
                static std::set<std::pair<uint64_t, int>> logged;
                if (result != 0 && logged.size() < 32 && logged.insert({ className, result }).second)
                {
                    char odf[9] = {}; std::memcpy(odf, &className, 8);
                    LogShimA(result > 0 ? LogLevel::Info : LogLevel::Warn, "WEAPONFX", "ODF=%s motionBone %s %s", odf,
                        config.bone.c_str(), result > 0 ? "driven" : "not in the first-person skeleton");
                }
                return result != 0;
            }
            catch (...) { return false; }
        }

        void TickPilotFpPresentation(float dt) noexcept
        {
            struct MotionGuard
            {
                bool ticked = false;
                ~MotionGuard() { if (!ticked) { g_PilotMotion.Reset(); g_PilotMotionDirty = true; } }
            } motionGuard;

            // Every return before the cue tick below also drops waiting sounds.
            struct CueGuard
            {
                bool ticked = false;
                ~CueGuard() { if (!ticked) g_PilotSoundCues.Clear(); }
            } cueGuard;

            const uint32_t shotHandle = g_LocalPilotShotHandle;
            g_LocalPilotShotHandle = 0;

            auto applyExu = [](uint32_t handle, const std::string& clip, int mode, float time, float* length) noexcept -> int
            {
                const WP::Identity owner{ 0, handle };
                return ExuAnimation(owner, clip, true, mode, time, length);
            };

            if (!g_Settings.meshRecoil)
            {
                g_PilotFpController.Reset(applyExu);
                g_PilotAmmoController.Reset();
                g_WeaponInspectWasDown = false;
                g_WeaponReloadWasDown = false;
                return;
            }

            try
            {
                void* user = nullptr;
                const uintptr_t userSlot = EngineGlobals::UserObjectSlot();
                if (!userSlot || !Read(reinterpret_cast<void*>(userSlot), 0, user) || !user || !IsPersonObject(user))
                {
                    g_PilotFpController.Reset(applyExu);
                    g_PilotAmmoController.Reset();
                    g_WeaponInspectWasDown = false;
                    g_WeaponReloadWasDown = false;
                    return;
                }

                int handle = 0;
                if (!TryGetGameObjectHandleValue(user, handle) || handle == 0) // live handles often have the top bit set
                {
                    g_PilotFpController.Reset(applyExu);
                    g_PilotAmmoController.Reset();
                    g_WeaponInspectWasDown = false;
                    g_WeaponReloadWasDown = false;
                    return;
                }

                void* objectClass = nullptr;
                uint64_t className = 0;
                const PilotPolicy::PilotPresentationConfig* pilotConfig = nullptr;
                const PilotFpMotionPolicy::Config* motionConfig = nullptr;
                if (ReadObjectClass(user, objectClass))
                {
                    const auto found = g_CraftClasses.find(objectClass);
                    if (found != g_CraftClasses.end() && Read(objectClass, kObjectClassName, className) &&
                        className == found->second.name)
                    {
                        pilotConfig = &found->second.pilot;
                        if (found->second.motion.Enabled()) motionConfig = &found->second.motion;
                    }
                }
                // Pools stopping on a still-live pilot hand the stock ammo back.
                auto releaseAmmoPools = [user, handle]() noexcept
                {
                    int32_t stockCur = 0, stockMax = 0;
                    if (g_PilotAmmoController.TakeStockRestore(static_cast<uint32_t>(handle), stockCur, stockMax))
                    {
                        const uint32_t obfMax = static_cast<uint32_t>(stockMax) ^ ObjectLayout::kGameObjectAmmoObfuscationKey;
                        const uint32_t obfCur = static_cast<uint32_t>(stockCur) ^ ObjectLayout::kGameObjectAmmoObfuscationKey;
                        Write(user, ObjectLayout::kGameObjectMaxAmmoObfuscated, obfMax);
                        Write(user, kGameObjectCurAmmoObfuscated, obfCur);
                        Write(user, kGameObjectAmmoRatio, stockMax > 0 ? static_cast<float>(stockCur) / static_cast<float>(stockMax) : 0.0f);
                    }
                    g_PilotAmmoController.Reset();
                };
                if (!pilotConfig || (!pilotConfig->HasAnyPresentation() && !pilotConfig->HasAnyAmmoPool() && !pilotConfig->HasAnySound() && !motionConfig))
                {
                    g_PilotFpController.Reset(applyExu);
                    releaseAmmoPools();
                    g_WeaponInspectWasDown = false;
                    g_WeaponReloadWasDown = false;
                    return;
                }

                int viewMode = 0;
                const uint32_t viewAddr = HookEngine::EngineAddress("CurrentViewMode");
                const bool cockpitView = viewAddr &&
                    Read(reinterpret_cast<void*>(static_cast<uintptr_t>(viewAddr)), 0, viewMode) &&
                    viewMode == Policy::kCockpitViewMode;

                int activeSlot = -1;
                void* carrier = nullptr;
                uint32_t selectedMask = 0;
                if (Read(user, kCarrier, carrier) && carrier && Read(carrier, kCarrierSelectedMask, selectedMask))
                    activeSlot = PilotPolicy::ActiveSlotFromSelectedMask(selectedMask);

                uint32_t rawCurAmmo = 0, rawMaxAmmo = 0;
                int32_t curAmmo = 0, maxAmmo = 0;
                const bool hasAmmo = Read(user, kGameObjectCurAmmoObfuscated, rawCurAmmo) &&
                    Read(user, ObjectLayout::kGameObjectMaxAmmoObfuscated, rawMaxAmmo);
                if (hasAmmo)
                {
                    curAmmo = static_cast<int32_t>(rawCurAmmo ^ ObjectLayout::kGameObjectAmmoObfuscationKey);
                    maxAmmo = static_cast<int32_t>(rawMaxAmmo ^ ObjectLayout::kGameObjectAmmoObfuscationKey);
                }

                const bool focused = GameWindowFocused() && !GameInputSuppressed();
                bool inspectPressed = false;
                if (g_WeaponInspectVk != 0 && focused)
                {
                    const bool down = (GetAsyncKeyState(static_cast<int>(g_WeaponInspectVk)) & 0x8000) != 0;
                    inspectPressed = down && !g_WeaponInspectWasDown;
                    g_WeaponInspectWasDown = down;
                }
                else
                {
                    g_WeaponInspectWasDown = false;
                }

                bool reloadPressed = false;
                if (g_WeaponReloadVk != 0 && focused)
                {
                    const bool down = (GetAsyncKeyState(static_cast<int>(g_WeaponReloadVk)) & 0x8000) != 0;
                    reloadPressed = down && !g_WeaponReloadWasDown;
                    g_WeaponReloadWasDown = down;
                }
                else
                {
                    g_WeaponReloadWasDown = false;
                }

                const uint32_t ownerHandle = static_cast<uint32_t>(handle);
                const bool shotFired = (shotHandle == ownerHandle);
                bool slotEmpty = (hasAmmo && maxAmmo > 0 && curAmmo <= 0);
                bool reloading = false;
                bool reloadRestarted = false;

                // Per-weapon pilot ammo pools (gameplay-affecting): SP or host-lifted MP/co-op only.
                const bool sp = IsSinglePlayerSession();
                const bool poolsAllowed = PilotPolicy::AmmoPoolsAllowed(sp, !sp && OsVersionHandshake::MpGateLiftActive());
                if (hasAmmo && poolsAllowed && pilotConfig->HasAnyAmmoPool())
                {
                    PilotPolicy::AmmoPoolTickInput poolIn;
                    poolIn.dt = dt;
                    poolIn.ownerHandle = ownerHandle;
                    poolIn.activeSlot = activeSlot;
                    poolIn.liveCurAmmo = curAmmo;
                    poolIn.liveMaxAmmo = maxAmmo;
                    poolIn.shotFired = shotFired;
                    poolIn.reloadPressed = reloadPressed;
                    const auto poolOut = g_PilotAmmoController.Tick(poolIn, pilotConfig);
                    if (poolOut.writeNative)
                    {
                        const uint32_t obfMax = static_cast<uint32_t>(poolOut.desiredMaxAmmo) ^ ObjectLayout::kGameObjectAmmoObfuscationKey;
                        const uint32_t obfCur = static_cast<uint32_t>(poolOut.desiredCurAmmo) ^ ObjectLayout::kGameObjectAmmoObfuscationKey;
                        Write(user, ObjectLayout::kGameObjectMaxAmmoObfuscated, obfMax);
                        Write(user, kGameObjectCurAmmoObfuscated, obfCur);
                        Write(user, kGameObjectAmmoRatio, poolOut.desiredAmmoRatio);
                    }
                    slotEmpty = poolOut.activeSlotEmpty;
                    reloading = poolOut.reloading;
                    reloadRestarted = poolOut.reloadRestarted;
                }
                else
                {
                    releaseAmmoPools();
                }

                uint32_t animState = 1;
                void* vhcl = nullptr;
                uint32_t groundFlags = 0;
                float vx = 0.0f, vy = 0.0f, vz = 0.0f;
                const bool grounded = Read(user, kPersonVehiclePtr, vhcl) && vhcl &&
                    Read(vhcl, kVehicleGroundFlags, groundFlags) &&
                    ((groundFlags & kVehicleGroundedBit) != 0u);
                const bool standingIdle = Read(user, kPersonAnimState, animState) &&
                    Read(user, kGameObjectVelocityX, vx) &&
                    Read(user, kGameObjectVelocityY, vy) &&
                    Read(user, kGameObjectVelocityZ, vz) &&
                    PilotPolicy::IsStandingIdle(animState, grounded, vx, vy, vz);

                PilotPolicy::TickInput tick;
                tick.dt = dt;
                tick.ownerHandle = ownerHandle;
                tick.cockpitView = cockpitView;
                tick.activeSlot = activeSlot;
                tick.slotEmpty = slotEmpty;
                tick.standingIdle = standingIdle;
                tick.shotFired = shotFired;
                tick.inspectPressed = inspectPressed;
                tick.reloading = reloading;
                tick.reloadRestarted = reloadRestarted;

                g_PilotFpController.Tick(tick, pilotConfig, applyExu);
                g_PilotSoundCues.Tick(tick, pilotConfig, g_PilotFpController.Channel(),
                    [](const std::string& file) {
                        const int sound = PlayPilotSound(file.c_str());
                        static int logged = 0;
                        if (logged < 20 && ++logged)
                            LogShimA(LogLevel::Info, "WEAPONFX", "pilot sound %s handle=%d", file.c_str(), sound);
                    });
                cueGuard.ticked = true;

                if (motionConfig && cockpitView)
                {
                    PilotFpMotionPolicy::TickInput motion;
                    motion.dt = dt;
                    motion.owner = ownerHandle;
                    motion.slot = activeSlot;
                    motion.shotFired = shotFired;
                    motion.moving = PilotFpMotionPolicy::IsMoving(animState, grounded, vx, vz);
                    // Another pilot's viewmodel may still hold an old pose.
                    if (g_PilotMotion.Owner() != ownerHandle) g_PilotMotionDirty = true;
                    const bool wasAtRest = g_PilotMotion.AtRest();
                    const auto pose = g_PilotMotion.Tick(motion, *motionConfig);
                    motionGuard.ticked = true;
                    // A viewmodel left mid-kick by a view change is put back by
                    // the first write after it returns.
                    if (!wasAtRest || !g_PilotMotion.AtRest() || g_PilotMotionDirty)
                        g_PilotMotionDirty = !ApplyPilotMotion(user, className, *motionConfig, pose);
                }
            }
            catch (...) {}
        }

        void __cdecl SimulationHook(float dt)
        {
            WaitForInstallation();
            if (auto* runtime = ActiveRuntime())
            {
                if (g_SimulationSerial != std::numeric_limits<uint64_t>::max())
                    runtime->BeginSimulationStep(++g_SimulationSerial, dt);
                TickPilotFpPresentation(dt);
            }
            else if (g_PilotFpController.Channel() != PilotPolicy::ActiveChannel::None ||
                     g_PilotAmmoController.OwnerHandle() != 0)
            {
                g_PilotFpController.Reset([](uint32_t handle, const std::string& clip, int mode, float time, float* length) noexcept -> int {
                    return ExuAnimation(WP::Identity{ 0, handle }, clip, true, mode, time, length);
                });
                g_PilotAmmoController.Reset();
            }
            g_Simulate(dt); // no dt from render or wall clock
        }

        void __fastcall SetWeaponHook(void* carrier, void*, int slot, void* weapon)
        {
            WaitForInstallation();
            void* previous = nullptr;
            if (g_Ready && EngineThread() && slot >= 0 && slot < 5 &&
                Read(carrier, kCarrierSlots + slot * sizeof(void*), previous) && previous != weapon)
            {
                auto found = g_Weapons.find(previous);
                if (found != g_Weapons.end()) ReleaseWeapon(found->second);
                RefreshWeaponPresentationState();
            }
            g_SetWeapon(carrier, slot, weapon);
        }

        void __cdecl ModelPoseHook(void* node, const WP::Matrix* nativePose)
        {
            WaitForInstallation();
            if (!g_Ready || !EngineThread()) { g_ModelPose(node, nativePose); return; }
            auto index = g_NodeByAddress.find(reinterpret_cast<uintptr_t>(node));
            if (index != g_NodeByAddress.end())
            {
                if (auto* runtime = ActiveRuntime())
                {
                    const auto key = index->second;
                    auto record = g_Nodes.find(key);
                    WP::Matrix copy, visual;
                    if (record != g_Nodes.end() && record->second.supported &&
                        LiveOwner(key.first, record->second.root) && Read(nativePose, 0, copy))
                    {
                        const auto& rest = record->second.rest;
                        if (copy.positionX != rest.positionX || copy.positionY != rest.positionY ||
                            copy.positionZ != rest.positionZ || !WP::ValidPose(copy))
                        { record->second.supported = false; g_ModelPose(node, nativePose); return; }
                        if (runtime->SetRecoilPose(key.first, key.second, copy) &&
                            runtime->TryGetVisualRecoilPose(key.first, key.second, visual))
                        { g_ModelPose(node, &visual); return; }
                    }
                }
            }
            g_ModelPose(node, nativePose); // gameplay input is never modified
        }

        bool ExactGogImage()
        {
            if (!ReferenceBuild::LiteralAddressesApply("Weapon presentation (native)")) return false;
            wchar_t path[32768] = {};
            const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
            if (!length || length >= std::size(path)) return false;
            std::string hash;
            // Steam's SteamStub-wrapped file unpacks to the same code; the
            // patcher installs this after the Steam settled-byte gate, and
            // ReplaceCall still byte-checks every site.
            return TryComputeFileSha256Hex(std::filesystem::path(path), hash) &&
                ReferenceBuild::IsReferenceSha256(hash);
        }

        bool ReplaceCall(uint32_t site, void* target, void* original)
        {
            uint8_t bytes[5] = {};
            if (!HookEngine::ReadMemory(site, bytes, sizeof(bytes)) || bytes[0] != 0xe8 ||
                HookEngine::ResolveRelCallTarget(site) != original) return false;
            auto payload = HookEngine::MakeJmp5Payload(site, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target)));
            payload[0] = 0xe8;
            return HookEngine::ApplyPatch({ site, HookEngine::PatchType::BYTES, std::move(payload),
                "Weapon presentation scoped call", true, std::vector<uint8_t>(bytes, bytes + 5) });
        }

        bool InstallCasingClassObserver()
        {
            const uint32_t site = HookEngine::ResolveNamedAddress("WeaponPresentation::WeaponClassPopCall");
            const uint32_t craft = HookEngine::ResolveNamedAddress("WeaponPresentation::CraftClassPopCall");
            const uint32_t pop = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");
            const uint32_t raw = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
            if (!site || !craft || !pop || !raw || HookEngine::ResolveRelCallTarget(site) != reinterpret_cast<void*>(pop) ||
                HookEngine::ResolveRelCallTarget(craft) != reinterpret_cast<void*>(pop)) return false;
            g_RawGet = reinterpret_cast<RawGet>(raw);
            Bridges::Configure(nullptr, reinterpret_cast<Bridges::PopScope>(pop), nullptr, ObserveWeaponClass, ObserveCraftClass);
            // Configure must retain the already-qualified shared factory.
            if (!ReplaceCall(site, reinterpret_cast<void*>(Bridges::WeaponClassScopePopBridge), reinterpret_cast<void*>(pop))) return false;
            g_WeaponScopeSite = site;
            if (!ReplaceCall(craft, reinterpret_cast<void*>(Bridges::CraftClassScopePopBridge), reinterpret_cast<void*>(pop))) return false;
            g_CraftScopeSite = craft;
            g_ClassReady = true;
            return true;
        }

        bool InstallCandidate()
        {
            // Resolve all semantic sites first. Partial install leaves observers
            // stood down; every already installed wrapper still forwards stock.
            const uint32_t ctor = HookEngine::ResolveNamedAddress("WeaponPresentation::WeaponCtor");
            const uint32_t dtor = HookEngine::ResolveNamedAddress("WeaponPresentation::WeaponDtor");
            const uint32_t sim = HookEngine::ResolveNamedAddress("WeaponPresentation::SimulationPass");
            const uint32_t slot = HookEngine::ResolveNamedAddress("WeaponPresentation::SetWeapon");
            const uint32_t model = HookEngine::ResolveNamedAddress("WeaponPresentation::ModelPose");
            const uint32_t fire = Bridges::ShotSite(false);
            const uint32_t machineFire = Bridges::ShotSite(true);
            const uint32_t weaponPop = g_WeaponScopeSite ? g_WeaponScopeSite :
                HookEngine::ResolveNamedAddress("WeaponPresentation::WeaponClassPopCall");
            const uint32_t craftPop = g_CraftScopeSite ? g_CraftScopeSite : HookEngine::ResolveNamedAddress("WeaponPresentation::CraftClassPopCall");
            const uint32_t factory = HookEngine::ResolveNamedAddress("WeaponPresentation::OrdnanceFactory");
            const uint32_t pop = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");
            const uint32_t rawGet = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
            const uint32_t find = HookEngine::ResolveNamedAddress("WeaponPresentation::RenderFind");
            const uint32_t update = HookEngine::ResolveNamedAddress("WeaponPresentation::RenderUpdate");
            const uint32_t detach = HookEngine::ResolveNamedAddress("WeaponPresentation::RenderDetach");
            if (!ctor || !dtor || !sim || !slot || !model || !fire || !machineFire || !weaponPop || !craftPop ||
                !factory || !pop || !rawGet || !find || !update || !detach) return false;
            if (HookEngine::ResolveRelCallTarget(fire) != GetShellCasingShotBridgeAddress() ||
                HookEngine::ResolveRelCallTarget(machineFire) != GetShellCasingShotBridgeAddress() ||
                HookEngine::ResolveRelCallTarget(weaponPop) != (g_ClassReady ?
                    reinterpret_cast<void*>(Bridges::WeaponClassScopePopBridge) : reinterpret_cast<void*>(pop)) ||
                HookEngine::ResolveRelCallTarget(craftPop) != (g_CraftScopeSite ?
                    reinterpret_cast<void*>(Bridges::CraftClassScopePopBridge) : reinterpret_cast<void*>(pop))) return false;
            g_RawGet = reinterpret_cast<RawGet>(rawGet);
            g_RenderFind = reinterpret_cast<RenderFind>(find);
            g_RenderUpdate = reinterpret_cast<RenderUpdate>(update);
            g_RenderDetach = reinterpret_cast<RenderDetach>(detach);
            Bridges::Configure(reinterpret_cast<Bridges::Factory>(factory), reinterpret_cast<Bridges::PopScope>(pop),
                ObserveShot, ObserveWeaponClass, ObserveCraftClass);
            constexpr uint8_t ctorBytes[] = { 0x55, 0x8b, 0xec, 0x81, 0xec, 0xe4, 0x00, 0x00, 0x00 };
            constexpr uint8_t commonBytes[] = { 0x55, 0x8b, 0xec, 0x83, 0xec, 0x18 };
            constexpr uint8_t dtorBytes[] = { 0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c };
            constexpr uint8_t slotBytes[] = { 0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc };
            constexpr uint8_t modelBytes[] = { 0x55, 0x8b, 0xec, 0x83, 0xec, 0x3c };
            if (!InstallInlineDetour32(g_CtorDetour, ctor, reinterpret_cast<void*>(WeaponCtorHook), 9,
                    ctorBytes, sizeof(ctorBytes), BZROpenShim::PublishTrampolineSlot(g_WeaponCtor))) return false;
            g_WeaponCtor = reinterpret_cast<WeaponCtor>(g_CtorDetour.trampoline);
            if (!InstallInlineDetour32(g_DtorDetour, dtor, reinterpret_cast<void*>(WeaponDtorHook), 6,
                    dtorBytes, sizeof(dtorBytes), BZROpenShim::PublishTrampolineSlot(g_WeaponDtor))) return false;
            g_WeaponDtor = reinterpret_cast<WeaponDtor>(g_DtorDetour.trampoline);
            if (!InstallInlineDetour32(g_SimDetour, sim, reinterpret_cast<void*>(SimulationHook), 6,
                    commonBytes, sizeof(commonBytes), BZROpenShim::PublishTrampolineSlot(g_Simulate))) return false;
            g_Simulate = reinterpret_cast<Simulate>(g_SimDetour.trampoline);
            if (!InstallInlineDetour32(g_SlotDetour, slot, reinterpret_cast<void*>(SetWeaponHook), 7,
                    slotBytes, sizeof(slotBytes), BZROpenShim::PublishTrampolineSlot(g_SetWeapon))) return false;
            g_SetWeapon = reinterpret_cast<SetWeapon>(g_SlotDetour.trampoline);
            // AnimationRateLod may already own this function's prologue.
            if (!ChainObj76SyncNodeHook(reinterpret_cast<void*>(ModelPoseHook), reinterpret_cast<void**>(&g_ModelPose)))
            {
                if (!InstallInlineDetour32(g_ModelDetour, model, reinterpret_cast<void*>(ModelPoseHook), 6,
                        modelBytes, sizeof(modelBytes), BZROpenShim::PublishTrampolineSlot(g_ModelPose))) return false;
                g_ModelPose = reinterpret_cast<ModelPose>(g_ModelDetour.trampoline);
            }
            if ((!g_ClassReady && !ReplaceCall(weaponPop, reinterpret_cast<void*>(Bridges::WeaponClassScopePopBridge), reinterpret_cast<void*>(pop))) ||
                (!g_CraftScopeSite && !ReplaceCall(craftPop, reinterpret_cast<void*>(Bridges::CraftClassScopePopBridge), reinterpret_cast<void*>(pop)))) return false;
            g_CraftScopeSite = craftPop;
            g_ClassReady = true;
            g_Ready = true;
            return true;
        }
    }

    void InstallWeaponPresentationNativeIfRequested() noexcept
    {
        HookEngine::CodePatchLock lock;
        if (g_InstallAttempted) return;
        g_InstallAttempted = true;
        try
        {
            TryGetUserConfigBool("SinglePlayer", "MuzzleFlash", g_Settings.muzzleFlash);
            TryGetUserConfigBool("SinglePlayer", "MeshRecoil", g_Settings.meshRecoil);
            {
                std::string inspectKey;
                if (TryGetUserConfigString("SinglePlayer", "WeaponInspectKey", inspectKey))
                    g_WeaponInspectVk = PilotPolicy::ParseKeyVk(inspectKey);
                std::string reloadKey;
                if (TryGetUserConfigString("SinglePlayer", "WeaponReloadKey", reloadKey))
                    g_WeaponReloadVk = PilotPolicy::ParseKeyVk(reloadKey);
            }
            const bool casings = IsShellCasingsEnabled();
            if (!casings && !g_Settings.muzzleFlash && !g_Settings.meshRecoil) return;
            if (!ExactGogImage()) return;
            // Independent from presentation/backend readiness. A failed flash
            // install cannot prevent ODF energy weapons from opting out of brass.
            if (casings)
                LogShimA(LogLevel::Info, "SHELLCASINGS", "ODF casingType observer ready=%d", InstallCasingClassObserver());
            if (!g_Settings.muzzleFlash && !g_Settings.meshRecoil) return;
            // Settings are the master switches, including for developer runs.
            // The bounded authored-ODF path has its own exact-GOG/SP guards;
            // blanket/legacy flashName activation remains unqualified.
            g_AuthoredOdfOnly = !kNativePresentationLiveQualified;
            LogShimA(LogLevel::Warn, "WEAPONFX", "authored ODF presentation requested; GOG/SP cannon+machinegun, MuzzleFlash=%d MeshRecoil=%d; assets/config required",
                g_Settings.muzzleFlash, g_Settings.meshRecoil);
            if (!g_MissionSeamInstalled || !InstallCandidate())
                LogShimA(LogLevel::Warn, "WEAPONFX", "native candidate inactive: build/site/lifecycle guard failed");
        }
        catch (...) { LogShimA(LogLevel::Warn, "WEAPONFX", "native candidate installation failed; stock firing retained"); }
    }

    void RefreshWeaponPresentationNativePoses() noexcept
    {
        auto* runtime = ActiveRuntime();
        if (!runtime) return;
        try
        {
            for (auto& entry : g_Weapons)
            {
                auto& state = entry.second;
                if (!state.token.Valid()) continue;
                WP::Matrix current;
                if (!CurrentWeaponPose(entry.first, state, current)) { ReleaseWeapon(state); continue; }
                const auto muzzle = WeaponConvergence::Multiply(state.correction, current);
                if (!runtime->SetMuzzlePose(state.token, muzzle)) { ReleaseWeapon(state); continue; }
                if (state.node.Valid())
                {
                    WP::Matrix local;
                    auto node = g_Nodes.find({ state.owner, state.node });
                    if (node == g_Nodes.end() || !node->second.supported ||
                        !Read(reinterpret_cast<void*>(state.node.address), kMatrix, local) ||
                        !runtime->SetRecoilPose(state.owner, state.node, local))
                        ReleaseWeapon(state);
                }
            }
        }
        catch (...) {}
    }

    // Optional read-only presentation bridge. The point uses precisely the
    // current, corrected firing mount used by the native muzzle flash adapter.
    // O(1) carrier-slot lookup; no object/weapon enumeration or native mutation.
    extern "C" __declspec(dllexport) int __cdecl OpenShimGetWeaponMuzzle(
        uint32_t handle, int slot, float* outPosition) noexcept
    {
        if (!outPosition || slot < 0 || slot >= 5 || !ActiveRuntime() || !EngineThread()) return 0;
        void* owner = GameObjectFromHandleGog(static_cast<int>(handle));
        void* carrier = nullptr;
        void* weapon = nullptr;
        if (!owner || !Read(owner, kCarrier, carrier) || !carrier ||
            !Read(carrier, kCarrierSlots + slot * sizeof(void*), weapon)) return 0;
        const auto found = g_Weapons.find(weapon);
        if (found == g_Weapons.end() || found->second.owner.lifetime != handle ||
            found->second.owner.address != reinterpret_cast<uintptr_t>(owner) || !found->second.token.Valid()) return 0;
        WP::Matrix pose;
        if (!CurrentWeaponPose(weapon, found->second, pose)) return 0;
        pose = WeaponConvergence::Multiply(found->second.correction, pose);
        if (!WP::ValidPose(pose)) return 0;
        return WriteMuzzlePoint(outPosition, pose);
    }

    // Read-only mount bridge (Docs/WEAPON_MOUNTS_SCOPE.md). World MAT_3D of a
    // craft's weapon hardpoint node, the obj_rel_parent_matrix(weapon->hard,
    // nullptr) frame MountWorldMatrix (0x006116A0) starts from, before the
    // weapon's muzzle offset and aim pose. Composed from the live native node
    // tree, so it is the simulation pose: no renderer, settings, session or
    // presentation binding needed. Writes 64 bytes (MAT_3D layout) to
    // outMatrix and returns 1; 0 on a stale handle, a non-craft, an empty or
    // out-of-range slot or an unreadable/invalid pose. Game thread only.
    extern "C" __declspec(dllexport) int __cdecl OpenShimGetHardpointTransform(
        uint32_t handle, int slot, void* outMatrix) noexcept
    {
        if (!outMatrix || slot < 0 || slot >= 5 || !EngineThread()) return 0;
        void* root = nullptr;
        void* owner = LiveObjectRoot(handle, root);
        void* vtable = nullptr;
        void* carrier = nullptr;
        void* weapon = nullptr;
        void* weaponRoot = nullptr;
        void* hardpoint = nullptr;
        uint32_t mask = 0;
        if (!owner || !Read(owner, 0, vtable) ||
            !VtableDerivesFrom(reinterpret_cast<uintptr_t>(vtable), ".?AVCraft@@") ||
            !Read(owner, kCarrier, carrier) || !carrier || !Read(carrier, kCarrierMask, mask) ||
            !(mask & (1u << slot)) || !Read(carrier, kCarrierSlots + slot * sizeof(void*), weapon) || !weapon ||
            !Read(weapon, kWeaponRoot, weaponRoot) || weaponRoot != root ||
            !Read(weapon, kWeaponHardpoint, hardpoint) || !hardpoint) return 0;
        WP::Matrix pose;
        if (!WP::ComposeNodeWorld(reinterpret_cast<uintptr_t>(root), reinterpret_cast<uintptr_t>(hardpoint),
                ReadNodeFrame, nullptr, pose)) return 0;
        return WriteTransform(outMatrix, pose);
    }

    // Read-only mount bridge. World MAT_3D of the named node (model part, at
    // most 8 characters, case-insensitive) in the object's native node tree,
    // composed like obj_rel_parent_matrix(node, nullptr). This is the
    // simulation pose the engine itself fires from; the Ogre nodes copy it
    // (ModelPose 0x00681A00), so it is valid off-screen and unrendered. A name
    // matching two nodes is refused rather than guessed. Writes 64 bytes
    // (MAT_3D layout) and returns 1; 0 otherwise. Game thread only.
    extern "C" __declspec(dllexport) int __cdecl OpenShimGetNodeTransform(
        uint32_t handle, const char* name, void* outMatrix) noexcept
    {
        if (!outMatrix || !name || !EngineThread()) return 0;
        char folded[WP::kMeshIdBytes + 1] = {};
        size_t length = 0;
        if (!FoldNodeName(name, folded, length)) return 0;
        const auto id = WP::ParseMeshId(std::string_view(folded, length));
        void* root = nullptr;
        if (!id || !LiveObjectRoot(handle, root)) return 0;
        WP::MeshLookupResult found;
        WP::Matrix pose;
        try { found = WP::FindMeshNode(reinterpret_cast<uintptr_t>(root), *id, ReadMeshFolded, nullptr); }
        catch (...) { return 0; } // bounded traversal allocates
        if (found.status != WP::MeshLookupStatus::Found ||
            !WP::ComposeNodeWorld(reinterpret_cast<uintptr_t>(root), found.node, ReadNodeFrame, nullptr, pose)) return 0;
        return WriteTransform(outMatrix, pose);
    }

    void RetireWeaponPresentationNativeBindings() noexcept
    {
        if (!g_Ready || !EngineThread()) return;
        for (auto& entry : g_Weapons) ReleaseWeapon(entry.second);
        // A restart can hand the new pilot the old handle; never carry pools
        // (and their captured stock max) or FP clip state across runs.
        g_PilotFpController.Reset([](uint32_t handle, const std::string& clip, int mode, float time, float* length) noexcept -> int {
            return ExuAnimation(WP::Identity{ 0, handle }, clip, true, mode, time, length);
        });
        g_PilotAmmoController.Reset();
        g_PilotSoundCues.Clear();
        g_PilotMotion.Reset();
        g_PilotMotionDirty = true;
        g_LocalPilotShotHandle = 0;
        // Keep node records through the restoration pass and through failed
        // restoration retries; only actual outer scene destruction forgets them.
    }

    void WeaponPresentationNativeSceneBegin() noexcept
    {
        if (g_Ready && EngineThread()) ++g_SceneDepth;
    }

    void WeaponPresentationNativeSceneComplete() noexcept
    {
        if (!g_Ready || !EngineThread() || !g_SceneDepth) return;
        if (--g_SceneDepth == 0)
        {
            g_Nodes.clear();
            g_NodeByAddress.clear();
            g_CockpitTwins.clear(); // the cockpit entity dies with the scene
        }
    }

    bool WeaponPresentationNativeThreadAllowed() noexcept
    {
        return !g_Ready || EngineThread();
    }

    int ResolveCraftCasingPort(void* weapon, void* ownerObj76,
        WeaponConvergence::Vec3& offset, WeaponConvergence::Vec3& direction) noexcept
    {
        if (!g_ClassReady || !EngineThread() || !weapon || !ownerObj76) return 0;
        void* owner = nullptr; void* objectClass = nullptr; void* carrier = nullptr;
        if (!TryGetGameObjectFromObj76(ownerObj76, owner) || !owner || !ReadObjectClass(owner, objectClass) ||
            !Read(owner, kCarrier, carrier) || !carrier) return 0;
        const auto config = g_CraftClasses.find(objectClass);
        uint64_t name = 0;
        if (config == g_CraftClasses.end() || !Read(objectClass, kObjectClassName, name) || name != config->second.name) return 0;
        const RecoilSlot* selected = nullptr;
        for (size_t i = 0; i < 5; ++i)
        {
            void* candidate = nullptr;
            if (!Read(carrier, kCarrierSlots + i * sizeof(void*), candidate)) return -1;
            if (candidate == weapon)
            { if (selected) return -1; selected = &config->second.slots[i]; }
        }
        if (!selected || !selected->casingPresent) return 0;
        if (!selected->casingOffset || !selected->casingDirection) return -1;
        offset = *selected->casingOffset; direction = *selected->casingDirection;
        const float norm = direction.x*direction.x + direction.y*direction.y + direction.z*direction.z;
        return norm > 1e-6f && std::isfinite(norm) ? 1 : -1;
    }
}
