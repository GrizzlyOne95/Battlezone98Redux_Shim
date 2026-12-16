// Menu Text Size and Menu Narration for the OpenShim Options hub and pages
// (issue #1480). Included once inside BZROpenShim::Hooks by bzr_options_ui.cpp,
// after the text-fit helpers, the localization helpers and the hub/category
// geometry. The rules are in include/ui_text_size_policy.h and
// include/menu_narration_policy.h, which the host tests cover; this file is
// the part that touches the engine's widgets.
//
// Both features are inert at their defaults. With [Display] MenuTextSize at
// Normal the engine's text scale call is never bound or called and no extra
// label is built, and with [General] MenuNarration at 0 no speech thread or
// COM object exists.

namespace TextSize = BZROpenShim::UiTextSizePolicy;

// cUI_Text scale setter (patches.json "UiTextSetScale"): __thiscall(float),
// stores the per-text scale and re-lays the text out when it changed. The
// stock button caption scale call (SetButtonTextScale) forwards to it.
static uint32_t g_UiTextSetScaleAddr = 0;
static TextSize::Level g_ShimMenuTextLevel = TextSize::Level::Normal;

// Bound on first need only. A build whose bytes differ keeps every label at
// the stock size (fail closed) and says so once in the log.
static bool ShimUiTextScaleBound()
{
    static int s_state = 0; // 0=unchecked 1=bound -1=unavailable
    if (s_state == 0)
    {
        const HookEngine::EngineRow rows[] = {
            { "UiTextSetScale", &g_UiTextSetScaleAddr },
        };
        s_state = HookEngine::BindEngineRows("Menu Text Size", rows) ? 1 : -1;
        if (s_state < 0)
        {
            g_UiTextSetScaleAddr = 0;
            Log(L"[SETTINGSUI] UiTextSetScale does not bind; Menu Text Size stays Normal\n");
        }
    }
    return s_state > 0;
}

// Re-reads both keys. Runs when an Options screen is built and whenever its
// values are refreshed, so a click on either row applies at once. False when
// a larger text size is selected but this build cannot apply it.
static bool ReloadShimMenuAccessibility()
{
    TextSize::Level level = TextSize::Level::Normal;
    std::string value;
    if (TryGetUserConfigString("Display", "MenuTextSize", value))
        level = TextSize::ParseLevel(value.c_str());
    bool applied = true;
    if (level != TextSize::Level::Normal && !ShimUiTextScaleBound())
    {
        level = TextSize::Level::Normal;
        applied = false;
    }
    g_ShimMenuTextLevel = level;
    MenuNarration::ReloadConfig();
    return applied;
}

// No-op until the row has bound, which only happens once a larger size was
// asked for; after that it also puts a label back to 1.0 when the player
// returns to Normal on a live page.
static void SetUiTextScale(void* label, float scale)
{
    if (label && g_UiTextSetScaleAddr)
        reinterpret_cast<FnUiSetFloat>(g_UiTextSetScaleAddr)(label, scale);
}

// A one-line label at the menu text size: the wanted scale while the text
// fits `widthPx`, else the largest scale that fits, down to kLabelMinScale.
// Only text too wide even at that scale is ellipsized. A label above the
// minimum fits by construction, so it is set whole: measuring it again at a
// scale chosen to fill the width exactly would let float rounding ellipsize a
// name that fits. Without the engine's scale call the stock size is all there
// is, and long text is ellipsized.
static bool SetShimMenuLabelText(void* label, const char* text, float widthPx)
{
    const float wanted = TextSize::Scale(g_ShimMenuTextLevel);
    float scale = 1.0f;
    bool fits = false;
    if (text && *text)
    {
        float width = 0.0f;
        if (!TryMeasureUiTextWidth(text, wanted, &width))
            width = kInputBindingUiLabelCharWidth * wanted * static_cast<float>(std::strlen(text));
        fits = width <= widthPx;
        if (fits)
            scale = wanted;
        else if (ShimUiTextScaleBound())
        {
            scale = TextSize::FitScale(wanted, width, widthPx, TextSize::kLabelMinScale);
            fits = scale > TextSize::kLabelMinScale;
        }
    }
    SetUiTextScale(label, scale);
    if (fits)
        return SetInputBindingUiLabelText(label, text);
    return SetInputBindingUiLabelText(
        label, FitUiTextToWidth(text, widthPx, scale, kInputBindingUiLabelCharWidth).c_str());
}

// Caption scale for a button whose stock scale is `baseScale` (hub tiles):
// larger with the level while the caption still fits, never below the base.
static float ShimMenuButtonTextScale(const char* text, float baseScale, float widthPx)
{
    const float wanted = TextSize::ButtonScale(baseScale, g_ShimMenuTextLevel);
    if (!(wanted > baseScale) || !text || !*text)
        return baseScale;
    float width = 0.0f;
    if (!TryMeasureUiTextWidth(text, wanted, &width))
        width = kInputBindingUiButtonCharWidth * wanted * static_cast<float>(std::strlen(text));
    return TextSize::FitScale(wanted, width, widthPx, baseScale);
}

// Description boxes. Labels cannot be moved once built, and larger lines need
// a larger pitch, so a box built while a larger size is selected carries one
// extra set of line labels per larger level beside its stock lines. Only one
// set holds text at a time. A box built at Normal has no extra labels, so the
// default adds no widget; picking a larger size on a live page then enlarges
// the rows at once and the description box the next time the page is built.
constexpr size_t kShimInfoBigLevels = TextSize::kLevelCount - 1;
constexpr size_t kShimInfoBigMaxLines = 5;
struct ShimInfoBigLines
{
    void* lines[kShimInfoBigLevels][kShimInfoBigMaxLines] = {};
    size_t count[kShimInfoBigLevels] = {};
};

static Shell::Rect ShimInfoBigLineRect(const Shell::Rect& box, TextSize::Level level, size_t line)
{
    return { box.x + 24.0f,
             box.y + TextSize::kInfoTopInset + TextSize::InfoLinePitch(level) * static_cast<float>(line),
             box.w - 48.0f, TextSize::InfoLineHeight(level) };
}

static void BuildShimInfoBigLines(ShimInfoBigLines& set, void* panel, const char* prefix,
                                  const Shell::Rect& box, size_t maxLines)
{
    if (g_ShimMenuTextLevel == TextSize::Level::Normal)
        return;
    char name[64] = {};
    for (size_t big = 0; big < kShimInfoBigLevels; ++big)
    {
        const TextSize::Level level = TextSize::LevelFromIndex(big + 1);
        set.count[big] = TextSize::InfoLineCount(box.h, level, (std::min)(maxLines, kShimInfoBigMaxLines));
        for (size_t line = 0; line < set.count[big]; ++line)
        {
            _snprintf_s(name, _TRUNCATE, "%s_InfoBig%zu_%zu", prefix, big, line);
            set.lines[big][line] = Shell::AddLabel(panel, panel, name, ShimInfoBigLineRect(box, level, line), "");
        }
    }
}

// Whether `text` wraps into this level's lines without being cut. A set that
// was not built (or has a single line, which the wrap helper cannot judge)
// never qualifies.
static bool ShimInfoTextFitsAt(const ShimInfoBigLines& set, TextSize::Level level, const char* text,
                               float widthPx)
{
    const size_t big = TextSize::IndexOf(level) - 1;
    if (big >= kShimInfoBigLevels || set.count[big] < 2 || !set.lines[big][0])
        return false;
    bool truncated = false;
    WrapUiTextToLines(text, widthPx, set.count[big], &truncated, TextSize::Scale(level));
    return !truncated;
}

// The level a description is shown at: the menu text size, or the nearest
// smaller one that shows all of it.
static TextSize::Level ShimInfoLevelFor(const ShimInfoBigLines& set, const char* text, float widthPx)
{
    return TextSize::ChooseInfoLevel(g_ShimMenuTextLevel, [&](TextSize::Level level) {
        return ShimInfoTextFitsAt(set, level, text, widthPx);
    });
}

// Puts `text` on the line set of its level and blanks the other sets.
// `normal` is the box's stock lines.
static void SetShimInfoBoxText(void* const* normal, size_t normalCount, const ShimInfoBigLines& set,
                               const char* text, float widthPx)
{
    const TextSize::Level level = ShimInfoLevelFor(set, text, widthPx);
    {
        std::vector<std::string> lines;
        if (level == TextSize::Level::Normal)
            lines = WrapUiTextToLines(text, widthPx, normalCount);
        for (size_t line = 0; line < normalCount; ++line)
            SetInputBindingUiLabelText(normal[line], line < lines.size() ? lines[line].c_str() : "");
    }
    for (size_t big = 0; big < kShimInfoBigLevels; ++big)
    {
        const TextSize::Level setLevel = TextSize::LevelFromIndex(big + 1);
        std::vector<std::string> lines;
        if (level == setLevel)
            lines = WrapUiTextToLines(text, widthPx, set.count[big], nullptr, TextSize::Scale(setLevel));
        for (size_t line = 0; line < set.count[big]; ++line)
        {
            void* const label = set.lines[big][line];
            if (!label)
                continue;
            if (level == setLevel)
                SetUiTextScale(label, TextSize::Scale(setLevel));
            SetInputBindingUiLabelText(label, line < lines.size() ? lines[line].c_str() : "");
        }
    }
}

// ---- narration ------------------------------------------------------------
static BZROpenShim::MenuNarrationPolicy::Gate g_ShimNarrationGate;

// Speaks a phrase once per focus. The Options text is cp1252, or cp1251 when
// the game runs in Russian.
static void ShimNarrate(const std::string& phrase)
{
    if (!MenuNarration::Enabled())
        return;
    if (g_ShimNarrationGate.ShouldSpeak(phrase))
        MenuNarration::Speak(phrase, ShimLanguage() == OptionsL10n::Russian ? 1251u : 1252u);
}

// The pointer left every item: the next item is read even if it is the same one.
static void ShimNarrationFocusLost()
{
    g_ShimNarrationGate.Reset();
}
