#pragma once

#include <string_view>
#include <string>
#include <cstdlib>
#include <cmath>
#include <cstdint>

namespace BZROpenShim::EngineFlameColor
{
    // Keep EXU's public 0..3 ABI; 4 and 5 are local texture variants.
    inline constexpr int Unspecified = -1;
    inline constexpr int RgbTag = 0x01000000;

    inline bool IsRgb(int color) { return (color & ~0x00FFFFFF) == RgbTag; }

    // Orange (CCA, 4) and blood-red (Black Dog, 5) have dedicated sprites only when
    // a mod ships them (Campaign Reimagined's exhaust_o / exhaust_bd rows). Without
    // them the flame is drawn as an RGB tint through the stock red/green/blue
    // sprites, so the faction colours work with stock files everywhere.
    inline constexpr int Rgb(int r, int g, int b) { return RgbTag | (r << 16) | (g << 8) | b; }
    inline constexpr int OrangeFallbackRgb = Rgb(255, 106, 20);   // CCA burnt orange
    inline constexpr int BlackDogFallbackRgb = Rgb(184, 16, 16);  // Black Dog blood red
    inline int FallbackRgb(int color)
    {
        if (color == 4) return OrangeFallbackRgb;
        if (color == 5) return BlackDogFallbackRgb;
        return color;
    }

    inline uint32_t TintVertex(uint32_t stock, uint32_t rgb)
    {
        return (stock & 0xFF000000u) | (rgb & 0x00FFFFFFu);
    }

    inline std::string_view Trim(std::string_view text)
    {
        const auto first = text.find_first_not_of(" \t\r\n");
        if (first == text.npos)
            return {};
        return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    }

    inline bool Equal(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            char c = a[i];
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c + ('a' - 'A'));
            if (c != b[i])
                return false;
        }
        return true;
    }

    inline int Parse(std::string_view value)
    {
        value = Trim(value);
        if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') &&
            value.back() == value.front())
            value = value.substr(1, value.size() - 2);
        constexpr std::string_view names[] = { "default", "blue", "red", "green", "orange", "blackdog" };
        for (int i = 0; i < 6; ++i)
            if (Equal(value, names[i]))
                return i;
        // Exact three-component normalized RGB. Never clamp typos into colors.
        const std::string numbers(value);
        const char* cursor = numbers.c_str();
        int rgb = RgbTag;
        for (int shift : {16, 8, 0})
        {
            char* end = nullptr;
            const float component = std::strtof(cursor, &end);
            if (end == cursor || !std::isfinite(component) || component < 0 || component > 1)
                return Unspecified;
            rgb |= static_cast<int>(component * 255.0f + 0.5f) << shift;
            if (shift && *end != ' ' && *end != '\t')
                return Unspecified;
            cursor = end;
        }
        if (!Trim(cursor).empty())
            return Unspecified;
        return rgb;
    }

    inline int ReadOdf(std::string_view text)
    {
        text = text.substr(0, text.find('\0'));
        bool hoverCraft = false;
        int color = Unspecified;
        while (!text.empty())
        {
            const auto end = text.find('\n');
            auto line = text.substr(0, end);
            text = end == text.npos ? std::string_view{} : text.substr(end + 1);
            // ODF comments may follow quoted values; ignore markers in quotes.
            char quote = 0;
            for (size_t i = 0; i < line.size(); ++i)
            {
                const char c = line[i];
                if (quote)
                {
                    if (c == quote)
                        quote = 0;
                }
                else if (c == '"' || c == '\'')
                    quote = c;
                else if (c == ';' || c == '#' ||
                         (c == '/' && i + 1 < line.size() && line[i + 1] == '/'))
                {
                    line = line.substr(0, i);
                    break;
                }
            }
            line = Trim(line);
            if (line.empty())
                continue;
            if (line.front() == '[')
            {
                const auto section = Trim(line.substr(1, line.size() - 2));
                hoverCraft = line.back() == ']' &&
                    (Equal(section, "hovercraftclass") || Equal(section, "hovercraft"));
                continue;
            }
            const auto equals = line.find('=');
            if (hoverCraft && equals != line.npos && Equal(Trim(line.substr(0, equals)), "flamecolor"))
                color = Parse(line.substr(equals + 1));
        }
        return color;
    }

    inline int Select(int exu, int odf, bool factionEnabled, char faction)
    {
        if (exu > 0 && exu <= 3)
            return exu;
        if ((odf >= 0 && odf <= 5) || IsRgb(odf))
            return odf;
        if (factionEnabled)
        {
            switch (faction)
            {
            case 'a': return 1;
            case 's': return 4;
            case 'c': return 3;
            case 'b': return 5;
            }
        }
        return 0;
    }

    // Sprite-table names tried, in order, for each texture colour (1..5). The
    // flame code resolves the first one present; the stress check expects the
    // handle it uses to name that same first-present candidate. RGB colours
    // render their first pass through the red manager. Stock (0) and invalid
    // colours have none.
    inline const char* const* CandidateNames(int color, size_t& count)
    {
        static const char* const blue[] = { "exhaust_b.0", "exhaust_b", "bflame.0", "bflame" };
        static const char* const red[] = { "exhaust_r.0", "exhaust_r", "rflame.0", "rflame" };
        static const char* const green[] = { "exhaust_g.0", "exhaust_g", "gflame.0", "gflame" };
        // Campaign Reimagined's palette-separated variants first; the generic
        // aliases remain as fallbacks for compatible add-ons.
        static const char* const orange[] = {
            "cr_exhaust_cca.0", "cr_exhaust_cca", "exhaust_o.0", "exhaust_o", "oflame.0", "oflame" };
        static const char* const blackDog[] = {
            "cr_exhaust_blackdog.0", "cr_exhaust_blackdog", "exhaust_bd.0", "exhaust_bd", "bdflame.0", "bdflame" };
        if (IsRgb(color))
            color = 2;
        switch (color)
        {
        case 1: count = sizeof(blue) / sizeof(blue[0]); return blue;
        case 2: count = sizeof(red) / sizeof(red[0]); return red;
        case 3: count = sizeof(green) / sizeof(green[0]); return green;
        case 4: count = sizeof(orange) / sizeof(orange[0]); return orange;
        case 5: count = sizeof(blackDog) / sizeof(blackDog[0]); return blackDog;
        }
        count = 0;
        return nullptr;
    }

    // Verdict of one [FLAME-CHECK] line (mode stress / OPENSHIM_ASSERT_JET_FLAMES).
    // `sprite` is the live sprite-table name at the handle the routed manager
    // draws with; `expected` is the first candidate present in the live table
    // (null when none is, where the designed fallback is the stock manager).
    // A colour-id check alone passed #1124, whose stale blue handle named
    // exhaust_r.0, so a coloured route passes only when the names agree.
    struct FlameCheck
    {
        int finalColor = 0;
        int exuColor = 0;
        int odfColor = Unspecified;
        bool factionEnabled = false;
        char faction = 0;
        bool usedStockManager = false;
        const char* sprite = nullptr;
        const char* expected = nullptr;
    };

    inline bool FlameCheckPasses(const FlameCheck& check)
    {
        if (check.finalColor == 0)
        {
            const bool overridden = check.exuColor > 0 || check.odfColor != Unspecified;
            const bool tinted = check.faction == 'a' || check.faction == 'c' || check.faction == 'b';
            return !(check.factionEnabled && !overridden && tinted);
        }
        if (!check.expected)
            return check.usedStockManager;
        return check.sprite && Equal(check.sprite, check.expected);
    }

    // Draw-time validate-on-use of a cached flame handle. `live` is the live
    // sprite-table name at the handle (null when the handle is outside the
    // table); `recorded` is the candidate it was resolved from. An unreadable
    // table is never stale: keep drawing rather than fall back spuriously.
    inline bool FlameHandleStale(bool tableReadable, const char* live, const char* recorded)
    {
        if (!tableReadable || !recorded)
            return false;
        return !live || !Equal(live, recorded);
    }
}
