#pragma once

// [Graphics] AntiAliasing: one Options row in place of three settings that
// interact (Ogre.cfg FSAA, [DX11Enhanced] FXAA, [DX11Enhanced] TemporalAA).
// Auto (or an absent/unknown value) keeps the legacy keys and Ogre.cfg as they
// are; any other mode decides all three, so a contradictory mix (TAA under
// MSAA, FXAA on top of MSAA) cannot be selected. Header-only for the tests.

#include <cctype>
#include <string_view>

namespace BZROpenShim::AntiAliasing
{
    enum class Mode
    {
        Auto = 0,
        Off,
        Fxaa,
        Msaa2,
        Msaa4,
        Msaa8,
        Taa,
    };

    inline bool EqualsNoCase(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        return true;
    }

    inline Mode ParseMode(std::string_view value)
    {
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) value.remove_suffix(1);
        if (EqualsNoCase(value, "off") || value == "0") return Mode::Off;
        if (EqualsNoCase(value, "fxaa")) return Mode::Fxaa;
        if (EqualsNoCase(value, "msaa2")) return Mode::Msaa2;
        if (EqualsNoCase(value, "msaa4")) return Mode::Msaa4;
        if (EqualsNoCase(value, "msaa8")) return Mode::Msaa8;
        if (EqualsNoCase(value, "taa")) return Mode::Taa;
        return Mode::Auto;
    }

    // Ogre.cfg "FSAA=" sample count for the mode, or -1 for Auto (leave it).
    inline int MsaaSamples(Mode mode)
    {
        switch (mode)
        {
        case Mode::Auto: return -1;
        case Mode::Msaa2: return 2;
        case Mode::Msaa4: return 4;
        case Mode::Msaa8: return 8;
        default: return 0;
        }
    }

    // FXAA and TAA run only on DX11 with the Enhanced profile. Their FSAA=0 is
    // therefore written to the Direct3D11 section alone, and only when the
    // profile is Enhanced, so a DX9 or Redux-profile player (for example one
    // who clicks a quality preset) keeps their MSAA instead of losing all AA.
    inline bool MsaaClearOnlyForDx11Enhanced(Mode mode) { return mode == Mode::Fxaa || mode == Mode::Taa; }

    // Effective FXAA / TemporalAA switch: Auto keeps the legacy key's value.
    inline bool FxaaEnabled(Mode mode, bool legacyKey) { return mode == Mode::Auto ? legacyKey : mode == Mode::Fxaa; }
    inline bool TaaEnabled(Mode mode, bool legacyKey) { return mode == Mode::Auto ? legacyKey : mode == Mode::Taa; }
}
