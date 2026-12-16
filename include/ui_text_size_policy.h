#pragma once
// Menu Text Size ([Display] MenuTextSize, issue #1480): the pure rules behind
// the larger-text option on OpenShim's Options hub and pages. No engine or
// Windows types, so tests/ui_text_size_policy_tests.cpp runs them on the host.
//
// Text never escapes its widget: a label takes the wanted scale only while it
// still fits its width (a name too long for its row shrinks a little, down to
// kLabelMinScale, instead of being cut), and a description drops to the next smaller level when the larger one would
// cut it short.

#include <cctype>
#include <cstddef>

namespace BZROpenShim::UiTextSizePolicy
{
    enum class Level
    {
        Normal = 0,
        Large = 1,
        ExtraLarge = 2,
    };
    inline constexpr size_t kLevelCount = 3;

    // Per-text scale handed to the engine's own text scale call. Normal is
    // exactly the stock 1.0 so an unset or unknown key changes nothing.
    constexpr float Scale(Level level)
    {
        return level == Level::ExtraLarge ? 1.30f : level == Level::Large ? 1.15f : 1.0f;
    }

    // Smallest scale for a one-line label that does not fit at its wanted size.
    inline constexpr float kLabelMinScale = 0.7f;

    constexpr Level LevelFromIndex(size_t index)
    {
        return index == 2 ? Level::ExtraLarge : index == 1 ? Level::Large : Level::Normal;
    }

    constexpr size_t IndexOf(Level level)
    {
        return static_cast<size_t>(level);
    }

    // Reads the ini value the way the Options rows do: case-insensitive, and
    // spaces, tabs, underscores and hyphens are ignored ("Extra Large",
    // "extra_large" and "ExtraLarge" are one value). Anything else, a null or
    // an empty string is Normal.
    inline Level ParseLevel(const char* text)
    {
        if (!text)
            return Level::Normal;
        char folded[16] = {};
        size_t length = 0;
        for (const char* cursor = text; *cursor; ++cursor)
        {
            const char ch = *cursor;
            if (ch == ' ' || ch == '\t' || ch == '_' || ch == '-' || ch == '\r' || ch == '\n')
                continue;
            if (length + 1 >= sizeof(folded))
                return Level::Normal;
            folded[length++] = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        auto equals = [&](const char* word) {
            size_t index = 0;
            for (; word[index] && index < length; ++index)
                if (word[index] != folded[index])
                    return false;
            return word[index] == '\0' && index == length;
        };
        if (equals("large"))
            return Level::Large;
        if (equals("extralarge"))
            return Level::ExtraLarge;
        return Level::Normal;
    }

    // The scale a one-line text gets in a slot `available` wide, when it
    // measures `widthAtWanted` at the wanted scale. Width grows linearly with
    // the scale, so the largest scale that still fits is wanted * available /
    // width. The result is never above `wanted` and never below `minScale`: a text
    // too wide even at that minimum is the caller's existing ellipsis case.
    inline float FitScale(float wanted, float widthAtWanted, float available, float minScale = 1.0f)
    {
        if (!(wanted > minScale))
            return minScale;
        if (!(widthAtWanted > 0.0f) || !(available > 0.0f))
            return minScale;
        if (widthAtWanted <= available)
            return wanted;
        const float fitted = wanted * available / widthAtWanted;
        return fitted < minScale ? minScale : fitted;
    }

    // Value buttons and hub tiles already carry their own base scale (0.85 and
    // 1.3). The level multiplies it; fitting to the button width stays with the
    // caller, which already shrinks long values.
    constexpr float ButtonScale(float baseScale, Level level)
    {
        return baseScale * Scale(level);
    }

    // Description boxes. A box paints its lines top down from an inset, and
    // keeps a strip at the bottom for the standing note under the divider:
    //
    //   box top + kInfoTopInset           first line
    //   ... one line every InfoLinePitch
    //   box bottom - kInfoNoteStrip       note line
    //
    // At Normal this is the stock layout: 32 px pitch and 30 px tall lines.
    inline constexpr float kInfoTopInset = 14.0f;
    inline constexpr float kInfoNoteStrip = 42.0f;
    inline constexpr float kInfoNoteGap = 4.0f;
    inline constexpr float kInfoBasePitch = 32.0f;
    inline constexpr float kInfoBaseLineHeight = 30.0f;

    constexpr float InfoLinePitch(Level level)
    {
        return kInfoBasePitch * Scale(level);
    }

    constexpr float InfoLineHeight(Level level)
    {
        return kInfoBaseLineHeight * Scale(level);
    }

    // How many description lines of this level fit above the note strip of a
    // box `boxHeight` tall, capped at `maxLines`. Zero when not even one fits.
    constexpr size_t InfoLineCount(float boxHeight, Level level, size_t maxLines)
    {
        const float room = boxHeight - kInfoNoteStrip - kInfoNoteGap - kInfoTopInset;
        const float height = InfoLineHeight(level);
        const float pitch = InfoLinePitch(level);
        size_t lines = 0;
        while (lines < maxLines && static_cast<float>(lines) * pitch + height <= room)
            ++lines;
        return lines;
    }

    // The level a description is shown at: the wanted one, or the nearest
    // smaller one that shows the whole text. `fitsAt(level)` says whether the
    // text wraps into that level's lines without being cut. Normal is the
    // floor whatever it answers, because that is what stock shows today.
    template <typename FitsAt>
    Level ChooseInfoLevel(Level wanted, FitsAt&& fitsAt)
    {
        for (size_t index = IndexOf(wanted); index > 0; --index)
        {
            const Level level = LevelFromIndex(index);
            if (fitsAt(level))
                return level;
        }
        return Level::Normal;
    }
}
