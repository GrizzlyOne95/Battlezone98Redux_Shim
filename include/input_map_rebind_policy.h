#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Which line of input.map a keyboard rebind may change. The engine needs every
// line of a block at once and accepts any block of a command, so a key added to
// a mouse block turns "left button" into "left button and that key". A command
// with no keyboard line therefore gets a block of its own.
namespace BZROpenShim::InputMapRebind
{
    // Block needs: command, closeLineIndex, bindingLines (lineIndex, positive,
    // source) and hasPositiveNonKeyboard, as the options UI parses them.
    template <typename Block>
    bool Apply(const std::vector<Block>& blocks,
               const std::string& command,
               const std::string& keyName,
               std::vector<std::string>& lines,
               std::string& outError)
    {
        const auto isKeyboard = [](const std::string& source)
        {
            constexpr char kWord[] = "keyboard";
            if (source.size() != sizeof(kWord) - 1)
                return false;
            for (size_t i = 0; i < source.size(); ++i)
            {
                const char c = source[i];
                if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != kWord[i])
                    return false;
            }
            return true;
        };

        bool found = false;
        size_t keyboardLine = SIZE_MAX;
        bool keyboardLineIsMixed = false;
        size_t lastClose = SIZE_MAX;
        for (const Block& block : blocks)
        {
            if (block.command != command)
                continue;
            found = true;
            if (block.closeLineIndex < lines.size())
                lastClose = block.closeLineIndex;
            if (keyboardLine != SIZE_MAX && !(keyboardLineIsMixed && !block.hasPositiveNonKeyboard))
                continue;
            for (const auto& line : block.bindingLines)
            {
                if (line.positive && isKeyboard(line.source) && line.lineIndex < lines.size())
                {
                    keyboardLine = line.lineIndex;
                    keyboardLineIsMixed = block.hasPositiveNonKeyboard;
                    break;
                }
            }
        }

        if (!found)
        {
            outError = "command " + command + " not found in input.map";
            return false;
        }

        if (keyboardLine != SIZE_MAX)
        {
            const std::string& original = lines[keyboardLine];
            const size_t signPos = original.find('+');
            const std::string prefix =
                signPos == std::string::npos ? std::string("\t") : original.substr(0, signPos);
            lines[keyboardLine] = prefix + "+ keyboard " + keyName;
            return true;
        }

        if (lastClose == SIZE_MAX)
        {
            outError = "no insertion point for " + command + " in input.map";
            return false;
        }

        // Same shape as the stock keyboard blocks, which stay off in the editor.
        const std::vector<std::string> added = {
            "", command + " {", "\t+ keyboard " + keyName, "\t- program EditMode", "}"
        };
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(lastClose + 1), added.begin(), added.end());
        return true;
    }
}
