#include "cloak_sound.h"
#include "tro_campaign_ui.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>

namespace
{
    int g_Failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL: %s\n", msg);
            ++g_Failures;
        }
    }

    void TestCloakSoundParsing()
    {
        using BZROpenShim::ParseCloakSoundsFromOdfText;

        const char* sample =
            "[GameObjectClass]\n"
            "cloakOnSound = \"wrong_section.wav\"\n"
            "[CraftClass]\n"
            "cloakAllowed = true\n"
            "cloakOnSound = \"my_cloak_on.wav\" // inline comment\n"
            "cloakOffSound = my_cloak_off.wav ; semicolon comment\n"
            "[HoverCraftClass]\n"
            "cloakOffSound = \"ignored_later_section.wav\"\n";

        const auto parsed = ParseCloakSoundsFromOdfText(sample);
        Check(parsed.onSound == "my_cloak_on.wav", "reads quoted cloakOnSound under [CraftClass]");
        Check(parsed.offSound == "my_cloak_off.wav", "reads unquoted cloakOffSound under [CraftClass]");

        const char* caseInsensitive =
            "[craftclass]\n"
            "CLOAKONSOUND=\"c_on.wav\"\r\n"
            "cloakoffsound = \"\"\r\n";
        const auto ci = ParseCloakSoundsFromOdfText(caseInsensitive);
        Check(ci.onSound == "c_on.wav", "case-insensitive [CraftClass] and key match");
        Check(ci.offSound.empty(), "empty quoted string stays empty");

        const auto empty = ParseCloakSoundsFromOdfText("[GameObjectClass]\nclassLabel = \"wingman\"\n");
        Check(empty.onSound.empty() && empty.offSound.empty(), "missing [CraftClass] yields empty overrides");
    }

    void TestTroCampaignUiSelection()
    {
        using namespace BZROpenShim;

        Check(ClassifyTroCampaign("blackdogs", "blackdogs", "chinese") == TroCampaignFaction::BlackDog,
              "classifies Black Dog campaign");
        Check(ClassifyTroCampaign("CHINESE", "blackdogs", "chinese") == TroCampaignFaction::Chinese,
              "classifies Chinese campaign case-insensitively");
        Check(ClassifyTroCampaign("american", "blackdogs", "chinese") == TroCampaignFaction::Other,
              "leaves NSDF campaign as Other");
        Check(ParseTroCampaignFaction("BlackDog") == TroCampaignFaction::BlackDog &&
              ParseTroCampaignFaction("blackdogs") == TroCampaignFaction::BlackDog,
              "campaignFaction blackdog/blackdogs");
        Check(ParseTroCampaignFaction("chinese") == TroCampaignFaction::Chinese &&
              ParseTroCampaignFaction("CRA") == TroCampaignFaction::Chinese,
              "campaignFaction chinese/cra");
        Check(ParseTroCampaignFaction("") == TroCampaignFaction::Other &&
              ParseTroCampaignFaction("nsdf") == TroCampaignFaction::Other,
              "unknown campaignFaction stays Other");

        std::set<std::string> shippedOnly = { "osh_bd_win.png", "osh_bd_fail.png", "osh_ch_fail.png" };
        auto existsShipped = [&](const char* n) { return shippedOnly.count(n) != 0; };

        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionSuccess, TroCampaignFaction::BlackDog, "win.png", existsShipped),
                          "osh_bd_win.png") == 0,
              "Black Dog win uses osh_bd_win.png when no mod override");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionSuccess, TroCampaignFaction::Chinese, "win.png", existsShipped),
                          "osh_bd_fail.png") == 0,
              "Chinese win reuses osh_bd_fail.png (identical in TRO 1.3) when no mod override");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionFailed, TroCampaignFaction::BlackDog, "failed.png", existsShipped),
                          "osh_bd_fail.png") == 0,
              "Black Dog fail uses osh_bd_fail.png");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionFailed, TroCampaignFaction::Chinese, "failed.png", existsShipped),
                          "osh_ch_fail.png") == 0,
              "Chinese fail uses osh_ch_fail.png");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionSuccess, TroCampaignFaction::Other, "win.png", existsShipped),
                          "win.png") == 0,
              "Non-TRO campaign keeps stock win.png");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionBriefing, TroCampaignFaction::BlackDog, "msnbrfus_center.png", existsShipped),
                          "msnbrfus_center.png") == 0,
              "Briefing keeps stock when msnbrfbd_center.png is absent");

        std::set<std::string> withMod = {
            "bd_win.png", "ch_win.png", "bd_fail.png", "ch_fail.png",
            "msnbrfbd_center.png", "msnbrfch_center.png",
            "osh_bd_win.png", "osh_bd_fail.png", "osh_ch_fail.png"
        };
        auto existsMod = [&](const char* n) { return withMod.count(n) != 0; };

        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionSuccess, TroCampaignFaction::BlackDog, "win.png", existsMod),
                          "bd_win.png") == 0,
              "Mod bd_win.png overrides osh_bd_win.png");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionSuccess, TroCampaignFaction::Chinese, "win.png", existsMod),
                          "ch_win.png") == 0,
              "Mod ch_win.png overrides osh_bd_fail.png");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionBriefing, TroCampaignFaction::BlackDog, "msnbrfus_center.png", existsMod),
                          "msnbrfbd_center.png") == 0,
              "Black Dog briefing uses msnbrfbd_center.png when present");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionBriefing, TroCampaignFaction::Chinese, "msnbrfus_center.png", existsMod),
                          "msnbrfch_center.png") == 0,
              "Chinese briefing uses msnbrfch_center.png when present");
        Check(std::strcmp(SelectTroScreenTexture(TroUiScreen::MissionBriefing, TroCampaignFaction::BlackDog, "custom_brief.png", existsMod),
                          "custom_brief.png") == 0,
              "Custom campaign briefing background is never overridden");
    }
}

int main()
{
    TestCloakSoundParsing();
    TestTroCampaignUiSelection();
    if (g_Failures != 0)
    {
        std::fprintf(stderr, "%d test(s) failed\n", g_Failures);
        return 1;
    }
    return 0;
}
