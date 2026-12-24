// The OPENSHIM_* / BZR_* environment redirect (src/patches/openshim_env_mapping.cpp):
// which openshim.ini key a legacy name reads, how the value is normalised, and
// the order the INI and the process environment are consulted in. Fake INI and
// environment readers stand in for GetPrivateProfileStringA and the process
// environment, so no plugin directory is involved.

#include "openshim_env_mapping.h"
#include "shell_casing_config.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include "test_check.h"

using OpenShimTest::Check;

namespace
{
    using namespace BZROpenShim::EnvConfig;

    struct FakeIni
    {
        std::map<std::tuple<IniFile, std::string, std::string>, std::string> values;
        mutable std::vector<std::string> reads;

        void Set(const char* section, const char* key, const char* value, IniFile file = IniFile::Main)
        {
            values[std::make_tuple(file, std::string(section), std::string(key))] = value;
        }

        // GetPrivateProfileStringA as TryReadIniValue wraps it: a missing key
        // and an empty value both read as absent.
        IniReader Reader() const
        {
            return [this](IniFile file, const char* section, const char* key, std::string& out)
            {
                reads.push_back(std::string(IniFileName(file)) + ":" + section + "/" + key);
                const auto it = values.find(std::make_tuple(file, std::string(section), std::string(key)));
                if (it == values.end() || it->second.empty())
                    return false;
                out = it->second;
                return true;
            };
        }
    };

    struct FakeEnv
    {
        std::map<std::string, std::string> values;
        mutable int calls = 0;

        // GetEnvironmentVariableA with a buffer: 0 when unset or empty,
        // otherwise the copy contract.
        EnvironmentReader Reader() const
        {
            return [this](const char* name, char* buffer, uint32_t size) -> uint32_t
            {
                ++calls;
                const auto it = values.find(name ? name : "");
                if (it == values.end() || it->second.empty())
                    return 0;
                return CopyEnvironmentValue(it->second, buffer, size);
            };
        }
    };

    // The INI answer for `name`, or "<none>".
    std::string Mapped(const FakeIni& ini, const char* name)
    {
        std::string out;
        if (!TryReadFromIni(name, ini.Reader(), out))
            return "<none>";
        return out;
    }

    // The whole lookup through a 256-byte buffer, or "<unset>".
    std::string Lookup(const char* name, const FakeIni* ini, const FakeEnv& env)
    {
        char buffer[256] = {};
        const IniReader reader = ini ? ini->Reader() : IniReader();
        const uint32_t length = GetEnvironmentValue(name, buffer, sizeof(buffer), ini ? &reader : nullptr, env.Reader());
        if (length == 0)
            return "<unset>";
        if (length >= sizeof(buffer))
            return "<too long>";
        return std::string(buffer, length);
    }

    void TestBooleanKeysNormalise()
    {
        FakeIni ini;
        for (const char* word : {"1", "true", "On", " yes ", "ENABLED"})
        {
            ini.Set("Diagnostics", "TraceHookHits", word);
            Check(Mapped(ini, "OPENSHIM_TRACE_HITS") == "1", std::string("true word '") + word + "' maps to 1");
        }
        for (const char* word : {"0", "false", "off", "No", "disabled"})
        {
            ini.Set("Diagnostics", "TraceHookHits", word);
            Check(Mapped(ini, "OPENSHIM_TRACE_HITS") == "0", std::string("false word '") + word + "' maps to 0");
        }
    }

    // The faction flame env names must not read [Display] JetFlames: the INI
    // answer is the merged FactionVfx setting, so a legacy JetFlames = 0 (old
    // shipped INI) must not invert into DISABLE=1, and JetFlames = 1 must not
    // force ENABLE=1 when FactionVfx is off.
    void TestFactionFlameNamesIgnoreLegacyIniKey()
    {
        FakeIni ini;
        ini.Set("Display", "JetFlames", "0");
        ini.Set("Display", "FactionVfx", "1");
        for (const char* name : {"OPENSHIM_DISABLE_FACTION_JET_FLAMES", "BZR_DISABLE_FACTION_JET_FLAMES",
                                 "OPENSHIM_FACTION_JET_FLAMES", "BZR_FACTION_JET_FLAMES"})
            Check(Mapped(ini, name) == "<none>", std::string(name) + " ignores JetFlames=0 with FactionVfx=1");
        ini.Set("Display", "JetFlames", "1");
        ini.Set("Display", "FactionVfx", "0");
        for (const char* name : {"OPENSHIM_DISABLE_FACTION_JET_FLAMES", "OPENSHIM_FACTION_JET_FLAMES"})
            Check(Mapped(ini, name) == "<none>", std::string(name) + " ignores JetFlames=1 with FactionVfx=0");
        FakeEnv env;
        env.values["OPENSHIM_FACTION_JET_FLAMES"] = "1";
        Check(Lookup("OPENSHIM_FACTION_JET_FLAMES", &ini, env) == "1", "a real env var still counts");
    }

    void TestDisableNamesInvertPositiveKeys()
    {
        FakeIni ini;
        ini.Set("Fixes", "ApcAlliedTargetDeploy", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_APC_DEPLOY_FIX") == "1", "fix turned off in the INI reads as DISABLE=1");
        Check(Mapped(ini, "BZR_DISABLE_APC_DEPLOY_FIX") == "1", "the BZR_ alias reads the same key");
        ini.Set("Fixes", "ApcAlliedTargetDeploy", "on");
        Check(Mapped(ini, "OPENSHIM_DISABLE_APC_DEPLOY_FIX") == "0", "fix left on reads as DISABLE=0");
        ini.Set("Fixes", "OrdnanceEntityLeak", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_ORDNANCE_ENTITY_LEAK_FIX") == "1", "ordnance leak fix off reads as DISABLE=1");
        Check(Mapped(ini, "BZR_DISABLE_ORDNANCE_ENTITY_LEAK_FIX") == "1", "ordnance leak BZR_ alias reads the same key");
        ini.Set("Fixes", "OrdnanceEntityLeak", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_ORDNANCE_ENTITY_LEAK_FIX") == "0", "ordnance leak fix on reads as DISABLE=0");
        ini.Set("Fixes", "ConstructorBuildOrderFix", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONSTRUCTOR_BUILD_ORDER_FIX") == "1", "build-order fix off reads as DISABLE=1");
        Check(Mapped(ini, "BZR_DISABLE_CONSTRUCTOR_BUILD_ORDER_FIX") == "1", "build-order BZR_ alias reads the same key");
        ini.Set("Fixes", "ConstructorBuildOrderFix", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONSTRUCTOR_BUILD_ORDER_FIX") == "0", "build-order fix on reads as DISABLE=0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_PERCEIVED_TEAM_TARGETING") == "<none>", "unset PerceivedTeamTargeting keeps the code default");
        ini.Set("Fixes", "PerceivedTeamTargeting", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_PERCEIVED_TEAM_TARGETING") == "1", "PerceivedTeamTargeting off reads as DISABLE=1");
        Check(Mapped(ini, "BZR_DISABLE_PERCEIVED_TEAM_TARGETING") == "1", "PerceivedTeamTargeting BZR_ alias reads the same key");
        ini.Set("Fixes", "PerceivedTeamTargeting", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_PERCEIVED_TEAM_TARGETING") == "0", "PerceivedTeamTargeting on reads as DISABLE=0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_ASCII_SAVE_PRECISION") == "<none>", "unset AsciiSavePrecision keeps the code default");
        ini.Set("Fixes", "AsciiSavePrecision", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_ASCII_SAVE_PRECISION") == "1", "ASCII save precision off reads as DISABLE=1");
        Check(Mapped(ini, "BZR_DISABLE_ASCII_SAVE_PRECISION") == "1", "ASCII save precision BZR_ alias reads the same key");
        ini.Set("Fixes", "AsciiSavePrecision", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_ASCII_SAVE_PRECISION") == "0", "ASCII save precision on reads as DISABLE=0");
        ini.Set("Features", "Database", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_DATABASE") == "1", "Database off reads as DISABLE=1");
        Check(Mapped(ini, "BZR_DISABLE_DATABASE") == "1", "Database BZR_ alias reads the same key");
        ini.Set("Features", "Database", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_DATABASE") == "0", "Database on reads as DISABLE=0");

        // ENABLE_ and DISABLE_ spellings of one key always disagree.
        ini.Set("Network", "LobbyBanButton", "yes");
        Check(Mapped(ini, "OPENSHIM_ENABLE_LOBBY_BAN_BUTTON") == "1", "ENABLE_ name reads the key as written");
        Check(Mapped(ini, "OPENSHIM_DISABLE_LOBBY_BAN_BUTTON") == "0", "DISABLE_ name reads it inverted");

        ini.Set("Network", "LobbyTeamButtons", "yes");
        Check(Mapped(ini, "OPENSHIM_ENABLE_LOBBY_TEAM_BUTTONS") == "1", "team buttons ENABLE_ reads as written");
        Check(Mapped(ini, "BZR_DISABLE_LOBBY_TEAM_BUTTONS") == "0", "team buttons DISABLE_ reads inverted");
        ini.Set("Network", "MpMatchModifiers", "yes");
        Check(Mapped(ini, "OPENSHIM_ENABLE_MP_MATCH_MODIFIERS") == "1", "match modifiers ENABLE_ reads as written");
        Check(Mapped(ini, "BZR_ENABLE_MP_MATCH_MODIFIERS") == "1", "match modifiers BZR_ alias reads as written");
        Check(Mapped(ini, "OPENSHIM_DISABLE_MP_MATCH_MODIFIERS") == "<none>", "match modifiers kill switch is not mapped");
        ini.Set("Network", "LobbyShowTeams", "yes");
        Check(Mapped(ini, "OPENSHIM_ENABLE_LOBBY_SHOW_TEAMS") == "1", "show teams ENABLE_ reads as written");
        Check(Mapped(ini, "BZR_DISABLE_LOBBY_SHOW_TEAMS") == "0", "show teams DISABLE_ reads inverted");

        // A missing ChunkMeshes key means off, not "unmapped" (which read as on).
        Check(Mapped(ini, "OPENSHIM_DISABLE_CHUNK_MESH_PROXY") == "1", "missing ChunkMeshes key disables chunk meshes");

        // Three legacy chunk switches share the one ChunkMeshes key.
        ini.Set("General", "ChunkMeshes", "false");
        for (const char* name : {"OPENSHIM_DISABLE_CHUNK_EXPERIMENTS", "BZR_DISABLE_CHUNK_MESH_PROXY",
                                 "OPENSHIM_DISABLE_GENERIC_CHUNK_BATCH"})
        {
            Check(Mapped(ini, name) == "1", std::string(name) + " follows [General] ChunkMeshes");
        }

        // SkinnedGibs is its own key, not ChunkMeshes: chunks off keeps gibs.
        Check(Mapped(ini, "OPENSHIM_DISABLE_SKINNED_GIBS") == "<none>", "unset SkinnedGibs keeps the code default");
        ini.Set("General", "SkinnedGibs", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_SKINNED_GIBS") == "1", "SkinnedGibs = 0 reads as DISABLE=1");
        ini.Set("General", "SkinnedGibs", "on");
        Check(Mapped(ini, "BZR_DISABLE_SKINNED_GIBS") == "0", "SkinnedGibs = on reads as DISABLE=0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_FRACTURE") == "<none>", "unset FractureOnePiece keeps the code default");
        ini.Set("General", "FractureOnePiece", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_FRACTURE") == "1", "FractureOnePiece = 0 reads as DISABLE=1");
        ini.Set("General", "FractureOnePiece", "on");
        Check(Mapped(ini, "OPENSHIM_DISABLE_FRACTURE") == "0", "FractureOnePiece = on reads as DISABLE=0");
        Check(Mapped(ini, "OPENSHIM_FRACTURE_PER_PART") == "<none>", "unset FracturePerPart keeps the code default (off)");
        ini.Set("General", "FracturePerPart", "1");
        Check(Mapped(ini, "OPENSHIM_FRACTURE_PER_PART") == "1", "FracturePerPart = 1 reads as 1 (not inverted)");
        ini.Set("General", "FracturePerPart", "off");
        Check(Mapped(ini, "OPENSHIM_FRACTURE_PER_PART") == "0", "FracturePerPart = off reads as 0");
        ini.Set("General", "SkinnedGibsMax", "96");
        Check(Mapped(ini, "OPENSHIM_SKINNED_GIBS_MAX") == "96", "numeric gib tuning passes through raw");
        Check(Mapped(ini, "OPENSHIM_SKINNED_GIBS_DRAW_DISTANCE") == "<none>", "unset gib draw distance keeps the code default");
        ini.Set("General", "SkinnedGibsDrawDistance", "0");
        Check(Mapped(ini, "OPENSHIM_SKINNED_GIBS_DRAW_DISTANCE") == "0", "gib draw distance passes through raw");

        // ShellCasings: its own inverted switch, raw numeric and list keys.
        Check(Mapped(ini, "OPENSHIM_DISABLE_SHELL_CASINGS") == "<none>", "unset ShellCasings keeps the code default");
        ini.Set("General", "ShellCasings", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_SHELL_CASINGS") == "1", "ShellCasings = 0 reads as DISABLE=1");
        ini.Set("General", "ShellCasings", "on");
        Check(Mapped(ini, "BZR_DISABLE_SHELL_CASINGS") == "0", "ShellCasings = on reads as DISABLE=0");
        // ShadowFarDistance: raw text, parsed by the shadow policy.
        Check(Mapped(ini, "OPENSHIM_SHADOW_FAR_DISTANCE") == "<none>", "unset ShadowFarDistance keeps the code default");
        ini.Set("Graphics", "ShadowFarDistance", "stock");
        Check(Mapped(ini, "OPENSHIM_SHADOW_FAR_DISTANCE") == "stock", "ShadowFarDistance passes through raw");
        ini.Set("General", "ShellCasingsMax", "64");
        Check(Mapped(ini, "OPENSHIM_SHELL_CASINGS_MAX") == "64", "casing pool size passes through raw");
        Check(Mapped(ini, "OPENSHIM_SHELL_CASINGS_DRAW_DISTANCE") == "<none>", "unset casing draw distance keeps the code default");
        ini.Set("General", "ShellCasingsDrawDistance", "120");
        Check(Mapped(ini, "OPENSHIM_SHELL_CASINGS_DRAW_DISTANCE") == "120", "casing draw distance passes through raw");
        ini.Set("General", "ShellCasingsClasses", "cannon,-gquake");
        Check(Mapped(ini, "OPENSHIM_SHELL_CASINGS_CLASSES") == "cannon,-gquake", "casing class list passes through raw");
        ini.Set("Diagnostics", "TraceShellCasings", "1");
        Check(Mapped(ini, "OPENSHIM_TRACE_SHELL_CASINGS") == "1", "TraceShellCasings maps from [Diagnostics]");
        Check(Mapped(ini, "OPENSHIM_PROFILE_SKINNED_GIBS") == "<none>",
              "unset ProfileSkinnedGibs keeps the profiler disabled");
        ini.Set("Diagnostics", "ProfileSkinnedGibs", "1");
        Check(Mapped(ini, "OPENSHIM_PROFILE_SKINNED_GIBS") == "1",
              "ProfileSkinnedGibs maps from [Diagnostics]");

        ini.Set("General", "ChunkCacheMaxMB", "128");
        Check(Mapped(ini, "OPENSHIM_CHUNK_CACHE_MAX_MB") == "128", "chunk cache size cap passes through raw");
        ini.Set("General", "ChunkCacheMaxAgeDays", "7");
        Check(Mapped(ini, "OPENSHIM_CHUNK_CACHE_MAX_AGE_DAYS") == "7", "chunk cache age limit passes through raw");

        // FastMenuTransitions: inverted switch.
        Check(Mapped(ini, "OPENSHIM_DISABLE_FAST_MENU_TRANSITIONS") == "<none>", "unset FastMenuTransitions keeps the code default");
        ini.Set("General", "FastMenuTransitions", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_FAST_MENU_TRANSITIONS") == "1", "FastMenuTransitions = 0 reads as DISABLE=1");
        ini.Set("General", "FastMenuTransitions", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_FAST_MENU_TRANSITIONS") == "0", "FastMenuTransitions = 1 reads as DISABLE=0");

        // FogDistanceCull: opt-in, read as written, both aliases.
        Check(Mapped(ini, "OPENSHIM_ENABLE_FOG_DISTANCE_CULL") == "<none>", "unset FogDistanceCull keeps the code default");
        ini.Set("Fixes", "FogDistanceCull", "1");
        Check(Mapped(ini, "OPENSHIM_ENABLE_FOG_DISTANCE_CULL") == "1", "FogDistanceCull = 1 reads as ENABLE=1");
        Check(Mapped(ini, "BZR_ENABLE_FOG_DISTANCE_CULL") == "1", "BZR_ alias reads the same key");
        ini.Set("Fixes", "FogDistanceCull", "0");
        Check(Mapped(ini, "OPENSHIM_ENABLE_FOG_DISTANCE_CULL") == "0", "FogDistanceCull = 0 reads as ENABLE=0");

        // MapListLetterJump: inverted switch.
        Check(Mapped(ini, "OPENSHIM_DISABLE_MAP_LIST_LETTER_JUMP") == "<none>", "unset MapListLetterJump keeps the code default");
        ini.Set("General", "MapListLetterJump", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_MAP_LIST_LETTER_JUMP") == "1", "MapListLetterJump = 0 reads as DISABLE=1");
        ini.Set("General", "MapListLetterJump", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_MAP_LIST_LETTER_JUMP") == "0", "MapListLetterJump = 1 reads as DISABLE=0");

        // MissionListWheelScroll: inverted switch.
        Check(Mapped(ini, "OPENSHIM_DISABLE_MISSION_LIST_WHEEL_SCROLL") == "<none>",
              "unset MissionListWheelScroll keeps the code default");
        ini.Set("General", "MissionListWheelScroll", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_MISSION_LIST_WHEEL_SCROLL") == "1",
              "MissionListWheelScroll = 0 reads as DISABLE=1");
        ini.Set("General", "MissionListWheelScroll", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_MISSION_LIST_WHEEL_SCROLL") == "0",
              "MissionListWheelScroll = 1 reads as DISABLE=0");

        // ControllerUi: opt-in switch with direct and inverted env names.
        Check(Mapped(ini, "OPENSHIM_CONTROLLER_UI") == "<none>",
              "unset ControllerUi keeps the code default");
        ini.Set("General", "ControllerUi", "1");
        Check(Mapped(ini, "OPENSHIM_CONTROLLER_UI") == "1",
              "ControllerUi = 1 reads as OPENSHIM_CONTROLLER_UI=1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONTROLLER_UI") == "0",
              "ControllerUi = 1 reads as DISABLE=0");
        ini.Set("General", "ControllerUi", "0");
        Check(Mapped(ini, "OPENSHIM_CONTROLLER_UI") == "0",
              "ControllerUi = 0 reads as OPENSHIM_CONTROLLER_UI=0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONTROLLER_UI") == "1",
              "ControllerUi = 0 reads as DISABLE=1");

        // ControllerMission: same opt-in pattern as ControllerUi.
        Check(Mapped(ini, "OPENSHIM_CONTROLLER_MISSION") == "<none>",
              "unset ControllerMission keeps the code default");
        ini.Set("General", "ControllerMission", "1");
        Check(Mapped(ini, "OPENSHIM_CONTROLLER_MISSION") == "1",
              "ControllerMission = 1 reads as OPENSHIM_CONTROLLER_MISSION=1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONTROLLER_MISSION") == "0",
              "ControllerMission = 1 reads as DISABLE=0");
        ini.Set("General", "ControllerMission", "0");
        Check(Mapped(ini, "OPENSHIM_CONTROLLER_MISSION") == "0",
              "ControllerMission = 0 reads as OPENSHIM_CONTROLLER_MISSION=0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONTROLLER_MISSION") == "1",
              "ControllerMission = 0 reads as DISABLE=1");

        // PathBlockFaces: inverted switch, trace from [Diagnostics].
        Check(Mapped(ini, "OPENSHIM_DISABLE_PATH_BLOCK_FACES") == "<none>", "unset PathBlockFaces keeps the code default");
        ini.Set("General", "PathBlockFaces", "0");
        Check(Mapped(ini, "OPENSHIM_DISABLE_PATH_BLOCK_FACES") == "1", "PathBlockFaces = 0 reads as DISABLE=1");
        ini.Set("General", "PathBlockFaces", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_PATH_BLOCK_FACES") == "0", "PathBlockFaces = 1 reads as DISABLE=0");
        ini.Set("Diagnostics", "TracePathBlock", "1");
        Check(Mapped(ini, "OPENSHIM_TRACE_PATH_BLOCK") == "1", "TracePathBlock maps from [Diagnostics]");

        // DisableControlSmoothing is the one General DISABLE_ key that is
        // itself negative, so it is read as written.
        ini.Set("General", "DisableControlSmoothing", "1");
        Check(Mapped(ini, "OPENSHIM_DISABLE_CONTROL_SMOOTHING") == "1", "negative key is not inverted again");
    }

    void TestAnyNationToggleIsPositive()
    {
        FakeIni ini;
        Check(Mapped(ini, "OPENSHIM_ANY_NATION_TOGGLE") == "<none>", "unset AnyNationToggle keeps the code default");
        ini.Set("Fixes", "AnyNationToggle", "1");
        Check(Mapped(ini, "OPENSHIM_ANY_NATION_TOGGLE") == "1", "AnyNationToggle = 1 turns the toggle on");
        ini.Set("Fixes", "AnyNationToggle", "0");
        Check(Mapped(ini, "OPENSHIM_ANY_NATION_TOGGLE") == "0", "AnyNationToggle = 0 turns it off");
    }

    void TestRunInBackgroundMapping()
    {
        FakeIni ini;
        Check(Mapped(ini, "OPENSHIM_RUN_IN_BACKGROUND") == "<none>", "absent key leaves the toggle unset");
        ini.Set("Testing", "RunInBackground", "1");
        Check(Mapped(ini, "OPENSHIM_RUN_IN_BACKGROUND") == "1", "[Testing] RunInBackground maps to the env name");
        ini.Set("Testing", "RunInBackground", "0");
        Check(Mapped(ini, "OPENSHIM_RUN_IN_BACKGROUND") == "0", "[Testing] RunInBackground=0 maps to 0");
    }

    void TestNamesMatchWithoutCase()
    {
        FakeIni ini;
        ini.Set("Diagnostics", "TraceSunFlash", "1");
        Check(Mapped(ini, "openshim_trace_sun_flash") == "1", "lower-case name still maps");
        Check(Mapped(ini, "OpenShim_Trace_Sun_Flash") == "1", "mixed-case name still maps");
        Check(Mapped(ini, "OPENSHIM_TRACE_SUN_FLASHX") == "<none>", "a longer name is not a prefix match");
        Check(Mapped(ini, "OPENSHIM_TRACE_SUN_FLAS") == "<none>", "a shorter name is not a prefix match");
    }

    void TestAbsentAndUnparseableKeys()
    {
        FakeIni ini;
        Check(Mapped(ini, "OPENSHIM_TRACE_HITS") == "<none>", "absent key gives no INI answer");

        ini.Set("Diagnostics", "TraceHookHits", "");
        Check(Mapped(ini, "OPENSHIM_TRACE_HITS") == "<none>", "empty value is treated as absent");

        ini.Set("Diagnostics", "TraceHookHits", "maybe");
        Check(Mapped(ini, "OPENSHIM_TRACE_HITS") == "<none>", "unrecognised bool word gives no INI answer");

        // An unparseable friendly key falls through to the verbatim
        // [Environment] entry for the same name.
        ini.Set("Environment", "OPENSHIM_TRACE_HITS", "raw");
        Check(Mapped(ini, "OPENSHIM_TRACE_HITS") == "raw", "unparseable friendly key falls back to [Environment]");
    }

    void TestFriendlyKeyBeatsEnvironmentSection()
    {
        FakeIni ini;
        ini.Set("Diagnostics", "TraceBznLoad", "0");
        ini.Set("Environment", "OPENSHIM_TRACE_BZN_LOAD", "1");
        Check(Mapped(ini, "OPENSHIM_TRACE_BZN_LOAD") == "0", "the documented key wins over [Environment]");

        FakeIni music;
        music.Set("Diagnostics", "TraceMusicRefill", "1");
        Check(Mapped(music, "OPENSHIM_TRACE_MUSIC_REFILL") == "1", "TraceMusicRefill maps to its trace switch");
    }

    void TestEnvironmentSectionPassesAnyName()
    {
        FakeIni ini;
        ini.Set("Environment", "OPENSHIM_SOMETHING_NEW", "  verbatim value ");
        Check(Mapped(ini, "OPENSHIM_SOMETHING_NEW") == "  verbatim value ", "[Environment] value is passed verbatim");
        Check(Mapped(ini, "OPENSHIM_SOMETHING_ELSE") == "<none>", "an unlisted name with no entry has no answer");
        Check(ini.reads.back() == "openshim.ini:Environment/OPENSHIM_SOMETHING_ELSE",
              "an unknown name goes straight to [Environment]");
    }

    void TestStringKeysAreVerbatim()
    {
        FakeIni ini;
        ini.Set("General", "SoundChannels", "64");
        Check(Mapped(ini, "OPENSHIM_MAX_SOUND_CHANNELS") == "64", "numeric setting is not bool-normalised");
        Check(Mapped(ini, "BZR_MAX_SOUND_CHANNELS") == "64", "numeric setting alias");

        ini.Set("SinglePlayer", "TurretAimPitchMultiplier", "1.5");
        Check(Mapped(ini, "OPENSHIM_TURRET_PITCH_MULTIPLIER") == "1.5", "float setting passes verbatim");

        ini.Set("Network", "StockFactionSet", "nsdf,cca");
        Check(Mapped(ini, "OPENSHIM_STOCK_FACTION_SET") == "nsdf,cca", "list setting passes verbatim");
    }

    void TestGovernorTuningWords()
    {
        FakeIni ini;
        const struct { const char* word; const char* expected; } cases[] = {
            {"openshim", "1"}, {"  Tuned ", "1"}, {"STOCK", "0"}, {"default", "0"},
            {"on", "1"}, {"0", "0"}, {"bogus", "<none>"},
        };
        for (const auto& c : cases)
        {
            ini.Set("Network", "GovernorTuning", c.word);
            Check(Mapped(ini, "OPENSHIM_GOVERNOR_TUNING") == c.expected,
                  std::string("GovernorTuning '") + c.word + "' -> " + c.expected);
            Check(Mapped(ini, "BZ_GOVERNOR_TUNING") == c.expected,
                  std::string("BZ_GOVERNOR_TUNING '") + c.word + "' -> " + c.expected);
        }
    }

    void TestProducerMenusDefaultOnFromTheirOwnFile()
    {
        FakeIni ini;
        Check(Mapped(ini, "OPENSHIM_ENABLE_PRODUCER_BUILD_MENU") == "1", "producer menus are on with no key");
        Check(!ini.reads.empty() &&
                  ini.reads.back() == "openshim_producer_build_menus.ini:ProducerBuildMenus/Enabled",
              "producer menus read their own INI");

        // The main INI does not reach it.
        ini.Set("ProducerBuildMenus", "Enabled", "0", IniFile::Main);
        Check(Mapped(ini, "BZR_ENABLE_PRODUCER_BUILD_MENU") == "1", "a main-INI key is not the producer switch");

        ini.Set("ProducerBuildMenus", "Enabled", "off", IniFile::ProducerBuildMenus);
        Check(Mapped(ini, "OPENSHIM_ENABLE_PRODUCER_BUILD_MENU_EXPERIMENT") == "0", "producer INI turns menus off");

        ini.Set("ProducerBuildMenus", "Enabled", "garbage", IniFile::ProducerBuildMenus);
        Check(Mapped(ini, "OPENSHIM_ENABLE_PRODUCER_BUILD_MENU") == "1", "unrecognised word keeps menus on");
    }

    void TestIniBeatsLaunchEnvironment()
    {
        FakeIni ini;
        FakeEnv env;
        env.values["OPENSHIM_TRACE_HITS"] = "0";
        ini.Set("Diagnostics", "TraceHookHits", "on");
        Check(Lookup("OPENSHIM_TRACE_HITS", &ini, env) == "1", "INI value beats the launch environment");

        // Absent from the INI: the launch environment still answers.
        env.values["OPENSHIM_TERRAIN_HD"] = "1";
        Check(Lookup("OPENSHIM_TERRAIN_HD", &ini, env) == "1", "launch environment answers when the INI is silent");
        Check(Lookup("OPENSHIM_NOT_SET_ANYWHERE", &ini, env) == "<unset>", "unset everywhere reads as unset");

        // No plugin directory: straight to the environment, and the
        // producer-menu default does not apply.
        Check(Lookup("OPENSHIM_TRACE_HITS", nullptr, env) == "0", "no plugin directory reads the environment");
        Check(Lookup("OPENSHIM_ENABLE_PRODUCER_BUILD_MENU", nullptr, env) == "<unset>",
              "producer default needs the plugin directory");
        Check(Lookup("OPENSHIM_ENABLE_PRODUCER_BUILD_MENU", &ini, env) == "1",
              "producer default applies with the plugin directory");
    }

    void TestShellCasingsDefaultOff()
    {
        FakeIni ini;
        FakeEnv env;
        auto enabled = [&](const FakeIni* settings) {
            const IniReader reader = ini.Reader();
            return BZROpenShim::ShellCasings::EnabledByEnvironment(
                [&](const char* name, char* value, uint32_t size) {
                    return GetEnvironmentValue(name, value, size, settings ? &reader : nullptr, env.Reader());
                });
        };
        Check(!enabled(&ini), "missing ShellCasings key defaults off");
        Check(!enabled(nullptr), "missing INI and environment default casings off");
        ini.Set("General", "ShellCasings", "on");
        Check(enabled(&ini), "ShellCasings = on explicitly enables casings");
        ini.Set("General", "ShellCasings", "0");
        Check(!enabled(&ini), "ShellCasings = 0 disables casings");
        ini.Set("General", "ShellCasings", "garbage");
        Check(!enabled(&ini), "malformed ShellCasings key defaults off");
        for (const char* name : {"OPENSHIM_DISABLE_SHELL_CASINGS", "BZR_DISABLE_SHELL_CASINGS"})
        {
            env.values.clear();
            env.values[name] = "0";
            Check(enabled(nullptr), std::string(name) + " = 0 preserves legacy opt-in");
            env.values[name] = "garbage";
            Check(!enabled(nullptr), std::string(name) + " malformed stays off");
        }
        env.values["OPENSHIM_DISABLE_SHELL_CASINGS"] = "0";
        env.values["BZR_DISABLE_SHELL_CASINGS"] = "1";
        Check(!enabled(nullptr), "either disable alias vetoes explicit opt-in");
        ini.Set("General", "ShellCasings", "1");
        Check(enabled(&ini), "friendly INI key still takes precedence over launch environment");
    }

    void TestCaptureNamesLetTheEnvironmentWin()
    {
        FakeIni ini;
        FakeEnv env;
        ini.Set("Diagnostics", "RelayLogging", "0");
        Check(Lookup("OPENSHIM_RELAY_CAPTURE", &ini, env) == "0", "capture reads the INI when the environment is unset");

        env.values["OPENSHIM_RELAY_CAPTURE"] = "1";
        Check(Lookup("OPENSHIM_RELAY_CAPTURE", &ini, env) == "1", "a set capture variable beats the INI");

        env.values["OPENSHIM_RELAY_CAPTURE"] = "";
        Check(Lookup("OPENSHIM_RELAY_CAPTURE", &ini, env) == "0", "an empty capture variable does not");

        // An ordinary name set in both places still takes the INI.
        env.values["OPENSHIM_TRACE_SUN_FLASH"] = "1";
        ini.Set("Diagnostics", "TraceSunFlash", "0");
        Check(Lookup("OPENSHIM_TRACE_SUN_FLASH", &ini, env) == "0", "non-capture name is INI first");

        Check(IsCaptureOverrideName("bz_bzrnet_trace_queue"), "capture names match without case");

        // Crash dumps: the ini key ships on, the old env kill switch still wins.
        FakeIni dumpIni;
        FakeEnv dumpEnv;
        dumpIni.Set("Diagnostics", "CrashMinidumps", "1");
        Check(Lookup("OPENSHIM_DISABLE_CRASH_DUMP", &dumpIni, dumpEnv) == "0", "CrashMinidumps = 1 leaves dumps on");
        dumpIni.Set("Diagnostics", "CrashMinidumps", "0");
        Check(Lookup("OPENSHIM_DISABLE_CRASH_DUMP", &dumpIni, dumpEnv) == "1", "CrashMinidumps = 0 turns dumps off");
        dumpIni.Set("Diagnostics", "CrashMinidumps", "1");
        dumpEnv.values["OPENSHIM_DISABLE_CRASH_DUMP"] = "1";
        Check(Lookup("OPENSHIM_DISABLE_CRASH_DUMP", &dumpIni, dumpEnv) == "1", "the env kill switch beats CrashMinidumps = 1");
        dumpEnv.values["OPENSHIM_DISABLE_CRASH_DUMP"] = "";
        dumpEnv.values["BZR_DISABLE_CRASH_DUMP"] = "1";
        Check(Lookup("BZR_DISABLE_CRASH_DUMP", &dumpIni, dumpEnv) == "1", "the BZR_ alias wins too");

        // Stock log throttle: [Fixes] StockLogThrottle ships on; the old env
        // kill switch still wins, and an absent key leaves the throttle on.
        FakeIni logIni;
        FakeEnv logEnv;
        Check(Lookup("OPENSHIM_STOCK_LOG_UNTHROTTLED", &logIni, logEnv) == "<unset>", "absent StockLogThrottle leaves it on");
        logIni.Set("Fixes", "StockLogThrottle", "1");
        Check(Lookup("OPENSHIM_STOCK_LOG_UNTHROTTLED", &logIni, logEnv) == "0", "StockLogThrottle = 1 keeps it on");
        logIni.Set("Fixes", "StockLogThrottle", "0");
        Check(Lookup("OPENSHIM_STOCK_LOG_UNTHROTTLED", &logIni, logEnv) == "1", "StockLogThrottle = 0 turns it off");
        logIni.Set("Fixes", "StockLogThrottle", "1");
        logEnv.values["OPENSHIM_STOCK_LOG_UNTHROTTLED"] = "1";
        Check(Lookup("OPENSHIM_STOCK_LOG_UNTHROTTLED", &logIni, logEnv) == "1", "the env kill switch beats StockLogThrottle = 1");

        // Failed-mesh retry limit: [Fixes] FailedMeshRetryLimit ships on; the
        // env kill switch (either name) beats the ini.
        FakeIni meshIni;
        FakeEnv meshEnv;
        Check(Lookup("OPENSHIM_DISABLE_MESH_RETRY_LIMIT", &meshIni, meshEnv) == "<unset>", "absent FailedMeshRetryLimit leaves it on");
        meshIni.Set("Fixes", "FailedMeshRetryLimit", "1");
        Check(Lookup("OPENSHIM_DISABLE_MESH_RETRY_LIMIT", &meshIni, meshEnv) == "0", "FailedMeshRetryLimit = 1 keeps it on");
        meshIni.Set("Fixes", "FailedMeshRetryLimit", "0");
        Check(Lookup("OPENSHIM_DISABLE_MESH_RETRY_LIMIT", &meshIni, meshEnv) == "1", "FailedMeshRetryLimit = 0 turns it off");
        Check(Lookup("BZR_DISABLE_MESH_RETRY_LIMIT", &meshIni, meshEnv) == "1", "the BZR_ name reads the same key");
        meshIni.Set("Fixes", "FailedMeshRetryLimit", "1");
        meshEnv.values["OPENSHIM_DISABLE_MESH_RETRY_LIMIT"] = "1";
        Check(Lookup("OPENSHIM_DISABLE_MESH_RETRY_LIMIT", &meshIni, meshEnv) == "1", "the env kill switch beats FailedMeshRetryLimit = 1");
        Check(!IsCaptureOverrideName("OPENSHIM_TRACE_HITS"), "trace flags are not capture names");
        Check(!IsCaptureOverrideName(nullptr), "null is not a capture name");
    }

    void TestTerrainReliefUiAndHarnessPrecedence()
    {
        FakeIni ini;
        FakeEnv env;
        constexpr const char* name = "OPENSHIM_TERRAIN_MICRO_RELIEF_TEST";
        Check(Lookup(name, &ini, env) == "<unset>", "absent relief setting is not mapped (off)");
        ini.Set("Terrain", "TerrainMicroRelief", "On");
        Check(Lookup(name, &ini, env) == "1", "saved UI On enables relief without launch environment");
        env.values[name] = "0";
        Check(Lookup(name, &ini, env) == "0", "flat harness control overrides saved On");
        ini.Set("Terrain", "TerrainMicroRelief", "Off");
        env.values[name] = "1";
        Check(Lookup(name, &ini, env) == "1", "relief harness overrides shipped Off");
        env.values.clear();
        Check(Lookup(name, &ini, env) == "0", "saved UI Off disables relief after harness ends");
        ini.Set("Terrain", "TerrainMicroRelief", "invalid");
        Check(Lookup(name, &ini, env) == "<unset>", "invalid relief setting does not opt in");
    }

    void TestTerrainPaintLivePrecedence()
    {
        FakeIni ini;
        FakeEnv env;
        constexpr const char* name = "OPENSHIM_TERRAIN_PAINT_LIVE";
        Check(IsCaptureOverrideName(name), "live paint env is a capture override");
        Check(Lookup(name, &ini, env) == "<unset>", "absent live paint key is not mapped (off)");
        ini.Set("Terrain", "TerrainPaintLive", "1");
        Check(Lookup(name, &ini, env) == "1", "saved On enables live paint without launch environment");
        env.values[name] = "0";
        Check(Lookup(name, &ini, env) == "0", "env 0 overrides saved On");
        ini.Set("Terrain", "TerrainPaintLive", "0");
        env.values[name] = "1";
        Check(Lookup(name, &ini, env) == "1", "env 1 overrides saved Off");
        env.values.clear();
        Check(Lookup(name, &ini, env) == "0", "saved Off disables live paint");
        ini.Set("Terrain", "TerrainPaintLive", "invalid");
        Check(Lookup(name, &ini, env) == "<unset>", "invalid live paint value does not opt in");
    }

    void TestTerrainIceParallaxPrecedence()
    {
        FakeIni ini;
        FakeEnv env;
        constexpr const char* name = "OPENSHIM_TERRAIN_ICE_PARALLAX";
        Check(IsCaptureOverrideName(name), "ice parallax env is a capture override");
        Check(Lookup(name, &ini, env) == "<unset>", "absent ice parallax key is not mapped (reader defaults on)");
        ini.Set("Terrain", "TerrainIceParallax", "1");
        Check(Lookup(name, &ini, env) == "1", "saved On enables ice parallax");
        env.values[name] = "0";
        Check(Lookup(name, &ini, env) == "0", "env 0 overrides saved On");
        env.values.clear();
        ini.Set("Terrain", "TerrainIceParallax", "0");
        Check(Lookup(name, &ini, env) == "0", "saved Off disables ice parallax");
        ini.Set("Terrain", "TerrainIceParallax", "invalid");
        Check(Lookup(name, &ini, env) == "<unset>", "invalid ice value is not mapped (reader defaults on)");
    }

    void TestTerrainPaintShadingPrecedence()
    {
        for (const auto& [name, key] : {std::pair<const char*, const char*>{"OPENSHIM_TERRAIN_PAINT_SELF_SHADOW", "TerrainPaintSelfShadow"},
                                        std::pair<const char*, const char*>{"OPENSHIM_TERRAIN_PAINT_CAVITY", "TerrainPaintCavity"}})
        {
            FakeIni ini;
            FakeEnv env;
            Check(IsCaptureOverrideName(name), "paint shading env is a capture override");
            Check(Lookup(name, &ini, env) == "<unset>", "absent paint shading key is not mapped (off)");
            ini.Set("Terrain", key, "1");
            Check(Lookup(name, &ini, env) == "1", "saved On enables paint shading");
            env.values[name] = "0";
            Check(Lookup(name, &ini, env) == "0", "env 0 overrides saved On");
            env.values.clear();
            ini.Set("Terrain", key, "0");
            Check(Lookup(name, &ini, env) == "0", "saved Off disables paint shading");
            ini.Set("Terrain", key, "invalid");
            Check(Lookup(name, &ini, env) == "<unset>", "invalid paint shading value does not opt in");
        }
    }

    // The number passes through verbatim; the reader in terrain_native_hd.inl
    // parses and range-checks it.
    void TestTerrainAnisotropyPrecedence()
    {
        const char* name = "OPENSHIM_TERRAIN_ANISOTROPY";
        FakeIni ini;
        FakeEnv env;
        Check(IsCaptureOverrideName(name), "terrain anisotropy env is a capture override");
        Check(Lookup(name, &ini, env) == "<unset>", "absent terrain anisotropy key is not mapped");
        ini.Set("Terrain", "TerrainAnisotropy", "16");
        Check(Lookup(name, &ini, env) == "16", "saved terrain anisotropy passes through");
        env.values[name] = "0";
        Check(Lookup(name, &ini, env) == "0", "env overrides saved terrain anisotropy");
    }

    void TestEmptyNamesPassThrough()
    {
        FakeIni ini;
        FakeEnv env;
        ini.Set("Environment", "", "x");
        Check(Lookup("", &ini, env) == "<unset>", "empty name goes to the environment");
        Check(env.calls == 1, "empty name makes exactly one environment call");
        std::string out;
        Check(!TryReadFromIni(nullptr, ini.Reader(), out), "null name has no INI answer");
        Check(!TryReadFromIni("", ini.Reader(), out), "empty name has no INI answer");
    }

    void TestCopyContract()
    {
        char buffer[8];
        std::memset(buffer, 'x', sizeof(buffer));
        Check(CopyEnvironmentValue("abc", nullptr, 0) == 4, "size 0 reports the size with terminator");
        Check(CopyEnvironmentValue("abc", nullptr, 4) == 0, "no buffer with a size copies nothing");
        Check(CopyEnvironmentValue("abc", buffer, 3) == 4 && buffer[0] == '\0',
              "too small reports the size and clears the buffer");
        Check(CopyEnvironmentValue("abc", buffer, 4) == 3 && std::strcmp(buffer, "abc") == 0,
              "an exact fit copies and reports the length");
        Check(CopyEnvironmentValue("", buffer, 4) == 0 && buffer[0] == '\0', "empty value copies the terminator");

        // A mapped value comes back through the same contract.
        FakeIni ini;
        FakeEnv env;
        ini.Set("General", "SoundChannels", "128");
        const IniReader reader = ini.Reader();
        char small[3] = {'x', 'x', 'x'};
        Check(GetEnvironmentValue("OPENSHIM_MAX_SOUND_CHANNELS", small, sizeof(small), &reader, env.Reader()) == 4,
              "mapped value too big for the buffer reports its size");
        Check(env.calls == 0, "a mapped value never consults the environment");
    }
}

int main()
{
    TestBooleanKeysNormalise();
    TestFactionFlameNamesIgnoreLegacyIniKey();
    TestDisableNamesInvertPositiveKeys();
    TestAnyNationToggleIsPositive();
    TestRunInBackgroundMapping();
    TestNamesMatchWithoutCase();
    TestAbsentAndUnparseableKeys();
    TestFriendlyKeyBeatsEnvironmentSection();
    TestEnvironmentSectionPassesAnyName();
    TestStringKeysAreVerbatim();
    TestGovernorTuningWords();
    TestProducerMenusDefaultOnFromTheirOwnFile();
    TestIniBeatsLaunchEnvironment();
    TestShellCasingsDefaultOff();
    TestCaptureNamesLetTheEnvironmentWin();
    TestTerrainReliefUiAndHarnessPrecedence();
    TestTerrainPaintLivePrecedence();
    TestTerrainIceParallaxPrecedence();
    TestTerrainPaintShadingPrecedence();
    TestTerrainAnisotropyPrecedence();
    TestEmptyNamesPassThrough();
    TestCopyContract();

    if (OpenShimTest::FailureCount() == 0)
        std::printf("openshim_env_mapping_tests: %d checks passed\n", OpenShimTest::CheckCount());
    return OpenShimTest::ExitCode();
}
