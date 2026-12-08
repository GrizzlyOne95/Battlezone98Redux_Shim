#pragma once

#include <cctype>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace BZROpenShim
{
    enum class TroUiScreen
    {
        MissionSuccess,
        MissionFailed,
        MissionBriefing,
    };

    enum class TroCampaignFaction
    {
        Other,
        BlackDog,
        Chinese,
    };

    namespace TroCampaignUiDetail
    {
        inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(a[i])) !=
                    std::tolower(static_cast<unsigned char>(b[i])))
                {
                    return false;
                }
            }
            return true;
        }
    }

    inline TroCampaignFaction ClassifyTroCampaign(std::string_view currentId,
                                                  std::string_view blackDogId,
                                                  std::string_view chineseId)
    {
        if (currentId.empty())
            return TroCampaignFaction::Other;
        if (!blackDogId.empty() && TroCampaignUiDetail::EqualsIgnoreCaseAscii(currentId, blackDogId))
            return TroCampaignFaction::BlackDog;
        if (!chineseId.empty() && TroCampaignUiDetail::EqualsIgnoreCaseAscii(currentId, chineseId))
            return TroCampaignFaction::Chinese;
        return TroCampaignFaction::Other;
    }

    // Maps a custom campaign's [WORKSHOP] campaignFaction value to a faction.
    inline TroCampaignFaction ParseTroCampaignFaction(std::string_view value)
    {
        using TroCampaignUiDetail::EqualsIgnoreCaseAscii;
        if (EqualsIgnoreCaseAscii(value, "blackdog") || EqualsIgnoreCaseAscii(value, "blackdogs"))
            return TroCampaignFaction::BlackDog;
        if (EqualsIgnoreCaseAscii(value, "chinese") || EqualsIgnoreCaseAscii(value, "cra"))
            return TroCampaignFaction::Chinese;
        return TroCampaignFaction::Other;
    }

    // Picks the TRO faction texture when available, preferring a mod override
    // (bd_win.png / bd_fail.png / ch_win.png / ch_fail.png / msnbrfbd_center.png
    // / msnbrfch_center.png) over OpenShim's bundled osh_*_win/fail.png assets,
    // and falling back cleanly to stockTexture if neither is present.
    template <typename ExistsFn>
    inline const char* SelectTroScreenTexture(TroUiScreen screen,
                                              TroCampaignFaction faction,
                                              const char* stockTexture,
                                              ExistsFn&& resourceExists)
    {
        if (faction == TroCampaignFaction::Other || !stockTexture)
            return stockTexture;

        switch (screen)
        {
        case TroUiScreen::MissionSuccess:
            if (faction == TroCampaignFaction::BlackDog)
            {
                if (resourceExists("bd_win.png")) return "bd_win.png";
                if (resourceExists("osh_bd_win.png")) return "osh_bd_win.png";
            }
            else if (faction == TroCampaignFaction::Chinese)
            {
                if (resourceExists("ch_win.png")) return "ch_win.png";
                // TRO 1.3's ch_win.bmp and bd_fail.bmp are byte-identical (CRA tank
                // destroying a Black Dog tank), so OpenShim ships one copy.
                if (resourceExists("osh_bd_fail.png")) return "osh_bd_fail.png";
            }
            return stockTexture;

        case TroUiScreen::MissionFailed:
            if (faction == TroCampaignFaction::BlackDog)
            {
                if (resourceExists("bd_fail.png")) return "bd_fail.png";
                if (resourceExists("osh_bd_fail.png")) return "osh_bd_fail.png";
            }
            else if (faction == TroCampaignFaction::Chinese)
            {
                if (resourceExists("ch_fail.png")) return "ch_fail.png";
                if (resourceExists("osh_ch_fail.png")) return "osh_ch_fail.png";
            }
            return stockTexture;

        case TroUiScreen::MissionBriefing:
            // Only replace the stock NSDF fallback so custom campaign briefing
            // backgrounds continue to win.
            if (!TroCampaignUiDetail::EqualsIgnoreCaseAscii(stockTexture, "msnbrfus_center.png"))
                return stockTexture;
            if (faction == TroCampaignFaction::BlackDog)
            {
                if (resourceExists("msnbrfbd_center.png")) return "msnbrfbd_center.png";
            }
            else if (faction == TroCampaignFaction::Chinese)
            {
                if (resourceExists("msnbrfch_center.png")) return "msnbrfch_center.png";
            }
            return stockTexture;
        }

        return stockTexture;
    }

    // Prepares the SetTextureOff call-site hook for the given TRO UI screen.
    // Returns nullptr (failing closed) if SetTextureOff or the call target
    // cannot be verified.
    void* PrepareTroCampaignUiHook(uint32_t callAddress, TroUiScreen screen);
}
