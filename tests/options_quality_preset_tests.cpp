// Graphics quality presets (#1478): the preset table names real registry rows
// and values, the four presets are told apart, and the matching helpers report
// the preset, Custom and the change counts. Docs/QUALITY_PRESETS.md.
#include "test_check.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

using OpenShimTest::Check;

namespace Registry
{
    // Same arrangement as options_ui_l10n_tests.cpp: bzr_options_ui.h carries
    // the real enum beside engine types the Linux lane cannot compile, and the
    // .inc files only name enumerators, so a new apply group is added here too.
    enum class ShimSettingApplyGroup
    {
        GlobalImprovement, UnderAttackAlert, TargetReticle, JetFlames, UnitVo, GlobalTurbo,
        NoDamageSlowdown,
        Headlights, PilotFlashlight, AutoSave, HudFeedback, HudPalette, ContextualHud,
        BzrNetRoute, RenderProfile, LiveEngineToggle, CustomizeShip, ReadOnNextUse, RestartRequired,
        SteamLauncher, MenuAccessibility,
        CareerStatsReset, ResetToStock, TroubleshootingBundle, RunBenchmark,
        QualityPresetState, QualityPresetApply,
        HudFadingPreset,
    };

#include "../src/patches/bzr_options_registry.inc"
#include "../src/patches/bzr_options_quality_presets.inc"
#include "../src/patches/bzr_options_categories.inc"
}

using Registry::ShimSettingApplyGroup;
using Registry::ShimSettingDescriptor;
using Registry::kShimQualityPresetCount;
using Registry::kShimQualityPresetCustom;
using Registry::kShimQualityPresetRowCount;
using Registry::kShimQualityPresetRows;

static const char* const kPresetNames[kShimQualityPresetCount] = { "Low", "Medium", "High", "Ultra" };

static const ShimSettingDescriptor* FindRow(const char* label)
{
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
        if (std::strcmp(setting.label, label) == 0)
            return &setting;
    return nullptr;
}

static const Registry::ShimSettingsCategory* FindCategory(const char* name)
{
    for (const auto& category : Registry::kShimSettingsCategories)
        if (std::strcmp(category.name, name) == 0)
            return &category;
    return nullptr;
}

static bool CategoryLists(const Registry::ShimSettingsCategory& category, const char* label)
{
    for (size_t r = 0; r < category.rowCount; ++r)
        if (std::strcmp(category.rows[r], label) == 0)
            return true;
    return false;
}

// The state in which every owned row sits on the given preset's value.
static Registry::ShimQualityPresetState StateOf(size_t preset)
{
    Registry::ShimQualityPresetState state = {};
    for (size_t line = 0; line < kShimQualityPresetRowCount; ++line)
        state.index[line] = Registry::ShimQualityPresetTarget(line, preset);
    return state;
}

static size_t LineOf(const char* key)
{
    for (size_t line = 0; line < kShimQualityPresetRowCount; ++line)
        if (std::strcmp(kShimQualityPresetRows[line].key, key) == 0)
            return line;
    OpenShimTest::Require(false, "the table owns the key the test names");
    return 0;
}

static void CheckTableNamesRegistryRows()
{
    const auto* experimental = FindCategory("Experimental");
    OpenShimTest::Require(experimental != nullptr, "the Experimental page exists");

    std::set<std::string> keys;
    for (size_t line = 0; line < kShimQualityPresetRowCount; ++line)
    {
        const auto& row = kShimQualityPresetRows[line];
        const std::string name = row.key;
        Check(keys.insert(name).second, name + " is listed once");

        size_t matches = 0;
        for (const auto& setting : Registry::g_ShimSettingsRegistry)
            if (setting.key && std::strcmp(setting.key, row.key) == 0)
                ++matches;
        Check(matches == 1, name + " names exactly one registry row");
        const ShimSettingDescriptor* setting = Registry::FindShimQualityPresetSetting(row.key);
        if (!setting)
            continue;

        Check(setting->section != nullptr, name + " is a real setting, not an action row");
        Check(!CategoryLists(*experimental, setting->label), name + " is not an Experimental row");
        Check(setting->applyGroup == ShimSettingApplyGroup::RestartRequired ||
                  setting->applyGroup == ShimSettingApplyGroup::LiveEngineToggle,
              name + " is a render row that applies live or after a restart");

        for (size_t preset = 0; preset < kShimQualityPresetCount; ++preset)
        {
            const std::string what = name + " " + kPresetNames[preset] + " value \"" + row.labels[preset] + "\"";
            size_t labelMatches = 0;
            for (size_t i = 0; i < setting->valueCount; ++i)
                if (std::strcmp(setting->valueLabels[i], row.labels[preset]) == 0)
                    ++labelMatches;
            Check(labelMatches == 1, what + " is exactly one of the row's value labels");
            const size_t target = Registry::ShimQualityPresetTarget(line, preset);
            Check(target != Registry::kShimQualityNoTarget && target < setting->valueCount,
                  what + " resolves to a value index");
        }
    }

    // Left out on purpose (Docs/QUALITY_PRESETS.md): style, experimental and
    // battlefield-visibility rows. A preset must never write them.
    for (const char* key : { "Renderer", "RenderProfile", "TerrainMicroRelief", "ScrapDrawDistance", "SkinnedGibs",
                             "SkinnedGibsGore" })
        Check(keys.count(key) == 0, std::string(key) + " is not owned by the presets");

    Check(Registry::ShimQualityPresetTarget(kShimQualityPresetRowCount, 0) == Registry::kShimQualityNoTarget,
          "a line past the table has no target");
    Check(Registry::ShimQualityPresetTarget(0, kShimQualityPresetCount) == Registry::kShimQualityNoTarget,
          "a preset past Ultra has no target");
}

static void CheckPresetsAreDistinct()
{
    for (size_t a = 0; a < kShimQualityPresetCount; ++a)
    {
        for (size_t b = a + 1; b < kShimQualityPresetCount; ++b)
        {
            size_t differing = 0;
            // A DX9 or Redux-profile player only sees the rows outside the
            // Enhanced-only sections change, so those must differ too.
            size_t differingEverywhere = 0;
            for (size_t line = 0; line < kShimQualityPresetRowCount; ++line)
            {
                if (Registry::ShimQualityPresetTarget(line, a) == Registry::ShimQualityPresetTarget(line, b))
                    continue;
                ++differing;
                const ShimSettingDescriptor* setting =
                    Registry::FindShimQualityPresetSetting(kShimQualityPresetRows[line].key);
                if (setting && (std::strcmp(setting->section, "General") == 0 ||
                                std::strcmp(setting->section, "Graphics") == 0 ||
                                std::strcmp(setting->section, "Fixes") == 0))
                    ++differingEverywhere;
            }
            const std::string pair = std::string(kPresetNames[a]) + " and " + kPresetNames[b];
            Check(differing > 0, pair + " differ");
            Check(differingEverywhere > 0, pair + " differ outside the Enhanced-only rows");
        }
    }
}

static void CheckMatching()
{
    for (size_t preset = 0; preset < kShimQualityPresetCount; ++preset)
    {
        const Registry::ShimQualityPresetState state = StateOf(preset);
        Check(Registry::DetectShimQualityPreset(state) == preset,
              std::string(kPresetNames[preset]) + " rows are detected as that preset");
        const auto same = Registry::DiffShimQualityPreset(state, preset);
        Check(same.changes == 0 && same.restartChanges == 0, "an active preset has nothing to change");
        for (size_t other = 0; other < kShimQualityPresetCount; ++other)
        {
            if (other == preset)
                continue;
            const auto diff = Registry::DiffShimQualityPreset(state, other);
            Check(diff.changes > 0 && diff.restartChanges <= diff.changes, "another preset has rows to change");
        }
    }

    // One row off a preset is Custom, and the count says which kind of row.
    Registry::ShimQualityPresetState state = StateOf(2);
    const size_t fxaa = LineOf("AntiAliasing");    // restart row
    const size_t scorch = LineOf("HullScorch");    // applies live
    state.index[fxaa] = Registry::ShimQualityPresetTarget(fxaa, 0);
    Check(Registry::ShimQualityPresetTarget(fxaa, 0) != Registry::ShimQualityPresetTarget(fxaa, 2),
          "Anti-aliasing differs between Low and High");
    Check(Registry::DetectShimQualityPreset(state) == kShimQualityPresetCustom, "one changed row reads Custom");
    auto diff = Registry::DiffShimQualityPreset(state, 2);
    Check(diff.changes == 1 && diff.restartChanges == 1, "a changed restart row counts as a restart change");

    state = StateOf(2);
    state.index[scorch] = Registry::ShimQualityPresetTarget(scorch, 0);
    diff = Registry::DiffShimQualityPreset(state, 2);
    Check(diff.changes == 1 && diff.restartChanges == 0, "a changed live row needs no restart");

    // The reader asks for each owned row once, in table order.
    size_t calls = 0;
    bool inOrder = true;
    const Registry::ShimQualityPresetState read =
        Registry::ReadShimQualityPresetState([&](const ShimSettingDescriptor& setting) {
            inOrder = inOrder && calls < kShimQualityPresetRowCount &&
                      std::strcmp(setting.key, kShimQualityPresetRows[calls].key) == 0;
            ++calls;
            return setting.defaultIndex;
        });
    Check(calls == kShimQualityPresetRowCount && inOrder, "state is read once per owned row, in table order");
    const size_t fresh = Registry::DetectShimQualityPreset(read);
    std::printf("rows at their absent-key defaults read as: %s\n",
                fresh < kShimQualityPresetCount ? kPresetNames[fresh] : "Custom");
}

static void CheckRows()
{
    // The Video row shows the state: the four presets in order, then Custom.
    const auto* stateRow = FindRow("Quality Preset");
    OpenShimTest::Require(stateRow != nullptr, "Quality Preset row exists");
    Check(stateRow->applyGroup == ShimSettingApplyGroup::QualityPresetState, "Quality Preset is the state row");
    Check(stateRow->section == nullptr && stateRow->key == nullptr, "Quality Preset has no ini key of its own");
    Check(stateRow->valueCount == kShimQualityPresetCount + 1, "Quality Preset shows four presets and Custom");
    for (size_t preset = 0; preset < kShimQualityPresetCount && preset < stateRow->valueCount; ++preset)
        Check(std::strcmp(stateRow->valueLabels[preset], kPresetNames[preset]) == 0,
              std::string("state value ") + kPresetNames[preset] + " is in preset order");
    Check(stateRow->valueCount > kShimQualityPresetCustom &&
              std::strcmp(stateRow->valueLabels[kShimQualityPresetCustom], "Custom") == 0,
          "the state after the presets is Custom");
    Check(stateRow->defaultIndex == kShimQualityPresetCustom, "the state row rests on Custom");

    const auto* video = FindCategory("Video");
    const auto* quality = FindCategory("Quality");
    OpenShimTest::Require(video != nullptr && quality != nullptr, "Video and Quality pages exist");
    Check(CategoryLists(*video, "Quality Preset"), "Quality Preset is on the Video page");
    Check(quality->rowCount == kShimQualityPresetCount, "the Quality page has one row per preset");

    size_t applyRows = 0;
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
        if (setting.applyGroup == ShimSettingApplyGroup::QualityPresetApply)
            ++applyRows;
    Check(applyRows == kShimQualityPresetCount, "there is one apply row per preset");

    for (size_t preset = 0; preset < kShimQualityPresetCount; ++preset)
    {
        const char* label = Registry::kShimQualityPresetRowLabels[preset];
        const auto* row = FindRow(label);
        OpenShimTest::Require(row != nullptr, "preset row exists");
        Check(row->applyGroup == ShimSettingApplyGroup::QualityPresetApply, std::string(label) + " applies a preset");
        Check(row->section == nullptr && row->key == nullptr, std::string(label) + " has no ini key");
        // Apply / Confirm? / Active: resting, armed, and matching.
        Check(row->valueCount == 3, std::string(label) + " has resting, armed and active states");
        Check(Registry::ShimQualityPresetFromRowLabel(label) == preset, std::string(label) + " maps to its preset");
        Check(preset < quality->rowCount && std::strcmp(quality->rows[preset], label) == 0,
              std::string(label) + " is on the Quality page in preset order");
    }
    Check(Registry::ShimQualityPresetFromRowLabel("Reset to Stock") == kShimQualityPresetCount,
          "another action row is not a preset");
    Check(Registry::ShimQualityPresetFromRowLabel(nullptr) == kShimQualityPresetCount, "a null label is not a preset");
}

int main()
{
    CheckTableNamesRegistryRows();
    CheckPresetsAreDistinct();
    CheckMatching();
    CheckRows();
    std::printf("quality presets: %zu owned rows, %zu presets\n", kShimQualityPresetRowCount,
                kShimQualityPresetCount);
    return OpenShimTest::ExitCode();
}
