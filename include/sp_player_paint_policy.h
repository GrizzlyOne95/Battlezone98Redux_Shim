#pragma once
// Pure policy of single-player player paint (Docs/SP_PLAYER_PAINT.md):
// the variant table, the stock material -> mask table, and the clone naming
// src/patches/sp_player_paint.cpp uses. No Ogre or engine access; host tested.
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>

namespace BZROpenShim::SpPlayerPaint
{
    // One paint choice. rgba feeds the shader's teamPaint uniform:
    // a > 1.5 turns paint on; rgb is the solid sRGB colour (rgb = 0 would be
    // camo, which OpenShim's single-channel masks cannot carry).
    // Add a row here (and to the Options row values) to offer a new paint.
    struct Variant
    {
        const char* key;    // [SinglePlayer] PlayerPaint value, clone suffix
        float rgba[4];
    };

    // The co-op tints of Campaign Reimagined's CRTeamSkins.lua (t2, t3, t4).
    inline constexpr Variant kVariants[] = {
        { "t2", { 0.80f, 0.18f, 0.12f, 2.0f } },  // red
        { "t3", { 0.20f, 0.38f, 0.85f, 2.0f } },  // blue
        { "t4", { 0.90f, 0.68f, 0.12f, 2.0f } },  // gold
    };

    // Null for "stock", empty, or an unknown key.
    inline const Variant* FindVariant(std::string_view key)
    {
        for (const Variant& v : kVariants)
        {
            const size_t n = std::strlen(v.key);
            if (key.size() != n)
                continue;
            bool same = true;
            for (size_t i = 0; i < n && same; ++i)
            {
                char c = key[i];
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                same = c == v.key[i];
            }
            if (same)
                return &v;
        }
        return nullptr;
    }

    struct MaskEntry
    {
        const char* material;  // stock material name, lower case
        const char* mask;      // BC4 mask file in openshim/renderer/enhanced
    };

    inline constexpr MaskEntry kMasks[] = {
#include "sp_player_paint_masks.inc"
    };

    // Marks every clone this feature makes: <source>@ospaint_<variant key>.
    inline constexpr std::string_view kCloneTag = "@ospaint_";

    inline bool IsPaintClone(std::string_view name)
    {
        return name.find(kCloneTag) != std::string_view::npos;
    }

    // The material name before any paint suffix.
    inline std::string_view StripPaintSuffix(std::string_view name)
    {
        const size_t at = name.find(kCloneTag);
        return at == std::string_view::npos ? name : name.substr(0, at);
    }

    inline std::string CloneName(std::string_view current, const Variant& variant)
    {
        std::string out(StripPaintSuffix(current));
        out += kCloneTag;
        out += variant.key;
        return out;
    }

    // The clone of `current` for `variant` is already on the sub-entity:
    // ours, or GPU skinning's clone of ours.
    inline bool PaintedWith(std::string_view current, const Variant& variant)
    {
        const size_t at = current.find(kCloneTag);
        return at != std::string_view::npos && current.substr(at + kCloneTag.size()) == variant.key;
    }

    namespace Detail
    {
        inline bool EatPrefix(std::string_view& s, std::string_view prefix)
        {
            if (s.size() <= prefix.size() || s.substr(0, prefix.size()) != prefix)
                return false;
            s.remove_prefix(prefix.size());
            return true;
        }

        inline bool EatSuffix(std::string_view& s, std::string_view suffix)
        {
            if (s.size() <= suffix.size() || s.substr(s.size() - suffix.size()) != suffix)
                return false;
            s.remove_suffix(suffix.size());
            return true;
        }

        // CR's team profile segment, "_team<digits>_<word>" (team2_nsdf).
        inline bool EatTeamProfile(std::string_view& s)
        {
            const size_t at = s.rfind("_team");
            if (at == std::string_view::npos || at == 0)
                return false;
            size_t i = at + 5;
            const size_t digits = i;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9')
                ++i;
            if (i == digits || i >= s.size() || s[i] != '_' || i + 1 >= s.size())
                return false;
            for (size_t j = i + 1; j < s.size(); ++j)
            {
                const char c = s[j];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
                    return false;
            }
            s = s.substr(0, at);
            return true;
        }
    }

    // Stock material name behind a sub-entity's current material: drops the
    // GPU-skinning clone path ("OpenShim/GpuSkin/<gen>/<tag>/<source>"), any
    // paint suffix, Campaign Reimagined's "_tm" team twin suffix, and CR's
    // runtime craft skin ("campaignReimagined_rt_<material>_<profile>_<occupied|
    // empty>", Scripts/RuntimeEnhancements.lua), which CR puts on a craft when
    // its pilot state changes, e.g. on boarding.
    inline std::string_view SourceKey(std::string_view current)
    {
        const size_t slash = current.rfind('/');
        if (slash != std::string_view::npos)
            current = current.substr(slash + 1);
        current = StripPaintSuffix(current);
        Detail::EatSuffix(current, "_tm");
        if (Detail::EatPrefix(current, "campaignReimagined_rt_"))
        {
            Detail::EatPrefix(current, "rt_");
            if (Detail::EatSuffix(current, "_occupied") || Detail::EatSuffix(current, "_empty"))
                Detail::EatSuffix(current, "_neutral") || Detail::EatTeamProfile(current);
        }
        // CR may have skinned the "_tm" twin itself.
        Detail::EatSuffix(current, "_tm");
        return current;
    }

    // The OpenShim mask for a stock material (case-insensitive), or null.
    inline const char* FindMask(std::string_view key)
    {
        for (const MaskEntry& e : kMasks)
        {
            const size_t n = std::strlen(e.material);
            if (key.size() != n)
                continue;
            bool same = true;
            for (size_t i = 0; i < n && same; ++i)
            {
                char c = key[i];
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                same = c == e.material[i];
            }
            if (same)
                return e.mask;
        }
        return nullptr;
    }

    // Paint applies to en-high techniques only (en-high, en-high-pssm,
    // en-high-noshadow): the only ones whose programs declare teamPaint.
    inline bool IsPaintScheme(std::string_view scheme)
    {
        return scheme.substr(0, 7) == "en-high";
    }

    // True when a map INI's customtags names co-op ("coop" or "co-op"), the
    // tag CR's co-op ports and other co-op missions carry (Skirmish uses the
    // same rule). Player paint stays off in those network games.
    inline bool IsCoopMapIni(std::string_view ini)
    {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
        const auto trim = [](std::string_view s) {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
                s.remove_prefix(1);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
                s.remove_suffix(1);
            return s;
        };
        while (!ini.empty())
        {
            const size_t end = ini.find('\n');
            std::string_view line = ini.substr(0, end);
            ini = end == std::string_view::npos ? std::string_view{} : ini.substr(end + 1);
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;
            const std::string_view key = trim(line.substr(0, eq));
            constexpr std::string_view kKey = "customtags";
            if (key.size() != kKey.size())
                continue;
            bool same = true;
            for (size_t i = 0; i < key.size() && same; ++i)
                same = lower(key[i]) == kKey[i];
            if (!same)
                continue;
            std::string value(trim(line.substr(eq + 1)));
            for (char& c : value)
                c = lower(c);
            if (value.find("coop") != std::string::npos || value.find("co-op") != std::string::npos)
                return true;
        }
        return false;
    }
}
