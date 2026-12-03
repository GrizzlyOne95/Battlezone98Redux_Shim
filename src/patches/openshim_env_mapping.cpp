// The decision half of the OPENSHIM_* / BZR_* environment redirect; see
// openshim_env_mapping.h for the lookup order. No Windows calls: the Win32
// readers live in openshim_env_config.cpp, and the unit tests supply fakes.

#include "openshim_env_mapping.h"
#include "bool_token.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace
{
    using BZROpenShim::EnvConfig::IniFile;
    using BZROpenShim::EnvConfig::IniReader;

    bool ParseBool(const std::string& raw, bool& out)
    {
        return BZROpenShim::BoolToken::TryParse(raw, out);
    }

    bool TryReadMappedBool(const IniReader& ini,
                           const char* section,
                           const char* key,
                           bool invert,
                           std::string& out)
    {
        std::string value;
        if (!ini(IniFile::Main, section, key, value))
            return false;

        bool enabled = false;
        if (!ParseBool(value, enabled))
            return false;
        if (invert)
            enabled = !enabled;
        out = enabled ? "1" : "0";
        return true;
    }

    // The chunk "disable" switches all follow [General] ChunkMeshes. A missing
    // key means off: the shipped ini has it off, and an older ini without the
    // key used to turn the feature on. A mapped value wins over the process
    // environment, so with no key the env switches cannot turn it back on:
    // set ChunkMeshes = 1 instead.
    bool TryReadChunkMeshesDisabled(const IniReader& ini, std::string& out)
    {
        std::string value;
        if (!ini(IniFile::Main, "General", "ChunkMeshes", value))
        {
            out = "1";
            return true;
        }
        return TryReadMappedBool(ini, "General", "ChunkMeshes", true, out);
    }

    // [Network] GovernorTuning is a named choice rather than a boolean, because
    // "1" would read as "turn something on" when what it actually selects is
    // which of two measured tuning sets the bandwidth governor runs. The plain
    // booleans stay accepted so an existing script setting 0/1 keeps working.
    bool TryReadMappedGovernorTuning(const IniReader& ini,
                                     const char* section,
                                     const char* key,
                                     std::string& out)
    {
        std::string value;
        if (!ini(IniFile::Main, section, key, value))
            return false;

        std::string token = value;
        token.erase(token.begin(), std::find_if(token.begin(), token.end(), [](unsigned char ch)
        {
            return !std::isspace(ch);
        }));
        token.erase(std::find_if(token.rbegin(), token.rend(), [](unsigned char ch)
        {
            return !std::isspace(ch);
        }).base(), token.end());
        std::transform(token.begin(), token.end(), token.begin(), [](unsigned char ch)
        {
            return static_cast<char>(std::tolower(ch));
        });

        if (token == "openshim" || token == "tuned")
        {
            out = "1";
            return true;
        }
        if (token == "stock" || token == "default")
        {
            out = "0";
            return true;
        }

        bool enabled = false;
        if (!ParseBool(value, enabled))
            return false;
        out = enabled ? "1" : "0";
        return true;
    }

    // ASCII case-insensitive, as _stricmp is in the C locale. Environment
    // names are ASCII.
    bool Equals(const char* left, const char* right)
    {
        if (!left || !right)
            return false;
        for (;; ++left, ++right)
        {
            const char a = BZROpenShim::BoolToken::Detail::ToLowerAscii(*left);
            const char b = BZROpenShim::BoolToken::Detail::ToLowerAscii(*right);
            if (a != b)
                return false;
            if (a == '\0')
                return true;
        }
    }

    bool TryReadFriendlyMapping(const char* name,
                                const IniReader& ini,
                                std::string& out)
    {
        // Crash minidumps: on unless [Diagnostics] CrashMinidumps = 0.
        if (Equals(name, "OPENSHIM_DISABLE_CRASH_DUMP") ||
            Equals(name, "BZR_DISABLE_CRASH_DUMP"))
        {
            return TryReadMappedBool(ini, "Diagnostics", "CrashMinidumps", true, out);
        }

        // Startup / patcher diagnostics.
        if (Equals(name, "OPENSHIM_TRACE_HITS"))
            return TryReadMappedBool(ini, "Diagnostics", "TraceHookHits", false, out);
        if (Equals(name, "OPENSHIM_ENABLE_D3D_STARTUP_HOOKS"))
            return TryReadMappedBool(ini, "Startup", "D3DStartupHooks", false, out);
        if (Equals(name, "OPENSHIM_ALLOW_STARTUP_AUTOLOAD"))
            return TryReadMappedBool(ini, "Startup", "AllowStartupAutoLoad", false, out);
        if (Equals(name, "OPENSHIM_TRACE_MAP_REFRESH") ||
            Equals(name, "OPENSHIM_TRACE_STEAM_MAP_REFRESH"))
        {
            return TryReadMappedBool(ini, "Diagnostics", "TraceMapRefresh", false, out);
        }
        if (Equals(name, "OPENSHIM_TRACE_JUMP_SNIPING") ||
            Equals(name, "OPENSHIM_TRACE_JUMPSNIPE"))
        {
            return TryReadMappedBool(ini, "Diagnostics", "TraceJumpSniping", false, out);
        }
        if (Equals(name, "OPENSHIM_TRACE_ARTILLERY_MASK") ||
            Equals(name, "OPENSHIM_TRACE_WEAPON_MASK"))
        {
            return TryReadMappedBool(ini, "Diagnostics", "TraceArtilleryMask", false, out);
        }
        if (Equals(name, "OPENSHIM_RUN_IN_BACKGROUND"))
            return TryReadMappedBool(ini, "Testing", "RunInBackground", false, out);
        if (Equals(name, "OPENSHIM_TRACE_SUN_FLASH"))
            return TryReadMappedBool(ini, "Diagnostics", "TraceSunFlash", false, out);
        if (Equals(name, "OPENSHIM_TRACE_BZN_LOAD"))
            return TryReadMappedBool(ini, "Diagnostics", "TraceBznLoad", false, out);
        if (Equals(name, "OPENSHIM_INTERACTIVE_FOG_WAKES"))
            return TryReadMappedBool(ini, "Experimental", "InteractiveFogWakes", false, out);
        if (Equals(name, "OPENSHIM_GPU_SKINNING"))
            return TryReadMappedBool(ini, "Experimental", "GpuSkinning", false, out);
        if (Equals(name, "OPENSHIM_GPU_INSTANCING"))
            return TryReadMappedBool(ini, "Experimental", "GpuInstancing", false, out);
        if (Equals(name, "OPENSHIM_DISABLE_PRECISE_TIMESTEP"))
            return TryReadMappedBool(ini, "Fixes", "PreciseTimestep", true, out);
        if (Equals(name, "OPENSHIM_MOUSE_EVERY_FRAME"))
            return TryReadMappedBool(ini, "Experimental", "MouseEveryFrame", false, out);
        if (Equals(name, "OPENSHIM_DISABLE_THREAD_SCHEDULING"))
            return TryReadMappedBool(ini, "Fixes", "ThreadScheduling", true, out);
        if (Equals(name, "OPENSHIM_DISABLE_MUSIC_SINGLE_FILL"))
            return TryReadMappedBool(ini, "Fixes", "MusicSingleFill", true, out);
        if (Equals(name, "OPENSHIM_DISABLE_MUSIC_REFILL_CATCHUP"))
            return TryReadMappedBool(ini, "Fixes", "MusicRefillCatchUp", true, out);

        // Working runtime features use positive INI keys; legacy DISABLE_*
        // environment names are inverted here so old call-site semantics remain
        // unchanged.
        if (Equals(name, "OPENSHIM_DISABLE_CHUNK_EXPERIMENTS") ||
            Equals(name, "BZR_DISABLE_CHUNK_EXPERIMENTS"))
        {
            return TryReadChunkMeshesDisabled(ini, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_CHUNK_MESH_PROXY") ||
            Equals(name, "BZR_DISABLE_CHUNK_MESH_PROXY"))
        {
            return TryReadChunkMeshesDisabled(ini, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_GENERIC_CHUNK_BATCH") ||
            Equals(name, "BZR_DISABLE_GENERIC_CHUNK_BATCH"))
        {
            return TryReadChunkMeshesDisabled(ini, out);
        }
        // Chunk cache pruning limits: raw numbers, clamped by the pruner.
        if (Equals(name, "OPENSHIM_CHUNK_CACHE_MAX_MB"))
            return ini(IniFile::Main, "General", "ChunkCacheMaxMB", out);
        if (Equals(name, "OPENSHIM_CHUNK_CACHE_MAX_AGE_DAYS"))
            return ini(IniFile::Main, "General", "ChunkCacheMaxAgeDays", out);
        // SkinnedGibs: person deaths as rigid limb gibs. Independent of
        // ChunkMeshes; the numeric keys are read raw and clamped by the
        // feature.
        if (Equals(name, "OPENSHIM_DISABLE_SKINNED_GIBS") || Equals(name, "BZR_DISABLE_SKINNED_GIBS"))
            return TryReadMappedBool(ini, "General", "SkinnedGibs", true, out);
        if (Equals(name, "OPENSHIM_SKINNED_GIBS_MAX"))
            return ini(IniFile::Main, "General", "SkinnedGibsMax", out);
        if (Equals(name, "OPENSHIM_SKINNED_GIBS_LINGER"))
            return ini(IniFile::Main, "General", "SkinnedGibsLinger", out);
        if (Equals(name, "OPENSHIM_SKINNED_GIBS_FORCE"))
            return ini(IniFile::Main, "General", "SkinnedGibsForce", out);
        if (Equals(name, "OPENSHIM_SKINNED_GIBS_DRAW_DISTANCE"))
            return ini(IniFile::Main, "General", "SkinnedGibsDrawDistance", out);
        if (Equals(name, "OPENSHIM_TRACE_SKINNED_GIBS"))
            return TryReadMappedBool(ini, "Diagnostics", "TraceSkinnedGibs", false, out);
        if (Equals(name, "OPENSHIM_PROFILE_SKINNED_GIBS"))
            return TryReadMappedBool(ini, "Diagnostics", "ProfileSkinnedGibs", false, out);
        // FractureOnePiece: one-piece craft and buildings cut into capped pieces on death
        // (shares the gib pool; the trace flag above also covers its log lines).
        if (Equals(name, "OPENSHIM_DISABLE_FRACTURE"))
            return TryReadMappedBool(ini, "General", "FractureOnePiece", true, out);
        // FracturePerPart: a stock partial-fragment chunk cut on its own (off by
        // default; the feature itself stays off in multiplayer).
        if (Equals(name, "OPENSHIM_FRACTURE_PER_PART"))
            return TryReadMappedBool(ini, "General", "FracturePerPart", false, out);
        // ShellCasings: cosmetic casings from cannon-like weapons. The class
        // list and numeric keys are read raw and parsed by the feature.
        if (Equals(name, "OPENSHIM_DISABLE_SHELL_CASINGS") || Equals(name, "BZR_DISABLE_SHELL_CASINGS"))
            return TryReadMappedBool(ini, "General", "ShellCasings", true, out);
        // Shadow far distance: the raw text is parsed by DecideFarDistance (a distance, or stock/off).
        if (Equals(name, "OPENSHIM_SHADOW_FAR_DISTANCE"))
            return ini(IniFile::Main, "Graphics", "ShadowFarDistance", out);
        if (Equals(name, "OPENSHIM_SHELL_CASINGS_MAX"))
            return ini(IniFile::Main, "General", "ShellCasingsMax", out);
        if (Equals(name, "OPENSHIM_SHELL_CASINGS_LINGER"))
            return ini(IniFile::Main, "General", "ShellCasingsLinger", out);
        if (Equals(name, "OPENSHIM_SHELL_CASINGS_DRAW_DISTANCE"))
            return ini(IniFile::Main, "General", "ShellCasingsDrawDistance", out);
        if (Equals(name, "OPENSHIM_SHELL_CASINGS_CLASSES"))
            return ini(IniFile::Main, "General", "ShellCasingsClasses", out);
        if (Equals(name, "OPENSHIM_TRACE_SHELL_CASINGS"))
            return TryReadMappedBool(ini, "Diagnostics", "TraceShellCasings", false, out);

        // PathBlockFaces: building path-grid footprints from collision faces
        // for ODFs that opt in. Its own inverted switch, default ON.
        if (Equals(name, "OPENSHIM_DISABLE_PATH_BLOCK_FACES"))
            return TryReadMappedBool(ini, "General", "PathBlockFaces", true, out);
        // FastMenuTransitions: menu screens without the Modable
        // rebuild. Inverted switch, default ON.
        if (Equals(name, "OPENSHIM_DISABLE_FAST_MENU_TRANSITIONS"))
            return TryReadMappedBool(ini, "General", "FastMenuTransitions", true, out);
        if (Equals(name, "OPENSHIM_TRACE_PATH_BLOCK"))
            return TryReadMappedBool(ini, "Diagnostics", "TracePathBlock", false, out);
        if (Equals(name, "OPENSHIM_DISABLE_MAP_REFRESH_FIXES") ||
            Equals(name, "BZR_DISABLE_MAP_REFRESH_FIXES"))
        {
            return TryReadMappedBool(ini, "General", "MapRefreshFixes", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_MAP_LIST_LETTER_JUMP"))
            return TryReadMappedBool(ini, "General", "MapListLetterJump", true, out);
        if (Equals(name, "OPENSHIM_DISABLE_MUSIC_GLOBAL_FOCUS"))
            return TryReadMappedBool(ini, "General", "MusicGlobalFocus", true, out);
        if (Equals(name, "OPENSHIM_DISABLE_CONTROL_SMOOTHING") ||
            Equals(name, "BZR_DISABLE_CONTROL_SMOOTHING"))
        {
            return TryReadMappedBool(ini, "General", "DisableControlSmoothing", false, out);
        }

        // [Fixes]: confirmed Redux engine defects OpenShim corrects. These are
        // ON by default and stay on for normal play -- they are bug fixes, not
        // enhancements -- but each one is now individually switchable, because
        // they apply in single-player and multiplayer alike and several of them
        // touch the simulation. A player in a lobby with stock clients, or
        // anyone bisecting a suspected regression, needs to be able to turn an
        // individual fix off without editing the process environment.
        if (Equals(name, "OPENSHIM_DISABLE_APC_DEPLOY_FIX") ||
            Equals(name, "BZR_DISABLE_APC_DEPLOY_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "ApcAlliedTargetDeploy", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_ORDNANCE_ENTITY_LEAK_FIX") ||
            Equals(name, "BZR_DISABLE_ORDNANCE_ENTITY_LEAK_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "OrdnanceEntityLeak", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_SPLINTER_UNDEAD_FIX") ||
            Equals(name, "BZR_DISABLE_SPLINTER_UNDEAD_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "SplinterUndead", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_HOWITZER_DEPLOY_FIX") ||
            Equals(name, "BZR_DISABLE_HOWITZER_DEPLOY_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "HowitzerUndeployedRetaliation", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_TUG_CARGO_FIX") ||
            Equals(name, "BZR_DISABLE_TUG_CARGO_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "TugCargoPostLoad", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_CONSTRUCTOR_RECYCLE_FIX") ||
            Equals(name, "BZR_DISABLE_CONSTRUCTOR_RECYCLE_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "ConstructorRecycleStaleTarget", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_CONSTRUCTOR_BUILD_ORDER_FIX") ||
            Equals(name, "BZR_DISABLE_CONSTRUCTOR_BUILD_ORDER_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "ConstructorBuildOrderFix", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_CONSTRUCTOR_REMOTE_BUILD_FIX") ||
            Equals(name, "BZR_DISABLE_CONSTRUCTOR_REMOTE_BUILD_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "ConstructorRemoteBuild", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_SNIPER_EJECT_AIM_FIX") ||
            Equals(name, "BZR_DISABLE_SNIPER_EJECT_AIM_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "SniperEjectAimFix", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_MAGNET_ZERO_RANGE_FIX") ||
            Equals(name, "BZR_DISABLE_MAGNET_ZERO_RANGE_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "MagnetZeroRangeGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_BRIEFING_PAGE_STRIDE_FIX") ||
            Equals(name, "BZR_DISABLE_BRIEFING_PAGE_STRIDE_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "BriefingPageStride", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_BRIEFING_PAGES") ||
            Equals(name, "BZR_DISABLE_BRIEFING_PAGES"))
        {
            return TryReadMappedBool(ini, "Features", "BriefingPages", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_DATABASE") ||
            Equals(name, "BZR_DISABLE_DATABASE"))
        {
            return TryReadMappedBool(ini, "Features", "Database", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_DG_PIECE_REUSE") ||
            Equals(name, "BZR_DISABLE_DG_PIECE_REUSE"))
        {
            return TryReadMappedBool(ini, "Fixes", "DynamicGeometryPieceReuse", true, out);
        }
        if (Equals(name, "OPENSHIM_DG_MATERIAL_CACHE") ||
            Equals(name, "BZR_DG_MATERIAL_CACHE"))
        {
            return TryReadMappedBool(ini, "Experimental", "DynamicGeometryMaterialCache", false, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_DG_FAST_SORT") ||
            Equals(name, "BZR_DISABLE_DG_FAST_SORT"))
        {
            return TryReadMappedBool(ini, "Fixes", "DynamicGeometryFastSort", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_RESTORE_CRAFT_BOUNDS") ||
            Equals(name, "BZR_DISABLE_RESTORE_CRAFT_BOUNDS"))
        {
            return TryReadMappedBool(ini, "Fixes", "RestoreCraftBounds", true, out);
        }
        if (Equals(name, "OPENSHIM_ENABLE_FOG_DISTANCE_CULL") ||
            Equals(name, "BZR_ENABLE_FOG_DISTANCE_CULL"))
        {
            return TryReadMappedBool(ini, "Fixes", "FogDistanceCull", false, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_UNFOCUSED_MOUSE_RELEASE") ||
            Equals(name, "BZR_DISABLE_UNFOCUSED_MOUSE_RELEASE"))
        {
            return TryReadMappedBool(ini, "Fixes", "UnfocusedMouseRelease", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_SCAVENGER_NETPROCESS_GUARD") ||
            Equals(name, "BZR_DISABLE_SCAVENGER_NETPROCESS_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "ScavengerNetProcessGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_LUA_FORMATION_FIX") ||
            Equals(name, "BZR_DISABLE_LUA_FORMATION_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "LuaFormationBinding", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_GETINDEPENDENCE_GUARD") ||
            Equals(name, "BZR_DISABLE_GETINDEPENDENCE_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "LuaGetIndependenceGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_OBJECTIVE_CAP_GUARD") ||
            Equals(name, "BZR_DISABLE_OBJECTIVE_CAP_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "ObjectiveCapGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_HANDLE_SEQUENCE_CHECK") ||
            Equals(name, "BZR_DISABLE_HANDLE_SEQUENCE_CHECK"))
        {
            return TryReadMappedBool(ini, "Fixes", "HandleSequenceCheck", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_ANCHOR_DRAG_GUARD") ||
            Equals(name, "BZR_DISABLE_ANCHOR_DRAG_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "AnchorDragGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_TERRAIN_ZONE_TABLE_GUARD") ||
            Equals(name, "BZR_DISABLE_TERRAIN_ZONE_TABLE_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "TerrainZoneTableGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_TERRAIN_HEIGHT_SAMPLE_GUARD") ||
            Equals(name, "BZR_DISABLE_TERRAIN_HEIGHT_SAMPLE_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "TerrainHeightSampleGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_NAN_TRANSFORM_GUARD") ||
            Equals(name, "BZR_DISABLE_NAN_TRANSFORM_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "NaNTransformGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_RENDER_SYNC_GUARD") ||
            Equals(name, "BZR_DISABLE_RENDER_SYNC_GUARD"))
        {
            return TryReadMappedBool(ini, "Fixes", "RenderSyncVtableGuard", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_GIVE_WEAPON_NIL_CLEARS_SELECTED") ||
            Equals(name, "BZR_DISABLE_GIVE_WEAPON_NIL_CLEARS_SELECTED"))
        {
            return TryReadMappedBool(ini, "Fixes", "GiveWeaponNilClearsSelected", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_BUILD_MENU_TEAM_COLOR_CLAMP") ||
            Equals(name, "BZR_DISABLE_BUILD_MENU_TEAM_COLOR_CLAMP"))
        {
            return TryReadMappedBool(ini, "Fixes", "BuildMenuTeamColorClamp", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_SNIPER_KILL_CREDIT") ||
            Equals(name, "BZR_DISABLE_SNIPER_KILL_CREDIT"))
        {
            return TryReadMappedBool(ini, "Fixes", "SniperKillCredit", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_LUA_SEND_LENGTH_FIX") ||
            Equals(name, "BZR_DISABLE_LUA_SEND_LENGTH_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "LuaSendLengthUnsigned", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_OBJECTIVE_OBJECTS_FIX") ||
            Equals(name, "BZR_DISABLE_OBJECTIVE_OBJECTS_FIX"))
        {
            return TryReadMappedBool(ini, "Fixes", "ObjectiveObjectsIterator", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_MP_MISSION_END_SYNC") ||
            Equals(name, "BZR_DISABLE_MP_MISSION_END_SYNC"))
        {
            return TryReadMappedBool(ini, "Fixes", "MissionEndSync", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_MP_HOST_LEAVE") ||
            Equals(name, "BZR_DISABLE_MP_HOST_LEAVE"))
        {
            return TryReadMappedBool(ini, "Fixes", "HostLeave", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_MP_SPLINTER_SYNC") ||
            Equals(name, "BZR_DISABLE_MP_SPLINTER_SYNC"))
        {
            return TryReadMappedBool(ini, "Fixes", "SplinterSync", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_MP_DAYWRECKER_ARMORY_COLLISION") ||
            Equals(name, "BZR_DISABLE_MP_DAYWRECKER_ARMORY_COLLISION"))
        {
            return TryReadMappedBool(ini, "Fixes", "DaywreckerArmoryCollision", true, out);
        }
        if (Equals(name, "OPENSHIM_DISABLE_SPLINTER_PAYLOAD_LOCAL") ||
            Equals(name, "BZR