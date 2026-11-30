#pragma once

// Engine-independent rules for the multiplayer lobby Briefing overlay
// (Docs/LOBBY_BRIEFING.md). Page 1 is <stem>.des, pages 2..9 are <stem>_N.des
// (BriefingPagesPolicy), and page N's image is <stem>_N.png.
#include "briefing_pages_policy.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim::LobbyBriefingPolicy
{
    namespace Pages = BriefingPagesPolicy;

    // The text block keeps its text in a 0x2800-byte buffer filled by
    // _snprintf, which leaves no terminator when it truncates; the "%<n>"
    // colour prefix takes two bytes of it.
    constexpr size_t kMaxPageTextChars = 0x2700;

    enum class KeyAction
    {
        None,
        Close,
        Prev,
        Next,
        ScrollUp,
        ScrollDown,
    };

    // The lobby record names the map file ("name.bzn"); the stem is the file
    // name without its folder, cut at the first '.' as the .des loader
    // (DescriptionFileLoad) and BriefingPagesPolicy::MissionBaseFromDesArg do.
    inline std::string MissionStemFromMapFile(const std::string& file)
    {
        std::string stem = file;
        const size_t slash = stem.find_last_of("/\\");
        if (slash != std::string::npos)
            stem.erase(0, slash + 1);
        const size_t dot = stem.find('.');
        if (dot != std::string::npos)
            stem.resize(dot);
        return stem;
    }

    inline std::string PageOneFileName(const std::string& stem)
    {
        return stem + ".des";
    }

    inline bool HasBriefing(const std::string& stem, const Pages::ExistsFn& exists)
    {
        const std::string first = PageOneFileName(stem);
        return !stem.empty() && first.size() <= Pages::kMaxNameLength && exists && exists(first);
    }

    // 0 when the map has no <stem>.des; otherwise 1 + the consecutive
    // <stem>_N.des pages (BriefingPagesPolicy::CountPages).
    inline int CountPages(const std::string& stem, const Pages::ExistsFn& exists)
    {
        if (!HasBriefing(stem, exists))
            return 0;
        return Pages::CountPages(stem, exists);
    }

    inline std::string PageTextFileName(const std::string& stem, int page)
    {
        return page <= 1 ? PageOneFileName(stem) : Pages::PageFileName(stem, page, ".des");
    }

    inline std::string PageImageFileName(const std::string& stem, int page)
    {
        return Pages::PageFileName(stem, page, ".png");
    }

    // Sidebar text under the picture, as the SP briefing pages' <m>_Np.des.
    inline std::string PageSidebarFileName(const std::string& stem, int page)
    {
        return Pages::PageFileName(stem, page, "p.des");
    }

    inline std::string ClipPageText(const std::string& text)
    {
        return text.size() <= kMaxPageTextChars ? text : text.substr(0, kMaxPageTextChars);
    }

    // Esc closes; Left/PgUp and Right/PgDn turn pages (as the SP briefing
    // pages); Up/Down scroll the text.
    inline KeyAction ActionForKey(uint32_t vk)
    {
        if (vk == 0x1B) // VK_ESCAPE
            return KeyAction::Close;
        if (vk == 0x26) // VK_UP
            return KeyAction::ScrollUp;
        if (vk == 0x28) // VK_DOWN
            return KeyAction::ScrollDown;
        const int step = Pages::StepForKey(vk);
        if (step < 0)
            return KeyAction::Prev;
        if (step > 0)
            return KeyAction::Next;
        return KeyAction::None;
    }

    // ---- the single-player campaign entry a lobby map shares ----
    //
    // A pack can ship one .bzn as both a campaign mission and a multiplayer
    // map (Campaign Reimagined: crcampgn.ini MISSION1 and misn2bcr.ini both
    // name misn2bcr.bzn). The multiplayer INI has no planet keys, so the
    // overlay takes them from the campaign [MISSIONn] whose missionBZN names
    // the map, as the SP briefing screen reads them (scanner FUN_0076C310:
    // missionName, missionBG, planet, planetDisplay/planetDesc for custom,
    // descColor as "r, g, b").
    struct CampaignEntry
    {
        std::string missionName;
        int missionIndex = 0;     // n of [MISSIONn]; 0 when not a number
        std::string missionBG;
        std::string planet;        // as written; only "custom" is shown
        std::string planetDisplay; // .ogv (spin) or .png (still)
        std::string planetDesc;    // planet description .des
        uint32_t descColor = 0;    // r<<16 | g<<8 | b (no alpha, as briefing_pages)
        bool hasDescColor = false;
    };

    inline std::string_view TrimIni(std::string_view s)
    {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\xEF' ||
                              s.front() == '\xBB' || s.front() == '\xBF'))
            s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
            s.remove_suffix(1);
        return s;
    }

    inline bool EqualNoCase(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            char x = a[i], y = b[i];
            if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
            if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
            if (x != y)
                return false;
        }
        return true;
    }

    // "r, g, b" or "r g b", each 0..255.
    inline bool ParseDescColor(std::string_view value, uint32_t& out)
    {
        int parts[3] = {};
        int count = 0;
        size_t i = 0;
        while (i < value.size() && count < 3)
        {
            while (i < value.size() && (value[i] == ' ' || value[i] == ',' || value[i] == '\t'))
                ++i;
            if (i >= value.size() || value[i] < '0' || value[i] > '9')
                break;
            int n = 0;
            while (i < value.size() && value[i] >= '0' && value[i] <= '9' && n <= 255)
                n = n * 10 + (value[i++] - '0');
            if (n > 255)
                return false;
            parts[count++] = n;
        }
        if (count != 3)
            return false;
        out = (static_cast<uint32_t>(parts[0]) << 16) | (static_cast<uint32_t>(parts[1]) << 8) |
              static_cast<uint32_t>(parts[2]);
        return true;
    }

    // Finds the [MISSIONn] section of one campaign INI whose missionBZN is
    // <stem>.bzn (case-insensitive). Comments start with ';'; values may be quoted.
    inline bool FindCampaignEntry(std::string_view ini, const std::string& stem, CampaignEntry& out)
    {
        if (stem.empty())
            return false;
        const std::string bzn = stem + ".bzn";
        CampaignEntry current;
        bool inMission = false, matched = false;
        auto finish = [&]() {
            if (inMission && matched)
            {
                out = current;
                return true;
            }
            return false;
        };
        size_t pos = 0;
        while (pos <= ini.size())
        {
            size_t end = ini.find('\n', pos);
            if (end == std::string_view::npos)
                end = ini.size();
            std::string_view line = TrimIni(ini.substr(pos, end - pos));
            pos = end + 1;
            if (line.empty() || line.front() == ';')
                continue;
            if (line.front() == '[')
            {
                if (finish())
                    return true;
                const size_t close = line.find(']');
                const std::string_view name = close == std::string_view::npos ? line.substr(1) : line.substr(1, close - 1);
                inMission = name.size() > 7 && EqualNoCase(name.substr(0, 7), "MISSION");
                matched = false;
                current = CampaignEntry();
                if (inMission)
                    for (const char ch : name.substr(7))
                    {
                        if (ch < '0' || ch > '9' || current.missionIndex > 9999)
                        {
                            current.missionIndex = 0;
                            break;
                        }
                        current.missionIndex = current.missionIndex * 10 + (ch - '0');
                    }
                continue;
            }
            if (!inMission)
                continue;
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;
            const std::string_view key = TrimIni(line.substr(0, eq));
            std::string_view value = TrimIni(line.substr(eq + 1));
            if (!value.empty() && value.front() == '"')
            {
                const size_t q = value.find('"', 1);
                value = q == std::string_view::npos ? value.substr(1) : value.substr(1, q - 1);
            }
            else
            {
                const size_t semi = value.find(';');
                if (semi != std::string_view::npos)
                    value = TrimIni(value.substr(0, semi));
            }
            if (EqualNoCase(key, "missionBZN"))
                matched = EqualNoCase(value, bzn);
            else if (EqualNoCase(key, "missionName"))
                current.missionName = std::string(value);
            else if (EqualNoCase(key, "missionBG"))
                current.missionBG = std::string(value);
            else if (EqualNoCase(key, "planet"))
                current.planet = std::string(value);
            else if (EqualNoCase(key, "planetDisplay"))
                current.planetDisplay = std::string(value);
            else if (EqualNoCase(key, "planetDesc"))
                current.planetDesc = std::string(value);
            else if (EqualNoCase(key, "descColor"))
                current.hasDescColor = ParseDescColor(value, current.descColor);
            if (pos > ini.size())
                break;
        }
        return finish();
    }

    inline bool IsCustomPlanet(const CampaignEntry& e)
    {
        return EqualNoCase(e.planet, "custom");
    }

    inline bool EndsWithNoCase(const std::string& s, std::string_view suffix)
    {
        return s.size() >= suffix.size() && EqualNoCase(std::string_view(s).substr(s.size() - suffix.size()), suffix);
    }
}
