// Included right after bzr_options_registry.inc, inside BZROpenShim::Hooks
// (bzr_options_ui.cpp) and by tests/options_ui_l10n_tests.cpp. Kept out of the
// registry file because scripts/sync_options_localization.py tokenizes that
// file as pure data.

// Index of the row value an ini string selects (case-insensitive, ignoring
// spaces, underscores and hyphens, like the feature parsers). Boolean words
// are accepted on rows that are plain on/off, inverted on/off or unit-VO.
// Unrecognized text selects the row's default.
static size_t ShimSettingIndexFromText(const ShimSettingDescriptor& setting, const std::string& value)
{
    // [Audio] MasterVolume is a whole number 0 to 100, read exactly as the
    // feature reads it (the raw text, so "-50" is not 50): a hand-typed 85
    // shows the nearest stop, and text the feature refuses shows 100%
    // because that is what plays. 0% and 100% are shown only for exactly
    // those values, so the row never reads silent or untouched while the
    // sound is neither. The ini value itself is left alone.
    if (setting.values == kShimSettingsMasterVolumeValues)
    {
        uint32_t masterPercent = 0;
        if (!BZROpenShim::AudioOutputPolicy::ParseMasterPercent(value.c_str(), masterPercent))
            return setting.defaultIndex;
        size_t nearest = setting.defaultIndex;
        uint32_t nearestGap = UINT32_MAX;
        for (size_t index = 0; index < setting.valueCount; ++index)
        {
            uint32_t rowPercent = 0;
            if (!BZROpenShim::AudioOutputPolicy::ParseMasterPercent(setting.values[index], rowPercent))
                continue;
            if (rowPercent != masterPercent &&
                (rowPercent == 0 || rowPercent >= BZROpenShim::AudioOutputPolicy::kMasterPercentMax))
                continue;
            const uint32_t gap = rowPercent > masterPercent ? rowPercent - masterPercent : masterPercent - rowPercent;
            if (gap < nearestGap)
            {
                nearestGap = gap;
                nearest = index;
            }
        }
        return nearest;
    }

    std::string normalized;
    normalized.reserve(value.size());
    for (char ch : value)
    {
        if (ch == ' ' || ch == '\t' || ch == '_' || ch == '-')
            continue;
        normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }

    // FrameLimit is a number, read exactly as the limiter reads it (the raw
    // text, so "-60" is not 60): text the limiter refuses shows Off because
    // the limiter is off, and an off-list cap it accepts (75, 200) shows the
    // nearest cap, never Off. The ini value itself is left alone.
    if (setting.values == kShimSettingsFrameLimitValues)
    {
        uint32_t limitFps = 0;
        if (!BZROpenShim::FrameLimiterPolicy::ParseLimit(value.c_str(), limitFps) ||
            limitFps == BZROpenShim::FrameLimiterPolicy::kOff)
            return 0;
        size_t nearest = 0;
        uint32_t nearestGap = UINT32_MAX;
        for (size_t index = 1; index < setting.valueCount; ++index)
        {
            uint32_t rowFps = 0;
            if (!BZROpenShim::FrameLimiterPolicy::ParseLimit(setting.values[index], rowFps))
                continue;
            const uint32_t gap = rowFps > limitFps ? rowFps - limitFps : limitFps - rowFps;
            if (gap < nearestGap)
            {
                nearestGap = gap;
                nearest = index;
            }
        }
        return nearest;
    }

    for (size_t index = 0; index < setting.valueCount; ++index)
    {
        std::string candidate;
        for (const char* cursor = setting.values[index]; *cursor; ++cursor)
        {
            if (*cursor == ' ' || *cursor == '_' || *cursor == '-')
                continue;
            candidate.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*cursor))));
        }
        if (normalized == candidate)
            return index;
    }

    // GameSpeed is a number: 2, 1.50 and 0.5x match their rows, and an
    // off-list speed the feature accepts (0.25, 2.5) shows the nearest row.
    // The ini value itself is left alone.
    uint32_t speedMilli = 0;
    if (setting.values == kShimSettingsGameSpeedValues &&
        BZROpenShim::GameSpeedPolicy::ParseSpeed(normalized.c_str(), speedMilli))
    {
        size_t nearest = setting.defaultIndex;
        uint32_t nearestGap = UINT32_MAX;
        for (size_t index = 0; index < setting.valueCount; ++index)
        {
            uint32_t rowMilli = 0;
            if (!BZROpenShim::GameSpeedPolicy::ParseSpeed(setting.values[index], rowMilli))
                continue;
            const uint32_t gap = rowMilli > speedMilli ? rowMilli - speedMilli : speedMilli - rowMilli;
            if (gap < nearestGap)
            {
                nearestGap = gap;
                nearest = index;
            }
        }
        return nearest;
    }

    // The DX11 SSAO / Cinematic Look / HDR bloom / HDR paper white levels are numbers: 0.3 and
    // 0.30 both read the 0.3 row, and an off-list value shows the nearest
    // row. A trailing % is not matched here because the runtime parsers do
    // not accept it either (Ssao::ParseClamped and the look parser fall back
    // to their defaults), so the row must not show a level the game is not
    // using (#1451). The ini value itself is left alone.
    if (setting.values == kShimSettingsSsaoStrengthValues || setting.values == kShimSettingsSsaoSunValues ||
        setting.values == kShimSettingsLookStrengthValues || setting.values == kShimSettingsLookSharpenValues ||
        setting.values == kShimSettingsHdrBloomValues ||
        setting.values == kShimSettingsBrightnessValues || setting.values == kShimSettingsHdrPaperWhiteValues)
    {
        char* end = nullptr;
        const double typed = std::strtod(normalized.c_str(), &end);
        if (end != normalized.c_str() && *end == '\0')
        {
            size_t nearest = setting.defaultIndex;
            double nearestGap = 1e30;
            for (size_t index = 0; index < setting.valueCount; ++index)
            {
                const double gap = std::fabs(std::strtod(setting.values[index], nullptr) - typed);
                if (gap < nearestGap)
                {
                    nearestGap = gap;
                    nearest = index;
                }
            }
            return nearest;
        }
    }

    bool token = false;
    if (setting.values == kShimSettingsOnOffValues && BZROpenShim::BoolToken::TryParse(normalized, token))
        return token ? 0 : 1;
    // The key disables the feature, so a true word means the row's Off.
    if (setting.values == kShimSettingsInvertedOnOffValues && BZROpenShim::BoolToken::TryParse(normalized, token))
        return token ? 1 : 0;
    if (setting.values == kShimSettingsUnitVoValues && BZROpenShim::BoolToken::TryParse(normalized, token))
        return token ? 0 : 2;
    // LegacyTankAi was a bool: old true/false values read as All teams/Off.
    if (setting.values == kShimSettingsLegacyTankAiValues && BZROpenShim::BoolToken::TryParse(normalized, token))
        return token ? 1 : 0;
    // Turbo was a bool too: true/false read as All teams/Off.
    if (setting.values == kShimSettingsTurboValues && BZROpenShim::BoolToken::TryParse(normalized, token))
        return token ? 1 : 0;

    return setting.defaultIndex;
}

// True for a number typed into the ini that none of the row's choices holds
// (IdleOpacity = 40, FrameLimit = 100). The feature may well use it while
// ShimSettingIndexFromText can only name a nearby or default choice.
static bool ShimSettingIsOffListNumber(const ShimSettingDescriptor& setting, const std::string& value)
{
    if (setting.valueCount <= 2) // on/off rows read words, not amounts
        return false;
    const auto parse = [](const char* text, double& out) {
        char* end = nullptr;
        out = std::strtod(text, &end);
        return end != text && end[std::strspn(end, " \t")] == '\0';
    };
    double typed = 0.0;
    if (!parse(value.c_str(), typed))
        return false;
    size_t numbers = 0;
    for (size_t index = 0; index < setting.valueCount; ++index)
    {
        double choice = 0.0;
        if (!parse(setting.values[index], choice))
            continue;
        if (std::fabs(choice - typed) < 1e-6)
            return false;
        ++numbers;
    }
    return numbers >= 2;
}

// Index of the value the shipped openshim.ini holds for a row.
static size_t ShimSettingShippedIndex(const ShimSettingDescriptor& setting)
{
    for (const ShimSettingStockValue& shipped : kShimSettingsShippedValues)
        if (setting.key && std::strcmp(shipped.key, setting.key) == 0)
            return ShimSettingIndexFromText(setting, shipped.value);
    return setting.defaultIndex;
}
