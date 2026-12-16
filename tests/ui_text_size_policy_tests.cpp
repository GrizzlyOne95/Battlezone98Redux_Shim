#include "ui_text_size_policy.h"
#include "test_check.h"

#include <cmath>
#include <string>

using OpenShimTest::Check;
using namespace BZROpenShim::UiTextSizePolicy;

namespace
{
    bool Near(float a, float b)
    {
        return std::fabs(a - b) < 0.001f;
    }
}

int main()
{
    // Stock stays stock: an unset, empty or unknown value changes nothing.
    Check(ParseLevel(nullptr) == Level::Normal && ParseLevel("") == Level::Normal &&
          ParseLevel("Normal") == Level::Normal && ParseLevel("huge") == Level::Normal &&
          ParseLevel("1") == Level::Normal && ParseLevel("LargeLargeLargeLarge") == Level::Normal,
          "absent, unknown and over-long values are Normal");
    Check(Near(Scale(Level::Normal), 1.0f), "Normal is exactly the stock text scale");
    Check(ParseLevel("Large") == Level::Large && ParseLevel("large") == Level::Large &&
          ParseLevel(" LARGE\r\n") == Level::Large,
          "Large parses case-insensitively and ignores surrounding white space");
    Check(ParseLevel("ExtraLarge") == Level::ExtraLarge && ParseLevel("Extra Large") == Level::ExtraLarge &&
          ParseLevel("extra_large") == Level::ExtraLarge && ParseLevel("EXTRA-LARGE") == Level::ExtraLarge,
          "Extra Large accepts the spellings the Options rows accept");
    Check(ParseLevel("Larg") == Level::Normal && ParseLevel("Larger") == Level::Normal &&
          ParseLevel("Extra") == Level::Normal,
          "a prefix or a longer word is not a level");
    Check(Scale(Level::Large) > Scale(Level::Normal) && Scale(Level::ExtraLarge) > Scale(Level::Large),
          "each level is larger than the one before");
    for (size_t index = 0; index < kLevelCount; ++index)
        Check(IndexOf(LevelFromIndex(index)) == index,
              "level " + std::to_string(index) + " round-trips through its index");
    Check(LevelFromIndex(99) == Level::Normal, "an out-of-range index is Normal");

    // One-line labels: the wanted scale while it fits, then the largest that
    // does, never below stock.
    Check(Near(FitScale(1.3f, 200.0f, 260.0f), 1.3f), "a label that fits keeps the wanted scale");
    Check(Near(FitScale(1.3f, 260.0f, 260.0f), 1.3f), "an exact fit keeps the wanted scale");
    Check(Near(FitScale(1.3f, 286.0f, 260.0f), 1.3f * 260.0f / 286.0f),
          "a label a little too wide shrinks just enough to fit");
    {
        // 286 px at 1.3 is 220 px at 1.0; the fitted scale puts it at 260 px.
        const float fitted = FitScale(1.3f, 286.0f, 260.0f);
        Check(Near(220.0f * fitted, 260.0f), "the fitted width lands on the available width");
    }
    Check(Near(FitScale(1.3f, 520.0f, 260.0f), 1.0f),
          "a label too wide even at stock size stays at stock size for the ellipsis path");
    Check(Near(FitScale(1.0f, 500.0f, 260.0f), 1.0f), "Normal never shrinks below stock by default");
    Check(Near(FitScale(1.0f, 300.0f, 240.0f, kLabelMinScale), 0.8f), "a long label shrinks to fit");
    Check(Near(FitScale(1.0f, 900.0f, 240.0f, kLabelMinScale), kLabelMinScale), "a label stops at its minimum");
    Check(Near(FitScale(1.3f, 0.0f, 260.0f), 1.0f) && Near(FitScale(1.3f, 200.0f, 0.0f), 1.0f) &&
          Near(FitScale(1.3f, -5.0f, 260.0f), 1.0f),
          "an unusable measurement falls back to stock size");
    Check(Near(FitScale(1.3f * 1.3f, 100.0f, 400.0f, 1.3f), 1.69f) &&
          Near(FitScale(1.3f * 1.3f, 800.0f, 400.0f, 1.3f), 1.3f),
          "a caller's own floor (hub tiles at 1.3) is honoured");

    Check(Near(ButtonScale(0.85f, Level::Normal), 0.85f) && Near(ButtonScale(0.85f, Level::Large), 0.9775f) &&
          Near(ButtonScale(1.3f, Level::ExtraLarge), 1.69f),
          "buttons multiply their own base scale by the level");

    // Description boxes. The category box is 228 tall and the hub box 170
    // (kShimCategoryInfo / kShimHubInfo in bzr_options_ui.cpp).
    Check(Near(InfoLinePitch(Level::Normal), 32.0f) && Near(InfoLineHeight(Level::Normal), 30.0f),
          "Normal keeps the stock 32 px pitch and 30 px lines");
    Check(InfoLineCount(228.0f, Level::Normal, 5) == 5, "the category box keeps its five stock lines");
    Check(InfoLineCount(228.0f, Level::Normal, 8) == 5, "a sixth Normal line would reach the note strip");
    Check(InfoLineCount(228.0f, Level::Large, 5) == 4 && InfoLineCount(228.0f, Level::ExtraLarge, 5) == 4,
          "the category box holds four larger lines");
    Check(InfoLineCount(170.0f, Level::Normal, 2) == 2, "the hub box keeps its two stock lines");
    Check(InfoLineCount(170.0f, Level::Large, 3) == 3 && InfoLineCount(170.0f, Level::ExtraLarge, 3) == 2,
          "the hub box holds three Large lines or two Extra Large ones");
    Check(InfoLineCount(40.0f, Level::Normal, 5) == 0 && InfoLineCount(228.0f, Level::Large, 0) == 0,
          "a box with no room, or no lines asked for, gets none");
    for (size_t index = 0; index < kLevelCount; ++index)
    {
        const Level level = LevelFromIndex(index);
        for (const float box : { 170.0f, 228.0f })
        {
            const size_t lines = InfoLineCount(box, level, 5);
            const float lastBottom = kInfoTopInset + static_cast<float>(lines - 1) * InfoLinePitch(level) +
                                     InfoLineHeight(level);
            Check(lines > 0 && lastBottom <= box - kInfoNoteStrip,
                  "level " + std::to_string(index) + " lines stay above the note strip of a " +
                      std::to_string(static_cast<int>(box)) + " px box");
        }
    }

    // A description steps down a level instead of being cut short.
    Check(ChooseInfoLevel(Level::ExtraLarge, [](Level) { return true; }) == Level::ExtraLarge,
          "a short description takes the wanted level");
    Check(ChooseInfoLevel(Level::ExtraLarge, [](Level level) { return level != Level::ExtraLarge; }) == Level::Large,
          "a description cut at Extra Large drops to Large");
    Check(ChooseInfoLevel(Level::ExtraLarge, [](Level) { return false; }) == Level::Normal,
          "a description that only fits at stock size stays at stock size");
    Check(ChooseInfoLevel(Level::Large, [](Level level) { return level == Level::ExtraLarge; }) == Level::Normal,
          "a level above the wanted one is never chosen");
    {
        int asked = 0;
        Check(ChooseInfoLevel(Level::Normal, [&](Level) { ++asked; return true; }) == Level::Normal && asked == 0,
              "Normal needs no measuring at all");
    }
    return OpenShimTest::ExitCode();
}
