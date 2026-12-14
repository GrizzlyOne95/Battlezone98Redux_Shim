#pragma once
// Menu Narration ([General] MenuNarration, issue #1480): the pure rules for
// what the Options screens hand to the speech voice. No engine or Windows
// types, so tests/menu_narration_policy_tests.cpp runs them on the host. The
// voice itself lives in src/patches/menu_narration.cpp.
//
// Text is the same single-byte ANSI the Options screens draw (cp1252, cp1251
// in Russian); bytes above 0x7F pass through untouched and the voice side
// converts them.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim::MenuNarrationPolicy
{
    // Longest phrase handed to the voice. The longest Options description is
    // well under this; the cap only bounds a runaway string.
    inline constexpr size_t kMaxSpokenChars = 600;

    // The pointer sweeps across rows on its way somewhere; the voice waits
    // this long for the focus to settle before it starts a phrase, so a sweep
    // reads the row it stops on instead of the first syllable of each.
    inline constexpr uint32_t kSettleMs = 160;

    inline bool IsAsciiDigit(char ch)
    {
        return ch >= '0' && ch <= '9';
    }

    // Screen text to speakable text:
    //  - the '*' restart marker and control characters are dropped;
    //  - "Label = Value" status lines read as "Label, Value";
    //  - a slash between words becomes a space ("Scrap/Pilot HUD"), a slash
    //    between digits stays ("1/2");
    //  - runs of spaces collapse, and the ends are trimmed;
    //  - anything past maxChars is cut at the last word boundary.
    inline std::string CleanForSpeech(std::string_view text, size_t maxChars = kMaxSpokenChars)
    {
        std::string out;
        out.reserve(text.size());
        for (size_t index = 0; index < text.size(); ++index)
        {
            char ch = text[index];
            const unsigned char byte = static_cast<unsigned char>(ch);
            if (ch == '*')
                continue;
            if (byte < 0x20 || byte == 0x7F)
                ch = ' ';
            else if (ch == '=')
            {
                while (!out.empty() && out.back() == ' ')
                    out.pop_back();
                out.push_back(',');
                ch = ' ';
            }
            else if (ch == '/')
            {
                const bool digitBefore = index > 0 && IsAsciiDigit(text[index - 1]);
                const bool digitAfter = index + 1 < text.size() && IsAsciiDigit(text[index + 1]);
                if (!(digitBefore && digitAfter))
                    ch = ' ';
            }
            if (ch == ' ' && (out.empty() || out.back() == ' '))
                continue;
            out.push_back(ch);
        }
        while (!out.empty() && out.back() == ' ')
            out.pop_back();
        if (out.size() > maxChars)
        {
            size_t cut = maxChars;
            while (cut > 0 && out[cut] != ' ')
                --cut;
            out.resize(cut > 0 ? cut : maxChars);
            while (!out.empty() && out.back() == ' ')
                out.pop_back();
        }
        return out;
    }

    // Appends `part` as its own sentence. An empty part adds nothing, and a
    // part that already ends a sentence does not get a second full stop.
    inline void AppendSentence(std::string& phrase, std::string_view part)
    {
        const std::string clean = CleanForSpeech(part);
        if (clean.empty())
            return;
        if (!phrase.empty())
        {
            const char last = phrase.back();
            if (last != '.' && last != '!' && last != '?' && last != ':')
                phrase.push_back('.');
            phrase.push_back(' ');
        }
        phrase += clean;
    }

    // A settings row under the pointer: "Label, Value. Description".
    inline std::string RowPhrase(std::string_view label, std::string_view value, std::string_view description)
    {
        std::string head = CleanForSpeech(label);
        const std::string cleanValue = CleanForSpeech(value);
        if (!cleanValue.empty())
        {
            if (!head.empty())
                head += ", ";
            head += cleanValue;
        }
        std::string phrase;
        AppendSentence(phrase, head);
        AppendSentence(phrase, description);
        return CleanForSpeech(phrase);
    }

    // A hub tile or a page that just opened: "Name. Blurb".
    inline std::string TitlePhrase(std::string_view name, std::string_view blurb)
    {
        std::string phrase;
        AppendSentence(phrase, name);
        AppendSentence(phrase, blurb);
        return CleanForSpeech(phrase);
    }

    // The hover callbacks fire whenever a button's hover state flips, and the
    // pages redraw their text often; the gate lets a phrase through once and
    // then holds it until the focus moves to something else. Reset() is the
    // pointer leaving every item, so coming back to the same row reads it
    // again.
    class Gate
    {
    public:
        bool ShouldSpeak(const std::string& phrase)
        {
            if (phrase.empty() || phrase == last_)
                return false;
            last_ = phrase;
            return true;
        }

        void Reset()
        {
            last_.clear();
        }

    private:
        std::string last_;
    };
}
