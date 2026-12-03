#pragma once

// Multiplayer name override policy (issue #1057).
//
// Redux sends one name per BZRNet connection: the Authorization `name` field
// is the fixed override buffer at 0x009453E0 when byte 0 is set, otherwise the
// platform account name (Steam GetPersonaName / Galaxy persona) read fresh
// at every launch. The buffer is filled by two things only:
//
//   * the stock /nickname= (or -nickname=, +nickname=) launch argument,
//     parsed by FUN_007D5120 with strtok and strncpy'd 0x80 bytes;
//   * OpenShim's [Network] Nickname, persisted in openshim.ini.
//
// Both survive a game reinstall (Steam keeps launch options in its own
// config; Steam's uninstall leaves files it did not install). Once either is
// set, later Steam renames are silently ignored. Before this header OpenShim
// had no way back to the account name: every entry point rejected an empty
// name, so a player who once set a nickname was stuck with it.
//
// Header-only and free of Windows calls so the tests can include it.

#include <cstddef>
#include <string>
#include <string_view>

namespace BZROpenShim
{
namespace NicknamePolicy
{
    // Same capacity as the native buffer; the last byte stays NUL.
    inline constexpr size_t kCapacity = 0x80;

    // The chat keyword that clears the override (/nickname clear). A player
    // who really wants to be called "clear" can still set it from the
    // multiplayer setup screen.
    inline constexpr std::string_view kClearKeyword = "clear";

    namespace Detail
    {
        inline char ToLowerAscii(char c)
        {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }

        inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (ToLowerAscii(a[i]) != ToLowerAscii(b[i]))
                    return false;
            }
            return true;
        }

        // FUN_007D5120's strtok delimiter set, " ,\t" at 0x008F068C (see
        // cli_multiparam_parser.cpp, which may drop the comma when its fix
        // is on; the value then only differs for a name containing a comma).
        inline bool IsStockArgDelimiter(char c)
        {
            return c == ' ' || c == ',' || c == '\t';
        }
    }

    // A name that can be stored: 1..capacity-1 bytes, no ASCII control
    // characters. Printable UTF-8 bytes are kept as they are; the game sends
    // the account name the same way.
    inline bool IsValidNickname(std::string_view value)
    {
        if (value.empty() || value.size() >= kCapacity)
            return false;
        for (const char c : value)
        {
            const unsigned char ch = static_cast<unsigned char>(c);
            if (ch < 0x20 || ch == 0x7F)
                return false;
        }
        return true;
    }

    // Expects already-trimmed text.
    inline bool IsClearKeyword(std::string_view trimmed)
    {
        return Detail::EqualsIgnoreCaseAscii(trimmed, kClearKeyword);
    }

    enum class EntryAction
    {
        None,  // nothing to apply
        Set,   // store the entry text as the override
        Clear, // drop the override and fall back to the account name
    };

    // What committing a nickname entry means. `trimmed` is the entry's text,
    // `placeholder` the display-only prompt, `current` the override in force.
    // An entry the player emptied while an override exists clears it; an
    // empty entry with no override, the prompt, or the unchanged value is a
    // no-op.
    inline EntryAction DecideEntryAction(std::string_view trimmed,
                                         std::string_view placeholder,
                                         std::string_view current)
    {
        if (trimmed.empty())
            return current.empty() ? EntryAction::None : EntryAction::Clear;
        if (trimmed == placeholder || trimmed == current)
            return EntryAction::None;
        return EntryAction::Set;
    }

    // Finds a stock /nickname= override on a raw command line, mirroring
    // FUN_007D5120: tokens split on space, comma and tab, a leading '/', '-' or
    // '+', case-insensitive "nickname=", value truncated to capacity-1 bytes,
    // last occurrence wins. Quotes are not special to the stock parser, so a
    // quoted token does not match. An empty value counts as found: stock
    // copies it and the buffer stays empty.
    inline bool FindLaunchNicknameOverride(const char* commandLine, std::string& out)
    {
        out.clear();
        if (!commandLine)
            return false;

        constexpr std::string_view kKey = "nickname=";
        bool found = false;
        const char* p = commandLine;
        while (*p)
        {
            while (*p && Detail::IsStockArgDelimiter(*p))
                ++p;
            const char* const start = p;
            while (*p && !Detail::IsStockArgDelimiter(*p))
                ++p;
            const std::string_view token(start, static_cast<size_t>(p - start));
            if (token.size() <= kKey.size())
                continue;
            if (token[0] != '/' && token[0] != '-' && token[0] != '+')
                continue;
            if (!Detail::EqualsIgnoreCaseAscii(token.substr(1, kKey.size()), kKey))
                continue;
            std::string_view value = token.substr(1 + kKey.size());
            if (value.size() > kCapacity - 1)
                value = value.substr(0, kCapacity - 1);
            out.assign(value.data(), value.size());
            found = true;
        }
        return found;
    }
}
}
