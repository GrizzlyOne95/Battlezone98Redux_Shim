#pragma once
// Pure policy of single-player player paint (Docs/SP_PLAYER_PAINT.md):
// the variant table, the stock material -> mask table, and the clone naming
// src/patches/sp_player_paint.cpp uses. No Ogre or engine access; host tested.
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>

#include "coop_map_policy.h"

namespace BZROpenShim::SpPlayerPaint
{
    // The co-op-map INI rule moved to coop_map_policy.h (shared with the
    // co-op turbo/reticle gates); kept visible under this namespace.
    using CoopMapPolicy::IsCoopMapIni;
    // One paint choice.
    //   pattern == nullptr : solid paint; rgba = { r, g, b, 2.0 } (sRGB tint).
    //   pattern != nullptr : 4-colour pattern; rgba = { 0, 0, 0, 3.0 },
    //                        pattern = tiling RGBA weight DDS filename,
    //                        pal[0..3] = sRGB palette colours (pal[0][3] = UV
    //                        tile scale, pal[1][3] = brightness gain).
    // Add a row here to offer a new solid colour or pattern palette.
    struct Variant
    {
        const char* key;       // [SinglePlayer] PlayerPaint value, clone suffix
        const char* label;     // UI display label
        const char* pattern;   // nullptr for solid; DDS name for pattern
        float rgba[4];
        float pal[4][4];
    };

    // A clone with the paint switched off (alpha 0: the shader skips it).
    inline constexpr Variant kPaintOff{ "off", "", nullptr, { 0.0f, 0.0f, 0.0f, 0.0f }, {} };

    inline constexpr const char* kCamoPatternTex = "openshim_pattern_camo.dds";
    inline constexpr const char* kWoodlandPatternTex = "openshim_pattern_woodland.dds";
    inline constexpr const char* kSplinterPatternTex = "openshim_pattern_splinter.dds";
    inline constexpr const char* kTigerPatternTex = "openshim_pattern_tiger.dds";

    // First set: 8 solid colours (t2/t3/t4 keep Campaign Reimagined's co-op
    // guest tints for backward compatibility) + 4 camo patterns (Digital,
    // Woodland, Splinter, Tiger Stripe) in 5 colour palettes each.
    inline constexpr Variant kVariants[] = {
        // ---- Solid colours (8) ----
        { "t2",    "Red",           nullptr, { 0.80f, 0.18f, 0.12f, 2.0f }, {} },
        { "t3",    "Blue",          nullptr, { 0.20f, 0.38f, 0.85f, 2.0f }, {} },
        { "t4",    "Gold",          nullptr, { 0.90f, 0.68f, 0.12f, 2.0f }, {} },
        { "olive", "Olive",         nullptr, { 0.36f, 0.45f, 0.24f, 2.0f }, {} },
        { "sand",  "Sand",          nullptr, { 0.76f, 0.65f, 0.44f, 2.0f }, {} },
        { "white", "Arctic White",  nullptr, { 0.86f, 0.88f, 0.90f, 2.0f }, {} },
        { "slate", "Slate Grey",    nullptr, { 0.32f, 0.36f, 0.42f, 2.0f }, {} },
        { "black", "Stealth Black", nullptr, { 0.14f, 0.15f, 0.17f, 2.0f }, {} },

        // ---- Digital Camo palettes (5) ----
        { "camo_green", "Digital Green", kCamoPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.035f, 0.095f, 0.050f, 1.0f },
            { 0.095f, 0.115f, 0.100f, 1.0f },
            { 0.140f, 0.200f, 0.105f, 0.0f },
            { 0.210f, 0.265f, 0.145f, 0.0f },
        } },
        { "camo_desert", "Digital Desert", kCamoPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.200f, 0.150f, 0.100f, 1.0f },
            { 0.320f, 0.250f, 0.170f, 1.0f },
            { 0.460f, 0.390f, 0.280f, 0.0f },
            { 0.620f, 0.550f, 0.420f, 0.0f },
        } },
        { "camo_arctic", "Digital Arctic", kCamoPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.220f, 0.250f, 0.290f, 1.0f },
            { 0.420f, 0.460f, 0.500f, 1.0f },
            { 0.640f, 0.680f, 0.720f, 0.0f },
            { 0.820f, 0.850f, 0.880f, 0.0f },
        } },
        { "camo_urban", "Digital Urban", kCamoPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.080f, 0.090f, 0.100f, 1.0f },
            { 0.180f, 0.190f, 0.210f, 1.0f },
            { 0.320f, 0.340f, 0.360f, 0.0f },
            { 0.480f, 0.500f, 0.520f, 0.0f },
        } },
        { "camo_night", "Digital Night", kCamoPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.030f, 0.040f, 0.060f, 1.0f },
            { 0.070f, 0.090f, 0.130f, 1.0f },
            { 0.120f, 0.150f, 0.210f, 0.0f },
            { 0.190f, 0.220f, 0.280f, 0.0f },
        } },

        // ---- Woodland Camo palettes (5) ----
        { "woodland_green", "Woodland Green", kWoodlandPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.035f, 0.095f, 0.050f, 1.0f },
            { 0.095f, 0.115f, 0.100f, 1.0f },
            { 0.140f, 0.200f, 0.105f, 0.0f },
            { 0.210f, 0.265f, 0.145f, 0.0f },
        } },
        { "woodland_desert", "Woodland Desert", kWoodlandPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.200f, 0.150f, 0.100f, 1.0f },
            { 0.320f, 0.250f, 0.170f, 1.0f },
            { 0.460f, 0.390f, 0.280f, 0.0f },
            { 0.620f, 0.550f, 0.420f, 0.0f },
        } },
        { "woodland_arctic", "Woodland Arctic", kWoodlandPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.220f, 0.250f, 0.290f, 1.0f },
            { 0.420f, 0.460f, 0.500f, 1.0f },
            { 0.640f, 0.680f, 0.720f, 0.0f },
            { 0.820f, 0.850f, 0.880f, 0.0f },
        } },
        { "woodland_urban", "Woodland Urban", kWoodlandPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.080f, 0.090f, 0.100f, 1.0f },
            { 0.180f, 0.190f, 0.210f, 1.0f },
            { 0.320f, 0.340f, 0.360f, 0.0f },
            { 0.480f, 0.500f, 0.520f, 0.0f },
        } },
        { "woodland_night", "Woodland Night", kWoodlandPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.030f, 0.040f, 0.060f, 1.0f },
            { 0.070f, 0.090f, 0.130f, 1.0f },
            { 0.120f, 0.150f, 0.210f, 0.0f },
            { 0.190f, 0.220f, 0.280f, 0.0f },
        } },

        // ---- Splinter Camo palettes (5) ----
        { "splinter_green", "Splinter Green", kSplinterPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.035f, 0.095f, 0.050f, 1.0f },
            { 0.095f, 0.115f, 0.100f, 1.0f },
            { 0.140f, 0.200f, 0.105f, 0.0f },
            { 0.210f, 0.265f, 0.145f, 0.0f },
        } },
        { "splinter_desert", "Splinter Desert", kSplinterPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.200f, 0.150f, 0.100f, 1.0f },
            { 0.320f, 0.250f, 0.170f, 1.0f },
            { 0.460f, 0.390f, 0.280f, 0.0f },
            { 0.620f, 0.550f, 0.420f, 0.0f },
        } },
        { "splinter_arctic", "Splinter Arctic", kSplinterPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.220f, 0.250f, 0.290f, 1.0f },
            { 0.420f, 0.460f, 0.500f, 1.0f },
            { 0.640f, 0.680f, 0.720f, 0.0f },
            { 0.820f, 0.850f, 0.880f, 0.0f },
        } },
        { "splinter_urban", "Splinter Urban", kSplinterPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.080f, 0.090f, 0.100f, 1.0f },
            { 0.180f, 0.190f, 0.210f, 1.0f },
            { 0.320f, 0.340f, 0.360f, 0.0f },
            { 0.480f, 0.500f, 0.520f, 0.0f },
        } },
        { "splinter_night", "Splinter Night", kSplinterPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.030f, 0.040f, 0.060f, 1.0f },
            { 0.070f, 0.090f, 0.130f, 1.0f },
            { 0.120f, 0.150f, 0.210f, 0.0f },
            { 0.190f, 0.220f, 0.280f, 0.0f },
        } },

        // ---- Tiger Stripe palettes (5) ----
        { "tiger_green", "Tiger Green", kTigerPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.035f, 0.095f, 0.050f, 1.0f },
            { 0.095f, 0.115f, 0.100f, 1.0f },
            { 0.140f, 0.200f, 0.105f, 0.0f },
            { 0.210f, 0.265f, 0.145f, 0.0f },
        } },
        { "tiger_desert", "Tiger Desert", kTigerPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.200f, 0.150f, 0.100f, 1.0f },
            { 0.320f, 0.250f, 0.170f, 1.0f },
            { 0.460f, 0.390f, 0.280f, 0.0f },
            { 0.620f, 0.550f, 0.420f, 0.0f },
        } },
        { "tiger_arctic", "Tiger Arctic", kTigerPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.220f, 0.250f, 0.290f, 1.0f },
            { 0.420f, 0.460f, 0.500f, 1.0f },
            { 0.640f, 0.680f, 0.720f, 0.0f },
            { 0.820f, 0.850f, 0.880f, 0.0f },
        } },
        { "tiger_urban", "Tiger Urban", kTigerPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.080f, 0.090f, 0.100f, 1.0f },
            { 0.180f, 0.190f, 0.210f, 1.0f },
            { 0.320f, 0.340f, 0.360f, 0.0f },
            { 0.480f, 0.500f, 0.520f, 0.0f },
        } },
        { "tiger_night", "Tiger Night", kTigerPatternTex, { 0.0f, 0.0f, 0.0f, 3.0f }, {
            { 0.030f, 0.040f, 0.060f, 1.0f },
            { 0.070f, 0.090f, 0.130f, 1.0f },
            { 0.120f, 0.150f, 0.210f, 0.0f },
            { 0.190f, 0.220f, 0.280f, 0.0f },
        } },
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
        // Campaign Reimagined's co-op team paint (<material>@crteam_<key>).
        current = current.substr(0, current.find("@crteam_"));
        Detail::EatSuffix(current, "_tm");
        if (Detail::EatPrefix(current, "campaignReimagined_rt_"))
        {
            Detail::EatPrefix(current, "rt_");
            if (Detail::EatSuffix(current, "_occupied") || Detail::EatSuffix(current, "_empty"))
                Detail::EatSuffix(current, "_neutral") || Detail::EatTeamProfile(current);
            // Made from a co-op team paint: CR writes its '@' as '_' here.
            current = current.substr(0, current.find("_crteam_"));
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

    // Canonical hull/suit key from a mask filename ("openshim_paint_avtank.dds" -> "avtank").
    inline std::string_view HullKeyFromMaskFile(std::string_view maskFile)
    {
        Detail::EatPrefix(maskFile, "openshim_paint_");
        Detail::EatSuffix(maskFile, ".dds");
        return maskFile;
    }

    // Canonical hull/suit key for a sub-entity's current material name, or empty if unmasked.
    inline std::string_view HullKeyForMaterial(std::string_view currentMaterial)
    {
        const char* const mask = FindMask(SourceKey(currentMaterial));
        return mask ? HullKeyFromMaskFile(mask) : std::string_view{};
    }

    // ---- Customize Ship screen policy (finishes, palettes, ship catalog) ----
    enum class FinishKind : size_t
    {
        Stock = 0,
        Solid = 1,
        Digital = 2,
        Woodland = 3,
        Splinter = 4,
        Tiger = 5,
        Count = 6,
    };

    struct FinishEntry
    {
        FinishKind kind;
        const char* label;
        const char* keyPrefix; // nullptr for Stock/Solid; e.g. "camo_" for Digital
    };

    inline constexpr FinishEntry kFinishes[] = {
        { FinishKind::Stock,    "Stock",        nullptr },
        { FinishKind::Solid,    "Solid",        nullptr },
        { FinishKind::Digital,  "Digital",      "camo_" },
        { FinishKind::Woodland, "Woodland",     "woodland_" },
        { FinishKind::Splinter, "Splinter",     "splinter_" },
        { FinishKind::Tiger,    "Tiger Stripe", "tiger_" },
    };

    struct ColorChoice
    {
        const char* key;   // variant key for Solid, or suffix for patterns
        const char* label;
    };

    inline constexpr ColorChoice kSolidColors[] = {
        { "t2",    "Red" },
        { "t3",    "Blue" },
        { "t4",    "Gold" },
        { "olive", "Olive" },
        { "sand",  "Sand" },
        { "white", "Arctic White" },
        { "slate", "Slate Grey" },
        { "black", "Stealth Black" },
    };

    inline constexpr ColorChoice kCamoPalettes[] = {
        { "green",  "Green" },
        { "desert", "Desert" },
        { "arctic", "Arctic" },
        { "urban",  "Urban" },
        { "night",  "Night" },
    };

    inline constexpr size_t kFinishCount = sizeof(kFinishes) / sizeof(kFinishes[0]);
    inline constexpr size_t kSolidColorCount = sizeof(kSolidColors) / sizeof(kSolidColors[0]);
    inline constexpr size_t kCamoPaletteCount = sizeof(kCamoPalettes) / sizeof(kCamoPalettes[0]);

    inline size_t ColorCountForFinish(FinishKind finish)
    {
        if (finish == FinishKind::Stock)
            return 0;
        return finish == FinishKind::Solid ? kSolidColorCount : kCamoPaletteCount;
    }

    inline const char* ColorLabelForFinish(FinishKind finish, size_t colorIndex)
    {
        if (finish == FinishKind::Solid)
            return colorIndex < kSolidColorCount ? kSolidColors[colorIndex].label : "";
        if (finish >= FinishKind::Digital && finish < FinishKind::Count)
            return colorIndex < kCamoPaletteCount ? kCamoPalettes[colorIndex].label : "";
        return "Default";
    }

    inline std::string VariantKeyForFinishAndColor(FinishKind finish, size_t colorIndex)
    {
        if (finish == FinishKind::Stock)
            return "stock";
        if (finish == FinishKind::Solid)
            return colorIndex < kSolidColorCount ? std::string(kSolidColors[colorIndex].key) : std::string("t2");
        const size_t fi = static_cast<size_t>(finish);
        if (fi < kFinishCount && kFinishes[fi].keyPrefix)
        {
            const size_t ci = colorIndex < kCamoPaletteCount ? colorIndex : 0;
            return std::string(kFinishes[fi].keyPrefix) + kCamoPalettes[ci].key;
        }
        return "stock";
    }

    inline void SplitVariantKey(std::string_view key, FinishKind& finishOut, size_t& colorOut)
    {
        finishOut = FinishKind::Stock;
        colorOut = 0;
        const Variant* const v = FindVariant(key);
        if (!v)
            return;
        if (!v->pattern)
        {
            finishOut = FinishKind::Solid;
            for (size_t i = 0; i < kSolidColorCount; ++i)
            {
                if (std::strcmp(kSolidColors[i].key, v->key) == 0)
                {
                    colorOut = i;
                    return;
                }
            }
            return;
        }
        const std::string_view vk(v->key);
        for (size_t fi = static_cast<size_t>(FinishKind::Digital); fi < kFinishCount; ++fi)
        {
            const std::string_view prefix(kFinishes[fi].keyPrefix);
            if (vk.size() > prefix.size() && vk.substr(0, prefix.size()) == prefix)
            {
                finishOut = kFinishes[fi].kind;
                const std::string_view suffix = vk.substr(prefix.size());
                for (size_t ci = 0; ci < kCamoPaletteCount; ++ci)
                {
                    if (suffix == kCamoPalettes[ci].key)
                    {
                        colorOut = ci;
                        return;
                    }
                }
                return;
            }
        }
    }

    inline const char* LabelForVariantKey(std::string_view key)
    {
        const Variant* const v = FindVariant(key);
        return v ? v->label : "Stock";
    }

    enum class ShipSide : size_t
    {
        Nsdf = 0,
        Cca = 1,
        BlackDogs = 2,
        Cra = 3,
        Count = 4,
    };

    inline constexpr const char* kSideLabels[static_cast<size_t>(ShipSide::Count)] = {
        "NSDF", "CCA", "Black Dogs", "CRA"
    };

    struct ShipEntry
    {
        ShipSide side;
        const char* name;
        const char* meshStem; // passed to VehiclePreview::Show
        const char* hullKey;  // [SinglePlayerPaintOverrides] key (from openshim_paint_<hullKey>.dds)
    };

    // Standard craft classes + pilots on foot for all 4 sides. The NSDF and
    // CCA nicknames are the stock ones (netveh.odf and the unit .inf files).
    inline constexpr ShipEntry kShipCatalog[] = {
        // ---- NSDF ----
        { ShipSide::Nsdf, "Pilot",               "aspilo", "aspilo" },
        { ShipSide::Nsdf, "Razor",               "avfigh", "avfigh" },
        { ShipSide::Nsdf, "Bobcat",              "avltnk", "avltnk" },
        { ShipSide::Nsdf, "Grizzly",             "avtank", "avtank" },
        { ShipSide::Nsdf, "Wolverine",           "avrckt", "avrckt" },
        { ShipSide::Nsdf, "Thunderbolt",         "avhraz", "avhraz" },
        { ShipSide::Nsdf, "Sasquatch",           "avwalk", "avwalk" },
        { ShipSide::Nsdf, "Scavenger",           "avscav", "avscav" },
        { ShipSide::Nsdf, "Hauler",              "avhaul", "avhaul" },
        { ShipSide::Nsdf, "Rat Pack",            "avapc",  "avapc"  },
        { ShipSide::Nsdf, "Mine Layer",          "avmine", "avmine" },
        { ShipSide::Nsdf, "Longbow",             "avartl", "avartl" },
        { ShipSide::Nsdf, "Badger",              "avturr", "avturr" },
        { ShipSide::Nsdf, "Constructor",         "avcnst", "avcnst" },
        { ShipSide::Nsdf, "Mobile Unit Factory", "avmuf",  "avmuf"  },
        { ShipSide::Nsdf, "Armory",              "avslf",  "avslf"  },
        { ShipSide::Nsdf, "Recycler",            "avrecy", "avrecy" },

        // ---- CCA ----
        { ShipSide::Cca, "Pilot",       "sspilo", "sspilo" },
        { ShipSide::Cca, "Flanker",     "svfigh", "svfigh" },
        { ShipSide::Cca, "Stoli",       "svltnk", "svltnk" },
        { ShipSide::Cca, "Czar",        "svtank", "svtank" },
        { ShipSide::Cca, "Tusker",      "svrckt", "svrckt" },
        { ShipSide::Cca, "Grendel",     "svhraz", "svhraz" },
        { ShipSide::Cca, "Golem",       "svwalk", "svwalk" },
        { ShipSide::Cca, "Scavenger",   "svscav", "svscav" },
        { ShipSide::Cca, "Tug",         "svhaul", "svhaul" },
        { ShipSide::Cca, "APC",         "svapc",  "svapc"  },
        { ShipSide::Cca, "Mine Layer",  "svmine", "svmine" },
        { ShipSide::Cca, "Cannoneer",   "svartl", "svartl" },
        { ShipSide::Cca, "Turret",      "svturr", "svturr" },
        { ShipSide::Cca, "Constructor", "svcnst", "svcnst" },
        { ShipSide::Cca, "Factory",     "svmuf",  "svmuf"  },
        { ShipSide::Cca, "Armory",      "svslf",  "svslf"  },
        { ShipSide::Cca, "Recycler",    "svrecy", "svrecy" },

        // ---- Black Dogs ----
        { ShipSide::BlackDogs, "Pilot",       "bspilo", "bdspilo" },
        { ShipSide::BlackDogs, "Heavy Pilot", "bsheav", "bdspilo" },
        { ShipSide::BlackDogs, "Scout",       "bvraz",  "bvraz"   },
        { ShipSide::BlackDogs, "Light Tank",  "bvltnk", "bvltnk"  },
        { ShipSide::BlackDogs, "Bulldog",     "bvtank", "bvtank"  },
        { ShipSide::BlackDogs, "Rocket Tank", "bvrckt", "bvrckt"  },
        { ShipSide::BlackDogs, "Bomber",      "bvhraz", "bvhraz"  },
        { ShipSide::BlackDogs, "Minotaur",    "bvwalk", "bvwalk"  },
        { ShipSide::BlackDogs, "Scavenger",   "bvscav", "bvscav"  },
        { ShipSide::BlackDogs, "Tug",         "bvhaul", "bvhaul"  },
        { ShipSide::BlackDogs, "APC",         "bvapc",  "bvapc"   },
        { ShipSide::BlackDogs, "Mine Layer",  "bvmine", "bvmine"  },
        { ShipSide::BlackDogs, "Howitzer",    "bvartl", "bvartl"  },
        { ShipSide::BlackDogs, "Turret",      "bvturr", "bvturr"  },
        { ShipSide::BlackDogs, "Constructor", "bvcnst", "bvcnst"  },
        { ShipSide::BlackDogs, "Factory",     "bvmuf",  "bvmuf"   },
        { ShipSide::BlackDogs, "Armory",      "bvslf",  "bvslf"   },
        { ShipSide::BlackDogs, "Recycler",    "bvrecy", "bvrecy"  },

        // ---- CRA ----
        { ShipSide::Cra, "Pilot",       "cspilo", "cspilo" },
        { ShipSide::Cra, "Scout",       "cvfigh", "cvfigh" },
        { ShipSide::Cra, "Light Tank",  "cvltnk", "cvltnk" },
        { ShipSide::Cra, "Tank",        "cvtnk",  "cvtnk"  },
        { ShipSide::Cra, "Heavy Tank",  "cvhtnk", "cvhtnk" },
        { ShipSide::Cra, "Rocket Tank", "cvrckt", "cvrckt" },
        { ShipSide::Cra, "Bomber",      "cvhraz", "cvhraz" },
        { ShipSide::Cra, "Walker",      "cvwalk", "cvwalk" },
        { ShipSide::Cra, "Scavenger",   "cvscav", "cvscav" },
        { ShipSide::Cra, "Tug",         "cvhaul", "cvhaul" },
        { ShipSide::Cra, "APC",         "cvapc",  "cvapc"  },
        { ShipSide::Cra, "Mine Layer",  "cvmine", "cvmine" },
        { ShipSide::Cra, "Howitzer",    "cvartl", "cvartl" },
        { ShipSide::Cra, "Turret",      "cvturr", "cvturr" },
        { ShipSide::Cra, "Constructor", "cvcnst", "cvcnst" },
        { ShipSide::Cra, "Factory",     "cvmuf",  "cvmuf"  },
        { ShipSide::Cra, "Armory",      "cvslf",  "cvslf"  },
        { ShipSide::Cra, "Recycler",    "cvrecy", "cvrecy" },
    };

    inline constexpr size_t kShipCatalogCount = sizeof(kShipCatalog) / sizeof(kShipCatalog[0]);

}
