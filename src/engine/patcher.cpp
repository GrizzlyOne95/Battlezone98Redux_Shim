// patcher.cpp
// BZR Open Shim - runtime patcher implementation
#include "patcher.h"
#include "diagnostic_switch.h"
#include "planet_video.h"
#include "multg_spawn_path_guard.h"
#include "sky_cloud_order.h"
#include "tro_menu_movie.h"
#include "tro_campaign_ui.h"
#include "cloak_sound.h"
#include "campaign_manifest_id.h"
#include "hook_engine.h"
#include "patch_config_parse.h"
#include "patches.h"
#include "../patches/bzr_hooks_internal.h"
#include "odf_item_hooks.h"
#include "scroll_helper.h"
#include "trampolines.h"
#include "d3d_startup_hooks.h"
#include "file_io_hooks.h"
#include "bzr_hooks.h"
#include "german_text_fixes.h"
#include "bzr_options_ui.h"
#include "openshim_preset_migration.h"
#include "openshim_layout.h"
#include "shim_log.h"
#include "sun_flash.h"
#include "screen_flash.h"
#include "openshim_sdk_v2.h"
#include "cli_multiparam_parser.h"
#include "redux_compatibility.h"
#include "p2p_reliable_send_fix.h"
#include "lobby_drop_keeps_match.h"
#include "ally_lock_keep.h"
#include "object_crash_guards.h"
#include "save_side_data.h"
#include "stock_bug_fix_policy.h"
#include "stock_bug_fixes.h"
#include "script_crash_guards.h"
#include "shell_casing_config.h"
#include "weapon_presentation_call_bridges.h"
#include "weapon_presentation_native.h"
#include "deferred_modable_rebuild.h"
#include "mp_lives_infinite.h"
#include "gas_copy_pool.h"
#include "construction_blob_faction.h"
#include "ascii_save_precision.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <new>
#include <vector>
#include <fstream>
#include <string>
#include <sstream>
#include <atomic>
#include <nlohmann/json.hpp>

namespace BZROpenShim
{
    static std::atomic<bool> g_ShutdownRequested{ false };
    void SignalPatcherShutdown() { g_ShutdownRequested = true; }

    struct PatcherConfig {
        nlohmann::json data;
        bool Load() {
            // One search order for the whole shim: HookEngine::ResolveNamedAddress
            // has to find the same file this does, or a "resolves" entry and the
            // patch that depends on it could come from different installs.
            // EffectivePatchesText also applies the running build's overlay
            // (build_overlay.h), so both readers see the same build's entries.
            try {
                const std::string& text = HookEngine::EffectivePatchesText();
                if (text.empty()) return false;
                data = nlohmann::json::parse(text);
                return true;
            } catch (...) {}
            return false;
        }
        // An in-code default is an address in the reference build. On any
        // other build only patches.json can supply one; a name it lacks reads
        // as 0 so the feature stands down. Relative offsets ("..._Offset") are
        // distances inside a site its own pattern located, so they stay.
        uint32_t DefaultFor(const std::string& name, uint32_t defaultVal) {
            const auto match = HookEngine::GetBuildInfo().match;
            if (match == HookEngine::BuildMatch::Base || match == HookEngine::BuildMatch::Unversioned) return defaultVal;
            if (name.size() > 7 && name.compare(name.size() - 7, 7, "_Offset") == 0) return defaultVal;
            Log(L"[BUILD] static_pointers '%hs' has no value for this build; the in-code 0x%08X belongs to the reference build, using 0\n",
                name.c_str(), defaultVal);
            return 0;
        }
        // Both readers are non-throwing (patch_config_parse.h). A hand-edited
        // patches.json with a non-string or non-hex "address" used to throw
        // out of the patch thread and take the game down; an unusable entry
        // is now named in the log and the in-code default applies, which is
        // what a missing entry already did.
        uint32_t GetStaticPointer(const std::string& name, uint32_t defaultVal = 0) {
            uint32_t value = 0; std::string error;
            switch (PatchConfig::ReadStaticPointer(data, name, value, error)) {
            case PatchConfig::LookupStatus::Found: return value;
            case PatchConfig::LookupStatus::Malformed:
                Log(L"[CONFIG] static_pointers '%hs': %hs; using default 0x%08X\n", name.c_str(), error.c_str(), defaultVal);
                return DefaultFor(name, defaultVal);
            default: return DefaultFor(name, defaultVal);
            }
        }
        bool GetBool(const std::string& name, bool defaultVal = false) {
            bool value = false; std::string error;
            switch (PatchConfig::ReadFeatureBool(data, name, value, error)) {
            case PatchConfig::LookupStatus::Found: return value;
            case PatchConfig::LookupStatus::Malformed:
                Log(L"[CONFIG] feature '%hs': %hs; using default %hs\n", name.c_str(), error.c_str(), defaultVal ? "true" : "false");
                return defaultVal;
            default: return defaultVal;
            }
        }
    };
    static PatcherConfig g_Config;

    // Main-menu version notice. The "Main Menu Version Text OpenShim" global
    // in patches.json points the game's version string pointer at this
    // buffer, so whatever it holds is what the shell prints.
    //
    // It carries the shim's own build version so a player can read back
    // which DLL is actually loaded. That matters because winmm.dll and
    // scripts/patches.json are deployed by hand and can drift apart, and
    // because a stale DLL left in the game directory is otherwise
    // indistinguishable from a current one at runtime.
    //
    // The version is read from this module's own VERSIONINFO resource
    // rather than a second hard-coded constant, so it cannot disagree with
    // src/engine/version.rc -- which is the value the updater compares
    // against the manifest (see ReadFileVersion in openshim_updater.cpp).
    static const char kOpenShimVersionTagFallback[] = "2.2.301 + BZR Open Shim";
    static char g_OpenShimVersionTag[96] = {};

    // Returns "2.2.301 + BZR Open Shim <a.b.c.d>", or the plain fallback
    // when the resource cannot be read. Never fails, never allocates after
    // the first call; the buffer has process lifetime because the patched
    // pointer outlives this function.
    static const char* GetOpenShimVersionTag()
    {
        if (g_OpenShimVersionTag[0])
            return g_OpenShimVersionTag;

        // Default to the historical text so a failure here is invisible
        // rather than blank.
        strcpy_s(g_OpenShimVersionTag, kOpenShimVersionTagFallback);

        HMODULE self = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCSTR>(&g_OpenShimVersionTag),
                                &self) ||
            !self)
        {
            return g_OpenShimVersionTag;
        }

        char modulePath[MAX_PATH] = {};
        if (GetModuleFileNameA(self, modulePath, MAX_PATH) == 0)
            return g_OpenShimVersionTag;

        DWORD ignored = 0;
        const DWORD infoSize = GetFileVersionInfoSizeA(modulePath, &ignored);
        if (infoSize == 0)
            return g_OpenShimVersionTag;

        std::vector<uint8_t> info(infoSize);
        if (!GetFileVersionInfoA(modulePath, 0, infoSize, info.data()))
            return g_OpenShimVersionTag;

        VS_FIXEDFILEINFO* fixed = nullptr;
        UINT fixedLen = 0;
        if (!VerQueryValueA(info.data(), "\\",
                            reinterpret_cast<LPVOID*>(&fixed), &fixedLen) ||
            !fixed || fixedLen < sizeof(VS_FIXEDFILEINFO))
        {
            return g_OpenShimVersionTag;
        }

        char composed[sizeof(g_OpenShimVersionTag)] = {};
        const int written = _snprintf_s(
            composed, _TRUNCATE, "%s %u.%u.%u.%u",
            kOpenShimVersionTagFallback,
            HIWORD(fixed->dwFileVersionMS), LOWORD(fixed->dwFileVersionMS),
            HIWORD(fixed->dwFileVersionLS), LOWORD(fixed->dwFileVersionLS));
        if (written > 0)
            strcpy_s(g_OpenShimVersionTag, composed);

        return g_OpenShimVersionTag;
    }

    // Public read of the same string (os_version_handshake.cpp hashes it).
    const char* GetOpenShimBuildVersionTag()
    {
        return GetOpenShimVersionTag();
    }
    static constexpr uint32_t kDefaultMaxSoundChannels = 256;
    static constexpr uint32_t kMaxSupportedSoundChannels = 256;
    // GAS master +0x04 is the voice cap: FirstGAS sets it to 0x40 through the
    // one-line setter at 0x0043A660, and the per-frame voice update
    // (0x0043A170) culls 3D sounds once its active count reaches it. +0x10 is
    // only ever zeroed at init/shutdown; nothing reads it.
    static constexpr uint32_t kGASMasterMaxObjectsOffset = 0x04;
    static constexpr DWORD kSoundChannelRefreshDelayMs = 1000;

    struct SoundChannelOverrideConfig {
        bool enabled = true;
        bool iniOverride = false;
        bool iniInvalid = false;
        bool envOverride = false;
        bool envInvalid = false;
        bool envClamped = false;
        const char* sourceEnv = nullptr;
        uint32_t requestedChannels = kDefaultMaxSoundChannels;
        uint32_t maxChannels = kDefaultMaxSoundChannels;
    };
    struct SoundChannelOverrideTargets {
        uint32_t gmStorageAddress = 0;
        uint32_t gasMasterAddress = 0;
        uint32_t initSiteAddress = 0;
    };
    struct SoundChannelOverrideThreadContext {
        uint32_t gmStorageAddress = 0;
        uint32_t gasMasterAddress = 0;
        uint32_t maxChannels = 0;
    };

    static bool ShouldLogHookHits() {
        static int s_cached = -1;
        if (s_cached < 0) {
            char value[8] = {};
            const DWORD len = GetEnvironmentVariableA("OPENSHIM_TRACE_HITS", value, static_cast<DWORD>(sizeof(value)));
            s_cached = (len > 0 && len < sizeof(value) && value[0] != '0') ? 1 : 0;
        }
        return s_cached != 0;
    }

    static bool ShouldEnableD3DStartupHooks() {
        static int s_cached = -1;
        if (s_cached < 0) {
            char value[8] = {};
            const DWORD len = GetEnvironmentVariableA("OPENSHIM_ENABLE_D3D_STARTUP_HOOKS", value, static_cast<DWORD>(sizeof(value)));
            s_cached = (len > 0 && len < sizeof(value) && value[0] != '0') ? 1 : 0;
        }
        return s_cached != 0;
    }

    // Reads [AutoSave] Enabled out of the openshim.ini next to the exe.
    // Deliberately defaults to "off" rather than mirroring autosave.cpp's own
    // default of 1: this is only used to make the autoload MORE conservative,
    // and an unreadable ini must not silently change the stock startup path.
    static bool AutoSaveEnabledForStartup() {
        const std::string ini = Layout::OpenShimIniPathA();
        if (ini.empty()) return false;
        return BZROpenShim::DiagnosticSwitch::IniBool("AutoSave", "Enabled", false, ini.c_str());
    }

    // The stock startup shell will happily resume the most recent save, and
    // OpenShim's AutoSave writes a rolling recovery slot that qualifies. The
    // two together mean launching the bare exe drops the player straight back
    // into the last autosaved mission instead of the main menu -- which is not
    // what a recovery slot is for. Manual saves are the checkpoints.
    //
    // So AllowStartupAutoLoad=1 asks for the stock path, but AutoSave being on
    // overrides it and keeps the autoload suppressed. A user who genuinely
    // wants the bare exe to resume an autosave can still say so explicitly with
    // OPENSHIM_FORCE_STARTUP_AUTOLOAD=1, which beats both.
    static bool ShouldSuppressStartupAutoLoad() {
        static int s_cached = -1;
        if (s_cached >= 0) return s_cached != 0;

        char value[8] = {};
        const DWORD forceLen = GetEnvironmentVariableA("OPENSHIM_FORCE_STARTUP_AUTOLOAD", value, static_cast<DWORD>(sizeof(value)));
        if (forceLen > 0 && forceLen < sizeof(value) && value[0] != '0') {
            s_cached = 0;
            return false;
        }

        ZeroMemory(value, sizeof(value));
        const DWORD allowLen = GetEnvironmentVariableA("OPENSHIM_ALLOW_STARTUP_AUTOLOAD", value, static_cast<DWORD>(sizeof(value)));
        const bool allow = (allowLen > 0 && allowLen < sizeof(value) && value[0] != '0');
        if (allow && AutoSaveEnabledForStartup()) {
            Log(L"[STARTUP] AllowStartupAutoLoad is on but AutoSave is enabled; "
                L"suppressing the shell autoload so the bare exe does not resume "
                L"the rolling recovery save. Set OPENSHIM_FORCE_STARTUP_AUTOLOAD=1 to override.\n");
            s_cached = 1;
            return true;
        }

        s_cached = allow ? 0 : 1;
        return s_cached != 0;
    }

    static bool EnvFlagEnabledByName(const char* name);
    static bool ShouldEnableChunkExperiments() {
        static int s_cached = -1;
        if (s_cached < 0) {
            if (EnvFlagEnabledByName("OPENSHIM_DISABLE_CHUNK_EXPERIMENTS") || EnvFlagEnabledByName("BZR_DISABLE_CHUNK_EXPERIMENTS")) s_cached = 0;
            else s_cached = 1;
        }
        return s_cached != 0;
    }

    // Redux creates the streaming music buffer with dwFlags 0x10188 --
    // LOCSOFTWARE | CTRLVOLUME | CTRLPOSITIONNOTIFY | GETCURRENTPOSITION2 --
    // and neither DSBCAPS_GLOBALFOCUS nor DSBCAPS_STICKYFOCUS. DirectSound
    // therefore stops the buffer whenever the game is not the foreground
    // window. That alone would only mute it, but the refill runs off play
    // position notifications: a stopped buffer's play cursor does not advance,
    // no notification fires, and the streaming thread blocks in
    // MsgWaitForMultipleObjects(INFINITE) without decoding. When focus returns
    // the ring is replayed while the thread catches up, so the music keeps
    // sounding but skips -- and anything that takes focus briefly (an overlay,
    // a notification toast) does the same thing for a shorter moment.
    //
    // Adding GLOBALFOCUS keeps the buffer playing across focus changes, which
    // keeps the notifications coming and the decoder fed.
    static bool ShouldEnableMusicBufferGlobalFocus() {
        static int s_cached = -1;
        if (s_cached < 0) {
            if (EnvFlagEnabledByName("OPENSHIM_DISABLE_MUSIC_GLOBAL_FOCUS")) s_cached = 0;
            else s_cached = 1;
        }
        return s_cached != 0;
    }

    // UserProcess::Execute low-passes every steer/pitch/throttle/strafe input
    // toward its target ((target - current) * dt * 5 for analog and mouse, * 1
    // for keys), which is the drag on mouse aim. The engine already has a flag
    // that assigns the target directly, but only the iOS platform sets it.
    // Opt-in, matching BZCC's "Control Smoothing" option: it applies to every
    // axis and to keyboard as well as mouse.
    static bool ShouldEnableDisableControlSmoothing() {
        static int s_cached = -1;
        if (s_cached < 0) {
            s_cached = EnvFlagEnabledByName("OPENSHIM_DISABLE_CONTROL_SMOOTHING") || EnvFlagEnabledByName("BZR_DISABLE_CONTROL_SMOOTHING") ? 1 : 0;
        }
        return s_cached != 0;
    }

    static bool ShouldEnableProducerBuildMenuExperiment() {
        static int s_cached = -1;
        if (s_cached < 0) {
            s_cached = EnvFlagEnabledByName("OPENSHIM_ENABLE_PRODUCER_BUILD_MENU") || EnvFlagEnabledByName("OPENSHIM_ENABLE_PRODUCER_BUILD_MENU_EXPERIMENT") || EnvFlagEnabledByName("BZR_ENABLE_PRODUCER_BUILD_MENU") ? 1 : 0;
        }
        return s_cached != 0;
    }

    static bool EnvFlagEnabledByName(const char* name) {
        if (!name || !*name) return false;
        char value[8] = {};
        const DWORD len = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
        return (len > 0 && len < sizeof(value) && value[0] != '0');
    }

    static bool ShouldEnableMapRefreshFixes(bool isSteam) {
        static int s_cachedSteam = -1; static int s_cachedGog = -1;
        int& cache = isSteam ? s_cachedSteam : s_cachedGog;
        if (cache >= 0) return cache != 0;
        if (EnvFlagEnabledByName("OPENSHIM_DISABLE_MAP_REFRESH_FIXES") || EnvFlagEnabledByName("BZR_DISABLE_MAP_REFRESH_FIXES")) { cache = 0; return false; }
        cache = 1; return true;
    }

    // [Fixes] VehicleListModScoping. Forces mod-scoped asset resolution for the
    // multiplayer vehicle list. Default on. It reloads the map's own .vxt and
    // drops cached description files first, so a list or .des loaded for one
    // mod does not leak into another. Before the 2026-10-21 name fix it loaded
    // "<map>.bzn.vxt", fell back to netveh.odf and so replaced BZP/BZP-T's
    // faction-only waiting-room list with stock ships.
    static bool ShouldEnableVehicleListModScoping() {
        static int s_cached = -1;
        if (s_cached >= 0) return s_cached != 0;
        if (EnvFlagEnabledByName("OPENSHIM_DISABLE_VEHICLE_LIST_MOD_SCOPING") || EnvFlagEnabledByName("BZR_DISABLE_VEHICLE_LIST_MOD_SCOPING")) { s_cached = 0; return false; }
        s_cached = 1; return true;
    }

    static bool IsMapRefreshPatchName(const char* name) {
        if (!name) return false;
        return strcmp(name, "Map Sorting") == 0 || strcmp(name, "Map List Rewrite for Hop-Fix 1/3") == 0 || strcmp(name, "Map List Rewrite for Hop-Fix 2/3") == 0 || strcmp(name, "Map List Rewrite for Hop-Fix 3/3") == 0;
    }

    // Declarative gating lives in scripts/patches.json ("platforms": ["steam"]),
    // applied by FilterPatchesForDistribution. This name list is kept as a
    // fail-safe for a deployed patches.json that predates that metadata: a
    // Steam-only rewrite applied to a GOG executable would patch the wrong
    // bytes, so both gates must agree before these survive on GOG.
    static bool IsSteamOnlyPatchName(const char* name) {
        if (!name) return false;
        return strcmp(name, "Map List Rewrite for Hop-Fix 1/3") == 0 ||
               strcmp(name, "Map List Rewrite for Hop-Fix 2/3") == 0 ||
               strcmp(name, "Map List Rewrite for Hop-Fix 3/3") == 0;
    }

    // Only "Chunk Render Resolve Hook" is a chunk experiment. Its hook body
    // early-returns unless a chunk flag is set, and it drives nothing else.
    //
    // The other two vtable hooks used to be listed here, and that was wrong.
    // Both grew into general per-tick drivers for work that has nothing to do
    // with chunks:
    //
    //   LegacyWorldUpdateRenderQueueHook (per rendered frame)
    //     RefreshHeadlightState, RefreshPilotFlashlightState,
    //     TickMpGateReconcile, TickOpenShimEventLayer,
    //     RefreshVehicleSkinningDiagnosticsIfNeeded
    //
    //   ChunkEffectSimulateHook (per sim tick)
    //     TickMpGateReconcile (secondary), MaybeDriveMultiplayerFlagRenderFallback,
    //     OgreShaderCacheTick, SyncSatelliteVisibility,
    //     MaybeSuppressStaleHopOutAttackAlert, the UiPerf heartbeat, and the
    //     deferred installs for mpauth, radar layout, career-stats MP and the
    //     jump-snipe probe
    //
    // The shipped default is [General] ChunkMeshes = 0, which this gate maps to
    // OPENSHIM_DISABLE_CHUNK_EXPERIMENTS, so on a default install every one of
    // those was dead -- silently, because a filtered patch produces no [SKIP]
    // line. Neither hook needs the chunk features: their chunk-side calls
    // (TickChunkProxyDebug, TrackChunkEffectActiveEntries,
    // LogChunkEffectRuntimeSample, the batching branch) all early-return on the
    // same flags, so with chunks off each hook costs one call-through plus a few
    // boolean tests.
    static bool IsChunkExperimentPatchName(const char* name) {
        if (!name) return false;
        return strcmp(name, "Chunk Render Resolve Hook") == 0;
    }

    static bool IsProducerBuildMenuExperimentPatchName(const char* name) { return IsProducerBuildMenuPatchName(name); }

    static bool IsMusicBufferGlobalFocusPatchName(const char* name) { return name && strcmp(name, "Music Buffer Global Focus") == 0; }

    static bool IsDisableControlSmoothingPatchName(const char* name) { return name && strcmp(name, "Disable Control Smoothing") == 0; }

    static bool IsAsciiSavePrecisionPatchName(const char* name) {
        return name && (strcmp(name, "ASCII Save Float Precision") == 0 ||
                        strcmp(name, "ASCII Save Double Precision") == 0);
    }

    // [Fixes] AsciiSavePrecision (default ON) arrives inverted through the
    // env mapping. Off leaves both writers on the stock 6-digit "%g".
    static bool ShouldEnableAsciiSavePrecision() {
        static int s_cached = -1;
        if (s_cached < 0)
            s_cached = (EnvFlagEnabledByName("OPENSHIM_DISABLE_ASCII_SAVE_PRECISION") ||
                        EnvFlagEnabledByName("BZR_DISABLE_ASCII_SAVE_PRECISION")) ? 0 : 1;
        return s_cached != 0;
    }

    static bool IsShellCasingPatchName(const char* name) { return name && strncmp(name, "Shell Casings ", 14) == 0; }

    // [General] ShellCasings (default OFF) arrives inverted through the env
    // mapping. The shared shot sites also serve MuzzleFlash/MeshRecoil.
    static bool ShouldEnableShellCasings() {
        static int s_cached = -1;
        if (s_cached < 0)
            s_cached = ShellCasings::EnabledByEnvironment([](const char* name, char* value, uint32_t size) {
                return GetEnvironmentVariableA(name, value, size);
            }) ? 1 : 0;
        return s_cached != 0;
    }

    static bool IsPathBlockFacesPatchName(const char* name) { return name && strcmp(name, "Path Block Faces BlockCells Hook") == 0; }

    // [General] PathBlockFaces (default ON: footprints change only for ODFs that
    // opt in with pathBlock = "faces"/"none"; the unblock guard covers every ODF)
    // arrives inverted through the env mapping.
    static bool ShouldEnablePathBlockFaces() {
        static int s_cached = -1;
        if (s_cached < 0)
            s_cached = EnvFlagEnabledByName("OPENSHIM_DISABLE_PATH_BLOCK_FACES") ? 0 : 1;
        return s_cached != 0;
    }

    // [General] FastMenuTransitions (default ON) arrives inverted through
    // the env mapping; off leaves every Modable setter stock.
    static bool ShouldEnableFastMenuTransitions() {
        static int s_cached = -1;
        if (s_cached < 0)
            s_cached = EnvFlagEnabledByName("OPENSHIM_DISABLE_FAST_MENU_TRANSITIONS") ? 0 : 1;
        return s_cached != 0;
    }

    // Campaign-enter pair of FastMenuTransitions; drops only its two sites.
    static bool ShouldEnableDeferCampaignMount() {
        static int s_cached = -1;
        if (s_cached < 0)
            s_cached = EnvFlagEnabledByName("OPENSHIM_DISABLE_DEFER_CAMPAIGN_MOUNT") ? 0 : 1;
        return s_cached != 0;
    }

    static bool IsBanFeaturePatchName(const char* name) {
        if (!name) return false;
        return strcmp(name, "Custom Command /help Handler") == 0 ||
               strcmp(name, "Joiner Event Hook") == 0 ||
               strcmp(name, "Ban Button Hook 1/2") == 0 ||
               strcmp(name, "Ban Button Hook 2/2") == 0;
    }

    static bool IsVehicleListModFixPatchName(const char* name) {
        return name && strncmp(name, "Vehicle List Mod Fix ", 21) == 0;
    }

    // 1/4, 2/4 and 4/4 reload the starting-vehicle pool from mod-scoped
    // assets: 1/4 drops each cached description file before reading it, 2/4
    // loads the selected map's own .vxt, 4/4 guards the netveh reload.
    // 3/4 is a one-byte "always update the select control" on the vehicle
    // picker. The map-list wheel is a different thiscall (ScrollUp 0x007CB500)
    // and does not use this byte.
    static bool IsVehicleListAssetScopingPatchName(const char* name) {
        return name && strstr(name, "Force Mod-Scoped Assets") != nullptr;
    }

    static const char* DistributionConfigKey(BzrDistribution distribution) {
        switch (distribution) {
        case BzrDistribution::GOG: return "gog";
        case BzrDistribution::Steam: return "steam";
        default: return nullptr;
        }
    }

    static bool ConfigNodeAllowsDistribution(const nlohmann::json& node, BzrDistribution distribution) {
        if (!node.contains("platforms")) return true;
        if (!node["platforms"].is_array()) return false;
        const char* key = DistributionConfigKey(distribution);
        if (!key) return false;
        for (const auto& platform : node["platforms"]) {
            if (platform.is_string() && platform.get<std::string>() == key) return true;
        }
        return false;
    }

    static bool PatchAllowsDistribution(const HookEngine::PatchDef& patch, BzrDistribution distribution) {
        static const char* groups[] = { "patches", "globals" };
        for (const char* group : groups) {
            if (!g_Config.data.contains(group) || !g_Config.data[group].is_array()) continue;
            for (const auto& node : g_Config.data[group]) {
                if (!node.contains("name") || !node["name"].is_string()) continue;
                if (node["name"].get<std::string>() == patch.name)
                    return ConfigNodeAllowsDistribution(node, distribution);
            }
        }
        return true;
    }

    static void FilterPatchesForDistribution(std::vector<HookEngine::PatchDef>& patches, BzrDistribution distribution) {
        patches.erase(std::remove_if(patches.begin(), patches.end(), [distribution](const HookEngine::PatchDef& patch) {
            return !PatchAllowsDistribution(patch, distribution);
        }), patches.end());
    }

    static bool ShouldEnableOgreMaterialCollisionGuard() {
        static int s_cached = -1;
        if (s_cached < 0) {
            if (EnvFlagEnabledByName("OPENSHIM_DISABLE_OGRE_MATERIAL_COLLISION_GUARD") ||
                EnvFlagEnabledByName("BZR_DISABLE_OGRE_MATERIAL_COLLISION_GUARD")) {
                s_cached = 0;
            } else if (EnvFlagEnabledByName("OPENSHIM_ENABLE_OGRE_MATERIAL_COLLISION_GUARD") ||
                       EnvFlagEnabledByName("BZR_ENABLE_OGRE_MATERIAL_COLLISION_GUARD")) {
                s_cached = 1;
            } else {
                // Duplicate material declarations otherwise escape Ogre's script
                // loader as ERR_DUPLICATE_ITEM and terminate the game. Keep the
                // guard on even if patches.json is missing; the disable variables
                // above remain an emergency compatibility escape hatch.
                s_cached = g_Config.GetBool("ogre_material_collision_guard", true) ? 1 : 0;
            }
        }
        return s_cached != 0;
    }

    static void FilterPatchesForRuntime(std::vector<HookEngine::PatchDef>& patches, BzrDistribution distribution) {
        const bool isSteam = distribution == BzrDistribution::Steam;
        if (!isSteam) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsSteamOnlyPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableMapRefreshFixes(isSteam)) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsMapRefreshPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableVehicleListModScoping()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsVehicleListAssetScopingPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableChunkExperiments()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsChunkExperimentPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableProducerBuildMenuExperiment()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsProducerBuildMenuExperimentPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableMusicBufferGlobalFocus()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsMusicBufferGlobalFocusPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableDisableControlSmoothing()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsDisableControlSmoothingPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableAsciiSavePrecision()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsAsciiSavePrecisionPatchName(p.name.c_str()); }), patches.end());
        }
        bool muzzleFlash = false, meshRecoil = false;
        TryGetUserConfigBool("SinglePlayer", "MuzzleFlash", muzzleFlash);
        TryGetUserConfigBool("SinglePlayer", "MeshRecoil", meshRecoil);
        if (!ShouldEnableShellCasings() && !muzzleFlash && !meshRecoil) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsShellCasingPatchName(p.name.c_str()); }), patches.end());
        }
        // Each blob emitter binds on its own; rows of an unbound emitter are dropped.
        ConstructionBlobFaction::ShouldInstall();
        patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return ConstructionBlobFaction::IsPatchName(p.name.c_str()) && !ConstructionBlobFaction::ShouldInstallRow(p.name.c_str()); }), patches.end());
        if (!ShouldEnablePathBlockFaces()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return IsPathBlockFacesPatchName(p.name.c_str()); }), patches.end());
        }
        if (!ShouldEnableFastMenuTransitions()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return DeferredModableRebuild::IsPatchName(p.name.c_str()) || DeferredModableRebuild::IsCampaignPatchName(p.name.c_str()); }), patches.end());
        } else if (!ShouldEnableDeferCampaignMount()) {
            patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) { return DeferredModableRebuild::IsCampaignPatchName(p.name.c_str()); }), patches.end());
        }
    }

    static SoundChannelOverrideConfig GetSoundChannelOverrideConfig() {
        static bool s_init = false; static SoundChannelOverrideConfig s_config = {};
        if (s_init) return s_config;
        s_init = true; s_config.enabled = true; s_config.requestedChannels = kDefaultMaxSoundChannels; s_config.maxChannels = kDefaultMaxSoundChannels;

        const std::string iniPath = Layout::OpenShimIniPathA();
        if (!iniPath.empty()) {
            {
                static constexpr char kUnset[] = "\x01__openshim_unset__";
                char iniValue[32] = {};
                GetPrivateProfileStringA("General", "SoundChannels", kUnset, iniValue,
                    static_cast<DWORD>(sizeof(iniValue)), iniPath.c_str());
                if (strcmp(iniValue, kUnset) != 0 && iniValue[0] != '\0') {
                    s_config.iniOverride = true;
                    char* end = nullptr;
                    const unsigned long parsed = strtoul(iniValue, &end, 10);
                    if (end == iniValue || *end != '\0') {
                        s_config.iniInvalid = true;
                    } else {
                        s_config.requestedChannels = static_cast<uint32_t>(parsed);
                        if (s_config.requestedChannels == 0) {
                            s_config.enabled = false;
                            s_config.maxChannels = 0;
                        } else {
                            s_config.enabled = true;
                            s_config.maxChannels = (std::min)(s_config.requestedChannels, kMaxSupportedSoundChannels);
                        }
                    }
                }
            }
        }

        const char* envNames[] = { "OPENSHIM_MAX_SOUND_CHANNELS", "BZR_MAX_SOUND_CHANNELS" };
        for (const char* envName : envNames) {
            char value[32] = {};
            const DWORD len = GetEnvironmentVariableA(envName, value, static_cast<DWORD>(sizeof(value)));
            if (!(len > 0 && len < sizeof(value))) continue;
            s_config.envOverride = true; s_config.sourceEnv = envName;
            char* end = nullptr; const unsigned long parsed = strtoul(value, &end, 10);
            if (end == value || *end != '\0') { s_config.envInvalid = true; return s_config; }
            s_config.requestedChannels = static_cast<uint32_t>(parsed);
            if (s_config.requestedChannels == 0) { s_config.enabled = false; s_config.maxChannels = 0; return s_config; }
            s_config.enabled = true;
            s_config.maxChannels = s_config.requestedChannels;
            if (s_config.maxChannels > kMaxSupportedSoundChannels) { s_config.maxChannels = kMaxSupportedSoundChannels; s_config.envClamped = true; }
            return s_config;
        }
        return s_config;
    }

    static void WriteZeroGuarded(uintptr_t addr) {
        __try { auto* flag = reinterpret_cast<volatile uint32_t*>(addr); *flag = 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void SuppressStartupShellAutoLoad() {
        const uintptr_t kAddr = g_Config.GetStaticPointer("StartupShellAutoLoadFlag", 0x008EAAA8);
        if (!ShouldSuppressStartupAutoLoad()) return;
        WriteZeroGuarded(kAddr);
    }

    static bool ScanForSoundChannelOverrideTargets(SoundChannelOverrideTargets& outTargets) {
        outTargets = {};
        std::string patternText; std::string error;
        const auto status = PatchConfig::ReadSectionPattern(g_Config.data, "audio_gas_pattern", patternText, error);
        if (status == PatchConfig::LookupStatus::Malformed) Log(L"[CONFIG] audio_gas_pattern: %hs; scan skipped\n", error.c_str());
        if (status != PatchConfig::LookupStatus::Found) return false;
        auto pVec = HookEngine::ParseIdaPattern(patternText);
        // An unparseable pattern yields an empty vector, which would otherwise
        // "match" at the first byte of the first region.
        if (pVec.empty()) return false;
        HMODULE hMain = GetModuleHandleA(nullptr); uint8_t* mainBase = reinterpret_cast<uint8_t*>(hMain);
        size_t mainSize = 0; if (hMain) {
            auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hMain);
            if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
                auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<uint8_t*>(hMain) + dos->e_lfanew);
                if (nt->Signature == IMAGE_NT_SIGNATURE) mainSize = nt->OptionalHeader.SizeOfImage;
            }
        }
        if (!mainBase || !mainSize) return false;
        HANDLE hProc = GetCurrentProcess(); MEMORY_BASIC_INFORMATION mbi = {}; uint8_t* addr = mainBase;
        while (addr < (mainBase + mainSize) && VirtualQuery(addr, &mbi, sizeof(mbi)) == sizeof(mbi)) {
            uint8_t* rBase = reinterpret_cast<uint8_t*>(mbi.BaseAddress); uint8_t* rEnd = rBase + mbi.RegionSize;
            if (rEnd <= mainBase || rBase >= (mainBase + mainSize)) { addr = rEnd; continue; }
            if (mbi.State != MEM_COMMIT || !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) { addr = rEnd; continue; }
            uint8_t* clipStart = (rBase < mainBase) ? mainBase : rBase; uint8_t* clipEnd = (rEnd > (mainBase + mainSize)) ? (mainBase + mainSize) : rEnd;
            const size_t clipSize = static_cast<size_t>(clipEnd - clipStart); if (clipSize < pVec.size()) { addr = rEnd; continue; }
            std::vector<uint8_t> buffer(clipSize); SIZE_T read = 0;
            if (!ReadProcessMemory(hProc, clipStart, buffer.data(), clipSize, &read) || read < pVec.size()) { addr = rEnd; continue; }
            for (size_t i = 0; i <= read - pVec.size(); ++i) {
                bool match = true; for (size_t j = 0; j < pVec.size(); ++j) { if (pVec[j] < 0x100 && buffer[i + j] != static_cast<uint8_t>(pVec[j])) { match = false; break; } }
                if (!match) continue;
                uint32_t gasA = 0; uint32_t gasB = 0; uint32_t gasC = 0; uint32_t gmS = 0;
                memcpy(&gasA, &buffer[i + 26], 4); memcpy(&gmS, &buffer[i + 48], 4); memcpy(&gasB, &buffer[i + 52], 4); memcpy(&gasC, &buffer[i + 57], 4);
                if (gasA == 0 || gmS == 0 || gasA != gasB || gasA != gasC) continue;
                outTargets.gmStorageAddress = gmS; outTargets.gasMasterAddress = gasA; outTargets.initSiteAddress = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(clipStart + i));
                return true;
            }
            addr = rEnd;
        }
        return false;
    }

    static bool ResolveSoundChannelOverrideTargets(bool isSteam, SoundChannelOverrideTargets& outTargets) {
        if (ScanForSoundChannelOverrideTargets(outTargets)) return true;
        outTargets.gmStorageAddress = g_Config.GetStaticPointer("GAS_GMStorage", 0x00915594);
        outTargets.gasMasterAddress = g_Config.GetStaticPointer("GAS_Master", 0x0091559C);
        return true;
    }

    static DWORD WINAPI SoundChannelOverrideThreadProc(LPVOID param) {
        SoundChannelOverrideThreadContext context = {};
        SoundChannelOverrideThreadContext* heapContext = reinterpret_cast<SoundChannelOverrideThreadContext*>(param);
        if (heapContext) { context = *heapContext; delete heapContext; }
        HANDLE hProc = GetCurrentProcess();
        while (!g_ShutdownRequested) {
            uint32_t gmPtr = 0; SIZE_T r = 0;
            if (ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(context.gmStorageAddress), &gmPtr, 4, &r) && r == 4) {
                const uint32_t base = (gmPtr != 0) ? gmPtr : context.gasMasterAddress;
                if (base != 0) {
                    uint32_t cur = 0; if (ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(base + kGASMasterMaxObjectsOffset), &cur, 4, &r) && cur != context.maxChannels) {
                        WriteProcessMemory(hProc, reinterpret_cast<LPVOID>(base + kGASMasterMaxObjectsOffset), &context.maxChannels, 4, &r);
                    }
                }
            }
            Sleep(kSoundChannelRefreshDelayMs);
        }
        return 0;
    }

    static void StartSoundChannelOverride(bool isSteam) {
        const auto config = GetSoundChannelOverrideConfig();
        Log(L"[SOUND] channels requested=%u applied=%u source=%hs enabled=%hs%hs%hs\n",
            config.requestedChannels,
            config.maxChannels,
            config.envOverride ? (config.sourceEnv ? config.sourceEnv : "environment") :
                (config.iniOverride ? "openshim.ini" : "default"),
            config.enabled ? "yes" : "no",
            config.envInvalid || config.iniInvalid ? " invalid-value" : "",
            config.envClamped || config.requestedChannels > kMaxSupportedSoundChannels ? " clamped" : "");
        if (!config.enabled) return;
        // The cap lives at a fixed struct offset that only the setter's own
        // bytes vouch for (the engine_addresses row pins its store
        // displacement). If this build's setter differs, writing +0x04 could
        // land on an unrelated field, so skip instead.
        uint32_t setterAddress = 0;
        const auto setterStatus = HookEngine::ResolveEngineAddress("GAS_SetMaxVoices", setterAddress);
        if (setterStatus != HookEngine::EngineAddressStatus::Bound) {
            Log(L"[SOUND] voice-cap setter GAS_SetMaxVoices not verified (status=%d); override skipped\n",
                static_cast<int>(setterStatus));
            return;
        }
        SoundChannelOverrideTargets targets = {}; if (!ResolveSoundChannelOverrideTargets(isSteam, targets)) return;
        auto* ctx = new (std::nothrow) SoundChannelOverrideThreadContext(); if (!ctx) return;
        ctx->gmStorageAddress = targets.gmStorageAddress; ctx->gasMasterAddress = targets.gasMasterAddress; ctx->maxChannels = config.maxChannels;
        HANDLE h = CreateThread(nullptr, 0, SoundChannelOverrideThreadProc, ctx, 0, nullptr);
        if (h) CloseHandle(h); else delete ctx;
    }

    // Routed through the structured shim logger (openshim.log). The old
    // private winmm_shim.log wide stream silently dropped every line once a
    // conversion failure latched the stream error flag, which hid all patch
    // and hook diagnostics.
    void Log(const wchar_t* fmt, ...) {
        va_list args; va_start(args, fmt);
        LogShimVW(LogLevel::Info, "patcher", fmt, args);
        va_end(args);
    }

    extern "C" void LogHit(const char* name) {
        static volatile long s_budget = 100;
        if (ShouldLogHookHits() && InterlockedDecrement(&s_budget) >= 0) Log(L"[HIT]  %hs\n", name);
    }

    static bool IsSteamExe() {
        // GOG and Steam both ship battlezone98redux.exe, so the name cannot
        // distinguish them. The Steam build is SteamStub-packed and carries a
        // ".bind" PE section - the exact property the Steam settled-byte
        // waits exist for - while the GOG build has none.
        const uint8_t* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
        if (!base) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const IMAGE_SECTION_HEADER* sect = IMAGE_FIRST_SECTION(nt);
        static const uint8_t kBindName[IMAGE_SIZEOF_SHORT_NAME] = { '.', 'b', 'i', 'n', 'd', 0, 0, 0 };
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (memcmp(sect[i].Name, kBindName, IMAGE_SIZEOF_SHORT_NAME) == 0) return true;
        }
        return false;
    }

    static uint32_t GetBZRVersion() {
        char path[MAX_PATH] = {}; GetModuleFileNameA(nullptr, path, MAX_PATH);
        DWORD d = 0; DWORD sz = GetFileVersionInfoSizeA(path, &d); if (sz == 0) return 0xFFFFFFFF;
        std::vector<uint8_t> buf(sz); if (!GetFileVersionInfoA(path, 0, sz, buf.data())) return 0xFFFFFFFF;
        VS_FIXEDFILEINFO* ffi = nullptr; UINT fl = 0;
        if (!VerQueryValueA(buf.data(), "\\", reinterpret_cast<LPVOID*>(&ffi), &fl) || !ffi) return 0xFFFFFFFF;
        uint32_t ver = static_cast<uint32_t>(LOWORD(ffi->dwFileVersionLS));
        if (ver == 0) ver = static_cast<uint32_t>(HIWORD(ffi->dwFileVersionLS));
        return ver;
    }

    static bool ReadBytesAt(uint32_t address, uint8_t* out, size_t len) {
        SIZE_T r = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), out, len, &r) && r == len;
    }

    static bool ReadExeSignature(std::vector<uint8_t>& outSig) {
        char path[MAX_PATH] = {}; GetModuleFileNameA(nullptr, path, MAX_PATH);
        HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        IMAGE_DOS_HEADER dos; DWORD r; ReadFile(h, &dos, sizeof(dos), &r, nullptr);
        IMAGE_NT_HEADERS32 nt; SetFilePointer(h, dos.e_lfanew, nullptr, FILE_BEGIN); ReadFile(h, &nt, sizeof(nt), &r, nullptr);
        uint32_t sigVA = g_Config.GetStaticPointer("BZR_SIGNATURE_ADDR", DEFAULT_BZR_SIGNATURE_ADDR);
        uint32_t sigRVA = sigVA - nt.OptionalHeader.ImageBase;
        std::vector<IMAGE_SECTION_HEADER> sects(nt.FileHeader.NumberOfSections);
        ReadFile(h, sects.data(), sects.size()*sizeof(IMAGE_SECTION_HEADER), &r, nullptr);
        for (const auto& s : sects) {
            if (sigRVA >= s.VirtualAddress && sigRVA < s.VirtualAddress + s.Misc.VirtualSize) {
                SetFilePointer(h, s.PointerToRawData + (sigRVA - s.VirtualAddress), nullptr, FILE_BEGIN);
                outSig.resize(256); ReadFile(h, outSig.data(), 256, &r, nullptr); CloseHandle(h); return true;
            }
        }
        CloseHandle(h); return false;
    }

    // The signature block comes from the executable file on disk. On GOG the
    // file holds plaintext, so live memory matching it means the code is
    // ready. On Steam the file holds SteamStub ciphertext instead: live
    // memory matching it means the page has NOT been decrypted yet, and
    // live memory differing from it means SteamStub has decrypted the page.
    // Polling for equality on Steam therefore only ever succeeded in the
    // pre-decrypt window; once the page was live it burned the full retry
    // budget (~10 s) and the caller proceeded anyway, discarding the
    // result. That delay pushed the whole patch batch past one-time
    // startup consumers such as the main-menu version label.
    static bool WaitForSignature(const std::vector<uint8_t>& sig, bool isSteam) {
        if (sig.empty()) return true;
        uint32_t addr = g_Config.GetStaticPointer("BZR_SIGNATURE_ADDR", DEFAULT_BZR_SIGNATURE_ADDR);
        std::vector<uint8_t> live(sig.size());
        for (int i = 0; i < PATCH_MAX_RETRIES; ++i) {
            if (g_ShutdownRequested) return false;
            if (ReadBytesAt(addr, live.data(), live.size())) {
                const bool matchesFile = memcmp(live.data(), sig.data(), sig.size()) == 0;
                if (isSteam ? !matchesFile : matchesFile) return true;
            }
            Sleep(PATCH_RETRY_DELAY_MS);
        }
        return false;
    }

    // Steam decrypts .text lazily, so a single read of a call opcode can come
    // back as ciphertext and resolve to null - permanently, because nothing
    // retried. Retry briefly, then fall back to the address for the build we
    // already version-gated on in RunPatcher.
    static void* ResolveCallTargetWithFallback(uint32_t instrAddr, bool isSteam, const char* cfgName, uint32_t fallback, const char* label) {
        void* target = isSteam ? HookEngine::ResolveRelCallTargetWithRetry(instrAddr, 100, 5) : HookEngine::ResolveRelCallTarget(instrAddr);
        if (target) return target;
        const uint32_t fb = g_Config.GetStaticPointer(cfgName, fallback);
        Log(L"[WARN] %hs call target unresolved at 0x%08X; using fallback 0x%08X\n", label, instrAddr, fb);
        return reinterpret_cast<void*>(fb);
    }

    static void ResolvePointers(uint32_t mapS, uint32_t h1, uint32_t h2, uint32_t h3, uint32_t tc, uint32_t tt, uint32_t ua1, uint32_t ua2, uint32_t oa, uint32_t tta, bool isSteam) {
        if (h1) { g_RetAddr_HopFix1 = reinterpret_cast<void*>(h1 + g_Config.GetStaticPointer("RetAddr_HopFix1_Offset", 0x0E)); g_BZRFnPtr_HopFix1 = reinterpret_cast<void(*)()>(ResolveCallTargetWithFallback(h1 + 9, isSteam, "HopFix1Call_Fallback", 0x005D4260, "Hop-Fix 1")); }
        if (h2) {
            g_RetAddr_HopFix2 = reinterpret_cast<void*>(h2 + g_Config.GetStaticPointer("RetAddr_HopFix2_Offset", 0x13));
            // Record the site and fallback so RestoreMapListSelection can
            // re-derive the select target later if this resolve still fails;
            // a null there means the replaced select(0) never runs and the
            // engine faults on the unselected list.
            g_HopFix2SelectCallSite = h2 + 0x0E;
            g_HopFix2SelectFallback = g_Config.GetStaticPointer("HopFix2_Fallback", 0x007CAFA0);
            g_BZRFnPtr_HopFix2 = reinterpret_cast<void(*)()>(ResolveCallTargetWithFallback(h2 + 0x0E, isSteam, "HopFix2_Fallback", 0x007CAFA0, "Hop-Fix 2 select"));
            g_MapListObject = reinterpret_cast<void**>(g_Config.GetStaticPointer("MapListObject", 0x0094555C));
        }
        if (h3) g_RetAddr_HopFix3 = reinterpret_cast<void*>(h3 + g_Config.GetStaticPointer("RetAddr_HopFix3_Offset", 0x07));
        g_BZRFnPtr_HopFix3Step = reinterpret_cast<void(*)()>(g_Config.GetStaticPointer("HopFix3Step_Fallback", 0x007A3130));
        if (mapS) g_RetAddr_Probe_MapSorting = reinterpret_cast<void*>(mapS + g_Config.GetStaticPointer("RetAddr_HopFix3_Offset", 0x07));
        if (tc) g_RetAddr_TurretCraftAimPitchMultiplier = reinterpret_cast<void*>(tc + g_Config.GetStaticPointer("RetAddr_TurretCraft_Offset", 0x08));
        if (tt) g_RetAddr_TurretTankAimPitchMultiplier = reinterpret_cast<void*>(tt + g_Config.GetStaticPointer("RetAddr_TurretCraft_Offset", 0x08));
        if (ua1) g_RetAddr_UnderAttackAlertHook1 = reinterpret_cast<void*>(ua1 + g_Config.GetStaticPointer("RetAddr_UnderAttack1_Offset", 0x34));
        if (ua2) g_RetAddr_UnderAttackAlertHook2 = reinterpret_cast<void*>(ua2 + g_Config.GetStaticPointer("RetAddr_UnderAttack1_Offset", 0x34));
        if (oa) g_RetAddr_OffensiveAttackRevealHook = reinterpret_cast<void*>(oa + g_Config.GetStaticPointer("RetAddr_OffensiveAttack_Offset", 0x0C));
        if (tta) g_RetAddr_TurretTankAttackRevealHook = reinterpret_cast<void*>(tta + g_Config.GetStaticPointer("RetAddr_OffensiveAttack_Offset", 0x0C));
        // 0x007D3360 is a validated GOG cUI helper, but the same address in the
        // settled Steam image has different context requirements.  Publishing
        // it on Steam lets the GOG-specific Map Sorting frame probe reach the
        // function with a plausible-but-invalid UI object and raise an access
        // violation during frontend startup.  All consumers already treat a
        // null getter as "scroll state unavailable" and retain the validated
        // HopFix3 frame delta, so fail closed until a Steam identity and ABI are
        // recovered independently.
        //
        // The GOG side is now closed as well, for two independent reasons.
        // The refresh that "jumps" the map list is Steam-only behaviour, so
        // the capture buys a GOG player nothing; and measured on GOG/Redux
        // 2.2.301 it never completed anyway. The frame walk reads [ebp-0xA4]
        // for the list context and gets an unaligned non-null value, which
        // passes its null check, so the following [ctx+0x17C] dereference
        // faults into the helper's own __except -- one handled first-chance
        // access violation per process, for a capture that cannot succeed.
        // (Symbolized: SafeCapture_MapSorting, trampolines.cpp.)
        //
        // This gates only that frame walk. g_BZRFn_GetScrollState stays
        // published on GOG, because the other consumers reach the same helper
        // through *g_MapListObject rather than a stack-frame guess, and those
        // are unaffected.
        g_EnableScrollRestore = false;
        g_BZRFn_GetScrollState = isSteam
            ? nullptr
            : reinterpret_cast<uint32_t(*)()>(g_Config.GetStaticPointer("GetScrollState", 0x007D3360));
        Log(L"[REFRESH] %hs scroll-state frame probe disabled; using HopFix3 frame delta\n",
            isSteam ? "Steam" : "GOG");
        g_BZRFn_ScrollUp = reinterpret_cast<void(*)()>(g_Config.GetStaticPointer("ScrollUp", 0x007CB500));
        g_BZRFn_ScrollDown = reinterpret_cast<void(*)()>(g_Config.GetStaticPointer("ScrollDown", 0x007CB540));
    }

    static void ResolveStaticReturnPointers() {
        auto ptr = [](const char* name, uint32_t fallback) -> void* {
            return reinterpret_cast<void*>(g_Config.GetStaticPointer(name, fallback));
        };

        g_RetAddr_VehicleListModFix1 = ptr("RetAddr_VehicleListModFix1", 0x00766C52);
        g_RetAddr_VehicleListModFix4 = ptr("RetAddr_VehicleListModFix4", 0x00798BE6);
        g_RetAddr_CommandHelpHandled = ptr("RetAddr_CommandHelpHandled", 0x00625052);
        g_RetAddr_CommandHelpFallback = ptr("RetAddr_CommandHelpFallback", 0x0062491F);
        g_RetAddr_JoinerEventHook = ptr("RetAddr_JoinerEventHook", 0x0073F435);
        g_RetAddr_BanHook1 = ptr("RetAddr_BanHook1", 0x007D0A35);
        g_RetAddr_BanHook2 = ptr("RetAddr_BanHook2", 0x007A691A);
        g_RetAddr_AutoSaveLoadHook = ptr("RetAddr_AutoSaveLoadHook", 0x0078B45F);
        // The restart hooks replay the stock prologue (push ebp; mov ebp,esp;
        // push ecx; mov [ebp-4],ecx: 7 bytes, pinned by the patches'
        // expected_original) and resume here to run the stock body. The
        // addresses come from the static_pointers rows; 0 makes the hook skip.
        g_RetAddr_RestartMissionPause = ptr("RetAddr_RestartMissionPause", 0);
        g_RetAddr_RestartMissionFailure = ptr("RetAddr_RestartMissionFailure", 0);
        // The trampoline replays the `mov eax, [global]` its JMP5 overwrites,
        // which ends at the return address. Take the global from the site
        // itself before the patch goes in, so a ported build replays its own
        // global; the patch's expected_original (A1 ...) has to match before
        // it is written, so the trampoline never runs on any other bytes.
        g_AutoSaveLoadReplayGlobal = 0;
        if (g_RetAddr_AutoSaveLoadHook) {
            uint32_t operand = 0; SIZE_T read = 0;
            if (ReadProcessMemory(GetCurrentProcess(),
                    reinterpret_cast<uint8_t*>(g_RetAddr_AutoSaveLoadHook) - sizeof(operand),
                    &operand, sizeof(operand), &read) && read == sizeof(operand))
                g_AutoSaveLoadReplayGlobal = operand;
        }
        // LensFlare::~LensFlare singleton guards. These hold the detour sites
        // themselves, not a return address: each trampoline derives its two
        // destinations as site+5 (replay resume) and site+13 (skip the call),
        // so the identical layout of the two sites needs no second address.
        // They are reached only after the paired "LensFlare MaterialManager
        // Guard" patch verified the same five bytes and was written, so a
        // stand-down here can never leave a trampoline entered.
        g_Site_LensFlareMatMgrGuard1 = ptr("LensFlareMatMgrGuardSite1", 0x004F92F1);
        g_Site_LensFlareMatMgrGuard2 = ptr("LensFlareMatMgrGuardSite2", 0x004F935C);
        g_BZRFnPtr_JoinerEventOriginal = reinterpret_cast<void(*)()>(
            g_Config.GetStaticPointer("JoinerEventOriginal", 0x00742560));
    }

    // Whether scripts/patches.json carries an entry for this name at all, which
    // is what separates a stale deploy from a signature that did not match.
    static bool PatchNameHasJsonEntry(const char* name) {
        if (!name) return false;
        // A patch is registered in either array (see patch_registration_tests),
        // so a "globals" entry that resolved to 0 -- or was ignored as
        // malformed -- must not be reported as a missing entry.
        for (const char* group : { "patches", "globals" }) {
            const nlohmann::json* section = PatchConfig::ArraySection(g_Config.data, group);
            if (!section) continue;
            for (const auto& p : *section) {
                if (PatchConfig::EntryName(p) == name) return true;
            }
        }
        return false;
    }

    // What the log calls a patches.json element whose "name" may itself be
    // the malformed part.
    static std::string ConfigEntryLabel(const nlohmann::json& node) {
        const std::string name = PatchConfig::EntryName(node);
        return name.empty() ? std::string("<unnamed>") : name;
    }

    // A retry pass re-scans only what is still unresolved. This used to be
    // scoped to the Redux compatibility trio, which left every other
    // require_unique signature with a single pre-settle attempt on Steam: they
    // missed, took no fallback (require_unique never falls back), and ended at
    // address 0 for the rest of the session.
    static void ScanForPatchAddresses(
        std::vector<HookEngine::PatchDef>& patches,
        bool isSteam,
        bool unresolvedOnly = false,
        bool missesAreProvisional = false) {
        std::vector<HookEngine::ScanTarget> targets;
        // Each element is validated on its own (patch_config_parse.h), so one
        // malformed entry in a hand-edited patches.json costs that one patch
        // and is named in the log. It used to throw out of this function,
        // silently dropping every entry after it, and a missing key was an
        // out-of-bounds read rather than an exception at all. The Steam
        // settle loop re-enters here up to ten times, so the complaint is
        // logged on the first pass only.
        const bool logMalformed = !unresolvedOnly;
        if (const nlohmann::json* section = PatchConfig::ArraySection(g_Config.data, "patches")) {
            for (const auto& p : *section) {
                PatchConfig::ScanEntry entry; std::string error;
                if (!PatchConfig::ParseScanEntry(p, entry, error)) {
                    if (logMalformed) Log(L"[CONFIG] patches entry '%hs': %hs; entry ignored\n", ConfigEntryLabel(p).c_str(), error.c_str());
                    continue;
                }
                // Two independent skips: a retry pass scans only patches
                // that are still unverified, and no pass ever scans a
                // pattern whose patch the distribution/runtime filters
                // already dropped from the list.
                const bool active = std::any_of(patches.begin(), patches.end(), [&entry, unresolvedOnly](const HookEngine::PatchDef& patch) {
                    return patch.name == entry.name && (!unresolvedOnly || !patch.verified);
                });
                if (!active) continue;
                HookEngine::ScanTarget t; t.name = entry.name; t.ida_pattern = entry.pattern; t.offset = entry.offset; t.expected_size = entry.expectedSize; t.fallback_addr = entry.fallback; t.require_unique = entry.requireUnique; targets.push_back(t);
            }
        }
        if (!unresolvedOnly) {
            if (const nlohmann::json* section = PatchConfig::ArraySection(g_Config.data, "globals")) {
                for (const auto& g : *section) {
                    PatchConfig::GlobalEntry entry; std::string error;
                    if (!PatchConfig::ParseGlobalEntry(g, isSteam, entry, error)) {
                        if (logMalformed) Log(L"[CONFIG] globals entry '%hs': %hs; entry ignored\n", ConfigEntryLabel(g).c_str(), error.c_str());
                        continue;
                    }
                    auto expVec = HookEngine::ParseIdaPattern(entry.expectedOriginal);
                    std::vector<uint8_t> exp; for (auto v : expVec) exp.push_back(static_cast<uint8_t>(v));
                    for (auto& p : patches) { if (p.name == entry.name) { p.address = entry.fallback; p.verified = (entry.fallback != 0); p.expected_original = exp; } }
                }
            }
        }
        HookEngine::ScanForPatterns("", patches, targets, missesAreProvisional);
        // A signature miss takes the recorded fallback only when the entry's
        // own pattern is present at fallback - offset, and the guard is then
        // the bytes observed at the site, as the scan path records them
        // (PatchConfig::VerifyFallbackSite). The old loop took the fallback
        // blind and built the guard from pattern index 0 with "??" as 0x00: a
        // site at a non-zero offset got a guard for the wrong bytes, so the
        // two HoverCraft rel32 hooks could never apply from their fallback,
        // and a guard that did happen to match proved nothing about the bytes
        // about to be overwritten. A rejected fallback leaves the patch
        // unresolved, so the Steam settle loop retries it and the tail report
        // names it under [SIGNATURE]; the rejection is logged once, on the
        // pass whose miss is final.
        const PatchConfig::MemoryReader readSite = [](uint32_t address, size_t length, std::vector<uint8_t>& out) {
            out.resize(length);
            return HookEngine::ReadMemory(address, out.data(), length);
        };
        for (const auto& t : targets) {
            if (t.require_unique) continue;
            for (auto& p : patches) {
                if (p.verified || p.name != t.name) continue;
                std::vector<uint8_t> guard; std::string why;
                if (PatchConfig::VerifyFallbackSite(HookEngine::ParseIdaPattern(t.ida_pattern), t.fallback_addr, t.offset, t.expected_size, readSite, guard, why)) {
                    p.address = t.fallback_addr; p.verified = true; p.expected_original = guard;
                    Log(L"[FALLBACK] %hs: signature not found by the scan; pattern verified at fallback 0x%08X, guarding %u byte(s)\n",
                        p.name.c_str(), p.address, static_cast<unsigned>(guard.size()));
                } else if (!missesAreProvisional) {
                    Log(L"[FALLBACK] %hs: fallback 0x%08X rejected (%hs); patch stands down\n",
                        p.name.c_str(), t.fallback_addr, why.c_str());
                }
            }
        }
    }

    static void FillJmp5Payloads(std::vector<HookEngine::PatchDef>& patches) {
        struct M { const char* n; void* f; } m[] = {
            {"ODF UseItem Hook", (void*)OdfUseItemDetour}, {"ODF GetItemSize Hook", (void*)OdfGetItemSizeDetour}, {"ODF UnlockItem Hook", (void*)OdfUnlockItemDetour}, {"Map Sorting", (void*)Trampoline_Probe_MapSorting}, {"GameObject Handle Stale Slot Guard", (void*)GameObjectHandleGetObjHardened}, {"Map List Rewrite for Hop-Fix 1/3", (void*)Trampoline_HopFix1}, {"Map List Rewrite for Hop-Fix 2/3", (void*)Trampoline_HopFix2}, {"Map List Rewrite for Hop-Fix 3/3", (void*)Trampoline_HopFix3}, {"Vehicle List Mod Fix 1/4 (Force Mod-Scoped Assets 1/3)", (void*)Trampoline_VehicleListModFix1}, {"Vehicle List Mod Fix 4/4 (Force Mod-Scoped Assets 3/3)", (void*)Trampoline_VehicleListModFix4}, {"Custom Command /help Handler", (void*)Trampoline_CommandHelp}, {"Joiner Event Hook", (void*)Trampoline_JoinerEventHook}, {"Ban Button Hook 1/2", (void*)Trampoline_BanButtonHook1}, {"Ban Button Hook 2/2", (void*)Trampoline_BanButtonHook2}, {"AutoSave Load Button Hook", (void*)Trampoline_AutoSaveLoadButtonHook}, {"Restart Mission Hook Pause", (void*)Trampoline_RestartMissionPauseHook}, {"Restart Mission Hook Failure", (void*)Trampoline_RestartMissionFailureHook}, {"TurretCraft Aim Pitch Multiplier", (void*)Trampoline_TurretCraftAimPitchMultiplier}, {"TurretTank Aim Pitch Multiplier", (void*)Trampoline_TurretTankAimPitchMultiplier}, {"Under Attack Alert Hook 1/2", (void*)Trampoline_UnderAttackAlertHook1}, {"Under Attack Alert Hook 2/2", (void*)Trampoline_UnderAttackAlertHook2}, {"Offensive Attack Reveal Hook", (void*)Trampoline_OffensiveAttackRevealHook}, {"TurretTank Attack Reveal Hook", (void*)Trampoline_TurretTankAttackRevealHook}, {"LensFlare MaterialManager Guard 1/2", (void*)Trampoline_LensFlareMatMgrGuard1}, {"LensFlare MaterialManager Guard 2/2", (void*)Trampoline_LensFlareMatMgrGuard2},
        };
        // FastMenuTransitions is all-or-nothing: a skipped rebuild without the
        // catch-up calls (or a gate without its store) would leave the group
        // stale. The two REL32 call sites are filled here too; FillRel32Payloads
        // has no target for them and leaves their payload alone.
        {
            std::vector<HookEngine::PatchDef*> sites;
            for (auto& p : patches)
                if (DeferredModableRebuild::IsPatchName(p.name.c_str())) sites.push_back(&p);
            // Resolves the detours for `group` and writes the payloads, or marks
            // every site unverified. `expected` is the exact site count.
            auto armSites = [](std::vector<HookEngine::PatchDef*>& group, size_t expected, bool ok, bool core) {
                std::vector<std::pair<void*, size_t>> detours;
                ok = ok && group.size() == expected;
                for (auto* p : group) {
                    size_t len = 0;
                    const bool typed = p->type == HookEngine::PatchType::JMP5 || p->type == HookEngine::PatchType::REL32;
                    void* detour = (ok && typed && p->verified)
                        ? DeferredModableRebuild::PrepareSite(p->name, p->address, len) : nullptr;
                    if (!detour) ok = false;
                    detours.emplace_back(detour, len);
                }
                if (ok) ok = core ? DeferredModableRebuild::FinalizeSites() : DeferredModableRebuild::FinalizeCampaignSites();
                for (size_t i = 0; i < group.size(); ++i) {
                    if (!ok) {
                        group[i]->verified = false;
                        continue;
                    }
                    const uint32_t target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detours[i].first));
                    if (group[i]->type == HookEngine::PatchType::REL32) {
                        const int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(group[i]->address + 4);
                        group[i]->payload.resize(4);
                        memcpy(group[i]->payload.data(), &rel, 4);
                    } else {
                        group[i]->payload = HookEngine::MakeJmp5Payload(group[i]->address, target, detours[i].second);
                    }
                }
                return ok;
            };
            std::vector<HookEngine::PatchDef*> campaign;
            for (auto& p : patches)
                if (DeferredModableRebuild::IsCampaignPatchName(p.name.c_str())) campaign.push_back(&p);
            bool coreOk = true;
            if (!sites.empty()) {
                coreOk = armSites(sites, static_cast<size_t>(DeferredModableRebuild::kSiteCount), true, true);
                if (!coreOk)
                    Log(L"[FastMenuTransitions] not all ten sites verified; menus keep the stock Modable rebuild\n");
            }
            // The campaign pair needs the core helpers and stands down alone.
            if (!campaign.empty()) {
                const bool campOk = armSites(campaign, static_cast<size_t>(DeferredModableRebuild::kCampaignSiteCount), coreOk && !sites.empty(), false);
                if (!campOk)
                    Log(L"[FastMenuTransitions] campaign enter sites not verified; entering a campaign keeps the stock Modable rebuild\n");
            }
        }
        for (auto& p : patches) {
            if (p.type != HookEngine::PatchType::JMP5 || !p.verified) continue;
            // The ODF item detours cannot serve a request without a trampoline
            // back to the engine loader: with no original they answer null/0 for
            // EVERY item, not just ODFs, which takes the sprite and font tables
            // with it. Resolve the original here, where the patch is actually
            // processed, and stand the hook down if that fails so the detour is
            // never written. (These installs used to live in FillRel32Payloads,
            // which skips them - they are JMP5 - so the originals stayed null
            // and every item load returned null.)
            if (p.name.rfind("ODF ", 0) == 0) {
                const bool installed =
                    (p.name == "ODF UseItem Hook")     ? OdfInstallUseItemHook(p.address) :
                    (p.name == "ODF GetItemSize Hook") ? OdfInstallGetItemSizeHook(p.address) :
                    (p.name == "ODF UnlockItem Hook")  ? OdfInstallUnlockItemHook(p.address) : true;
                if (!installed) {
                    Log(L"[ODF] %hs: original-call trampoline unavailable at 0x%08X; leaving stock loader\n",
                        p.name.c_str(), p.address);
                    p.verified = false;
                    continue;
                }
            }
            if (p.name == Hooks::kAipCommentPatchName) {
                p.payload = HookEngine::MakeJmp5Payload(p.address, Hooks::PrepareAipCommentEndHook(p.address),
                                                        p.expected_original.size());
                continue;
            }
            // PathBlockFaces relocates BlockCells' 6-byte prologue into its
            // own trampoline and resolves the grid globals it needs; any miss
            // stands the hook down before the detour is written.
            if (IsPathBlockFacesPatchName(p.name.c_str())) {
                if (!Hooks::InstallPathBlockHook(p.address)) {
                    p.verified = false;
                    continue;
                }
                p.payload = HookEngine::MakeJmp5Payload(p.address,
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(Hooks::GetPathBlockCellsDetourAddress())), 6);
                continue;
            }
            // ProducerRallyPoints set mode: each detour relocates its 6-byte
            // prologue into a trampoline; a mismatch stands that hook down
            // and V keeps the immediate rally set.
            if (const int rallyHook = Hooks::ProducerRallyCommandHookIndex(p.name.c_str()); rallyHook >= 0) {
                void* detour = Hooks::PrepareProducerRallyCommandHook(rallyHook, p.address);
                if (!detour) {
                    p.verified = false;
                    continue;
                }
                p.payload = HookEngine::MakeJmp5Payload(p.address,
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour)), 6);
                continue;
            }
            if (const int coopHook = Hooks::CoopProductionSharingHookIndex(p.name.c_str()); coopHook >= 0) {
                void* detour = Hooks::PrepareCoopProductionSharingHook(coopHook, p.address);
                if (!detour) {
                    p.verified = false;
                    continue;
                }
                p.payload = HookEngine::MakeJmp5Payload(
                    p.address, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour)),
                    Hooks::CoopProductionSharingHookPatchLength(coopHook));
                continue;
            }
            // RtsMarkers object-order pings: same trampoline pattern; a
            // prologue mismatch leaves the site stock.
            if (Hooks::IsRtsMarkersObjectCommandHook(p.name.c_str())) {
                void* detour = Hooks::PrepareRtsMarkersObjectCommandHook(p.address);
                if (!detour) {
                    p.verified = false;
                    continue;
                }
                p.payload = HookEngine::MakeJmp5Payload(p.address,
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour)), 6);
                continue;
            }
            for (auto& x : m) {
                if (p.name == x.n) {
                    size_t l = (p.name.find("Turret") != std::string::npos && p.name.find("Pitch") != std::string::npos) ? 8 : (p.name.find("Reveal") != std::string::npos ? 12 : (p.name.find("Volley") != std::string::npos ? 6 : (p.name.find("Attack Alert") != std::string::npos ? 52 : 5)));
                    p.payload = HookEngine::MakeJmp5Payload(p.address, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(x.f)), l); break;
                }
            }
        }
    }

    static void FillRel32Payloads(std::vector<HookEngine::PatchDef>& patches, bool isSteam) {
        for (auto& p : patches) {
            if (p.type != HookEngine::PatchType::REL32 || !p.verified) continue;
            uint32_t target = 0;
            if (p.name == "Campaign Manifest ID") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    CampaignManifestId::PrepareThunk(p.address - 1)));
            }
            else if (p.name.rfind("TRO Banner Mode Refresh ", 0) == 0) {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareTroModeRefreshHook(p.address - 1)));
            }
            else if (p.name == "Craft Cloak PlaySound") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareCloakSoundHook(p.address - 1, true)));
            }
            else if (p.name == "Craft Decloak PlaySound") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareCloakSoundHook(p.address - 1, false)));
            }
            else if (p.name == "TRO Mission Success Image") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareTroCampaignUiHook(p.address - 1, TroUiScreen::MissionSuccess)));
            }
            else if (p.name == "TRO Mission Failed Image") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareTroCampaignUiHook(p.address - 1, TroUiScreen::MissionFailed)));
            }
            else if (p.name == "TRO Mission Briefing Image") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareTroCampaignUiHook(p.address - 1, TroUiScreen::MissionBriefing)));
            }
            else if (p.name.rfind("MultG Team Path Find ", 0) == 0) {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareMultGPathFindHook(p.address - 1)));
            }
            else if (p.name == "Sky Cloud Layer Draw") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareSkyCloudOrderHook(p.address - 1)));
            }
            else if (p.name == "Custom Planet Video Playback") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareCustomPlanetVideoHook(p.address - 1)));
            }
            else if (p.name.find("Vehicle List Mod Fix 2/4") != std::string::npos) target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(VehicleListModFix2));
            else if (p.name == "Chunk Render Resolve Hook") target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ChunkRenderResolveHook));
            else if (p.name == "Target Reticle Popup Recent-Hit Getter Hook") target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(TargetReticlePopupRecentHitGetterHook));
            else if (p.name == "World Builder Save Destination Dialog") {
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                    PrepareEditorSaveDialogHook(p.address - 1)));
            }
            else if (Hooks::IsScriptCrashGuardPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                target = Hooks::PrepareScriptCrashGuard(p.name.c_str(), p.address - 1, original);
            }
            else if (Hooks::IsStockBugFixPatchName(p.name.c_str()) ||
                     Hooks::IsSaveSideDataPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                target = Hooks::IsStockBugFixPatchName(p.name.c_str())
                    ? Hooks::PrepareStockBugFix(p.name.c_str(), p.address - 1, original)
                    : Hooks::PrepareSaveSideData(p.name.c_str(), p.address - 1, original);
            }
            else if (Hooks::IsObjectCrashGuardPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                target = Hooks::PrepareObjectCrashGuard(p.name.c_str(), p.address - 1, original);
            }
            else if (p.name == "Pilot Carrier Weapon Null Guard") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("Carrier::GetWeapon");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[PILOTSAFE] weapon-slot call identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected);
                    continue;
                }
                SetPersonCarrierGetWeaponOriginal(original);
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(PersonCarrierGetWeaponGuard));
            }
            else if (p.name == "Person Sniper Scan Weapon Null Guard") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("Carrier::GetWeapon");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[PILOTSAFE] sniper-scan call identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected);
                    continue;
                }
                SetPersonCarrierGetWeaponOriginal(original);
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(PersonSniperScanGetWeaponGuard));
            }
            else if (p.name == "Scavenger Process Scrap Position Guard") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                // Verifies the call target against the pinned engine_addresses
                // row and RTTI-checks all three ScavengerProcess-family vtables;
                // any failure leaves the stock call in place.
                if (!original || !ConfigureScavengerProcessGuard(original))
                    continue;
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(ScavengerProcessScrapPositionGuard));
            }
            else if (IsShellCasingPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("WeaponPresentation::OrdnanceFactory");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[SHELLCASINGS] %hs identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.name.c_str(), p.address - 1, original, expected);
                    continue;
                }
                Hooks::SetShellCasingFactoryOriginal(original);
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(Hooks::GetShellCasingShotBridgeAddress()));
                Log(L"[SHELLCASINGS] %hs redirected site=0x%08X factory=%p\n", p.name.c_str(), p.address - 1, original);
            }
            else if (Hooks::IsLobbyDropKeepsMatchPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                target = Hooks::PrepareLobbyDropKeepsMatchHook(p.name.c_str(), p.address - 1, original);
            }
            else if (Hooks::IsAllyLockKeepPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                target = Hooks::PrepareAllyLockKeepHook(p.name.c_str(), p.address - 1, original);
            }
            else if (p.name == "HoverCraft Turbo Sound Stop Guard") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("Sound::Find");
                const uint32_t listHead =
                    HookEngine::ResolveNamedAddress("Sound::ListHead");
                if (!original || expected == 0 || listHead == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[SNDFIX] turbo-stop call identity failed site=0x%08X original=%p expected=0x%08X listHead=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected, listHead);
                    continue;
                }
                SetHoverCraftTurboSoundResolves(
                    original, reinterpret_cast<void*>(static_cast<uintptr_t>(listHead)));
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(HoverCraftTurboSoundStopFindThunk));
            }
            else if (p.name == "Pilot Carrier Null Guard") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("Carrier::GetSelected");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[PILOTSAFE] call identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected);
                    continue;
                }
                SetPersonCarrierGetSelectedOriginal(original);
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(PersonCarrierGetSelectedGuard));
            }
            else if (p.name == "Neutral Attack Order Target Hook") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("Team::EnemyP(int)");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[NEUTORDER] call identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected);
                    continue;
                }
                SetControlPanelEnemyPOriginal(original);
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(ControlPanelEnemyPAttackOrderHook));
            }
            else if (p.name.rfind("AIP Prereq Name Resolve Probe", 0) == 0) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("PREREQ_WhatIs");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[AIPRES] call identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected);
                    continue;
                }
                SetAipPrereqWhatIsOriginal(original);
                // Three call sites, one shared original: the account loader
                // (construction program items) and the two matching tables.
                if (p.name.find("Force Matching") != std::string::npos)
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AipPrereqWhatIsProbeForceMatching));
                else if (p.name.find("Building Matching") != std::string::npos)
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AipPrereqWhatIsProbeBuildingMatching));
                else
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AipPrereqWhatIsProbe));
            }
            else if (p.name.rfind("AI Multi Producer Maker", 0) == 0) {
                // Both sites need the same four helpers, so resolve them once
                // and stand the whole feature down unless every one of them,
                // plus this site's own callee, verifies.
                const bool collect = p.name.find("Collect") != std::string::npos;
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected = HookEngine::ResolveNamedAddress(
                    collect ? "AI FindObjectClass" : "AI Units_Init");
                const uint32_t isBuilding = HookEngine::ResolveNamedAddress("AI IsBuilding");
                const uint32_t class2Unit = HookEngine::ResolveNamedAddress("AI Class2UnitType");
                const uint32_t class2Building = HookEngine::ResolveNamedAddress("AI Class2BuildingType");
                const uint32_t getPrereq = HookEngine::ResolveNamedAddress("AI GetPrereq");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected ||
                    isBuilding == 0 || class2Unit == 0 || class2Building == 0 || getPrereq == 0) {
                    Log(L"[AIMAKER] identity failed site=0x%08X original=%p expected=0x%08X helpers=%08X/%08X/%08X/%08X; leaving stock registration\n",
                        p.address - 1, original, expected,
                        isBuilding, class2Unit, class2Building, getPrereq);
                    continue;
                }
                SetAiMakerHelperOriginals(reinterpret_cast<void*>(isBuilding),
                                          reinterpret_cast<void*>(class2Unit),
                                          reinterpret_cast<void*>(class2Building),
                                          reinterpret_cast<void*>(getPrereq));
                if (collect) {
                    SetAiFindObjectClassOriginal(original);
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AiFindObjectClassCollectHook));
                } else {
                    SetAiUnitsInitOriginal(original);
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AiUnitsInitMultiMakerHook));
                }
            }
            else if (p.name == "Sun Screen Flash Contribution Hook") {
                // Verify the instruction, not just the operand: the byte in
                // front has to be a CALL rel32 and it has to resolve to
                // ScreenFlash::AddFlash. A build whose layout moved leaves the
                // payload empty, so ApplyPatch skips it and stock stands.
                if (!SunFlash::VerifyCallSite(p.address, isSteam ? 300 : 1, 10)) { Log(L"[SUNFLASH] call site verify failed at 0x%08X; leaving stock flash in place\n", p.address); continue; }
                SunFlash::LoadConfig();
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(SunFlash::ThunkAddress()));
            }
            else if (ScreenFlash::CallSiteIndex(p.name.c_str()) >= 0) {
                // Same instruction-anchored check as the sun site, per site:
                // mov ecx, ScreenFlash / call the expected ScreenFlash method.
                const auto site = static_cast<unsigned long>(ScreenFlash::CallSiteIndex(p.name.c_str()));
                if (!ScreenFlash::VerifyCallSite(site, p.address, isSteam ? 300 : 1, 10)) { Log(L"[SCREENFLASH] call site verify failed at 0x%08X; leaving stock flash in place\n", p.address); continue; }
                ScreenFlash::LoadConfig();
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ScreenFlash::ThunkAddress(site)));
            }
            else if (p.name.find("Damage Reveal Probe") != std::string::npos) {
                // The hook calls on to whatever this call reached, so take
                // that from the call's own rel32 and require it to be the
                // routine the engine_addresses row names.
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected = HookEngine::EngineAddress("GameObjectSetDamageFlags");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[OWNREVEAL] %hs identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.name.c_str(), p.address - 1, original, expected);
                    continue;
                }
                SetDamageFlagsOriginal(original);
                target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(DamageRevealProbeHook));
            }
            else if (ConstructionBlobFaction::IsPatchName(p.name.c_str())) {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                target = ConstructionBlobFaction::Rel32Target(p.name.c_str(), original, static_cast<uint32_t>(p.address - 1));
                if (!target) continue;
            }
            else if (p.name == "Splinter Emitter Owner Propagation") {
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected =
                    HookEngine::ResolveNamedAddress("GameObjectClass::Build");
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[OWNREVEAL] splinter build identity failed site=0x%08X original=%p expected=0x%08X; leaving stock call\n",
                        p.address - 1, original, expected);
                    continue;
                }
                SetSprayEmitterBuildOriginal(original);
                target = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(SprayEmitterBuildOwnerHook));
            }
            else if (p.name.find("HoverCraft Engine Flame Emit Hook") != std::string::npos) target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(Trampoline_EngineFlameHoverCraftEmit));
            else if (p.name == "Artillery Weapon Mask Select Hook" ||
                     p.name == "LayMines Weapon Mask Select Hook" ||
                     p.name == "LayMines Weapon Mask Trigger Hook") {
                // The handlers call on to whatever this call reached, so take
                // that from the call's own rel32 and require it to be the
                // routine the engine_addresses row names.
                const bool trigger = p.name == "LayMines Weapon Mask Trigger Hook";
                const char* rowName = trigger ? "CarrierSetSelected" : "CarrierGetWeapon";
                void* original = isSteam
                    ? HookEngine::ResolveRelCallTargetWithRetry(p.address - 1, 300, 10)
                    : HookEngine::ResolveRelCallTarget(p.address - 1);
                const uint32_t expected = HookEngine::EngineAddress(rowName);
                if (!original || expected == 0 ||
                    reinterpret_cast<uintptr_t>(original) != expected) {
                    Log(L"[WMASK] %hs identity failed site=0x%08X original=%p expected %hs=0x%08X; leaving stock call\n",
                        p.name.c_str(), p.address - 1, original, rowName, expected);
                    continue;
                }
                if (trigger) {
                    SetCarrierSetSelectedOriginal(original);
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(Trampoline_LayMinesSetSelected));
                } else {
                    SetCarrierGetWeaponOriginal(original);
                    target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
                        p.name == "Artillery Weapon Mask Select Hook"
                            ? Trampoline_ArtilleryWeaponSelect
                            : Trampoline_LayMinesWeaponSelect));
                }
            }
            if (target) { int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(p.address + 4); p.payload.resize(4); memcpy(p.payload.data(), &rel, 4); }
        }
    }

    // The sixth "Infinite" step of the MP Lives button: five always-on sites,
    // all or nothing. A step that cycles to 6 without the launch fill (or a
    // label that says Infinite without effect) would mislead, so any miss
    // leaves the stock button.
    static void ArmInfiniteLives(std::vector<HookEngine::PatchDef>& patches, bool isSteam) {
        bool any = false;
        for (const auto& p : patches) if (MpLivesInfinite::IsPatchName(p.name.c_str())) { any = true; break; }
        if (!any) return;
        if (const char* why = MpLivesInfinite::Arm(patches, isSteam))
            Log(L"[LIVES] infinite step disabled: %hs\n", why);
        else
            Log(L"[LIVES] infinite step armed\n");
    }

    // A gameplay patch that did not land leaves its option dead; tell the
    // Options menu so it shows Unavailable instead of On.
    static void MarkPatchOptionFailed(const char* patchName) {
        const std::string name = patchName;
        if (name.find("Aim Pitch Multiplier") != std::string::npos)
            Hooks::MarkOptionHookFailed("TurretAimPitch", "Unavailable: Turret anti-air pitch did not hook on this game build (see openshim.log).");
        else if (name.find("Artillery Weapon Mask") != std::string::npos ||
                 name.find("Artillery Volley Trigger Hook") != std::string::npos)
            Hooks::MarkOptionHookFailed("AiWeaponMaskArtillery", "Unavailable: AI howitzer volley did not hook on this game build (see openshim.log).");
        else if (name.find("LayMines Weapon Mask") != std::string::npos)
            Hooks::MarkOptionHookFailed("AiWeaponMaskMinelayer", "Unavailable: AI mine volley did not hook on this game build (see openshim.log).");
    }

    // The four artillery volley sites replace a whole 5-byte instruction pair
    // (`mov r32,[vtbl+8]` + `call r32`) rather than a rel32 operand, so the
    // payload is built here as an explicit CALL rel32 instead of going through
    // the REL32 or JMP5 fillers. A site whose address never resolved keeps an
    // empty payload and ApplyPatch leaves the stock indirect call alone.
    static void FillArtilleryVolleyPayloads(std::vector<HookEngine::PatchDef>& patches) {
        const uint32_t target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(Trampoline_ArtilleryTriggerVolley));
        for (auto& p : patches) {
            if (p.type != HookEngine::PatchType::BYTES || !p.verified) continue;
            if (p.name.find("Artillery Volley Trigger Hook") == std::string::npos) continue;
            if (p.address == 0) continue;
            const int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(p.address + 5);
            p.payload.resize(5);
            p.payload[0] = 0xE8;
            memcpy(p.payload.data() + 1, &rel, 4);
        }
    }

    // Replacement for stock's 1.0000001f at 0x008A2608, read by the one mulss
    // that derives the screen-space 2D depth floor from the camera near clip
    // ("HUD 2D Depth Floor Margin"). 1e-4 of relative margin is far above the
    // float rounding of the projected z, and far below the 0.0005+ steps that
    // separate HUD layers, so layer order is unchanged.
    static const float kHud2DDepthFloorScale = 1.0001f;

    // Disable Control Smoothing rewrites `mov dword [flag],0` (C7 05 <flag> 00 00 00 00)
    // to store 1. The flag address is the operand of the site the row matched, so the
    // payload is built from the observed guard bytes; a patch whose guard does not
    // have that shape keeps its empty payload and is skipped.
    static void FillControlSmoothingPayload(std::vector<HookEngine::PatchDef>& patches) {
        for (auto& p : patches) {
            if (!IsDisableControlSmoothingPatchName(p.name.c_str())) continue;
            const auto& g = p.expected_original;
            if (!p.verified || g.size() != 10 || g[0] != 0xC7 || g[1] != 0x05) continue;
            p.payload = g;
            p.payload[6] = 0x01;
        }
    }

    static void FillDwordPayloads(std::vector<HookEngine::PatchDef>& patches) {
        const uint32_t tag = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetOpenShimVersionTag()));
        const uint32_t depthFloorScale = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&kHud2DDepthFloorScale));
        const uint32_t flameC = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(EngineFlameControlHook));
        const uint32_t flameS = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(EngineFlameSubmitHook));
        const uint32_t chunkE = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ChunkEffectSimulateHook));
        const uint32_t legacyRQ = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(LegacyWorldUpdateRenderQueueHook));
        for (auto& p : patches) {
            if (p.type != HookEngine::PatchType::DWORD) continue;
            uint32_t val = 0;
            if (p.name.find("Main Menu") != std::string::npos ||
                p.name == "Startup Log Version Text OpenShim")
            {
                val = tag;
            }
            else if (p.name == "Engine Flame Control VTable Hook") val = flameC;
            else if (p.name == "Engine Flame Submit VTable Hook") val = flameS;
            else if (ConstructionBlobFaction::IsPatchName(p.name.c_str())) val = ConstructionBlobFaction::DwordTarget(p.name.c_str());
            else if (p.name == "Chunk Effect Simulate VTable Hook") val = chunkE;
            else if (p.name == "Legacy World Update RenderQueue VTable Hook") val = legacyRQ;
            else if (p.name == "HUD 2D Depth Floor Margin") val = depthFloorScale;
            // The game keeps these pointers for the life of the process;
            // the strings are static storage in this DLL.
            else if (p.name == "ASCII Save Float Precision") val = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AsciiSavePrecision::kFloatFormat));
            else if (p.name == "ASCII Save Double Precision") val = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AsciiSavePrecision::kDoubleFormat));
            else if (p.name == "TRO Banner Movie Name") val = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetTroBannerMovieName()));
            else if (p.name == "Sprite Table Name Width Full") val = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(StockBugFix::kSpriteLineFull));
            else if (p.name == "Sprite Table Name Width Short") val = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(StockBugFix::kSpriteLineShort));
            else if (IsProducerBuildMenuPatchName(p.name.c_str())) val = ProducerBuildMenuPatchTarget(p.name.c_str());
            if (val) { p.payload.resize(4); memcpy(p.payload.data(), &val, 4); }
        }
    }

    // The shell reads the campaign INIs once, about 2.5 s into a Steam launch,
    // which is before the main batch below writes its patches. Missing that
    // read collapses every campaignID in a folder to the folder key, so CR's
    // four campaigns all open the first INI found (Black Dog). Write this one
    // site as soon as its scan verifies and take it out of the batch; on any
    // failure it stays in the batch, as before.
    static bool g_CampaignManifestIdEarlyTried = false;
    static std::vector<uint8_t> g_CampaignManifestIdEarlyPayload;
    static uint32_t g_CampaignManifestIdEarlyAddress = 0;
    static void ApplyCampaignManifestIdEarly(std::vector<HookEngine::PatchDef>& patches) {
        if (g_CampaignManifestIdEarlyTried) return;
        const auto it = std::find_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& p) {
            return p.name == "Campaign Manifest ID";
        });
        if (it == patches.end() || !it->verified || it->address == 0) return;
        HookEngine::PatchDef site = *it;
        const uint32_t target = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
            CampaignManifestId::PrepareThunk(site.address - 1)));
        if (!target) return;
        const int32_t rel = static_cast<int32_t>(target) - static_cast<int32_t>(site.address + 4);
        site.payload.resize(4);
        memcpy(site.payload.data(), &rel, 4);
        if (!HookEngine::ApplyPatches({ site })[0]) {
            Log(L"[CAMPAIGN-ID] early write failed at 0x%08X; left to the main batch\n", site.address);
            return;
        }
        g_CampaignManifestIdEarlyTried = true;
        g_CampaignManifestIdEarlyPayload = site.payload;
        g_CampaignManifestIdEarlyAddress = site.address;
        Log(L"[OK]   Campaign Manifest ID wrote 4 bytes to 0x%08X (early, before the campaign INI scan)\n", site.address);
        Log(L"[PATCH-STATUS] name=Campaign Manifest ID state=applied reason=-\n");
        patches.erase(it);
    }

    // SteamStub only decrypts once, but say so plainly if the early write
    // was lost by the time the main batch runs.
    static void VerifyCampaignManifestIdEarly() {
        if (g_CampaignManifestIdEarlyAddress == 0) return;
        uint8_t cur[4] = {}; SIZE_T r = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(g_CampaignManifestIdEarlyAddress), cur, sizeof(cur), &r) ||
            r != sizeof(cur) || memcmp(cur, g_CampaignManifestIdEarlyPayload.data(), sizeof(cur)) != 0)
            LogShimA(LogLevel::Warn, "patcher", "[CAMPAIGN-ID] early write at 0x%08X no longer present; campaign IDs revert to folder keys",
                g_CampaignManifestIdEarlyAddress);
    }

    static void WaitForExpectedBytes(std::vector<HookEngine::PatchDef>& patches, bool isSteam) {
        if (!isSteam) return;
        for (int i = 0; i < 2500; ++i) {
            if (g_ShutdownRequested) return;
            bool all = true;
            for (const auto& p : patches) {
                if (p.address == 0 || p.expected_original.empty()) continue;
                if (p.name.find("Offensive Attack") == std::string::npos &&
                    !IsBanFeaturePatchName(p.name.c_str()) &&
                    !MpLivesInfinite::IsPatchName(p.name.c_str()) &&
                    !IsVehicleListModFixPatchName(p.name.c_str())) continue;
                std::vector<uint8_t> cur(p.expected_original.size()); SIZE_T r;
                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(p.address), cur.data(), cur.size(), &r) || cur != p.expected_original) { all = false; break; }
            }
            if (all) return; Sleep(10);
        }
    }

    static void RunPatcherUnguarded(uint32_t shimVersion) {
        // Move OpenShim's old root files (openshim.ini, scripts\patches.json,
        // shader_cache\, state files, tools\lan, profiler CSVs, frame PNGs)
        // under openshim\ and logs\ before any config read below.
        Layout::MigrateLegacyLayout();
        Layout::DrainMigrationLog([](const char* line) {
            LogShimA(LogLevel::Info, "layout", "%s", line);
        });
        g_Config.Load();
        // Preset migration must happen before normal player configuration is
        // fully applied, or the loader must explicitly reload the migrated
        // file before using its values. Run it here – early enough that the
        // corrected file is used for this boot where practical – and before
        // any TryGetUserConfigBool / GetSoundChannelOverrideConfig reads.
        // Documented in openshim_preset_migration.h.
        {
            // The migration parses a user-editable openshim.ini and walks
            // the filesystem; the header promises it never corrupts the
            // source file on failure, and an abort here would be worse than
            // a skipped migration.
            try {
                auto mr = TryMigratePlayerPresetOnStartup();
                (void)mr;
            } catch (const std::exception& e) {
                Log(L"[CONFIG] preset migration threw %hs; openshim.ini used as found\n", e.what());
            } catch (...) {
                Log(L"[CONFIG] preset migration threw a non-standard exception; openshim.ini used as found\n");
            }
            OpenShimInvalidateEnvIniCache();
            // If migration migrated or failed, subsequent config reads will
            // either see the new file or (for quarantined settings) the
            // fail-closed in-memory fallback. No further reload is needed
            // because all config readers are lazy GetPrivateProfileStringA
            // consumers that re-read the file on the next query if this
            // completed before their first Initialize*.
        }
        SetBzrDistribution(BzrDistribution::Unknown);
        const bool isSteam = IsSteamExe(); g_EnableScrollRestore = true;
        if (ShouldEnableD3DStartupHooks()) ApplyD3DStartupHooks();
        ApplyTrnSaveNormalizeHooks();
        // Which build is this? patches.json names the builds it has addresses
        // for (build_overlay.h); anything else gets no engine patches at all.
        // Said once, plainly, because "OpenShim does nothing after a game
        // update" is otherwise indistinguishable from a broken install.
        g_Config.Load();
        const HookEngine::BuildInfo& build = HookEngine::GetBuildInfo();
        const uint32_t gameVer = GetBZRVersion();
        switch (build.match) {
        case HookEngine::BuildMatch::Unknown:
            Log(L"[BUILD] battlezone98redux.exe build %u (link stamp 0x%08X) is not one scripts/patches.json has addresses for "
                L"(it has: %hs). Engine patches stay off for this build; a patches.json for it can be generated with "
                L"reverse_engineering/build_port/port_patches.py.\n",
                gameVer, build.exeStamp, build.known.c_str());
            return;
        case HookEngine::BuildMatch::Unversioned:
            // A patches.json from before build blocks: keep the old version check.
            if (gameVer != static_cast<uint32_t>(g_Config.GetStaticPointer("BZR_EXPECTED_VERSION", BZR_EXPECTED_VERSION))) {
                Log(L"[BUILD] battlezone98redux.exe build %u is not %u, and scripts/patches.json names no builds; engine patches stay off\n",
                    gameVer, static_cast<unsigned>(BZR_EXPECTED_VERSION));
                return;
            }
            break;
        default:
            Log(L"[BUILD] battlezone98redux.exe build %u (link stamp 0x%08X) is patches.json build %hs (%hs)\n",
                gameVer, build.exeStamp, build.label.c_str(),
                build.match == HookEngine::BuildMatch::Base ? "base entries" : "overlay entries");
            break;
        }
        const BzrDistribution distribution = isSteam ? BzrDistribution::Steam : BzrDistribution::GOG;
        SetBzrDistribution(distribution);
        Log(L"[PLATFORM] distribution=%hs steamStub=%hs\n",
            distribution == BzrDistribution::Steam ? "Steam" : "GOG",
            isSteam ? "yes" : "no");
        // Publish the result of the check above. Everything past this point
        // writes version-specific addresses, so reaching here IS the definition
        // of a compatible build -- and callers outside the patcher have no other
        // way to ask. This was never being set: the check early-returns on a
        // mismatch and simply fell through on success, leaving the flag false
        // forever. dllmain gates engine-level AutoSave on it, so AutoSave never
        // initialized on any build.
        //
        // IsCompatibleGameVersion is public SDK API, and features and mods use
        // it to mean "the addresses written into code apply". On a build that
        // runs from a patches.json overlay only the file's addresses do, so it
        // stays false there.
        SetCompatibleVersion(HookEngine::IsReferenceBuild());
        std::vector<uint8_t> sig;
        if (ReadExeSignature(sig)) {
            const bool codeReady = WaitForSignature(sig, isSteam);
            Log(L"[SIGNATURE] code-ready wait %hs distribution=%hs (settle-retry scan backstops a timeout)\n",
                codeReady ? "ready" : "TIMED OUT, proceeding anyway",
                isSteam ? "Steam" : "GOG");
        } else if (isSteam) {
            // The signature wait is the only sign SteamStub has decrypted
            // .text; without it every guard below would compare ciphertext.
            Log(L"[BUILD] no code-ready signature for this build (static_pointers BZR_SIGNATURE_ADDR); "
                L"cannot tell when SteamStub has finished, so engine patches stay off\n");
            return;
        }
        const ReduxCompatibilityGate compatibilityGate = PrepareReduxCompatibilityGate(isSteam);
        StartSoundChannelOverride(isSteam);
        // Before FirstGAS runs: the pool can only move while it is empty.
        Hooks::InstallGasCopyPoolIfPossible();
        Hooks::InstallGasRecordGuardIfPossible();
        // Before the first menu looks its labels up.
        Hooks::InstallGermanTextFixes();
        g_Config.Load(); auto patches = BuildPatchList(); FilterPatchesForDistribution(patches, distribution); FilterPatchesForRuntime(patches, distribution);
        // On Steam a first-pass miss is not yet a verdict: the retry loop below
        // follows. Report it as pending rather than failed.
        ScanForPatchAddresses(patches, isSteam, false, isSteam);
        ApplyCampaignManifestIdEarly(patches);
        if (isSteam) {
            const auto unresolvedCount = [&patches]() {
                size_t count = 0;
                for (const auto& patch : patches) {
                    if (!patch.verified) ++count;
                }
                return count;
            };
            // SteamStub can still be rewriting pages in the milliseconds around
            // the settlement sample, and a require_unique target never takes a
            // fallback, so a single early attempt strands it at address 0 for
            // the session. Retry every unresolved signature, not just the Redux
            // compatibility trio.
            //
            // Stop on stall rather than always spending the full budget: a
            // signature that is simply absent on this build would otherwise add
            // a second to every launch. Settling resolves in bursts, so a
            // couple of barren passes are tolerated before giving up, and the
            // pass that concedes is the one that logs the verdict.
            constexpr int kSettleAttempts = 10;
            constexpr int kMaxBarrenPasses = 2;
            int barren = 0;
            for (int attempt = 0; attempt < kSettleAttempts; ++attempt) {
                const size_t before = unresolvedCount();
                if (before == 0) break;
                const bool lastChance =
                    attempt + 1 == kSettleAttempts || barren + 1 > kMaxBarrenPasses;
                Sleep(100);
                ScanForPatchAddresses(patches, isSteam, true, !lastChance);
                ApplyCampaignManifestIdEarly(patches);
                const size_t after = unresolvedCount();
                if (after == 0) break;
                barren = (after < before) ? 0 : barren + 1;
                if (barren > kMaxBarrenPasses) break;
            }
        }
        // .text has settled by now (on Steam the signature wait only proves
        // decryption has started), so the CLI delimiter repair applied at
        // attach can have its .text corroboration settled, and a SteamStub
        // restore over the .data write is reported rather than failing silently.
        BZROpenShim::VerifyCliMultiParameterOptionFix();
        auto findAddr = [&patches](const char* n) -> uint32_t { for (const auto& p : patches) { if (p.name == n) return p.address; } return 0; };
        ResolvePointers(findAddr("Map Sorting"), findAddr("Map List Rewrite for Hop-Fix 1/3"), findAddr("Map List Rewrite for Hop-Fix 2/3"), findAddr("Map List Rewrite for Hop-Fix 3/3"), findAddr("TurretCraft Aim Pitch Multiplier"), findAddr("TurretTank Aim Pitch Multiplier"), findAddr("Under Attack Alert Hook 1/2"), findAddr("Under Attack Alert Hook 2/2"), findAddr("Offensive Attack Reveal Hook"), findAddr("TurretTank Attack Reveal Hook"), isSteam);
        ResolveStaticReturnPointers();
        TestInitDelayPoint("ResolveBzrHooks");
        ResolveBzrHooks(isSteam); InitBzrHookStrings(); SuppressStartupShellAutoLoad();
        // Fail closed on engine addresses that did not bind: drop every patch
        // whose trampoline or hook needs one before any payload is filled.
        patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& patch) {
            const char* missing = FindUnboundEngineHelperForPatch(patch.name.c_str());
            if (!missing) return false;
            Log(L"[ADDR] %hs stands down: engine helper %hs is unbound\n", patch.name.c_str(), missing);
            Log(L"[PATCH-STATUS] name=%hs state=failed reason=engine helper %hs unbound\n", patch.name.c_str(), missing);
            MarkPatchOptionFailed(patch.name.c_str());
            return true;
        }), patches.end());
        FillJmp5Payloads(patches); FillDwordPayloads(patches); FillControlSmoothingPayload(patches); FillRel32Payloads(patches, isSteam); ArmInfiniteLives(patches, isSteam); FillArtilleryVolleyPayloads(patches); WaitForExpectedBytes(patches, isSteam);
        Hooks::ConfigureP2PReliablePatches(patches);
        Hooks::ConfigureP2PEarlyUnreliablePatches(patches);
        Hooks::ConfigureSyncJoinDefaultPatch(patches);
        // Apply critical patches (JMP5 hooks, version notice, etc.) BEFORE the
        // deferred-hook retry loop. The retry loop can take ~25 seconds for
        // Steam input binding UI hooks, and the game may crash during that
        // window if critical fixes (e.g. AutoSave +0x150 null callback) are
        // not yet installed.
        TestInitDelayPoint("ApplyPatches");
        int app = ApplyReduxCompatibilityPatches(patches, compatibilityGate);
        for (const auto& patch : patches) {
            if (!IsReduxCompatibilityPatchName(patch.name.c_str())) continue;
            if (ReduxCompatibilityPatchApplied(patch.name.c_str()))
                Log(L"[PATCH-STATUS] name=%hs state=applied reason=-\n", patch.name.c_str());
            else
                Log(L"[PATCH-STATUS] name=%hs state=failed reason=compatibility guard; see [COMPAT]/[LOCALE]/[BZN]/[TRN] lines\n",
                    patch.name.c_str());
        }
        patches.erase(std::remove_if(patches.begin(), patches.end(), [](const HookEngine::PatchDef& patch) {
            return IsReduxCompatibilityPatchName(patch.name.c_str());
        }), patches.end());
        // One suspension of the other threads covers the whole list (see
        // HookEngine::ApplyPatches); applying them one by one cost a thread
        // snapshot and a suspension round per patch, which put four seconds
        // between the game reaching this point and its critical fixes.
        const std::vector<bool> applied = HookEngine::ApplyPatches(patches);
        VerifyCampaignManifestIdEarly();
        if (g_CampaignManifestIdEarlyAddress) app++;
        for (size_t i = 0; i < patches.size(); ++i) {
            const auto& p = patches[i];
            if (applied[i]) {
                app++;
                if (IsShellCasingPatchName(p.name.c_str()))
                    WeaponPresentation::NativeBridges::RecordShotSite(
                        p.name == "Shell Casings MachineGun Shot Call", p.address - 1);
                if (p.name == "Sun Screen Flash Contribution Hook") SunFlash::SetPatchInstalled(true);
                if (p.name == "TRO Banner Mode Refresh 1/2") NoteTroModeRefreshHookInstalled(0);
                if (p.name == "TRO Banner Mode Refresh 2/2") NoteTroModeRefreshHookInstalled(1);
                if (const int rallyHook = Hooks::ProducerRallyCommandHookIndex(p.name.c_str()); rallyHook >= 0)
                    Hooks::NoteProducerRallyCommandHookInstalled(rallyHook);
                if (const int coopHook = Hooks::CoopProductionSharingHookIndex(p.name.c_str()); coopHook >= 0)
                    Hooks::NoteCoopProductionSharingHookInstalled(coopHook);
                Hooks::NoteScriptCrashGuardInstalled(p.name.c_str());
                if (Hooks::IsRtsMarkersObjectCommandHook(p.name.c_str()))
                    Hooks::NoteRtsMarkersObjectCommandHookInstalled();
                if (ScreenFlash::CallSiteIndex(p.name.c_str()) >= 0)
                    ScreenFlash::SetPatchInstalled(static_cast<unsigned long>(ScreenFlash::CallSiteIndex(p.name.c_str())), p.address);
                Log(L"[OK]   %hs wrote %u bytes to 0x%08X\n", p.name.c_str(), static_cast<unsigned>(p.payload.size()), p.address);
                Log(L"[PATCH-STATUS] name=%hs state=applied reason=-\n", p.name.c_str());
            } else {
                Log(L"[SKIP] %hs address=0x%08X verified=%hs payload=%u\n", p.name.c_str(), p.address, p.verified ? "yes" : "no", static_cast<unsigned>(p.payload.size()));
                MarkPatchOptionFailed(p.name.c_str());
                // Feature-gated patches were erased from the list above, so
                // anything still here that did not write is a real failure.
                Log(L"[PATCH-STATUS] name=%hs state=failed reason=%hs\n", p.name.c_str(),
                    p.address == 0 ? "address unresolved" : p.payload.empty() ? "no payload" : !p.verified ? "bytes unverified" : "write rejected");
            }
        }
        // Shared firing sites must be committed before the ODF/presentation
        // installer validates/adopts them; it never competes for these calls.
        Hooks::InstallWeaponPresentationNativeIfRequested();
        Log(L"[DONE] Applied=%d of %u\n", app, static_cast<unsigned>(patches.size() + (g_CampaignManifestIdEarlyAddress ? 1 : 0)));
        RestoreSavedTroMode();
        // A patch this build knows about that still sits at address 0 either had
        // no scripts/patches.json entry (a deploy where winmm.dll moved and the
        // json did not) or had one whose signature never matched (require_unique
        // takes no fallback, and a fallback whose site does not carry the
        // pattern is refused, so both land on 0). Those are wholly
        // different faults -- one is fixed by redeploying a file, the other by
        // revisiting a signature -- and reporting both as a stale json sent
        // readers to the wrong place. Separate them by whether an entry exists.
        {
            std::string missingEntry, unmatched;
            int missingEntryCount = 0, unmatchedCount = 0;
            for (const auto& p : patches) {
                if (p.address != 0) continue;
                if (PatchNameHasJsonEntry(p.name.c_str())) {
                    if (!unmatched.empty()) unmatched += ", ";
                    unmatched += p.name;
                    ++unmatchedCount;
                } else {
                    if (!missingEntry.empty()) missingEntry += ", ";
                    missingEntry += p.name;
                    ++missingEntryCount;
                }
            }
            if (missingEntryCount > 0) {
                Log(L"[STALE-CONFIG] %d patch(es) had no scripts/patches.json entry and were never "
                    L"attempted: %hs -- check that patches.json was deployed alongside winmm.dll\n",
                    missingEntryCount, missingEntry.c_str());
            }
            if (unmatchedCount > 0) {
                Log(L"[SIGNATURE] %d patch(es) have a scripts/patches.json entry whose signature "
                    L"never matched this image: %hs -- the entry is present; the pattern needs "
                    L"revisiting for this build\n",
                    unmatchedCount, unmatched.c_str());
            }
        }
        SetAppliedPatchCount(app); SetPatchingComplete(true);
        TestInitDelayPoint("PostApply");
        InstallBriefingAssetOverrides();
        InstallOgreMaterialCollisionGuard(ShouldEnableOgreMaterialCollisionGuard());
        RetryDeferredRuntimeHooks();
        if (!AreInputBindingUiHooksInstalled() || !AreRequiredDeferredRuntimeHooksInstalled()) {
            // Steam's executable code pages do not all settle at once, so keep
            // retrying the required deferred hooks even if the input UI hooks
            // became ready first. Not gated on the store: GOG normally passes
            // the check above at once, and if it ever does not, it gets the
            // same retries. Renderer-dependent installers do not rely on this
            // loop (the renderer may load after it ends); they also run from
            // Hooks::RunDeferredSceneMutations every frame.
            for (int i = 0; i < 250; ++i) {
                if (g_ShutdownRequested) return;
                if (AreInputBindingUiHooksInstalled() && AreRequiredDeferredRuntimeHooksInstalled()) break;
                Sleep(100);
                RetryDeferredRuntimeHooks();
            }
        }
        double holdMs = 0.0;
        const unsigned holds = HookEngine::CodeHoldTotals(holdMs);
        Log(L"[HOLD] boot code writes held the game's threads %u time(s), %.0f ms suspending in total\n", holds, holdMs);
    }

    // Last-resort barrier for the patch thread. A C++ exception escaping it
    // is std::terminate: the game dies at launch with nothing in the log to
    // say why. Everything that reads patches.json above is non-throwing by
    // construction (patch_config_parse.h), so what this catches is the
    // remainder -- a library throw, std::bad_alloc -- and the cost is the
    // rest of the patch set for this session, not the process.
    void RunPatcher(uint32_t shimVersion) {
        try {
            RunPatcherUnguarded(shimVersion);
        } catch (const std::exception& e) {
            Log(L"[PATCHER] aborted by exception: %hs; patches after this point were not applied\n", e.what());
        } catch (...) {
            Log(L"[PATCHER] aborted by a non-standard exception; patches after this point were not applied\n");
        }
    }
}
