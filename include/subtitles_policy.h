// subtitles_policy.h
// BZR Open Shim - engine-independent rules for mission voice-line subtitles
// (Issue #1475). Header-only so host unit tests exercise the exact name,
// text, table, wrap and paging rules the HUD painter uses.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace BZROpenShim::Subtitles
{
    // The game keeps the playing voice file's name in a 16-byte buffer.
    inline constexpr size_t kNameBufferChars = 16;
    inline constexpr size_t kMaxStemChars = kNameBufferChars - 1;
    // Longest subtitle text kept for one voice line (the longest stock
    // transcript is under 900 characters).
    inline constexpr size_t kMaxTextChars = 1023;
    inline constexpr size_t kMaxLineChars = 159;
    inline constexpr size_t kLinesPerPage = 2;
    inline constexpr size_t kMaxPages = 32;
    inline constexpr size_t kMaxLines = kMaxPages * kLinesPerPage;
    // A page stays up at least this long when the clip has room for it.
    inline constexpr uint32_t kMinPageMs = 1500;
    // Clip length guess for a line with no known duration (a mod's own text
    // file): reading speed of spoken English, with a floor.
    inline constexpr uint32_t kEstimateCharsPerSecond = 18;
    inline constexpr uint32_t kMinEstimateMs = 2500;
    // Page time never jumps more than this in one frame, so a stall or a
    // pause does not skip pages.
    inline constexpr uint32_t kMaxFrameStepMs = 250;
    inline constexpr float kLargeScale = 1.5f;
    // A mission whose files include this table is taken to draw its own
    // subtitles (Campaign Reimagined's ScriptSubtitles reads it), so the shim
    // stays out of the way for that mission.
    inline constexpr const char* kScriptSubtitleMarkerFile = "durations.csv";
    inline constexpr const char* kTextFileExtension = ".txt";

    inline constexpr float kExtraLargeScale = 2.0f;
    inline constexpr float kMinScale = 0.85f;
    inline constexpr float kMaxScale = 2.0f;

    // [Display] SubtitleSize: "Normal", "Large", "Extra Large" (any case,
    // spaces ignored) or a number, held to 0.85-2.00. Anything else is Normal.
    inline float ParseSize(std::string_view value) noexcept
    {
        char key[16] = {};
        size_t length = 0;
        for (char c : value)
        {
            if (c == ' ' || c == '\t')
                continue;
            if (length >= sizeof(key) - 1)
                return 1.0f;
            key[length++] = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        }
        const std::string_view word(key, length);
        if (word == "large")
            return kLargeScale;
        if (word == "extralarge")
            return kExtraLargeScale;
        // Digits with at most one point, so the numeric locale never matters.
        float number = 0.0f, place = 0.0f;
        bool digits = false;
        for (char c : word)
        {
            if (c == '.' && place == 0.0f)
            {
                place = 1.0f;
                continue;
            }
            if (c < '0' || c > '9')
                return 1.0f;
            digits = true;
            if (place == 0.0f)
                number = number * 10.0f + static_cast<float>(c - '0');
            else
                number += static_cast<float>(c - '0') * (place /= 10.0f);
        }
        return digits ? (std::clamp)(number, kMinScale, kMaxScale) : 1.0f;
    }

    // Two-letter code of the game's language index (GameLanguageGet, 1-7;
    // not the column order of localization_table.csv); empty for English and anything unknown.
    inline const char* LanguageCode(int language) noexcept
    {
        static constexpr const char* kCodes[] = { "", "fr", "de", "es", "it", "pt", "ru" };
        return language >= 1 && language <= 7 ? kCodes[language - 1] : "";
    }

    // Clip length from the start of a WAV file: data bytes over the byte rate.
    // fileSize bounds a data chunk whose size field is wrong. 0 when unknown.
    inline uint32_t WavDurationMs(const uint8_t* data, size_t size, size_t fileSize) noexcept
    {
        const auto u32 = [data](size_t at) noexcept {
            return static_cast<uint32_t>(data[at]) | static_cast<uint32_t>(data[at + 1]) << 8 |
                   static_cast<uint32_t>(data[at + 2]) << 16 | static_cast<uint32_t>(data[at + 3]) << 24;
        };
        if (!data || size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
            return 0;
        uint32_t byteRate = 0;
        for (size_t at = 12; at <= size && size - at >= 8;)
        {
            const uint32_t length = u32(at + 4);
            const size_t body = at + 8;
            if (std::memcmp(data + at, "fmt ", 4) == 0 && length >= 16 && size - body >= 16)
                byteRate = u32(body + 8);
            else if (std::memcmp(data + at, "data", 4) == 0)
            {
                if (byteRate == 0 || fileSize <= body)
                    return 0;
                const uint64_t bytes = std::min<uint64_t>(length, fileSize - body);
                return static_cast<uint32_t>(std::min<uint64_t>(bytes * 1000u / byteRate, 600000u));
            }
            if (length > size - body)
                return 0;
            at = body + length + (length & 1u);
        }
        return 0;
    }

    // "MISN0101.WAV" / "sounds\misn0101.wav" -> "misn0101". False when the
    // name is empty or holds anything a voice file name does not.
    inline bool StemFromName(const char* name, size_t capacity, char (&out)[kMaxStemChars + 1]) noexcept
    {
        out[0] = '\0';
        if (!name)
            return false;
        size_t length = 0;
        while (length < capacity && name[length] != '\0')
            ++length;
        size_t begin = 0;
        for (size_t i = 0; i < length; ++i)
            if (name[i] == '/' || name[i] == '\\')
                begin = i + 1;
        size_t end = length;
        for (size_t i = length; i > begin; --i)
        {
            if (name[i - 1] == '.')
            {
                end = i - 1;
                break;
            }
        }
        if (end <= begin || end - begin > kMaxStemChars)
            return false;
        size_t written = 0;
        for (size_t i = begin; i < end; ++i)
        {
            char c = name[i];
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
            const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok)
            {
                out[0] = '\0';
                return false;
            }
            out[written++] = c;
        }
        out[written] = '\0';
        return written > 0;
    }

    namespace Detail
    {
        // "<kbd>", "</kbd>", "<b>": a short letters-only tag. Returns its
        // length in bytes, or 0 when `text` does not start with one.
        inline size_t MarkupTagLength(std::string_view text) noexcept
        {
            if (text.size() < 3 || text[0] != '<')
                return 0;
            size_t i = 1;
            if (text[i] == '/')
                ++i;
            const size_t lettersBegin = i;
            while (i < text.size() && i - lettersBegin < 8 &&
                   ((text[i] >= 'a' && text[i] <= 'z') || (text[i] >= 'A' && text[i] <= 'Z')))
                ++i;
            if (i == lettersBegin || i >= text.size() || text[i] != '>')
                return 0;
            return i + 1;
        }

        // The UTF-8 punctuation a transcript commonly carries, mapped to what
        // the game's byte-indexed font can draw. Returns the bytes consumed.
        inline size_t Utf8Punctuation(std::string_view text, const char*& replacement) noexcept
        {
            replacement = nullptr;
            const auto byte = [&](size_t i) { return static_cast<unsigned char>(text[i]); };
            if (text.size() >= 2 && byte(0) == 0xC2 && byte(1) == 0xA0)
            {
                replacement = " ";
                return 2;
            }
            if (text.size() >= 3 && byte(0) == 0xE2 && byte(1) == 0x80)
            {
                switch (byte(2))
                {
                case 0x98: case 0x99: replacement = "'"; return 3;
                case 0x9C: case 0x9D: replacement = "\""; return 3;
                case 0x93: case 0x94: replacement = "-"; return 3;
                case 0xA6: replacement = "..."; return 3;
                default: break;
                }
            }
            return 0;
        }
    }

    // One display line from raw subtitle text: drops a UTF-8 byte-order mark
    // and short markup tags (the transcripts mark keys as <kbd>T</kbd>), maps
    // typographic punctuation to ASCII, turns line breaks and tabs into
    // spaces, collapses runs of spaces and trims. Returns the length; 0 when
    // nothing printable is left. utf8 = false for Windows-1251 text, where the
    // same byte pairs are Cyrillic letters.
    inline size_t SanitizeText(std::string_view raw, char (&out)[kMaxTextChars + 1], bool utf8 = true) noexcept
    {
        size_t length = 0;
        bool pendingSpace = false;
        const auto put = [&](char c) {
            if (c == ' ')
            {
                pendingSpace = length > 0;
                return;
            }
            if (pendingSpace && length < kMaxTextChars)
                out[length++] = ' ';
            pendingSpace = false;
            if (length < kMaxTextChars)
                out[length++] = c;
        };

        size_t i = 0;
        if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF)
            i = 3;
        while (i < raw.size() && length < kMaxTextChars)
        {
            const std::string_view rest = raw.substr(i);
            if (const size_t tag = Detail::MarkupTagLength(rest))
            {
                i += tag;
                continue;
            }
            const char* replacement = nullptr;
            if (const size_t used = utf8 ? Detail::Utf8Punctuation(rest, replacement) : 0)
            {
                for (const char* p = replacement; *p; ++p)
                    put(*p);
                i += used;
                continue;
            }
            const unsigned char ch = static_cast<unsigned char>(raw[i++]);
            if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ')
                put(' ');
            else if (ch >= 0x20u && ch != 0x7Fu)
                put(static_cast<char>(ch));
        }
        // The cap can land right after a pending space was written.
        while (length > 0 && out[length - 1] == ' ')
            --length;
        out[length] = '\0';
        return length;
    }

    // ---- built-in table (resources/subtitles/stock_voice_lines.txt) ----
    //
    // One voice line per row: stem <TAB> clip length in milliseconds <TAB>
    // text. Lines starting with ';' are comments. scripts/
    // sync_subtitle_transcripts.py writes the file sorted by stem.

    struct TableEntry
    {
        std::string_view stem;
        uint32_t durationMs = 0;
        std::string_view text;
    };

    // Views in `out` point into `data`, which must outlive them. Rows that
    // break the format are skipped and reported in `errors`. Returns the
    // number of rows kept; `out` is sorted by stem.
    inline size_t ParseTable(std::string_view data, std::vector<TableEntry>& out,
                             std::vector<std::string>* errors = nullptr)
    {
        out.clear();
        size_t lineNumber = 0;
        size_t pos = 0;
        const auto fail = [&](const char* what) {
            if (errors)
                errors->push_back("line " + std::to_string(lineNumber) + ": " + what);
        };
        while (pos < data.size())
        {
            size_t end = data.find('\n', pos);
            if (end == std::string_view::npos)
                end = data.size();
            std::string_view line = data.substr(pos, end - pos);
            pos = end + 1;
            ++lineNumber;
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            if (line.empty() || line.front() == ';')
                continue;

            const size_t tab1 = line.find('\t');
            const size_t tab2 = tab1 == std::string_view::npos ? tab1 : line.find('\t', tab1 + 1);
            if (tab2 == std::string_view::npos)
            {
                fail("expected stem, milliseconds and text separated by tabs");
                continue;
            }
            TableEntry entry;
            entry.stem = line.substr(0, tab1);
            const std::string_view duration = line.substr(tab1 + 1, tab2 - tab1 - 1);
            entry.text = line.substr(tab2 + 1);

            bool stemOk = !entry.stem.empty() && entry.stem.size() <= kMaxStemChars;
            for (const char c : entry.stem)
                stemOk = stemOk && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-');
            if (!stemOk)
            {
                fail("stem must be 1 to 15 lowercase letters, digits, '_' or '-'");
                continue;
            }
            bool durationOk = !duration.empty() && duration.size() <= 7;
            uint32_t ms = 0;
            for (const char c : duration)
            {
                durationOk = durationOk && c >= '0' && c <= '9';
                ms = ms * 10u + static_cast<uint32_t>(c - '0');
            }
            if (!durationOk || ms == 0)
            {
                fail("clip length must be a positive whole number of milliseconds");
                continue;
            }
            entry.durationMs = ms;
            bool textOk = !entry.text.empty() && entry.text.size() <= kMaxTextChars;
            for (const char c : entry.text)
                textOk = textOk && static_cast<unsigned char>(c) >= 0x20u && static_cast<unsigned char>(c) < 0x7Fu;
            if (!textOk)
            {
                fail("text must be 1 to 1023 printable ASCII characters");
                continue;
            }
            out.push_back(entry);
        }
        std::stable_sort(out.begin(), out.end(),
                         [](const TableEntry& a, const TableEntry& b) { return a.stem < b.stem; });
        for (size_t i = 1; i < out.size();)
        {
            if (out[i].stem == out[i - 1].stem)
            {
                if (errors)
                    errors->push_back("duplicate stem " + std::string(out[i].stem));
                out.erase(out.begin() + static_cast<std::ptrdiff_t>(i));
            }
            else
            {
                ++i;
            }
        }
        return out.size();
    }

    inline const TableEntry* FindEntry(const std::vector<TableEntry>& table, std::string_view stem) noexcept
    {
        const auto it = std::lower_bound(table.begin(), table.end(), stem,
                                         [](const TableEntry& entry, std::string_view key) { return entry.stem < key; });
        return it != table.end() && it->stem == stem ? &*it : nullptr;
    }

    inline uint32_t EstimateDurationMs(size_t textChars) noexcept
    {
        const uint64_t ms = (static_cast<uint64_t>(textChars) * 1000u) / kEstimateCharsPerSecond;
        return static_cast<uint32_t>(std::max<uint64_t>(kMinEstimateMs, std::min<uint64_t>(ms, 600000u)));
    }

    // ---- wrap and paging ----

    struct Layout
    {
        uint16_t start[kMaxLines] = {};
        uint16_t length[kMaxLines] = {};
        size_t count = 0;
    };

    // Greedy word wrap of sanitized text (single spaces between words).
    // `measure(const char*)` returns the drawn width of a NUL-terminated
    // string in the units of `maxWidth`. A word wider than the line gets a
    // line of its own. Text past kMaxLines lines is dropped. No allocation.
    template <typename Measure>
    inline void WrapText(const char* text, float maxWidth, Measure&& measure, Layout& out) noexcept
    {
        out.count = 0;
        if (!text)
            return;
        size_t total = 0;
        while (total < kMaxTextChars && text[total] != '\0')
            ++total;
        char scratch[kMaxLineChars + 1];
        size_t pos = 0;
        while (pos < total && out.count < kMaxLines)
        {
            while (pos < total && text[pos] == ' ')
                ++pos;
            if (pos >= total)
                break;
            const size_t lineStart = pos;
            size_t lineEnd = lineStart;
            while (lineEnd < total)
            {
                size_t wordEnd = lineEnd;
                while (wordEnd < total && text[wordEnd] == ' ')
                    ++wordEnd;
                while (wordEnd < total && text[wordEnd] != ' ')
                    ++wordEnd;
                const size_t candidate = wordEnd - lineStart;
                bool fits = candidate <= kMaxLineChars;
                if (fits)
                {
                    std::memcpy(scratch, text + lineStart, candidate);
                    scratch[candidate] = '\0';
                    fits = measure(static_cast<const char*>(scratch)) <= maxWidth;
                }
                if (!fits)
                {
                    if (lineEnd == lineStart)
                        lineEnd = lineStart + (std::min)(candidate, kMaxLineChars);
                    break;
                }
                lineEnd = wordEnd;
            }
            out.start[out.count] = static_cast<uint16_t>(lineStart);
            out.length[out.count] = static_cast<uint16_t>(lineEnd - lineStart);
            ++out.count;
            pos = lineEnd;
        }
    }

    struct Paging
    {
        uint32_t endMs[kMaxPages] = {};
        size_t count = 0;
    };

    // Splits the clip between pages of kLinesPerPage lines by each page's
    // share of the characters, with kMinPageMs per page while the clip is
    // long enough to give every page that much.
    inline void BuildPaging(const Layout& layout, uint32_t durationMs, Paging& out) noexcept
    {
        out.count = 0;
        const size_t pages = (layout.count + kLinesPerPage - 1) / kLinesPerPage;
        if (pages == 0)
            return;
        uint32_t chars[kMaxPages] = {};
        uint64_t totalChars = 0;
        for (size_t line = 0; line < layout.count; ++line)
        {
            chars[line / kLinesPerPage] += static_cast<uint32_t>(layout.length[line]) + 1u;
            totalChars += static_cast<uint64_t>(layout.length[line]) + 1u;
        }
        uint64_t share[kMaxPages] = {};
        uint64_t sum = 0;
        for (size_t page = 0; page < pages; ++page)
        {
            share[page] = totalChars ? (static_cast<uint64_t>(durationMs) * chars[page]) / totalChars : 0;
            share[page] = std::max<uint64_t>(share[page], kMinPageMs);
            sum += share[page];
        }
        const bool squeeze = durationMs > 0 && sum > durationMs;
        uint64_t running = 0;
        for (size_t page = 0; page < pages; ++page)
        {
            running += squeeze ? (share[page] * durationMs) / sum : share[page];
            out.endMs[page] = static_cast<uint32_t>(std::min<uint64_t>(running, 0xFFFFFFFFu));
        }
        out.count = pages;
    }

    // The page showing `elapsedMs` into the clip. The last page stays up
    // until the game reports the voice line over.
    inline size_t PageAt(const Paging& paging, uint32_t elapsedMs) noexcept
    {
        for (size_t page = 0; page + 1 < paging.count; ++page)
            if (elapsedMs < paging.endMs[page])
                return page;
        return paging.count ? paging.count - 1 : 0;
    }

    inline uint32_t AdvanceElapsed(uint32_t elapsedMs, uint64_t lastMs, uint64_t nowMs) noexcept
    {
        if (nowMs <= lastMs)
            return elapsedMs;
        const uint64_t step = std::min<uint64_t>(nowMs - lastMs, kMaxFrameStepMs);
        return static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(elapsedMs) + step, 0xFFFFFFFFu));
    }

    // ---- placement ----

    struct Box
    {
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0; // backing panel
        int textX = 0;                      // centre of each line
        int textY = 0;                      // top of the first line
        int lineStep = 0;                   // distance between line tops
        int border = 1;                     // frame thickness
    };

    // Widest line the wrap may produce, in pixels.
    inline float MaxLineWidth(int viewW) noexcept
    {
        return static_cast<float>((std::max)(240, (viewW * 56) / 100));
    }

    // Bottom-centre panel sized to the page: its bottom edge sits at 95.5% of
    // the view height, where Campaign Reimagined's own subtitles sit. It can
    // cross the radar and the hull bar, so it is drawn in front of them.
    inline Box ComputeBox(int viewW, int viewH, float widestLine, float lineHeight, size_t lines) noexcept
    {
        Box box;
        const int textW = (std::max)(1, static_cast<int>(widestLine + 0.999f));
        const int textH = (std::max)(8, static_cast<int>(lineHeight + 0.999f));
        const int padX = (std::max)(10, (textH * 3) / 4);
        const int padY = (std::max)(6, textH / 2);
        const int gap = (std::max)(2, textH / 6);
        const int count = static_cast<int>(std::max<size_t>(1, (std::min)(lines, kLinesPerPage)));
        const int panelW = (std::min)(viewW - 16, textW + padX * 2);
        const int panelH = count * textH + (count - 1) * gap + padY * 2;
        box.textX = viewW / 2;
        box.x1 = box.textX - panelW / 2;
        box.x2 = box.x1 + panelW;
        box.y2 = (std::min)(viewH - 8, (viewH * 955) / 1000);
        box.y1 = (std::max)(8, box.y2 - panelH);
        box.textY = box.y1 + padY;
        box.lineStep = textH + gap;
        box.border = (std::max)(1, textH / 14);
        return box;
    }
}
