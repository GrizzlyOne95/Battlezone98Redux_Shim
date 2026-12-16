// The options-UI localization table: the shipped CSV parses, every registry
// row, value label, category and pseudo row has its key, the English column
// matches the compiled text, and lookups fall back to English instead of
// blank. Docs/OPTIONS_UI_LOCALIZATION.md.
#include "audio_output_policy.h"
#include "bool_token.h"
#include "frame_limiter_policy.h"
#include "game_speed_policy.h"
#include "options_ui_l10n.h"
#include "test_check.h"

#include <cctype>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>

#ifndef OPENSHIM_L10N_TABLE
#error OPENSHIM_L10N_TABLE must name resources/localization/openshim_localization.csv
#endif

using OpenShimTest::Check;
namespace L10n = BZROpenShim::OptionsL10n;

namespace Registry
{
    // bzr_options_ui.h carries the real enum but also __thiscall engine
    // types the Linux lane cannot compile; the .inc only names enumerators,
    // so a new apply group must be added here as well.
    enum class ShimSettingApplyGroup
    {
        GlobalImprovement, UnderAttackAlert, TargetReticle, JetFlames, UnitVo, GlobalTurbo,
        NoDamageSlowdown,
        Headlights, PilotFlashlight, AutoSave, HudFeedback, HudPalette, ContextualHud,
        BzrNetRoute, RenderProfile, LiveEngineToggle, ReadOnNextUse, RestartRequired,
        SteamLauncher, MenuAccessibility,
        CareerStatsReset, ResetToStock, TroubleshootingBundle, RunBenchmark,
        QualityPresetState, QualityPresetApply,
        HudFadingPreset, CustomizeShip,
    };

#include "../src/patches/bzr_options_registry.inc"
#include "../src/patches/bzr_options_index.inc"
#include "../src/patches/bzr_options_hud_fading.inc"
#include "../src/patches/bzr_options_categories.inc"
}

static std::string ReadFile(const char* path)
{
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

static bool EnglishIs(const L10n::Table& table, const std::string& key, const char* english)
{
    const char* cell = table.Find(key, L10n::English);
    const bool ok = cell && english && std::strcmp(cell, english) == 0;
    if (!ok)
        OpenShimTest::Fail("%s: English cell is \"%s\", code has \"%s\"", key.c_str(), cell ? cell : "(missing)",
                           english ? english : "(null)");
    return ok;
}

static void CheckShippedTable()
{
    const std::string text = ReadFile(OPENSHIM_L10N_TABLE);
    OpenShimTest::Require(!text.empty(), "shipped localization table is readable");
    const std::string header = "Key~English~French~German~Spanish~Italian~Russian~Portuguese\r\n";
    Check(text.compare(0, header.size(), header) == 0,
          "table starts with the stock header and CRLF");
    Check(text.find('\t') == std::string::npos, "table has no tabs");
    Check(!(text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF), "table is ANSI, not UTF-8 with BOM");

    L10n::Table table;
    std::string error;
    OpenShimTest::Require(table.Parse(text, &error), "shipped localization table parses");

    std::set<std::string> seen;
    for (const auto& key : table.KeysInOrder())
    {
        if (!seen.insert(key).second)
            OpenShimTest::Fail("duplicate key %s", key.c_str());
        if (key.compare(0, 9, "openshim_") != 0)
            OpenShimTest::Fail("key %s is outside the openshim_ namespaces", key.c_str());
    }

    std::set<std::string> iniKeys;
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
    {
        Check(setting.label && *setting.label, "every row has an English label");
        Check(setting.description && *setting.description, std::string(setting.label) + " has a description");
        if (setting.key && *setting.key)
            Check(iniKeys.insert(setting.key).second, std::string("ini key is unique: ") + setting.key);
        EnglishIs(table, L10n::RowKey(setting.key, setting.label, "label"), setting.label);
        EnglishIs(table, L10n::RowKey(setting.key, setting.label, "desc"), setting.description);
        for (size_t i = 0; i < setting.valueCount; ++i)
        {
            const std::string own = L10n::RowValueKey(setting.key, setting.label, setting.values[i]);
            if (table.Has(own))
                EnglishIs(table, own, setting.valueLabels[i]);
            else
                EnglishIs(table, L10n::CommonValueKey(setting.valueLabels[i]), setting.valueLabels[i]);
        }
    }

    for (const auto& category : Registry::kShimSettingsCategories)
    {
        EnglishIs(table, L10n::CategoryKey(category.name, "name"), category.name);
        EnglishIs(table, L10n::CategoryKey(category.name, "title"), category.title);
        EnglishIs(table, L10n::CategoryKey(category.name, "blurb"), category.blurb);
    }

    const char* const pseudoRows[] = {
        Registry::kShimRowUpdateCheck, Registry::kShimRowKeyBindings, Registry::kShimRowMenuTheme,
        Registry::kShimRowBans, Registry::kShimRowNextPage,
    };
    for (const char* row : pseudoRows)
    {
        EnglishIs(table, "openshim_ui:row:" + L10n::Slug(row) + ":label", row);
        Check(table.Has("openshim_ui:row:" + L10n::Slug(row) + ":desc"), std::string(row) + " has a description key");
    }
    // A link row is described by the blurb of the page it opens.
    for (const auto& link : Registry::kShimLinkRows)
        EnglishIs(table, "openshim_ui:row:" + L10n::Slug(link.label) + ":label", link.label);

    std::printf("shipped table: %zu keys, %zu registry rows, %zu categories\n", table.Size(),
                sizeof(Registry::g_ShimSettingsRegistry) / sizeof(Registry::g_ShimSettingsRegistry[0]),
                sizeof(Registry::kShimSettingsCategories) / sizeof(Registry::kShimSettingsCategories[0]));
}

static void CheckFallback()
{
    // File order is the stock one: Russian before Portuguese.
    const char* text =
        "\xEF\xBB\xBF"
        "Key~English~French~German~Spanish~Italian~Russian~Portuguese\r\n"
        "~~~~~~~\r\n"
        "\r\n"
        "a:full~On~Oui~An~Si~Si~\xC2\xEA\xEB~Ligado\r\n"
        "a:sparse~Off~Non~~~~~\r\n"
        "a:short~Back~Retour\n"
        "a:dup~First~Premier~~~~~\r\n"
        "a:dup~Second~Deuxieme~~~~~\r\n";
    L10n::Table table;
    std::string error;
    Check(table.Parse(text, &error), "BOM, spacers, blank lines and LF-only lines parse");
    Check(table.Size() == 4, "four distinct keys");

    Check(std::strcmp(table.Find("a:full", L10n::Russian), "\xC2\xEA\xEB") == 0,
          "language 7 reads the Russian column byte for byte (cp1251)");
    Check(std::strcmp(table.Find("a:full", L10n::Portuguese), "Ligado") == 0,
          "language 6 reads the Portuguese column although it is last in the file");
    Check(std::strcmp(table.Find("a:dup", L10n::French), "Deuxieme") == 0, "a later duplicate wins");
    Check(table.Find("a:sparse", L10n::German) == nullptr, "an empty cell is missing, never \"\"");
    Check(table.Find("a:short", L10n::Spanish) == nullptr, "a short row is missing its trailing cells");
    Check(table.Find("a:full", 0) == nullptr && table.Find("a:full", 8) == nullptr, "out-of-range languages miss");

    const std::string sparse[] = { "a:sparse" };
    Check(std::strcmp(L10n::Pick(table, L10n::German, sparse, 1, "Off"), "Off") == 0, "empty cell falls back to English");
    Check(std::strcmp(L10n::Pick(table, L10n::French, sparse, 1, "Off"), "Non") == 0, "present cell is used");
    const std::string unknown[] = { "a:nope" };
    Check(std::strcmp(L10n::Pick(table, L10n::French, unknown, 1, "Code"), "Code") == 0, "unknown key falls back to English");
    const std::string full[] = { "a:full" };
    Check(std::strcmp(L10n::Pick(table, L10n::English, full, 1, "Compiled"), "Compiled") == 0,
          "English always returns the compiled string, not the table's");
    Check(std::strcmp(L10n::Pick(table, 9, full, 1, "Compiled"), "Compiled") == 0, "unknown language is English");
    const std::string chain[] = { "a:sparse", "a:full" };
    Check(std::strcmp(L10n::Pick(table, L10n::German, chain, 2, "x"), "An") == 0, "the first non-empty key in a chain wins");

    L10n::Table bad;
    Check(!bad.Parse("Name~English\r\nx~y\r\n", &error), "a header without Key is rejected");
    Check(!bad.Parse("Key~French\r\n", &error), "a header without English is rejected");
    Check(!bad.Parse("", &error), "an empty table is rejected");

    Check(L10n::Slug("Reticle & Hits") == "ReticleHits", "slug keeps ASCII letters and digits");
    Check(L10n::RowKey("RenderProfile", "Render Profile", "label") == "openshim_opt:RenderProfile:label",
          "a row is named by its ini key");
    Check(L10n::RowKey("", "Reset Career Stats", "desc") == "openshim_opt:ResetCareerStats:desc",
          "a keyless row is named by its label");
    Check(L10n::RowValueKey("RenderProfile", "x", "Enhanced") == "openshim_opt:RenderProfile:value:Enhanced",
          "a value is named by the ini value it writes");
}

// Reset to Stock must classify every row: a new row has to be given a stock
// value or an explicit reason to be left alone.
static void CheckStockClassification()
{
    std::set<std::string> stockKeys, keepKeys;
    for (const auto& stock : Registry::kShimSettingsStockValues)
        Check(stockKeys.insert(stock.key).second, std::string("stock value listed once: ") + stock.key);
    for (const char* key : Registry::kShimSettingsStockKeepKeys)
    {
        Check(keepKeys.insert(key).second, std::string("keep key listed once: ") + key);
        Check(!stockKeys.count(key), std::string("key is both reset and kept: ") + key);
    }

    size_t rows = 0;
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
    {
        if (!setting.key)
            continue;
        ++rows;
        const bool kept = keepKeys.count(setting.key) != 0;
        const Registry::ShimSettingStockValue* stock = nullptr;
        for (const auto& entry : Registry::kShimSettingsStockValues)
            if (std::strcmp(entry.key, setting.key) == 0)
                stock = &entry;
        Check(kept || stock, std::string(setting.key) + " has a Reset to Stock classification");
        if (!stock)
            continue;
        bool valid = false;
        for (size_t i = 0; i < setting.valueCount; ++i)
            valid |= std::strcmp(setting.values[i], stock->value) == 0;
        Check(valid, std::string(setting.key) + " stock value is one of its values");
    }
    Check(stockKeys.size() + keepKeys.size() == rows, "every classified key is a registry row");
}

// Every registry row is on exactly one category screen, and every category label is
// a registry row or a pseudo row. The runtime only logs a miss, so a new row
// without a category entry ships unreachable.
static void CheckCategoryCoverage()
{
    std::set<std::string> pseudoRows = {
        Registry::kShimRowUpdateCheck, Registry::kShimRowKeyBindings, Registry::kShimRowMenuTheme,
        Registry::kShimRowBans, Registry::kShimRowNextPage,
    };
    std::set<size_t> opened; // categories a link row or a hub tile opens
    for (const auto& link : Registry::kShimLinkRows)
    {
        Check(pseudoRows.insert(link.label).second, std::string(link.label) + " is one link row");
        Check(opened.insert(link.category).second, std::string(link.label) + " opens a page no other link opens");
    }
    std::set<std::string> registryLabels;
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
        registryLabels.insert(setting.label);

    std::set<std::string> listed;
    // A category screen has 2 columns of 8 slots (kShimCategoryMaxRows in bzr_options_ui.cpp); the
    // row loop drops anything past the 16th silently, link rows included.
    constexpr size_t kMaxRowsPerPage = 16;
    const size_t hubTiles = Registry::ShimCategoryIndex("System") + 1;
    Check(hubTiles == 9, "the hub has nine tiles");
    std::set<std::string> shortcuts;
    for (size_t c = 0; c < Registry::kShimSettingsCategoryCount; ++c)
    {
        const auto& category = Registry::kShimSettingsCategories[c];
        // Quality opens from the Quality Preset row itself.
        Check(c < hubTiles || opened.count(c) || std::strcmp(category.name, "Quality") == 0,
              std::string(category.name) + " can be reached");
        Check(category.rowCount <= kMaxRowsPerPage,
              std::string(category.name) + " fits the 16 slots of a category page");
        std::set<std::string> onPage;
        for (size_t r = 0; r < category.rowCount; ++r)
        {
            const std::string row = category.rows[r];
            Check(registryLabels.count(row) || pseudoRows.count(row),
                  std::string(category.name) + " lists known row \"" + row + "\"");
            Check(onPage.insert(row).second, "\"" + row + "\" is on " + category.name + " once");
            if (Registry::IsShimShortcutCategory(c))
                shortcuts.insert(row);
            else
                Check(listed.insert(row).second, "\"" + row + "\" has only one home page");
        }
    }
    // A shortcut page repeats rows; it is never a row's only place. The link
    // to the Accessibility page has no other home.
    for (const std::string& row : shortcuts)
        Check(listed.count(row) != 0 || row == Registry::kShimRowAccessibility, "\"" + row + "\" also has a home page");
    for (const std::string& label : registryLabels)
        Check(listed.count(label) != 0, label + " is in a category");
}

static const Registry::ShimSettingDescriptor* FindRow(const char* label)
{
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
        if (std::strcmp(setting.label, label) == 0)
            return &setting;
    return nullptr;
}

// Changed Settings lists nothing on a fresh install: the shipped index of every
// row is what the shipped openshim.ini gives it.
static void CheckShippedValues()
{
    const std::string text = ReadFile(OPENSHIM_SHIPPED_INI);
    OpenShimTest::Require(!text.empty(), "shipped openshim.ini is readable");
    std::map<std::string, std::string> ini; // "section|key", lower case
    const auto lower = [](std::string s) {
        for (char& ch : s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    };
    const auto trim = [](const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r") - a + 1);
    };
    std::istringstream lines(text);
    std::string line, section;
    while (std::getline(lines, line))
    {
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#')
            continue;
        if (line[0] == '[')
        {
            section = lower(line.substr(1, line.find(']') - 1));
            continue;
        }
        const size_t eq = line.find('=');
        if (eq != std::string::npos)
            ini[section + "|" + lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1, line.find(';', eq) - eq - 1));
    }
    size_t compared = 0;
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
    {
        if (!setting.key)
            continue;
        const auto found = ini.find(lower(setting.section) + "|" + lower(setting.key));
        if (found == ini.end())
            continue;
        ++compared;
        Check(Registry::ShimSettingShippedIndex(setting) == Registry::ShimSettingIndexFromText(setting, found->second),
              std::string(setting.key) + " = " + found->second + " in openshim.ini matches its shipped value");
        for (size_t k = 0; k < setting.pairedKeyCount; ++k)
        {
            const auto paired = ini.find(lower(setting.section) + "|" + lower(setting.pairedKeys[k].key));
            if (paired != ini.end())
                Check(paired->second == setting.pairedKeys[k].values[Registry::ShimSettingShippedIndex(setting)],
                      std::string(setting.pairedKeys[k].key) + " matches its row's shipped value");
        }
    }
    Check(compared > 100, "most rows are in the shipped openshim.ini");
    for (const auto& shipped : Registry::kShimSettingsShippedValues)
    {
        bool known = false;
        for (const auto& setting : Registry::g_ShimSettingsRegistry)
            known = known || (setting.key && std::strcmp(setting.key, shipped.key) == 0);
        Check(known, std::string(shipped.key) + " in the shipped table is a registry row");
    }
}

static void CheckHudFading()
{
    using namespace Registry;
    for (const auto& meter : kShimHudFadingMeters)
    {
        const ShimSettingDescriptor* fade = nullptr;
        const ShimSettingDescriptor* idle = nullptr;
        for (const auto& setting : g_ShimSettingsRegistry)
        {
            if (setting.key && std::strcmp(setting.key, meter.fadeKey) == 0)
                fade = &setting;
            if (setting.key && std::strcmp(setting.key, meter.idleKey) == 0)
                idle = &setting;
        }
        Check(fade && std::strcmp(fade->section, "Display") == 0, std::string(meter.fadeKey) + " is a [Display] row");
        Check(idle && std::strcmp(idle->section, "Display") == 0 && idle->values == kShimFadeOpacities,
              std::string(meter.idleKey) + " is a [Display] idle opacity row");
    }
    Check(std::strcmp(kShimFadeOpacities[kShimFadeIdleHidden], "0") == 0 &&
              std::strcmp(kShimFadeOpacities[kShimFadeIdleSubtle], "25") == 0,
          "Hidden is 0% and Subtle is 25%");

    ShimHudFadingMeterState m[kShimHudFadingMeterCount];
    const auto set = [&m](bool fades, size_t idle) {
        for (auto& meter : m)
            meter = { fades, idle, kShimFadeIdleSubtle };
    };
    set(false, kShimFadeIdleSubtle);
    Check(DetectShimHudFading(m) == kShimHudFadingOff && !ShimHudFadingLosesChoices(m), "nothing fades: Off");
    m[6].idleDefault = m[6].idle = kShimFadeIdleHidden; // the Cmd row's default
    Check(!ShimHudFadingLosesChoices(m), "untouched defaults are not choices");
    m[2].idle = 3;
    Check(DetectShimHudFading(m) == kShimHudFadingOff && ShimHudFadingLosesChoices(m), "Off over a chosen idle opacity asks first");
    set(true, kShimFadeIdleSubtle);
    Check(DetectShimHudFading(m) == kShimHudFadingSubtle && !ShimHudFadingLosesChoices(m), "all at 25%: Subtle");
    m[0].fades = false;
    Check(DetectShimHudFading(m) == kShimHudFadingCustom && ShimHudFadingLosesChoices(m), "one meter off: Custom, asks first");
    set(true, kShimFadeIdleSubtle);
    m[0].idle = kShimFadeIdleOffList;
    Check(DetectShimHudFading(m) == kShimHudFadingCustom, "a hand-typed opacity is Custom");
    set(false, kShimFadeIdleSubtle);
    m[0].idle = kShimFadeIdleOffList;
    Check(ShimHudFadingLosesChoices(m), "Off over a hand-typed opacity asks first");
    for (const auto& setting : g_ShimSettingsRegistry)
    {
        const std::string key = setting.key ? setting.key : "";
        if (key == "RadarHudIdleOpacity")
            Check(ShimSettingIsOffListNumber(setting, "40") && !ShimSettingIsOffListNumber(setting, "25") &&
                      !ShimSettingIsOffListNumber(setting, "25.0 ") && !ShimSettingIsOffListNumber(setting, "junk"),
                  "only an unlisted number is off-list");
        if (key == "FrameLimit")
            Check(ShimSettingIsOffListNumber(setting, "101"), "FrameLimit 101 is off-list");
        if (key == "RadarHudFade")
            Check(!ShimSettingIsOffListNumber(setting, "2"), "on/off rows have no off-list numbers");
        if (setting.key)
            for (size_t i = 0; i < setting.valueCount; ++i)
                Check(!ShimSettingIsOffListNumber(setting, setting.values[i]), key + " lists its own values");
    }
    set(true, kShimFadeIdleHidden);
    Check(DetectShimHudFading(m) == kShimHudFadingHidden && !ShimHudFadingLosesChoices(m), "all at 0%: Hidden");
    Check(NextShimHudFading(kShimHudFadingOff) == kShimHudFadingSubtle && NextShimHudFading(kShimHudFadingSubtle) == kShimHudFadingHidden &&
              NextShimHudFading(kShimHudFadingHidden) == kShimHudFadingOff && NextShimHudFading(kShimHudFadingCustom) == kShimHudFadingOff,
          "Off, Subtle, Hidden, Off; Custom goes to Off");
}

static void CheckTweakedRows()
{
    // Removed rows are gone; the keys stay readable from the ini only.
    for (const char* gone : { "Empty Craft Glow", "Emissive Pulse", "Star Twinkle", "Show Own MP Flag",
                              "Live Nickname", "Mesh Chunks", "Fracture Debris", "No Smoothing" })
        Check(FindRow(gone) == nullptr, std::string(gone) + " is no longer a row");

    // Input Smoothing: DisableControlSmoothing is inverted. On writes 0.
    const auto* smooth = FindRow("Input Smoothing");
    OpenShimTest::Require(smooth != nullptr, "Input Smoothing row exists");
    Check(std::strcmp(smooth->key, "DisableControlSmoothing") == 0, "Input Smoothing key");
    Check(std::strcmp(smooth->values[0], "0") == 0 && std::strcmp(smooth->values[1], "1") == 0,
          "Input Smoothing On writes 0, Off writes 1");
    Check(Registry::ShimSettingIndexFromText(*smooth, "0") == 0, "smoothing 0 reads On");
    Check(Registry::ShimSettingIndexFromText(*smooth, "1") == 1, "smoothing 1 reads Off");
    Check(Registry::ShimSettingIndexFromText(*smooth, "false") == 0, "smoothing false reads On");
    Check(Registry::ShimSettingIndexFromText(*smooth, "True") == 1, "smoothing true reads Off");
    Check(Registry::ShimSettingIndexFromText(*smooth, "no") == 0, "smoothing no reads On");
    Check(Registry::ShimSettingIndexFromText(*smooth, "garbage") == 0, "smoothing garbage reads default On");
    Check(smooth->defaultIndex == 0, "smoothing absent key shows On");

    // Plain on/off rows keep their synonyms.
    const auto* raw = FindRow("Raw Mouse Input");
    OpenShimTest::Require(raw != nullptr, "Raw Mouse Input row exists");
    Check(Registry::ShimSettingIndexFromText(*raw, "true") == 0, "on/off true reads On");
    Check(Registry::ShimSettingIndexFromText(*raw, "off") == 1, "on/off off reads Off");

    // [Audio] Master Volume and Mono Audio (#1479): both live, both stock by
    // default, and the Master Volume row shows what the feature plays.
    const auto* master = FindRow("Master Volume");
    OpenShimTest::Require(master != nullptr, "Master Volume row exists");
    Check(std::strcmp(master->section, "Audio") == 0 && std::strcmp(master->key, "MasterVolume") == 0,
          "Master Volume is [Audio] MasterVolume");
    Check(master->applyGroup == Registry::ShimSettingApplyGroup::LiveEngineToggle, "Master Volume applies live");
    Check(std::strcmp(master->values[master->defaultIndex], "100") == 0, "Master Volume defaults to 100%");
    Check(Registry::ShimSettingIndexFromText(*master, "100") == 10, "MasterVolume 100 reads 100%");
    Check(Registry::ShimSettingIndexFromText(*master, "50") == 5, "MasterVolume 50 reads 50%");
    Check(Registry::ShimSettingIndexFromText(*master, " 0 ") == 0, "MasterVolume 0 reads 0%");
    Check(Registry::ShimSettingIndexFromText(*master, "87") == 9, "MasterVolume 87 shows nearest 90%");
    Check(Registry::ShimSettingIndexFromText(*master, "3") == 1, "MasterVolume 3 shows 10%, not silent");
    Check(Registry::ShimSettingIndexFromText(*master, "97") == 9, "MasterVolume 97 shows 90%, not untouched");
    Check(Registry::ShimSettingIndexFromText(*master, "85") == 8, "MasterVolume 85 shows 80% (a tie goes down)");
    Check(Registry::ShimSettingIndexFromText(*master, "-50") == 10, "a signed MasterVolume shows 100% (the feature plays 100%)");
    Check(Registry::ShimSettingIndexFromText(*master, "50%") == 10, "MasterVolume with a % sign shows 100%");
    Check(Registry::ShimSettingIndexFromText(*master, "150") == 10, "out-of-range MasterVolume shows 100%");
    Check(Registry::ShimSettingIndexFromText(*master, "loud") == 10, "invalid MasterVolume shows 100%");
    for (size_t index = 0; index < master->valueCount; ++index)
    {
        uint32_t percent = 0;
        Check(BZROpenShim::AudioOutputPolicy::ParseMasterPercent(master->values[index], percent),
              "every Master Volume stop is a value the feature accepts");
    }
    const auto* mono = FindRow("Mono Audio");
    OpenShimTest::Require(mono != nullptr, "Mono Audio row exists");
    Check(std::strcmp(mono->section, "Audio") == 0 && std::strcmp(mono->key, "MonoAudio") == 0,
          "Mono Audio is [Audio] MonoAudio");
    Check(mono->applyGroup == Registry::ShimSettingApplyGroup::LiveEngineToggle, "Mono Audio applies live");
    Check(std::strcmp(mono->values[mono->defaultIndex], "0") == 0, "Mono Audio defaults to off");
    // HDR display output (#1481): off when the key is absent; paper white is
    // a number, so a hand-typed value shows its nearest row.
    const auto* hdrOutput = FindRow("HDR Display Output");
    OpenShimTest::Require(hdrOutput != nullptr, "HDR Display Output row exists");
    Check(std::strcmp(hdrOutput->key, "HdrOutput") == 0 && hdrOutput->defaultIndex == 1,
          "HDR Display Output is off by default");
    const auto* paperWhite = FindRow("HDR Paper White");
    OpenShimTest::Require(paperWhite != nullptr, "HDR Paper White row exists");
    Check(std::strcmp(paperWhite->values[paperWhite->defaultIndex], "200") == 0, "paper white defaults to 200");
    Check(Registry::ShimSettingIndexFromText(*paperWhite, "200.0") == paperWhite->defaultIndex,
          "paper white 200.0 reads 200 nits");
    Check(std::strcmp(paperWhite->values[Registry::ShimSettingIndexFromText(*paperWhite, "260")], "250") == 0,
          "paper white 260 shows nearest 250 nits");
    Check(Registry::ShimSettingIndexFromText(*paperWhite, "bright") == paperWhite->defaultIndex,
          "paper white junk shows the default");

    // Game Speed matches numerically: 0.5 / 1.0 / 1.5 / 2.0 / 3.0 / 4.0.
    const auto* speed = FindRow("Game Speed");
    OpenShimTest::Require(speed != nullptr, "Game Speed row exists");
    Check(Registry::ShimSettingIndexFromText(*speed, "2") == 3, "GameSpeed 2 reads 2x");
    Check(Registry::ShimSettingIndexFromText(*speed, "1.50") == 2, "GameSpeed 1.50 reads 1.5x");
    Check(Registry::ShimSettingIndexFromText(*speed, "1") == 1, "GameSpeed 1 reads 1x");
    Check(Registry::ShimSettingIndexFromText(*speed, "4x") == 5, "GameSpeed 4x reads 4x");
    Check(Registry::ShimSettingIndexFromText(*speed, "0.25") == 0, "GameSpeed 0.25 shows nearest 0.5x");
    Check(Registry::ShimSettingIndexFromText(*speed, "2.6") == 4, "GameSpeed 2.6 shows nearest 3x");
    Check(Registry::ShimSettingIndexFromText(*speed, "9") == 1, "out-of-range GameSpeed shows 1x (the feature runs 1x)");
    Check(Registry::ShimSettingIndexFromText(*speed, "fast") == 1, "invalid GameSpeed shows 1x");

    // Frame Limit matches the way the limiter parses: 0 / 30 / 60 / 90 / 120 /
    // 144 / 165 / 240, an accepted off-list cap shows the nearest cap, and
    // text the limiter refuses shows Off because the limiter is off.
    const auto* limit = FindRow("Frame Limit");
    OpenShimTest::Require(limit != nullptr, "Frame Limit row exists");
    Check(limit->defaultIndex == 0 && std::strcmp(limit->values[0], "0") == 0,
          "Frame Limit absent key shows Off");
    Check(limit->applyGroup == Registry::ShimSettingApplyGroup::LiveEngineToggle,
          "Frame Limit applies live");
    Check(Registry::ShimSettingIndexFromText(*limit, "0") == 0, "FrameLimit 0 reads Off");
    Check(Registry::ShimSettingIndexFromText(*limit, "off") == 0, "FrameLimit off reads Off");
    Check(Registry::ShimSettingIndexFromText(*limit, "60") == 2, "FrameLimit 60 reads 60 fps");
    Check(Registry::ShimSettingIndexFromText(*limit, " 144 ") == 5, "FrameLimit 144 reads 144 fps");
    Check(Registry::ShimSettingIndexFromText(*limit, "240") == 7, "FrameLimit 240 reads 240 fps");
    Check(Registry::ShimSettingIndexFromText(*limit, "75") == 2, "FrameLimit 75 shows nearest 60 fps");
    Check(Registry::ShimSettingIndexFromText(*limit, "20") == 1, "FrameLimit 20 shows nearest 30 fps, not Off");
    Check(Registry::ShimSettingIndexFromText(*limit, "1000") == 7, "FrameLimit 1000 shows nearest 240 fps");
    Check(Registry::ShimSettingIndexFromText(*limit, "5") == 0, "FrameLimit below the floor shows Off (limiter is off)");
    Check(Registry::ShimSettingIndexFromText(*limit, "-60") == 0, "FrameLimit -60 shows Off (limiter refuses it)");
    Check(Registry::ShimSettingIndexFromText(*limit, "60fps") == 0, "FrameLimit 60fps shows Off (limiter refuses it)");
    for (size_t index = 0; index < limit->valueCount; ++index)
    {
        uint32_t fps = 0;
        Check(BZROpenShim::FrameLimiterPolicy::ParseLimit(limit->values[index], fps),
              "every Frame Limit row value is one the limiter accepts");
        Check(Registry::ShimSettingIndexFromText(*limit, limit->values[index]) == index,
              "every Frame Limit row value reads back as its own row");
    }

    // VSync: plain on/off, On when the key is absent (Ogre.cfg untouched),
    // and a restart row because Ogre reads the value once at start.
    const auto* vsync = FindRow("VSync");
    OpenShimTest::Require(vsync != nullptr, "VSync row exists");
    Check(vsync->defaultIndex == 0 && std::strcmp(vsync->values[0], "1") == 0,
          "VSync absent key shows On");
    Check(vsync->applyGroup == Registry::ShimSettingApplyGroup::RestartRequired,
          "VSync is a restart row");
    Check(std::strcmp(vsync->section, "Graphics") == 0 && std::strcmp(vsync->key, "VSync") == 0,
          "VSync row writes [Graphics] VSync, the key the bootstrap reads");

    // DX11 SSAO / Cinematic Look rows: numeric match, default row when absent,
    // shipped defaults select the default rows, live-apply group.
    struct FxCase { const char* label; const char* key; const char* text; size_t expect; };
    const FxCase fx[] = {
        { "SSAO Strength", "ScreenSpaceAOStrength", "1.0", 2 }, { "SSAO Strength", "ScreenSpaceAOStrength", "1", 2 },
        { "SSAO Strength", "ScreenSpaceAOStrength", "1.6", 4 }, { "SSAO Strength", "ScreenSpaceAOStrength", "x", 2 },
        { "SSAO Sunlight", "ScreenSpaceAODirect", "0.3", 2 }, { "SSAO Sunlight", "ScreenSpaceAODirect", "0.30", 2 },
        { "SSAO Sunlight", "ScreenSpaceAODirect", "0", 0 },
        { "Look Strength", "CinematicLookStrength", "1.0", 3 }, { "Look Strength", "CinematicLookStrength", "0.6", 1 },
        { "Look Sharpen", "CinematicSharpen", "0.35", 2 }, { "Look Sharpen", "CinematicSharpen", "0", 0 },
        { "Look Sharpen", "CinematicSharpen", "", 2 },
    };
    for (const FxCase& c : fx)
    {
        const auto* row = FindRow(c.label);
        OpenShimTest::Require(row != nullptr, "DX11 fx row exists");
        Check(std::strcmp(row->key, c.key) == 0 && std::strcmp(row->section, "DX11Enhanced") == 0, "fx row writes its [DX11Enhanced] key");
        Check(Registry::ShimSettingIndexFromText(*row, c.text) == c.expect, "fx numeric value selects its row");
        Check(row->applyGroup == Registry::ShimSettingApplyGroup::LiveEngineToggle, "fx row applies live");
    }
    for (const char* toggle : { "DX11 SSAO", "DX11 Cinematic Look" })
    {
        const auto* row = FindRow(toggle);
        OpenShimTest::Require(row != nullptr, "DX11 fx toggle exists");
        Check(Registry::ShimSettingIndexFromText(*row, "1") == 0, "fx toggle 1 reads On");
        Check(Registry::ShimSettingIndexFromText(*row, "0") == 1, "fx toggle 0 reads Off");
        Check(std::strcmp(row->values[row->defaultIndex], "0") == 0, "fx toggle defaults Off");
    }

    // Brightness (#1473): [Graphics] Brightness, numeric match, 100% (no
    // change) when absent or unreadable, live apply, on the Lighting page.
    const auto* brightness = FindRow("Brightness");
    OpenShimTest::Require(brightness != nullptr, "Brightness row exists");
    Check(std::strcmp(brightness->section, "Graphics") == 0 && std::strcmp(brightness->key, "Brightness") == 0,
        "Brightness row writes [Graphics] Brightness");
    Check(brightness->applyGroup == Registry::ShimSettingApplyGroup::LiveEngineToggle, "Brightness applies live");
    Check(std::strcmp(brightness->values[brightness->defaultIndex], "1.0") == 0 &&
          std::strcmp(brightness->valueLabels[brightness->defaultIndex], "100%") == 0, "Brightness defaults to 100%");
    struct BrightnessCase { const char* text; const char* label; };
    const BrightnessCase brightnessCases[] = {
        { "1.0", "100%" }, { "1", "100%" }, { "1.00", "100%" }, { "", "100%" }, { "bright", "100%" }, { "120%", "100%" },
        { "0.7", "70%" }, { "1.2", "120%" }, { "1.20", "120%" }, { "1.5", "150%" },
        { "0.5", "70%" }, { "2.0", "150%" }, { "1.26", "130%" },
    };
    for (const BrightnessCase& c : brightnessCases)
        Check(std::strcmp(brightness->valueLabels[Registry::ShimSettingIndexFromText(*brightness, c.text)], c.label) == 0,
            std::string("Brightness \"") + c.text + "\" shows " + c.label);
    bool brightnessOnVideo = false;
    for (const char* label : Registry::kShimCategoryVideo)
        brightnessOnVideo = brightnessOnVideo || std::strcmp(label, "Brightness") == 0;
    Check(brightnessOnVideo, "Brightness is on the Video page");
    bool brightnessStock = false;
    for (const auto& stock : Registry::kShimSettingsStockValues)
        brightnessStock = brightnessStock || (std::strcmp(stock.key, "Brightness") == 0 && std::strcmp(stock.value, "1.0") == 0);
    Check(brightnessStock, "Reset to Stock writes Brightness = 1.0");

    // Destruction Chunks: one row drives FractureOnePiece, ChunkMeshes and
    // FracturePerPart. Off / Stock / Whole Hull / Per Part, default Whole Hull.
    const auto* chunks = FindRow("Destruction Chunks");
    OpenShimTest::Require(chunks != nullptr, "Destruction Chunks row exists");
    Check(std::strcmp(chunks->key, "FractureOnePiece") == 0, "Destruction Chunks primary key");
    Check(chunks->valueCount == 4 && chunks->defaultIndex == 2, "Destruction Chunks has 4 modes, default Whole Hull");
    Check(chunks->pairedKeyCount == 2 &&
              std::strcmp(chunks->pairedKeys[0].key, "ChunkMeshes") == 0 &&
              std::strcmp(chunks->pairedKeys[1].key, "FracturePerPart") == 0,
          "Destruction Chunks drives ChunkMeshes and FracturePerPart");
    // Every mode is a distinct key combination, so the read path can tell them apart.
    for (size_t a = 0; a < chunks->valueCount; ++a)
        for (size_t b = a + 1; b < chunks->valueCount; ++b)
        {
            bool same = std::strcmp(chunks->values[a], chunks->values[b]) == 0;
            for (size_t k = 0; same && k < chunks->pairedKeyCount; ++k)
                same = std::strcmp(chunks->pairedKeys[k].values[a], chunks->pairedKeys[k].values[b]) == 0;
            Check(!same, "Destruction Chunks modes are distinct");
        }
    // The default mode must equal every key's absent value (a fresh ini).
    Check(std::strcmp(chunks->values[chunks->defaultIndex], "1") == 0, "default mode leaves FractureOnePiece on");
    // A null absentValue matches any mode; ChunkMeshes is off when missing, so it must be null.
    Check(chunks->pairedKeys[0].absentValue == nullptr, "missing ChunkMeshes does not pick a mode");
    for (size_t k = 0; k < chunks->pairedKeyCount; ++k)
        Check(!chunks->pairedKeys[k].absentValue ||
                  std::strcmp(chunks->pairedKeys[k].values[chunks->defaultIndex], chunks->pairedKeys[k].absentValue) == 0,
              "default mode matches the paired key's absent value");
    for (const auto& setting : Registry::g_ShimSettingsRegistry)
        for (size_t k = 0; k < setting.pairedKeyCount; ++k)
            Check(std::strcmp(setting.pairedKeys[k].key, setting.key) != 0, "paired key differs from primary");
}

int main()
{
    CheckShippedValues();
    CheckHudFading();
    CheckTweakedRows();
    CheckFallback();
    CheckShippedTable();
    CheckStockClassification();
    CheckCategoryCoverage();
    return OpenShimTest::ExitCode();
}
