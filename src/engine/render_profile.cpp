// Pure renderer-profile resolution core. No Win32, no Ogre, no process state:
// everything here is a deterministic function of its inputs so the decision
// table can be unit-tested without launching the game.

#include "render_profile.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace BZROpenShim::RenderProfiles
{
    namespace
    {
        constexpr std::string_view kModernSchemes[] = {
            "high-pssm", "high", "high-noshadow",
            "medium-pssm", "medium", "medium-noshadow",
            "low-pssm", "low", "low-noshadow",
            "lowest-pssm", "lowest", "lowest-noshadow",
        };

        void SetReason(ResolverResult& result, const char* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            std::vsnprintf(result.reason, sizeof(result.reason), fmt, args);
            va_end(args);
        }

        bool IsValidEnum(uint8_t value, uint8_t maxValue)
        {
            return value <= maxValue;
        }
    }

    bool IsModernMaterialScheme(std::string_view scheme)
    {
        for (const std::string_view candidate : kModernSchemes)
        {
            if (scheme == candidate)
            {
                return true;
            }
        }
        return false;
    }

    std::string_view DefaultModernMaterialScheme()
    {
        return kModernSchemes[0]; // "high-pssm": the engine's default quality
    }

    std::string_view NormalizeModernMaterialScheme(std::string_view scheme,
                                                   std::string_view lastModern)
    {
        if (scheme.empty())
        {
            return !lastModern.empty() && IsModernMaterialScheme(lastModern)
                ? lastModern
                : DefaultModernMaterialScheme();
        }

        if (scheme.size() > 3 && (scheme.starts_with("og-") || scheme.starts_with("en-")))
        {
            scheme.remove_prefix(3);
        }

        if (IsModernMaterialScheme(scheme))
        {
            return scheme;
        }

        return !lastModern.empty() && IsModernMaterialScheme(lastModern)
            ? lastModern
            : DefaultModernMaterialScheme();
    }

    Profile ProfileForMaterialScheme(std::string_view scheme)
    {
        if (scheme.starts_with("en-"))
        {
            return Profile::Enhanced;
        }
        if (scheme.starts_with("og-"))
        {
            return Profile::Retro;
        }
        // Unprefixed modern and foreign schemes alike render through the
        // engine-native baseline; only our prefixes are policy-owned.
        return Profile::Redux;
    }

    bool BuildMaterialSchemeForProfile(Profile profile,
                                       std::string_view modernBase,
                                       char* outScheme,
                                       size_t outCapacity)
    {
        if (outScheme == nullptr || outCapacity == 0)
        {
            return false;
        }

        switch (profile)
        {
        case Profile::Enhanced:
        case Profile::Retro:
        {
            const std::string_view prefix = (profile == Profile::Enhanced) ? "en-" : "og-";
            if (prefix.size() + modernBase.size() + 1 > outCapacity)
            {
                return false;
            }
            std::snprintf(outScheme, outCapacity, "%.*s%.*s",
                          static_cast<int>(prefix.size()), prefix.data(),
                          static_cast<int>(modernBase.size()), modernBase.data());
            return true;
        }
        case Profile::Redux:
        default:
            if (modernBase.size() + 1 > outCapacity)
            {
                return false;
            }
            std::snprintf(outScheme, outCapacity, "%.*s",
                          static_cast<int>(modernBase.size()), modernBase.data());
            return true;
        }
    }

    ViewportReapplyDecision DecideViewportSchemeReapply(Profile effective,
                                                        std::string_view current,
                                                        std::string_view lastModern)
    {
        ViewportReapplyDecision decision;
        // Same ownership rule as the setMaterialScheme hook: only the engine's
        // native quality names and our own prefixes carry policy. Everything
        // else stays exactly as found, so a Workshop material script keeps
        // its own technique selection through a boot, an ini reload or an
        // EXU request.
        const bool oursOrNative = IsModernMaterialScheme(current) ||
                                  current.starts_with("en-") ||
                                  current.starts_with("og-");
        if (!oursOrNative)
        {
            decision.foreignScheme = true;
            return decision;
        }
        const std::string_view modernBase = NormalizeModernMaterialScheme(current, lastModern);
        if (!BuildMaterialSchemeForProfile(effective, modernBase, decision.scheme,
                                           sizeof(decision.scheme)))
        {
            return decision; // nothing buildable: leave the viewport alone
        }
        decision.rewriteScheme = (std::string_view(decision.scheme) != current);
        return decision;
    }

    GlowAction DecideGlowCompositor(Profile effective, bool suppressedByRetro)
    {
        if (effective == Profile::Retro)
        {
            return GlowAction::Disable;
        }
        return suppressedByRetro ? GlowAction::Restore : GlowAction::LeaveAlone;
    }

    namespace
    {
        std::string_view TrimAscii(std::string_view s)
        {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
                s.remove_prefix(1);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
                s.remove_suffix(1);
            return s;
        }

        char ToLowerChar(char c)
        {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }

        bool IEqualsAscii(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (ToLowerChar(a[i]) != ToLowerChar(b[i]))
                    return false;
            }
            return true;
        }

        bool IStartsWithAscii(std::string_view text, std::string_view prefix)
        {
            if (text.size() < prefix.size())
                return false;
            return IEqualsAscii(text.substr(0, prefix.size()), prefix);
        }

        bool ParseIntAscii(std::string_view val, long& out)
        {
            val = TrimAscii(val);
            if (val.empty())
                return false;
            int sign = 1;
            size_t idx = 0;
            if (val[0] == '-')
            {
                sign = -1;
                idx = 1;
            }
            else if (val[0] == '+')
            {
                idx = 1;
            }
            if (idx >= val.size() || val[idx] < '0' || val[idx] > '9')
                return false;
            long parsed = 0;
            while (idx < val.size() && val[idx] >= '0' && val[idx] <= '9')
            {
                if (parsed < 10000000L)
                    parsed = parsed * 10L + (val[idx] - '0');
                ++idx;
            }
            out = sign * parsed;
            return true;
        }

        bool ParseSimpleFloatAscii(std::string_view val, float& out)
        {
            val = TrimAscii(val);
            if (val.empty())
                return false;
            int sign = 1;
            size_t idx = 0;
            if (val[0] == '-')
            {
                sign = -1;
                idx = 1;
            }
            else if (val[0] == '+')
            {
                idx = 1;
            }
            bool sawDigit = false;
            double whole = 0.0;
            while (idx < val.size() && val[idx] >= '0' && val[idx] <= '9')
            {
                whole = whole * 10.0 + static_cast<double>(val[idx] - '0');
                sawDigit = true;
                ++idx;
            }
            double frac = 0.0;
            double scale = 1.0;
            if (idx < val.size() && val[idx] == '.')
            {
                ++idx;
                while (idx < val.size() && val[idx] >= '0' && val[idx] <= '9')
                {
                    frac = frac * 10.0 + static_cast<double>(val[idx] - '0');
                    scale *= 10.0;
                    sawDigit = true;
                    ++idx;
                }
            }
            if (!sawDigit)
                return false;
            out = static_cast<float>(sign * (whole + (scale > 1.0 ? frac / scale : 0.0)));
            return true;
        }
    }

    LegacyTrnVisuals ParseLegacyTrnVisuals(std::string_view trnText)
    {
        LegacyTrnVisuals out{};

        // First pass: [NormalView] keys.
        bool inNormalView = false;
        bool inSize = false;
        bool sizeSeen = false; // the engine reads only the first [Size]
        size_t pos = 0;
        while (pos < trnText.size())
        {
            const size_t nl = trnText.find('\n', pos);
            std::string_view line = (nl == std::string_view::npos)
                ? trnText.substr(pos)
                : trnText.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? trnText.size() : (nl + 1);

            if (const size_t semi = line.find(';'); semi != std::string_view::npos)
                line = line.substr(0, semi);
            if (const size_t slash = line.find("//"); slash != std::string_view::npos)
                line = line.substr(0, slash);
            line = TrimAscii(line);
            if (line.empty())
                continue;

            if (line.front() == '[')
            {
                const size_t close = line.find(']');
                if (close != std::string_view::npos)
                {
                    std::string_view section = TrimAscii(line.substr(1, close - 1));
                    inNormalView = IEqualsAscii(section, "NormalView");
                    inSize = !sizeSeen && IEqualsAscii(section, "Size");
                    sizeSeen = sizeSeen || inSize;
                }
                continue;
            }
            if (inSize)
            {
                const size_t eq = line.find('=');
                long sv = 0;
                if (eq != std::string_view::npos && ParseIntAscii(TrimAscii(line.substr(eq + 1)), sv))
                {
                    const std::string_view key = TrimAscii(line.substr(0, eq));
                    if (IEqualsAscii(key, "MinX")) out.sizeMinX = static_cast<float>(sv);
                    else if (IEqualsAscii(key, "MinZ")) out.sizeMinZ = static_cast<float>(sv);
                    else if (IEqualsAscii(key, "Width")) out.sizeWidth = static_cast<float>(sv);
                    else if (IEqualsAscii(key, "Depth")) out.sizeDepth = static_cast<float>(sv);
                }
                continue;
            }
            if (!inNormalView)
                continue;

            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;
            std::string_view key = TrimAscii(line.substr(0, eq));
            std::string_view val = TrimAscii(line.substr(eq + 1));

            long iv = 0;
            if (IEqualsAscii(key, "FogBreak") && ParseIntAscii(val, iv))
            {
                float fb = static_cast<float>(iv) * 0.01f;
                if (fb < 0.01f) fb = 0.01f;
                if (fb > 0.99f) fb = 0.99f;
                out.fogBreak = fb;
            }
            else if (IEqualsAscii(key, "ShadowLuma") && ParseIntAscii(val, iv))
            {
                // BZ 1.5 ReadTerrainIni: <= 0 or > 100 falls back to carAmbient (0.0 sentinel).
                if (iv > 0 && iv <= 100)
                    out.shadowLuma = static_cast<float>(iv) * 0.01f;
                else
                    out.shadowLuma = 0.0f;
            }
            else if (IEqualsAscii(key, "GroundFogTop") && ParseIntAscii(val, iv))
            {
                out.groundFogTop = static_cast<float>(iv);
            }
            else if (IEqualsAscii(key, "GroundFogBottom") && ParseIntAscii(val, iv))
            {
                out.groundFogBottom = static_cast<float>(iv);
            }
            else if (IEqualsAscii(key, "GroundFogStart") && ParseIntAscii(val, iv))
            {
                out.groundFogStart = static_cast<float>(iv);
            }
            else if (IEqualsAscii(key, "Wave") && ParseIntAscii(val, iv))
            {
                if (iv >= 0 && iv <= 15)
                    out.waveCategory = static_cast<int>(iv);
                else
                    out.waveCategory = -1;
            }
        }

        out.groundFogEnabled = (out.groundFogTop > 0.0f) && (out.groundFogTop > out.groundFogBottom);

        return out;
    }

    std::vector<uint8_t> BuildLegacyWaveCornerMask(const uint8_t* matBytes,
                                                   size_t matSize,
                                                   int zonesX,
                                                   int zonesZ,
                                                   int waveMat)
    {
        constexpr int kZone = kLegacyTerrainZoneCells;
        if (matBytes == nullptr || zonesX <= 0 || zonesZ <= 0 || zonesX > 64 || zonesZ > 64 ||
            waveMat < 0 || waveMat > 15)
            return {};
        const size_t cellsX = static_cast<size_t>(zonesX) * kZone;
        const size_t cellsZ = static_cast<size_t>(zonesZ) * kZone;
        if (matSize != cellsX * cellsZ * 2)
            return {};

        // Cell grid, row 0 south, from the zone-by-zone file order.
        std::vector<uint8_t> waves(cellsX * cellsZ, 0);
        size_t offset = 0;
        for (int zz = 0; zz < zonesZ; ++zz)
            for (int zx = 0; zx < zonesX; ++zx)
                for (int row = 0; row < kZone; ++row)
                    for (int col = 0; col < kZone; ++col, offset += 2)
                    {
                        const unsigned entry = matBytes[offset] | (matBytes[offset + 1] << 8);
                        const int base = static_cast<int>((entry >> 12) & 15u);
                        const int next = static_cast<int>((entry >> 8) & 15u);
                        const size_t z = static_cast<size_t>(zz) * kZone + row;
                        const size_t x = static_cast<size_t>(zx) * kZone + col;
                        waves[z * cellsX + x] = (base == waveMat && next == waveMat) ? 1 : 0;
                    }

        const size_t cornersX = cellsX + 1;
        const size_t cornersZ = cellsZ + 1;
        std::vector<uint8_t> mask(cornersX * cornersZ, 0);
        bool any = false;
        for (size_t z = 0; z < cornersZ; ++z)
            for (size_t x = 0; x < cornersX; ++x)
            {
                int total = 0;
                int waving = 0;
                for (int dz = -1; dz <= 0; ++dz)
                    for (int dx = -1; dx <= 0; ++dx)
                    {
                        const long long cx = static_cast<long long>(x) + dx;
                        const long long cz = static_cast<long long>(z) + dz;
                        if (cx < 0 || cz < 0 || cx >= static_cast<long long>(cellsX) || cz >= static_cast<long long>(cellsZ))
                            continue;
                        ++total;
                        waving += waves[static_cast<size_t>(cz) * cellsX + static_cast<size_t>(cx)];
                    }
                const uint8_t value = static_cast<uint8_t>((waving * 255 + total / 2) / total);
                mask[z * cornersX + x] = value;
                any = any || value != 0;
            }
        if (!any)
            return {};
        return mask;
    }

    float ParseTrnFogBreak(std::string_view trnText)
    {
        return ParseLegacyTrnVisuals(trnText).fogBreak;
    }

    uint32_t CapabilitiesForBackend(ActiveBackend backend)
    {
        // Both backends carry the distance-faded normal-map sharpening and the
        // scheme-policy layer: the en-/og- techniques resolve to SM4 delegates
        // on DX11 and SM3 delegates on DX9.
        uint32_t mask = static_cast<uint32_t>(CapSchemeRewrite) |
                        static_cast<uint32_t>(CapNormalSharpening);

        if (backend == ActiveBackend::DX11)
        {
            mask |= static_cast<uint32_t>(CapLinearLighting) |
                    static_cast<uint32_t>(CapTerrainEnhanced) |
                    static_cast<uint32_t>(CapObjectEnhanced) |
                    static_cast<uint32_t>(CapModernPssm) |
                    static_cast<uint32_t>(CapLightSelection);
        }

        // CapIblResources is deliberately NOT granted here: it reflects a
        // runtime resource-validation finding, not a backend property. The
        // runtime ORs it in when the deployed Enhanced resource set verifies.
        return mask;
    }

    ResolverResult ResolveRenderProfile(const ResolverInput& input)
    {
        ResolverResult result;

        // --- backend: requested preference vs observed reality -------------
        result.effectiveBackend = input.detectedBackend;

        const bool requestedValid =
            IsValidEnum(static_cast<uint8_t>(input.requestedBackend),
                        static_cast<uint8_t>(RendererBackend::DX11));
        const bool detectedValid =
            IsValidEnum(static_cast<uint8_t>(input.detectedBackend), 1u);

        if (!detectedValid)
        {
            // Corrupt runtime state must never escalate into an invalid enum
            // leaving this unit; DX9 is the engine's historical baseline.
            result.effectiveBackend = ActiveBackend::DX9;
            result.fellBack = true;
            SetReason(result, "invalid detected backend state; assuming DX9");
        }
        else if (requestedValid &&
                 input.requestedBackend != RendererBackend::Auto &&
                 (input.requestedBackend == RendererBackend::DX9) !=
                     (input.detectedBackend == ActiveBackend::DX9))
        {
            // The preference is honored at the next launch (restart-scoped);
            // report the divergence instead of hiding it behind the effective
            // value. Not a failure: the active session simply has not caught
            // up yet.
            result.fellBack = true;
            SetReason(result, "%s renderer requested; restart required to apply (session is on %s)",
                      input.requestedBackend == RendererBackend::DX11 ? "DX11" : "DX9",
                      input.detectedBackend == ActiveBackend::DX11 ? "DX11" : "DX9");
        }

        // --- profile: hard constraints, then content intent, then user -----
        Profile winning = Profile::Redux;

        const bool overridePresent =
            input.contentOverridePresent &&
            IsValidEnum(static_cast<uint8_t>(input.contentOverride), 3u);

        if (!overridePresent || input.contentOverride == ContentRequest::Inherit)
        {
            winning = IsValidEnum(static_cast<uint8_t>(input.userProfile), 2u)
                ? input.userProfile
                : Profile::Redux;
        }
        else
        {
            switch (input.contentOverride)
            {
            case ContentRequest::Retro:
                winning = Profile::Retro;
                break;
            case ContentRequest::Enhanced:
                winning = Profile::Enhanced;
                break;
            case ContentRequest::Redux:
            case ContentRequest::Inherit:
            default:
                winning = Profile::Redux;
                break;
            }
        }

        // Capability validation applies regardless of who asked: a mission
        // cannot resurrect a capability the session lacks. Enhanced carries a
        // second hard requirement beyond the scheme layer: the deployed
        // mandatory resource set (programs/shaders/textures) must have
        // verified on disk. Missing mandatory resources degrade cleanly to
        // Redux; the OPTIONAL IBL set only affects the CapIblResources bit
        // and can never gate the profile by itself.
        // Policy: DX9 is the legacy/stock backend (fixes only; Stock and Retro).
        // Enhanced is DX11-only regardless of who asked.
        if (winning == Profile::Enhanced && result.effectiveBackend == ActiveBackend::DX9)
        {
            result.fellBack = true;
            SetReason(result, "Enhanced requires DX11; DX9 runs Stock/Retro only");
            winning = Profile::Redux;
        }
        if (winning == Profile::Enhanced && !HasCapability(input.capabilityMask, CapSchemeRewrite))
        {
            result.fellBack = true;
            SetReason(result, "Enhanced unavailable: scheme policy layer inactive");
            winning = Profile::Redux;
        }
        if (winning == Profile::Enhanced && !HasCapability(input.capabilityMask, CapEnhancedResources))
        {
            result.fellBack = true;
            SetReason(result, "Enhanced unavailable: mandatory renderer resource set missing/invalid");
            winning = Profile::Redux;
        }

        result.effectiveProfile = winning;
        return result;
    }

    namespace Abi
    {
        bool ProfileToAbi(Profile profile, uint32_t& outValue)
        {
            switch (profile)
            {
            case Profile::Retro:
                outValue = kProfileRetro;
                return true;
            case Profile::Redux:
                outValue = kProfileRedux;
                return true;
            case Profile::Enhanced:
                outValue = kProfileEnhanced;
                return true;
            default:
                outValue = kProfileUnknown;
                return false;
            }
        }

        bool ProfileFromAbi(uint32_t value, Profile& outProfile)
        {
            switch (value)
            {
            case kProfileRetro:
                outProfile = Profile::Retro;
                return true;
            case kProfileRedux:
                outProfile = Profile::Redux;
                return true;
            case kProfileEnhanced:
                outProfile = Profile::Enhanced;
                return true;
            default:
                return false;
            }
        }

        bool RequestFromAbi(uint32_t value, ContentRequest& outRequest)
        {
            switch (value)
            {
            case kRequestInherit:
                outRequest = ContentRequest::Inherit;
                return true;
            case kRequestRetro:
                outRequest = ContentRequest::Retro;
                return true;
            case kRequestRedux:
                outRequest = ContentRequest::Redux;
                return true;
            case kRequestEnhanced:
                outRequest = ContentRequest::Enhanced;
                return true;
            default:
                return false;
            }
        }
    }
}
