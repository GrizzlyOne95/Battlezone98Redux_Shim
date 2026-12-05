#pragma once

// Extra multiplayer map-list filters, free-text search, favorites matching,
// mode-based row colors, and unknown lobby map formatting as pure rules over
// the fields the stock UI already reads. The engine hooks that feed these live
// in src/patches/mp_map_filter_extras.cpp; this header has no Windows or
// engine dependency so unit tests can drive every rule directly.
//
// Stock filters (cMapManager::BuildFilteredMapList, 0x00752A50) match on the
// map entry's type character (+0x38), its player range (+0x18 min, +0x1C
// max), its file name (+0x00), and its Workshop id (+0x3C, the literal "0"
// for a stock map).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace BZROpenShim
{
namespace MapFilterExtras
{
    enum class Extra
    {
        None,
        Favorites,       // matches user-defined openshim/map_favorites.txt
        FivePlusPlayers, // the map supports five or more players
        StockOnly,       // shipped with the game, not from the Workshop
        StockBz98,       // stock base-game map (workshopId == "0", not evolve_*)
        StockTro,        // stock Red Odyssey map (workshopId == "0", evolve_*)
        MissionMpi,      // Mission MPI (mode char 'M')
        ActionMpi,       // Action MPI (mode char 'A')
        CrCoop,          // Campaign Reimagined co-op map (CR's Workshop id)
    };

    // Campaign Reimagined's Workshop item. Every multiplayer map CR ships is a
    // co-op mission. A copy under the game's mods folder sits in a folder
    // named after the same id.
    constexpr const char kCrWorkshopId[] = "3686673790";

    struct ExtraFilterInfo
    {
        Extra extra;
        const char* key;   // internal key, never shown
        const char* label; // English name (logs); the list shows the translated one
    };

    // Keys carry a prefix no stock key has, so a stock key can never be taken
    // for an extra one.
    constexpr ExtraFilterInfo kExtraFilters[] = {
        { Extra::Favorites,       "OpenShim:Favorites",    "Favorites" },
        { Extra::FivePlusPlayers, "OpenShim:5PlusPlayers", "5+ Players" },
        { Extra::StockOnly,       "OpenShim:Stock",        "Stock Maps" },
        { Extra::StockBz98,       "OpenShim:StockBZ98",    "Stock (BZ98)" },
        { Extra::StockTro,        "OpenShim:StockTRO",     "Stock (TRO)" },
        { Extra::MissionMpi,      "OpenShim:MissionMPI",   "Mission MPI" },
        { Extra::ActionMpi,       "OpenShim:ActionMPI",    "Action MPI" },
        { Extra::CrCoop,          "OpenShim:CRCoop",       "CR Co-op" },
    };

    inline Extra ExtraFromKey(const char* key)
    {
        if (!key)
            return Extra::None;
        for (const ExtraFilterInfo& info : kExtraFilters)
        {
            if (std::strcmp(key, info.key) == 0)
                return info.extra;
        }
        return Extra::None;
    }

    namespace Detail
    {
        inline char Lower(char c)
        {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }

        inline char Upper(char c)
        {
            return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
        }

        inline bool StartsWithIgnoreCase(const char* text, const char* prefix)
        {
            if (!text || !prefix)
                return false;
            for (size_t i = 0; prefix[i] != '\0'; ++i)
            {
                if (text[i] == '\0' || Lower(text[i]) != Lower(prefix[i]))
                    return false;
            }
            return true;
        }

        inline bool EqualsIgnoreCase(const char* a, const char* b)
        {
            if (!a || !b)
                return false;
            size_t i = 0;
            for (; a[i] != '\0' && b[i] != '\0'; ++i)
            {
                if (Lower(a[i]) != Lower(b[i]))
                    return false;
            }
            return a[i] == '\0' && b[i] == '\0';
        }

        // Strips trailing ".bzn" or ".ini" (case-insensitive) and returns the
        // lowercase stem for canonical comparison.
        inline std::string NormalizeMapStem(const char* name)
        {
            if (!name)
                return {};
            size_t len = std::strlen(name);
            if (len > 4)
            {
                const char* tail = name + (len - 4);
                if (EqualsIgnoreCase(tail, ".bzn") || EqualsIgnoreCase(tail, ".ini"))
                    len -= 4;
            }
            std::string out;
            out.reserve(len);
            for (size_t i = 0; i < len; ++i)
                out.push_back(Lower(name[i]));
            return out;
        }
    }

    struct FavoriteRule
    {
        std::string workshopId; // e.g. "0" for stock or numeric Workshop folder ID
        std::string mapStem;    // normalized lowercase stem, or "*" for all maps in mod
    };

    class FavoritesList
    {
    public:
        void Clear() { rules_.clear(); }
        bool Empty() const { return rules_.empty(); }
        size_t Size() const { return rules_.size(); }

        // Parses one line of the form:
        //   <workshop_id><TAB or SPACE><map_stem_or_wildcard>
        // Leading/trailing whitespace and '#' comments are ignored.
        bool AddLine(const char* line)
        {
            if (!line)
                return false;
            const char* p = line;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
                ++p;
            if (*p == '\0' || *p == '#')
                return false;

            const char* idStart = p;
            while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '#')
                ++p;
            const size_t idLen = static_cast<size_t>(p - idStart);
            if (idLen == 0)
                return false;

            while (*p == ' ' || *p == '\t')
                ++p;
            if (*p == '\0' || *p == '\r' || *p == '\n' || *p == '#')
                return false;

            const char* mapStart = p;
            while (*p != '\0' && *p != '\r' && *p != '\n' && *p != '#')
                ++p;
            while (p > mapStart && (p[-1] == ' ' || p[-1] == '\t'))
                --p;
            const size_t mapLen = static_cast<size_t>(p - mapStart);
            if (mapLen == 0)
                return false;

            FavoriteRule rule;
            rule.workshopId.assign(idStart, idLen);
            std::string rawMap(mapStart, mapLen);
            rule.mapStem = (rawMap == "*") ? "*" : Detail::NormalizeMapStem(rawMap.c_str());
            if (rule.mapStem.empty())
                return false;
            rules_.push_back(std::move(rule));
            return true;
        }

        void ParseText(const char* text)
        {
            Clear();
            if (!text)
                return;
            const char* p = text;
            while (*p != '\0')
            {
                const char* lineStart = p;
                while (*p != '\0' && *p != '\n')
                    ++p;
                std::string line(lineStart, static_cast<size_t>(p - lineStart));
                AddLine(line.c_str());
                if (*p == '\n')
                    ++p;
            }
        }

        bool Matches(const char* workshopId, const char* fileName) const
        {
            if (rules_.empty() || !workshopId || !fileName)
                return false;
            const std::string stem = Detail::NormalizeMapStem(fileName);
            for (const FavoriteRule& r : rules_)
            {
                if (r.workshopId != workshopId)
                    continue;
                if (r.mapStem == "*" || r.mapStem == stem)
                    return true;
            }
            return false;
        }

    private:
        std::vector<FavoriteRule> rules_;
    };

    // Full predicate over the stock MapEntry fields.
    // `workshopId` is the entry's +0x3C text; stock marks its own maps "0".
    // `fileName` is +0x00 (e.g. "evolve_01.bzn" or "multst01.bzn").
    // `modeChar` is +0x38 ('S', 'D', 'K', 'M', 'A', ...).
    inline bool MatchesExtra(Extra extra, int minPlayers, int maxPlayers,
                             const char* workshopId, const char* fileName,
                             char modeChar, const FavoritesList* favorites = nullptr)
    {
        (void)minPlayers;
        const bool isStock = workshopId && std::strcmp(workshopId, "0") == 0;
        switch (extra)
        {
        case Extra::None:
            return true;
        case Extra::Favorites:
            return favorites && favorites->Matches(workshopId, fileName);
        case Extra::FivePlusPlayers:
            return maxPlayers >= 5;
        case Extra::StockOnly:
            return isStock;
        case Extra::StockBz98:
            return isStock && !Detail::StartsWithIgnoreCase(fileName, "evolve_");
        case Extra::StockTro:
            return isStock && Detail::StartsWithIgnoreCase(fileName, "evolve_");
        case Extra::MissionMpi:
            return Detail::Upper(modeChar) == 'M';
        case Extra::ActionMpi:
            return Detail::Upper(modeChar) == 'A';
        case Extra::CrCoop:
            return workshopId && std::strcmp(workshopId, kCrWorkshopId) == 0;
        }
        return false;
    }

    // Backwards-compatible 4-argument overload used by existing callers/tests.
    inline bool MatchesExtra(Extra extra, int minPlayers, int maxPlayers, const char* workshopId)
    {
        return MatchesExtra(extra, minPlayers, maxPlayers, workshopId, "", '\0', nullptr);
    }

    // Case-insensitive (ASCII) substring match. An empty or null needle
    // matches everything.
    inline bool ContainsIgnoreCase(const char* haystack, const char* needle)
    {
        if (!needle || !*needle)
            return true;
        if (!haystack)
            return false;
        const size_t needleLength = std::strlen(needle);
        for (const char* start = haystack; *start; ++start)
        {
            size_t i = 0;
            while (i < needleLength && start[i] &&
                   Detail::Lower(start[i]) == Detail::Lower(needle[i]))
            {
                ++i;
            }
            if (i == needleLength)
                return true;
        }
        return false;
    }

    // A search matches the title the list shows (+0x20) or the map's file
    // name (+0x00), so both "Achilles" and "mpach" find the same map.
    inline bool MatchesSearch(const char* title, const char* fileName, const char* search)
    {
        return ContainsIgnoreCase(title, search) || ContainsIgnoreCase(fileName, search);
    }

    // Returns a 24-bit RGB color (0x00RRGGBB) for a stock map-list row based
    // on the MapEntry's mode character (+0x38), or 0 to leave the stock color
    // unchanged.
    inline uint32_t MapListModeColorRgb(char modeChar)
    {
        switch (Detail::Upper(modeChar))
        {
        case 'S': return 0x66E67A; // Strategy: readable HUD green
        case 'D': return 0xFF7060; // Deathmatch: coral red
        case 'K': return 0xFFD25A; // King of the Hill: gold
        case 'M': return 0x64CCFF; // Mission MPI: sky cyan
        case 'A': return 0xD88CFF; // Action MPI: violet
        default:  return 0;
        }
    }

    // Formats a readable fallback label when a multiplayer lobby advertises a
    // map not installed on the local machine: "<workshopId>/<mapFile>" for
    // Workshop maps, or "<mapFile>" when workshopId is empty or "0".
    // Returns false if mapFile is null/empty or outSize == 0.
    inline bool FormatUnknownLobbyMapName(const char* workshopId, const char* mapFile,
                                          char* out, size_t outSize)
    {
        if (!out || outSize == 0)
            return false;
        out[0] = '\0';
        if (!mapFile || !*mapFile)
            return false;

        const bool hasMod = workshopId && *workshopId && std::strcmp(workshopId, "0") != 0;
        int written = 0;
        if (hasMod)
            written = std::snprintf(out, outSize, "%s/%s", workshopId, mapFile);
        else
            written = std::snprintf(out, outSize, "%s", mapFile);
        return written > 0;
    }
}
}
