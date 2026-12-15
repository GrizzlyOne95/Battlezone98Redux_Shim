// bzr_options_quality_presets.inc
//
// One-click graphics quality presets (#1478): which registry rows a preset
// owns and the value each preset gives them. Data plus the matching helpers,
// included after bzr_options_registry.inc by bzr_options_ui.cpp and by
// tests/options_quality_preset_tests.cpp. Docs/QUALITY_PRESETS.md.
//
// A row is named by its primary ini key and each preset value by the row's
// English value label, so the table reads like the Options screen and a
// multi-key row (Destruction Chunks) needs nothing special.
//
// Adding a row is one line here; the tests check the key and all four labels
// against the registry. What belongs:
//   - picture quality against frame rate only: never gameplay, and never a
//     row that changes what the player can see of the battlefield (Scrap
//     Draw Distance stays out for that reason);
//   - no row from the Experimental page and no style choice (Render Profile);
//   - a higher preset never makes a row cheaper than a lower one.
// The values come from the rows' own cost notes, not from benchmark runs.

constexpr size_t kShimQualityPresetCount = 4;
// Index of "Custom" in kShimSettingsQualityStateValues: the rows match no preset.
constexpr size_t kShimQualityPresetCustom = kShimQualityPresetCount;

// Registry labels of the four preset action rows, in preset order.
static const char* const kShimQualityPresetRowLabels[kShimQualityPresetCount] = {
    "Low Preset", "Medium Preset", "High Preset", "Ultra Preset" };

struct ShimQualityPresetRow
{
    const char* key;                             // the registry row's primary ini key
    const char* labels[kShimQualityPresetCount]; // value label for Low, Medium, High, Ultra
};

static const ShimQualityPresetRow kShimQualityPresetRows[] =
{
    // key                           Low             Medium           High             Ultra
    // [DX11Enhanced]
    // [Graphics]: one row for FSAA/FXAA/TAA. Ultra uses TAA, which needs HdrPipeline (on at Ultra).
    { "AntiAliasing",             { "Off",          "FXAA",          "FXAA",          "TAA" } },
    { "EnhancedLightSelectionV2", { "Off",          "On",            "On",            "On" } },
    { "SpecialRefraction",        { "Off",          "Off",           "On",            "On" } },
    { "ScreenSpaceAO",            { "Off",          "Off",           "On",            "On" } },
    { "HdrPipeline",              { "Off",          "Off",           "Off",           "On" } },
    { "CinematicLook",            { "Off",          "Off",           "Off",           "On" } },
    // [Graphics]
    { "ShadowFarDistance",        { "Stock (128 m)", "Full (256 m)", "Full (256 m)",  "Full (256 m)" } },
    // [Terrain]
    { "TerrainHdEnabled",         { "Off",          "On",            "On",            "On" } },
    { "TerrainIceParallax",       { "Off",          "Off",           "On",            "On" } },
    { "TerrainPaintCavity",       { "Off",          "Off",           "On",            "On" } },
    { "TerrainPaintSelfShadow",   { "Off",          "Off",           "Off",           "On" } },
    // [LocalDamage]
    { "HullScorch",               { "Off",          "On",            "On",            "On" } },
    // [General]: Destruction Chunks (FractureOnePiece + its paired keys) and casings
    { "FractureOnePiece",         { "Stock",        "Whole Hull",    "Whole Hull",    "Per Part" } },
    { "ShellCasings",             { "Off",          "Off",           "On",            "On" } },
    // [Fixes]: the draw-saving switches. On is the cheaper state for all but Scrap Glow.
    { "SkipNonEmissiveGlow",      { "On",           "Off",           "Off",           "Off" } },
    { "AnimationRateLod",         { "On",           "On",            "Off",           "Off" } },
    { "HalfRateFarShadows",       { "On",           "On",            "Off",           "Off" } },
    { "SkipDebrisShadows",        { "On",           "On",            "Off",           "Off" } },
    { "FogDistanceCull",          { "On",           "On",            "Off",           "Off" } },
    { "ScrapShadowDistance",      { "Past 50 m",    "Past 100 m",    "Past 150 m",    "Off" } },
    { "ScrapGlow",                { "Off",          "On",            "On",            "On" } },
};
constexpr size_t kShimQualityPresetRowCount =
    sizeof(kShimQualityPresetRows) / sizeof(kShimQualityPresetRows[0]);

// The registry row a table line names, or null.
static const ShimSettingDescriptor* FindShimQualityPresetSetting(const char* key)
{
    for (const ShimSettingDescriptor& setting : g_ShimSettingsRegistry)
    {
        if (setting.key && std::strcmp(setting.key, key) == 0)
            return &setting;
    }
    return nullptr;
}

// Index of an English value label in a row, or the row's valueCount when it has none.
static size_t ShimQualityPresetValueIndex(const ShimSettingDescriptor& setting, const char* label)
{
    for (size_t i = 0; i < setting.valueCount; ++i)
    {
        if (std::strcmp(setting.valueLabels[i], label) == 0)
            return i;
    }
    return setting.valueCount;
}

// The value index a preset gives a table line, or kShimQualityNoTarget when
// the line names no registry row or no value of it (the tests rule both out).
constexpr size_t kShimQualityNoTarget = static_cast<size_t>(-1);
static size_t ShimQualityPresetTarget(size_t line, size_t preset)
{
    if (line >= kShimQualityPresetRowCount || preset >= kShimQualityPresetCount)
        return kShimQualityNoTarget;
    const ShimQualityPresetRow& row = kShimQualityPresetRows[line];
    const ShimSettingDescriptor* setting = FindShimQualityPresetSetting(row.key);
    if (!setting)
        return kShimQualityNoTarget;
    const size_t index = ShimQualityPresetValueIndex(*setting, row.labels[preset]);
    return index < setting->valueCount ? index : kShimQualityNoTarget;
}

// Which preset a preset action row applies, by its registry label;
// kShimQualityPresetCount for any other row.
static size_t ShimQualityPresetFromRowLabel(const char* label)
{
    for (size_t preset = 0; preset < kShimQualityPresetCount; ++preset)
    {
        if (label && std::strcmp(kShimQualityPresetRowLabels[preset], label) == 0)
            return preset;
    }
    return kShimQualityPresetCount;
}

// The current value index of every table line, in table order. currentIndex
// is asked once per line (the screen's reader hits openshim.ini each time).
struct ShimQualityPresetState
{
    size_t index[kShimQualityPresetRowCount];
};
template <typename CurrentIndexFn>
static ShimQualityPresetState ReadShimQualityPresetState(CurrentIndexFn&& currentIndex)
{
    ShimQualityPresetState state = {};
    for (size_t line = 0; line < kShimQualityPresetRowCount; ++line)
    {
        const ShimSettingDescriptor* setting = FindShimQualityPresetSetting(kShimQualityPresetRows[line].key);
        state.index[line] = setting ? currentIndex(*setting) : kShimQualityNoTarget;
    }
    return state;
}

// How far a state is from a preset: the rows a click would rewrite, and how
// many of those only take effect after a restart.
struct ShimQualityPresetDiff
{
    size_t changes = 0;
    size_t restartChanges = 0;
};
static ShimQualityPresetDiff DiffShimQualityPreset(const ShimQualityPresetState& state, size_t preset)
{
    ShimQualityPresetDiff diff;
    for (size_t line = 0; line < kShimQualityPresetRowCount; ++line)
    {
        const size_t target = ShimQualityPresetTarget(line, preset);
        if (target == kShimQualityNoTarget || state.index[line] == target)
            continue;
        ++diff.changes;
        const ShimSettingDescriptor* setting = FindShimQualityPresetSetting(kShimQualityPresetRows[line].key);
        if (setting && setting->applyGroup == ShimSettingApplyGroup::RestartRequired)
            ++diff.restartChanges;
    }
    return diff;
}

// The preset every owned row matches, or kShimQualityPresetCustom.
static size_t DetectShimQualityPreset(const ShimQualityPresetState& state)
{
    for (size_t preset = 0; preset < kShimQualityPresetCount; ++preset)
    {
        if (DiffShimQualityPreset(state, preset).changes == 0)
            return preset;
    }
    return kShimQualityPresetCustom;
}
