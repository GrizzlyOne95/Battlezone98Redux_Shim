#include "save_label_policy.h"
#include "test_check.h"
#include <string>

using namespace BZROpenShim::SaveLabelPolicy;
using OpenShimTest::Check;

int main()
{
    // Excerpt of Campaign Reimagined's crcampgn.ini.
    const std::string campaign =
        "[DESCRIPTION]\r\n"
        "missionName = \"Campaign Reimagined: NSDF\"\r\n"
        "\r\n"
        "[WORKSHOP]\r\n"
        "mapType = \"campaign\"\r\n"
        "[MISSION1]\r\n"
        "; Shared offline/co-op BZN and Lua\r\n"
        "missionName = \"Red Arrival\"\r\n"
        "missionBZN = \"misn2bcr.bzn\"\r\n"
        "[MISSION3]\r\n"
        "missionName = \"The Relic Discovered\"\r\n"
        "missionBZN = \"misn04cr.bzn\"\r\n";

    Check(MissionStem("misn04cr") == "misn04cr", "bare stem kept");
    Check(MissionStem("misn04cr.BZN") == "misn04cr", ".bzn removed, any case");

    Check(DescriptionName(campaign) == "Campaign Reimagined: NSDF", "campaign title from [DESCRIPTION]");
    Check(DescriptionName("[MISSION1]\nmissionName = \"x\"\n").empty(), "no [DESCRIPTION]: empty");
    Check(DescriptionName("[DESCRIPTION]\nmissionName = Plain Title ; note\n") == "Plain Title", "unquoted value, comment cut");

    Check(ShortCampaignName("Campaign Reimagined: NSDF") == "CR NSDF", "initials before the colon");
    Check(ShortCampaignName("Campaign Reimagined: Soviet (CCA)") == "CR Soviet (CCA)", "rest kept as written");
    Check(ShortCampaignName("Frontiers: Recon") == "Frontiers: Recon", "one-word prefix stays");
    Check(ShortCampaignName("ISDF Chronicles") == "ISDF Chronicles", "no colon stays");

    BZROpenShim::LobbyBriefingPolicy::CampaignEntry entry;
    Check(BZROpenShim::LobbyBriefingPolicy::FindCampaignEntry(campaign, "misn04cr", entry), "entry found");
    Check(entry.missionIndex == 3, "mission index from [MISSION3]");
    Check(BZROpenShim::LobbyBriefingPolicy::FindCampaignEntry(campaign, "misn2bcr", entry) && entry.missionIndex == 1,
          "first mission index");

    Check(MissionTitle("misn04cr", DescriptionName(campaign), 3, "The Relic Discovered") ==
              "CR NSDF 03: The Relic Discovered",
          "campaign title");
    Check(MissionTitle("misn04", "", 0, "") == "misn04", "no campaign entry: stem");
    Check(MissionTitle("x", "Campaign Reimagined: NSDF", 0, "Name") == "x", "unnumbered section: stem");
    Check(MissionTitle("x", "Campaign Reimagined: NSDF", 12, "") == "CR NSDF 12", "no mission name");

    const LocalTime when{ 2026, 11, 29, 21, 5 };
    Check(FormatLabel("CR NSDF 03: The Relic Discovered", "QuickSave", &when) ==
              "CR NSDF 03: The Relic Discovered - QuickSave - 2026-11-29 21:05",
          "full label");
    Check(FormatLabel("", "AutoSave", &when) == "AutoSave - 2026-11-29 21:05", "no mission name");
    Check(FormatLabel("misn04", "AutoSave", nullptr) == "misn04 - AutoSave", "no time");
    Check(FormatLabel("misn04", nullptr, &when) == "misn04 - 2026-11-29 21:05", "null suffix");

    Check(DescriptionName("\xEF\xBB\xBF[DESCRIPTION]\r\nmissionName = \"BOM Title\"\r\n") == "BOM Title",
          "UTF-8 BOM before the first section");
    const auto indexOf = [](const char* section) {
        BZROpenShim::LobbyBriefingPolicy::CampaignEntry e;
        const std::string ini = std::string("[") + section + "]\nmissionBZN = \"m.bzn\"\n";
        return BZROpenShim::LobbyBriefingPolicy::FindCampaignEntry(ini, "m", e) ? e.missionIndex : -1;
    };
    Check(indexOf("MISSION2a") == 0, "non-numeric section: no index");
    Check(indexOf("MISSION123456789") == 0, "overlong number: no index, no overflow");
    Check(indexOf("mission07") == 7, "lower-case, leading zero");
    return OpenShimTest::ExitCode();
}
