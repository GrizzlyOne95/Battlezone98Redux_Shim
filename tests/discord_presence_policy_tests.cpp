// Pins the Discord Rich Presence policy (include/discord_presence_policy.h):
// id validation, planet/faction tables, Workshop-mod path parsing, the
// state/details composition, IPC JSON (escaping, optional fields) and the
// send-rate gate.

#include "discord_presence_policy.h"

#include "test_check.h"

#include <cstring>
#include <string>

using OpenShimTest::Check;
using namespace BZROpenShim::DiscordPresencePolicy;

namespace
{
    bool Contains(const std::string& haystack, const std::string& needle)
    {
        return haystack.find(needle) != std::string::npos;
    }

    void ApplicationIds()
    {
        Check(IsValidApplicationId("12345678901234567"), "17 digits accepted");
        Check(IsValidApplicationId("12345678901234567890"), "20 digits accepted");
        Check(!IsValidApplicationId("1234567890123456"), "16 digits refused");
        Check(!IsValidApplicationId("123456789012345678901"), "21 digits refused");
        Check(!IsValidApplicationId("12345678901234567a"), "letter refused");
        Check(!IsValidApplicationId(""), "empty refused");
    }

    void PlanetsAndFactions()
    {
        Check(std::strcmp(PlanetDisplayName("ma"), "Mars") == 0, "ma is Mars");
        Check(std::strcmp(PlanetDisplayName("mn"), "Moon") == 0, "mn is Moon");
        Check(std::strcmp(PlanetDisplayName("el"), "Elysium") == 0, "el is Elysium");
        Check(PlanetDisplayName("xx")[0] == '\0', "unknown code has no name");
        Check(PlanetAssetKey("ma") == "planet_ma", "planet asset key");
        Check(PlanetAssetKey("xx").empty(), "unknown planet names no asset");

        Check(std::strcmp(FactionDisplayName("avtank"), "NSDF") == 0, "av is NSDF");
        Check(std::strcmp(FactionDisplayName("svtank"), "CCA") == 0, "sv is CCA");
        Check(std::strcmp(FactionDisplayName("bvtank"), "Black Dogs") == 0, "bv is Black Dogs");
        Check(std::strcmp(FactionDisplayName("cvtank"), "CRA") == 0, "cv is CRA");
        Check(std::strcmp(FactionDisplayName("AVTANK"), "NSDF") == 0, "prefix case-insensitive");
        Check(FactionDisplayName("ispilo")[0] == '\0', "pilot ODF claims no faction");
        Check(FactionDisplayName("ivtank")[0] == '\0', "BZ2 iv prefix is not a BZ1 faction");
        Check(FactionAssetKey("avtank") == "faction_nsdf", "NSDF asset key");
        Check(FactionAssetKey("svtank") == "faction_cca", "CCA asset key");
        Check(FactionAssetKey("bvtank") == "faction_blackdogs", "Black Dogs asset key");
        Check(FactionAssetKey("cvtank") == "faction_cra", "CRA asset key");
        Check(FactionAssetKey("ispilo").empty(), "no faction, no asset");
    }

    void ModPaths()
    {
        ModRef mod = ModFromPath(
            "C:\\Games\\Battlezone 98 Redux\\mods\\3686673790\\world\\misn01.bzn");
        Check(mod.found && mod.segment == "3686673790", "GOG CR folder found");
        Check(mod.display == "Campaign Reimagined", "CR item id has a friendly name");

        mod = ModFromPath(
            "D:\\Steam\\steamapps\\workshop\\content\\301650\\123456789\\maps\\dune.bzn");
        Check(mod.found && mod.segment == "123456789", "Steam Workshop item found");
        Check(mod.display == "Workshop mod 123456789", "unknown item id stays numeric");

        mod = ModFromPath(
            "D:\\Steam\\steamapps\\workshop\\content\\301650\\3686673790\\misn2bcr.bzn");
        Check(mod.found && mod.display == "Campaign Reimagined", "CR over Steam too");

        mod = ModFromPath("C:\\BZR\\packaged_mods\\Retro\\maps\\retro1.bzn");
        Check(mod.found && mod.display == "Retro", "packaged_mods folder named");

        mod = ModFromPath("C:\\BZR\\addon\\My Mod\\x.bzn");
        Check(mod.found && mod.display == "My Mod", "addon folder named");

        mod = ModFromPath("C:/BZR/MODS/OtherMod/maps/y.bzn");
        Check(mod.found && mod.display == "OtherMod", "container match is case-insensitive");

        mod = ModFromPath("C:\\BZR\\BZ_ASSETS\\worlds\\misn01.bzn");
        Check(!mod.found, "stock tree belongs to no mod");

        mod = ModFromPath("C:\\BZR\\mods\\loose.bzn");
        Check(!mod.found, "a file loose in mods/ is not a mod folder");

        mod = ModFromPath("misn01.bzn");
        Check(!mod.found, "bare file name has no mod");
    }

    Snapshot MissionSnapshot()
    {
        Snapshot snap;
        snap.phase = Phase::Mission;
        snap.mapStem = "misn01";
        snap.planetCode = "ma";
        snap.vehicleOdf = "avtank";
        snap.vehicleDisplay = "Grizzly";
        snap.startEpochSec = 1700000000;
        return snap;
    }

    void Composition()
    {
        const Config cfg;

        const Snapshot menu;
        Check(ComposeState(menu, cfg) == "In Menus", "menu state");
        Check(ComposeDetails(menu, cfg) == "Battlezone 98 Redux", "menu details");

        Snapshot snap = MissionSnapshot();
        Check(ComposeState(snap, cfg) == "Piloting Grizzly (NSDF)", "mission state names craft and faction");
        Check(ComposeDetails(snap, cfg) == "misn01 (Mars)", "stem details carry the planet");

        snap.campaignEntry = true;
        snap.missionName = "Welcome to Mars";
        Check(ComposeDetails(snap, cfg) == "Welcome to Mars", "campaign name replaces the stem");
        snap.campaignEntry = false;

        snap.modDisplay = "Campaign Reimagined";
        Check(ComposeDetails(snap, cfg) == "misn01 (Mars) - Campaign Reimagined", "mod suffix appended");

        snap.paused = true;
        Check(ComposeState(snap, cfg) == "Piloting Grizzly (NSDF) (Paused)", "paused suffix");
        snap.paused = false;

        Config noVehicle = cfg;
        noVehicle.showVehicle = false;
        Check(ComposeState(snap, noVehicle) == "In Game", "hidden vehicle reads generic");

        Snapshot pilot = MissionSnapshot();
        pilot.onFoot = true;
        pilot.vehicleOdf = "ispilo";
        pilot.vehicleDisplay = "Pilot";
        Check(ComposeState(pilot, cfg) == "On Foot", "ejected pilot reads on foot");
        Check(ComposeState(pilot, noVehicle) == "In Game", "hidden pilot reads generic");

        Config noMission = cfg;
        noMission.showMission = false;
        Check(ComposeDetails(snap, noMission) == "Single Player", "hidden mission reads generic");

        Snapshot loading;
        loading.phase = Phase::Loading;
        loading.mapStem = "dune";
        Check(ComposeState(loading, cfg) == "Loading Mission", "loading state");

        // 100 two-byte characters must truncate on a character boundary.
        snap.modDisplay.clear();
        snap.missionName.clear();
        for (int i = 0; i < 100; ++i)
            snap.missionName += "\xC3\xA9"; // "é", 200 bytes total
        snap.campaignEntry = true;
        const std::string details = ComposeDetails(snap, cfg);
        Check(details.size() <= kMaxFieldBytes, "details truncated to the Discord limit");
        Check(details.size() == 128, "truncation keeps whole UTF-8 sequences");
    }

    void Json()
    {
        Check(BuildHandshakeJson("123456789012345678") ==
                  "{\"v\":1,\"client_id\":\"123456789012345678\"}",
              "handshake shape");

        const Config cfg;
        Snapshot snap = MissionSnapshot();
        const std::string json = BuildSetActivityJson(snap, cfg, 4242, "7");
        Check(Contains(json, "\"cmd\":\"SET_ACTIVITY\""), "activity command");
        Check(Contains(json, "\"pid\":4242"), "pid present");
        Check(Contains(json, "\"state\":\"Piloting Grizzly (NSDF)\""), "state present");
        Check(Contains(json, "\"details\":\"misn01 (Mars)\""), "details present");
        Check(Contains(json, "\"timestamps\":{\"start\":1700000000}"), "elapsed anchor present");
        Check(Contains(json, "\"large_image\":\"planet_ma\""), "planet art named");
        Check(Contains(json, "\"large_text\":\"Mars\""), "planet hover text named");
        Check(Contains(json, "\"small_image\":\"faction_nsdf\""), "faction art named");
        Check(Contains(json, "\"nonce\":\"7\""), "nonce present");
        Check(!Contains(json, "\"party\""), "single player sends no party");

        Config noTime = cfg;
        noTime.showTime = false;
        Check(!Contains(BuildSetActivityJson(snap, noTime, 1, "1"), "timestamps"),
              "ShowTime=0 drops the anchor");

        const Snapshot menu;
        const std::string menuJson = BuildSetActivityJson(menu, cfg, 1, "1");
        Check(Contains(menuJson, "\"state\":\"In Menus\""), "menu activity");
        Check(!Contains(menuJson, "timestamps"), "menu has no elapsed anchor");
        Check(!Contains(menuJson, "assets"), "menu names no art");

        snap.multiplayer = true;
        snap.players = 3;
        snap.maxPlayers = 8;
        Check(Contains(BuildSetActivityJson(snap, cfg, 1, "1"),
                       "\"party\":{\"id\":\"bzr-1700000000\",\"size\":[3,8]}"),
              "multiplayer party sent");

        snap.players = 9; // inconsistent walk vs lobby limit: send nothing
        Check(!Contains(BuildSetActivityJson(snap, cfg, 1, "1"), "\"party\""),
              "inconsistent party omitted");
        snap.players = 3;

        Config noParty = cfg;
        noParty.showParty = false;
        Check(!Contains(BuildSetActivityJson(snap, noParty, 1, "1"), "\"party\""),
              "ShowParty=0 drops the party");

        // Hostile map text must never break the frame.
        snap.mapStem = "a\"b\\c\nd\x01\x1f";
        snap.planetCode = "zz"; // unknown planet: no art, no suffix
        const std::string hostile = BuildSetActivityJson(snap, cfg, 1, "1");
        Check(Contains(hostile, "a\\\"b\\\\c\\nd\\u0001\\u001f"), "controls and quotes escaped");
        Check(hostile.find('\n') == std::string::npos, "no raw newline in frame");
        Check(!Contains(hostile, "large_image"), "unknown planet names no art");

        Check(BuildClearActivityJson(9, "3") ==
                  "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":9,\"activity\":null},\"nonce\":\"3\"}",
              "clear activity shape");
    }

    void RateGate()
    {
        Check(RateGateAllows(0, 1000), "first send allowed");
        Check(!RateGateAllows(1000, 1000 + kMinUpdateIntervalMs - 1), "inside the window refused");
        Check(RateGateAllows(1000, 1000 + kMinUpdateIntervalMs), "at the window edge allowed");
        Check(!RateGateAllows(5000, 4000), "backwards clock refused");
    }

    void Equality()
    {
        const Snapshot a = MissionSnapshot();
        Snapshot b = a;
        Check(a == b, "identical snapshots compare equal");
        b.vehicleOdf = "avscout";
        Check(a != b, "a vehicle hop changes the snapshot");
    }
}

int main()
{
    ApplicationIds();
    PlanetsAndFactions();
    ModPaths();
    Composition();
    Json();
    RateGate();
    Equality();
    return OpenShimTest::ExitCode();
}
