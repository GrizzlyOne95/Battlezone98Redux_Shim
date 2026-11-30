#pragma once

// Engine-independent rules for the text on the injected AutoSave/QuickSave
// load buttons (Save\<slot>.label.txt, src/patches/autosave.cpp). The label
// names the mission and the local time of the save:
//   campaign mission  "CR NSDF 03: The Relic Discovered - QuickSave - 2026-11-29 21:40"
//   anything else     "misn04 - AutoSave - 2026-11-29 21:40"
// The campaign name and number come from the campaign INI beside the .bzn
// whose [MISSIONn] has missionBZN = <stem>.bzn (LobbyBriefingPolicy).
#include "lobby_briefing_policy.h"
#include <cstdio>
#include <string>
#include <string_view>

namespace BZROpenShim::SaveLabelPolicy
{
    namespace Ini = LobbyBriefingPolicy;

    // The engine's mission-name buffer may hold "misn04" or "misn04.bzn".
    inline std::string MissionStem(std::string_view name)
    {
        if (name.size() > 4 && Ini::EqualNoCase(name.substr(name.size() - 4), ".bzn"))
            name.remove_suffix(4);
        return std::string(name);
    }

    // [DESCRIPTION] missionName of one INI: the campaign's title in the
    // Custom Campaign list. Empty when absent.
    inline std::string DescriptionName(std::string_view ini)
    {
        bool inDescription = false;
        size_t pos = 0;
        while (pos < ini.size())
        {
            size_t end = ini.find('\n', pos);
            if (end == std::string_view::npos)
                end = ini.size();
            const std::string_view line = Ini::TrimIni(ini.substr(pos, end - pos));
            pos = end + 1;
            if (line.empty() || line.front() == ';')
                continue;
            if (line.front() == '[')
            {
                const size_t close = line.find(']');
                const std::string_view name = close == std::string_view::npos ? line.substr(1) : line.substr(1, close - 1);
                inDescription = Ini::EqualNoCase(Ini::TrimIni(name), "DESCRIPTION");
                continue;
            }
            if (!inDescription)
                continue;
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos || !Ini::EqualNoCase(Ini::TrimIni(line.substr(0, eq)), "missionName"))
                continue;
            std::string_view value = Ini::TrimIni(line.substr(eq + 1));
            if (!value.empty() && value.front() == '"')
            {
                const size_t q = value.find('"', 1);
                value = q == std::string_view::npos ? value.substr(1) : value.substr(1, q - 1);
            }
            else if (const size_t semi = value.find(';'); semi != std::string_view::npos)
                value = Ini::TrimIni(value.substr(0, semi));
            return std::string(Ini::TrimIni(value));
        }
        return {};
    }

    // "Campaign Reimagined: NSDF" -> "CR NSDF": a title of the form
    // "<several words>: <rest>" keeps the initials of the words before the
    // colon. A one-word prefix, or a title without a colon, stays as written.
    inline std::string ShortCampaignName(std::string_view title)
    {
        title = Ini::TrimIni(title);
        const size_t colon = title.find(':');
        if (colon == std::string_view::npos)
            return std::string(title);
        const std::string_view prefix = Ini::TrimIni(title.substr(0, colon));
        const std::string_view rest = Ini::TrimIni(title.substr(colon + 1));
        std::string initials;
        bool atWordStart = true;
        int words = 0;
        for (const char ch : prefix)
        {
            if (ch == ' ' || ch == '\t')
            {
                atWordStart = true;
                continue;
            }
            if (atWordStart)
            {
                initials.push_back(ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : ch);
                ++words;
            }
            atWordStart = false;
        }
        if (words < 2)
            return std::string(title);
        return rest.empty() ? initials : initials + " " + std::string(rest);
    }

    // The mission part of the label. Without a campaign entry it is the stem.
    inline std::string MissionTitle(const std::string& stem, const std::string& campaignTitle, int missionIndex,
                                    const std::string& missionName)
    {
        if (missionIndex <= 0 || campaignTitle.empty())
            return stem;
        char number[16] = {};
        std::snprintf(number, sizeof(number), "%02d", missionIndex);
        std::string out = ShortCampaignName(campaignTitle) + " " + number;
        if (!missionName.empty())
            out += ": " + missionName;
        return out;
    }

    struct LocalTime
    {
        int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    };

    inline std::string FormatLabel(const std::string& missionTitle, const char* suffix, const LocalTime* when)
    {
        std::string out = missionTitle;
        if (suffix && *suffix)
            out += out.empty() ? std::string(suffix) : " - " + std::string(suffix);
        if (when && when->year > 0)
        {
            char stamp[32] = {};
            std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d", when->year, when->month, when->day,
                          when->hour, when->minute);
            out += out.empty() ? std::string(stamp) : " - " + std::string(stamp);
        }
        return out;
    }
}
