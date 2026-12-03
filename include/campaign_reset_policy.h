#pragma once
// Engine-independent rules for the stock campaign RESET PROGRESS button
// (src/patches/campaign_reset.cpp, Docs/CAMPAIGN_RESET.md).
//
// The game keeps one {current, furthest} record per campaign key in
// cpProgress.def. "current" is the mission the campaign screen offers (0 is
// mission 1); "furthest" is how far the Archive reaches. A finished campaign
// keeps current on its last mission, so its screen never shows mission 1 again.
//
// Portable C++14: the Linux CTest lane builds the tests with -Werror.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
namespace CampaignResetPolicy
{
    // The five stock campaign screens. Ids are the shell factory cases that
    // build cUI_Mission for a fixed campaign (FUN_007C7AD0); keys are the
    // std::string globals those cases pass (static initializers at
    // 0x00404903..0x004049C3 assign the literals). The Single Player buttons
    // request these ids (USAMission -> 0x07, USSRMission -> 0x08,
    // trainingMission -> 0x09, BDMission -> 0x21, CHMission -> 0x22).
    struct StockCampaign
    {
        uint32_t screenId;
        const char* key;
        // Name shown on the confirmation screen (localization key / English).
        const char* nameKey;
        const char* nameEnglish;
    };

    // The name literals are repeated in campaign_reset.cpp's one-line
    // ShimText calls so scripts/sync_options_localization.py collects them.
    static const StockCampaign kStockCampaigns[] = {
        { 0x07, "usa", "openshim_ui:campaign_reset_name_usa", "Stars and Stripes" },
        { 0x08, "ussr", "openshim_ui:campaign_reset_name_ussr", "Red Brigade" },
        { 0x09, "training", "openshim_ui:campaign_reset_name_training", "Training" },
        { 0x21, "blackdogs", "openshim_ui:campaign_reset_name_blackdogs", "Black Dogs" },
        { 0x22, "chinese", "openshim_ui:campaign_reset_name_chinese", "Red Odyssey" },
    };
    static const size_t kStockCampaignCount = sizeof(kStockCampaigns) / sizeof(kStockCampaigns[0]);

    inline const StockCampaign* FindByScreenId(uint32_t screenId)
    {
        for (size_t i = 0; i < kStockCampaignCount; ++i)
            if (kStockCampaigns[i].screenId == screenId)
                return &kStockCampaigns[i];
        return nullptr;
    }

    inline bool KeyEquals(const StockCampaign& campaign, const char* text, size_t length)
    {
        return text && std::strlen(campaign.key) == length && std::memcmp(campaign.key, text, length) == 0;
    }

    struct Progress
    {
        int32_t current;
        int32_t furthest;
    };

    enum class Mode
    {
        // Back to mission 1; the Archive keeps every mission reached.
        Restart,
        // Back to mission 1 and an empty Archive, as on a new profile.
        Erase,
    };

    // A record the game could not have written (negative) is left alone.
    inline bool IsSane(const Progress& p)
    {
        return p.current >= 0 && p.furthest >= 0;
    }

    // The button shows only when there is something to reset.
    inline bool HasProgress(const Progress& p)
    {
        return IsSane(p) && (p.current > 0 || p.furthest > 0);
    }

    // Restart changes something only when the screen is past mission 1.
    inline bool CanRestart(const Progress& p)
    {
        return IsSane(p) && p.current > 0;
    }

    inline Progress Apply(const Progress& p, Mode mode)
    {
        if (mode == Mode::Erase)
            return Progress{ 0, 0 };
        // Keep the Archive: never let furthest fall below the mission the
        // player had reached (stock keeps furthest >= current).
        return Progress{ 0, p.furthest > p.current ? p.furthest : p.current };
    }

    // Engine std::string (MSVC x86, the game's VS2013 runtime): 16-byte
    // buffer/pointer union at +0, size at +0x10, capacity at +0x14; the text
    // is inline while capacity < 16. Returns false for an implausible header.
    static const size_t kEngineStringSizeOffset = 0x10;
    static const size_t kEngineStringCapacityOffset = 0x14;
    static const uint32_t kEngineStringInlineCapacity = 15;

    inline bool EngineStringHeaderPlausible(uint32_t size, uint32_t capacity, size_t maxSize)
    {
        return capacity >= kEngineStringInlineCapacity && size <= capacity && size <= maxSize;
    }

    inline bool EngineStringIsInline(uint32_t capacity)
    {
        return capacity <= kEngineStringInlineCapacity;
    }
}
}
