#pragma once
// Does a unit's own ODF already throw authored death pieces? Chunk mods (the
// "Explosion Chunks" Workshop item and campaigns that bundle it) point
// xplDetonate/explosionName at a quakeblast whose quakeClass is a piece of the
// wreck. OpenShim's generated pieces would then be a second set on top.
// Text in, answer out; no engine access, so the tests run anywhere.

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>

namespace BZROpenShim::OwnDeathPieces
{
    inline char Lower(char c)
    {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    inline bool EqualsNoCase(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (Lower(a[i]) != Lower(b[i]))
                return false;
        return true;
    }

    inline std::string_view Trim(std::string_view s)
    {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
            s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.remove_suffix(1);
        return s;
    }

    // First value of `key` in [section], unquoted and without a // comment.
    // Empty when absent. NULL counts as absent, as it does in the engine.
    inline std::string Value(std::string_view text, std::string_view section, std::string_view key)
    {
        bool inside = false;
        while (!text.empty())
        {
            const size_t end = text.find_first_of("\r\n");
            std::string_view line = text.substr(0, end);
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
            line = Trim(line.substr(0, line.find("//")));
            if (line.empty())
                continue;
            if (line.front() == '[')
            {
                inside = EqualsNoCase(Trim(line.substr(1, line.find(']') - 1)), section);
                continue;
            }
            const size_t equals = line.find('=');
            if (!inside || equals == std::string_view::npos || !EqualsNoCase(Trim(line.substr(0, equals)), key))
                continue;
            std::string_view value = Trim(line.substr(equals + 1));
            if (!value.empty() && value.front() == '"')
            {
                value.remove_prefix(1);
                value = Trim(value.substr(0, value.find('"')));
            }
            return EqualsNoCase(value, "NULL") ? std::string() : std::string(value);
        }
        return {};
    }

    // An explosion ODF that throws at least one piece. Pieces are grenades or
    // spray bombs. Stock shock waves (xbmbxpl, xpltrsa) are quakeblasts as
    // well, but theirs is a "seismic" ordnance and leaves no wreck.
    // readOdf(name, out) -> bool loads "<name>.odf".
    template <typename ReadOdf>
    bool ExplosionThrowsPieces(std::string_view explosionOdf, ReadOdf&& readOdf)
    {
        if (!EqualsNoCase(Value(explosionOdf, "ExplosionClass", "classLabel"), "quakeblast") ||
            std::atoi(Value(explosionOdf, "QuakeBlastClass", "quakeCount").c_str()) <= 0)
        {
            return false;
        }
        const std::string piece = Value(explosionOdf, "QuakeBlastClass", "quakeClass");
        std::string text;
        if (piece.empty() || !readOdf(piece, text))
            return false;
        const std::string label = Value(text, "OrdnanceClass", "classLabel");
        return EqualsNoCase(label, "grenade") || EqualsNoCase(label, "spraybomb");
    }

    template <typename ReadOdf>
    bool UnitThrowsPieces(const std::string& unit, ReadOdf&& readOdf)
    {
        std::string unitText;
        if (unit.empty() || !readOdf(unit, unitText))
            return false;
        const std::string explosions[] = {
            Value(unitText, "CraftClass", "xplDetonate"),
            Value(unitText, "GameObjectClass", "explosionName"),
        };
        for (const std::string& name : explosions)
        {
            std::string text;
            if (!name.empty() && readOdf(name, text) && ExplosionThrowsPieces(text, readOdf))
                return true;
        }
        return false;
    }
}
