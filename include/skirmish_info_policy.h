#pragma once

// Engine-independent text rules for the Skirmish screen's map facts and ship
// description (src/patches/skirmish_screen.cpp). Both come from the .des files
// the stock multiplayer lobby shows: <map>.des opens with "WORLD: Moon",
// "SIZE: Small", ... and <ship>.des holds HULL, AMMO and the weapons.
//
// Ported from OpenShim Extended by Psycho37089 (13d82f021, 196c0a784).
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace BZROpenShim::SkirmishInfoPolicy
{
    inline constexpr size_t kMaxFacts = 5;
    inline constexpr const char* kFactKeys[] = { "WORLD", "SIZE", "POWERUPS", "GEYSERS", "SCRAP" };
    // Longer than these it is prose with a colon in it, not a fact.
    inline constexpr size_t kMaxFactLabel = 16;
    inline constexpr size_t kMaxFactValue = 40;

    // The lines of `text` up to a NUL, without a UTF-8 BOM. CRLF, LF and lone
    // CR all end a line.
    inline std::vector<std::string> SplitLines(const std::string& text)
    {
        std::vector<std::string> lines(1);
        size_t i = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
        for (; i < text.size() && text[i] != '\0'; ++i)
        {
            if (text[i] == '\r' || text[i] == '\n')
            {
                if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
                    ++i;
                lines.emplace_back();
            }
            else
                lines.back().push_back(text[i]);
        }
        return lines;
    }

    // Tabs and other control characters become spaces, runs of spaces become
    // one, and both ends are trimmed. ANSI letters (0x80 and up) are kept.
    inline std::string Clean(const std::string& s)
    {
        std::string out;
        for (const char ch : s)
        {
            const unsigned char u = static_cast<unsigned char>(ch);
            if (u > ' ' && u != 0x7F)
                out.push_back(ch);
            else if (!out.empty() && out.back() != ' ')
                out.push_back(' ');
        }
        if (!out.empty() && out.back() == ' ')
            out.pop_back();
        return out;
    }

    // The label of a "LABEL: value" piece, upper-cased (ASCII only); empty when
    // it has none.
    inline std::string FactLabel(const std::string& piece)
    {
        const size_t colon = piece.find(':');
        std::string label = colon == std::string::npos ? std::string() : Clean(piece.substr(0, colon));
        for (char& ch : label)
            if (ch >= 'a' && ch <= 'z')
                ch = static_cast<char>(ch - 'a' + 'A');
        return label;
    }

    inline bool IsFactKey(const std::string& label)
    {
        for (const char* key : kFactKeys)
            if (label == key)
                return true;
        return false;
    }

    // One line's "LABEL: value" pieces. Stock maps put two on one line with
    // tabs between them ("GEYSERS: 11\tSCRAP: 140"), so a tab, or two spaces,
    // starts a new piece when a label follows it.
    inline std::vector<std::string> SplitPieces(const std::string& line)
    {
        std::vector<std::string> pieces(1);
        size_t pos = 0;
        while (pos < line.size())
        {
            size_t end = pos;
            while (end < line.size() && line[end] != '\t' && line.compare(end, 2, "  ") != 0)
                ++end;
            const std::string part = line.substr(pos, end - pos);
            if (!FactLabel(part).empty() && !FactLabel(pieces.back()).empty())
                pieces.emplace_back();
            pieces.back() += " " + part;
            pos = end;
            while (pos < line.size() && (line[pos] == '\t' || line[pos] == ' '))
                ++pos;
        }
        for (std::string& piece : pieces)
            piece = Clean(piece);
        return pieces;
    }

    // The map facts in a map's .des, as written there ("WORLD: Moon"), at most
    // kMaxFacts. They are a block of short "LABEL: value" lines: one with a
    // label of kFactKeys, or, in a translated file, at least three of any
    // label. A fact without a value or with only "?" (multst35) is left out.
    // Empty when the text has no such block.
    inline std::vector<std::string> MapFacts(const std::string& text)
    {
        std::vector<std::string> facts;
        size_t seen = 0;
        bool known = false;
        for (const std::string& line : SplitLines(text))
        {
            if (Clean(line).empty())
                continue;
            bool isFactLine = true;
            std::vector<std::string> found;
            bool lineKnown = false;
            size_t count = 0;
            for (const std::string& piece : SplitPieces(line))
            {
                const std::string label = FactLabel(piece);
                const std::string value = label.empty() ? std::string() : Clean(piece.substr(piece.find(':') + 1));
                if (label.empty() || label.size() > kMaxFactLabel || value.size() > kMaxFactValue ||
                    label.find_first_of(".,!?") != std::string::npos)
                {
                    isFactLine = false;
                    break;
                }
                ++count;
                lineKnown = lineKnown || IsFactKey(label);
                if (value.find_first_not_of("?-. ") != std::string::npos)
                    found.push_back(piece);
            }
            if (isFactLine)
            {
                facts.insert(facts.end(), found.begin(), found.end());
                seen += count;
                known = known || lineKnown;
                continue;
            }
            if (known || seen >= 3)
                break;
            facts.clear();
            seen = 0;
        }
        if (!known && seen < 3)
            facts.clear();
        if (facts.size() > kMaxFacts)
            facts.resize(kMaxFacts);
        return facts;
    }

    // A ship's description, at most `maxLines` non-blank lines. A line `fits`
    // refuses is wrapped at a space while there are lines to spare; the caller
    // clips what is still too wide.
    inline std::vector<std::string> ShipLines(const std::string& text, size_t maxLines,
                                              const std::function<bool(const std::string&)>& fits)
    {
        std::vector<std::string> lines;
        for (const std::string& raw : SplitLines(text))
        {
            const std::string line = Clean(raw);
            if (!line.empty() && lines.size() < maxLines)
                lines.push_back(line);
        }
        for (size_t i = 0; i < lines.size() && lines.size() < maxLines; ++i)
        {
            if (fits(lines[i]))
                continue;
            size_t cut = lines[i].rfind(' ');
            while (cut != std::string::npos && !fits(lines[i].substr(0, cut)))
                cut = cut == 0 ? std::string::npos : lines[i].rfind(' ', cut - 1);
            if (cut == std::string::npos)
                continue;
            const std::string rest = lines[i].substr(cut + 1);
            lines[i].resize(cut);
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(i) + 1, rest);
        }
        return lines;
    }
}
