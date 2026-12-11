#pragma once

// Pure, engine-independent key lookup for the in-mission controller (#1229).
// The controller sends keyboard scancodes for the actions in
// mission_controller_policy.h. This header finds the key each action is bound
// to in the live input.map (or input_bz2.map under [Gameplay]
// Bz2ControlScheme), so a player's rebinds are followed; the stock defaults are
// used only when no map text could be read or the action has no block.
//
// Evidence for the key-name table: the GOG 2.2.301 exe's key-name pointer
// table (read by MapKeyNameFromCode, 0x00434F60, which accepts codes 1..0x80)
// holds the 1998 layout, where codes 0x01..0x58 are the PC set-1 scancodes
// (0x10 "Q", 0x4E "GreyPlus", 0x52 "Insert", 0x57 "F11", 0x58 "F12"). Codes
// from 0x59 up ("GreySlash", "GreyHome" ... "GreyDelete", "RightCtrl") are
// the engine's own numbering for E0 (extended) keys, not scancodes; how the
// engine maps DirectInput codes onto them was not traced. Of those, only the
// grey navigation block is resolved below, as the E0 form of the matching
// keypad key, the same assumption the stock defaults already make for
// GreyInsert and the grey arrows. Every other extended name is reported as
// unknown and its action is left unbound rather than guessed.
//
// input.map grammar used here (stock files, e.g. 1.5's input.map):
//   name {            block start; a name may repeat (each block is one
//     + keyboard Q    alternative binding, e.g. zoom_factor_plus has GreyPlus
//     - program  X    and Equal); several "+" lines in one block are a chord
//   }                 (eject = B + LeftControl); "-" lines are exclusions.
// Only a block whose one "+" line is a single "+ keyboard <key>" can be
// replayed as one key; chords, mouse and joystick bindings are skipped.

#include "mission_controller_policy.h"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim::MissionController
{
    struct KeyScancode
    {
        uint16_t scancode = 0;
        bool extended = false;
    };

    enum class KeySource : uint8_t
    {
        Default = 0,  // no readable map, or no block for the action
        InputMap = 1, // single-key binding found in the map
        Unbound = 2,  // the action is in the map but cannot be sent as one known key
    };

    struct MissionKeyDef
    {
        uint32_t bit;
        const char* command;      // input.map command, nullptr = always the default
        KeyScancode defaultKey;
    };

    // Stock defaults (Docs/STOCK_KEYBINDINGS.md, from the Redux input.map).
    // kKeyCenter stays fixed on C: in-vehicle C is pitch_up and C is
    // center_player only in ControlMode, so no single command names it.
    inline constexpr std::array<MissionKeyDef, 17> kMissionKeyDefs = { {
        { kKeyThrottleUp,    "throttle_up",       { 0x10, false } }, // Q
        { kKeyThrottleDown,  "throttle_down",     { 0x1F, false } }, // S
        { kKeyTurbo,         "turbo",             { 0x11, false } }, // W
        { kKeyStrafeLeft,    "strafe_left",       { 0x1E, false } }, // A
        { kKeyStrafeRight,   "strafe_right",      { 0x20, false } }, // D
        { kKeyJump,          "jump",              { 0x12, false } }, // E
        { kKeyDeploy,        "deploy",            { 0x25, false } }, // K
        { kKeyLink,          "weapon_link",       { 0x26, false } }, // L
        { kKeyCloak,         "cloak",             { 0x22, false } }, // G
        { kKeyCenter,        nullptr,             { 0x2E, false } }, // C
        { kKeyFrontalTarget, "frontal_target",    { 0x14, false } }, // T
        { kKeyBeacon,        "drop_beacon",       { 0x19, false } }, // P
        { kKeyZoomIn,        "zoom_factor_plus",  { 0x4E, false } }, // GreyPlus
        { kKeyZoomOut,       "zoom_factor_minus", { 0x4A, false } }, // GreyMinus
        { kKeyZoomReset,     "zoom_factor_reset", { 0x52, true } },  // GreyInsert
        { kKeyTrackYawLeft,  "track_yaw_minus",   { 0x4B, true } },  // GreyLeftArrow
        { kKeyTrackYawRight, "track_yaw_plus",    { 0x4D, true } },  // GreyRightArrow
    } };

    namespace KeyMapDetail
    {
        // Engine key names for codes 0x01..0x58, index == set-1 scancode.
        inline constexpr std::array<const char*, 0x59> kScancodeNames = { {
            nullptr, "*Esc", "One", "Two", "Three", "Four", "Five", "Six",
            "Seven", "Eight", "Nine", "Zero", "Minus", "Equal", "Backspace", "Tab",
            "Q", "W", "E", "R", "T", "Y", "U", "I",
            "O", "P", "LeftBracket", "RightBracket", "Enter", "LeftControl", "A", "S",
            "D", "F", "G", "H", "J", "K", "L", "Semicolon",
            "Quote", "BackQuote", "LeftShift", "BackSlash", "Z", "X", "C", "V",
            "B", "N", "M", "Comma", "Period", "Slash", "RightShift", "GreyStar",
            "LeftAlt", "Space", "CAPSLock", "F1", "F2", "F3", "F4", "F5",
            "F6", "F7", "F8", "F9", "F10", "NUMLock", "ScrollLock", "Home",
            "UpArrow", "PageUp", "GreyMinus", "LeftArrow", "Keypad5", "RightArrow", "GreyPlus", "End",
            "DownArrow", "PageDown", "Insert", "Delete", "SYSREQ", nullptr, "LeftBackSlash", "F11",
            "F12",
        } };

        struct ExtendedName
        {
            const char* name;
            uint16_t scancode;
        };
        // Grey navigation block: the E0 form of the keypad key with the same
        // scancode (see the header comment for why only these).
        inline constexpr std::array<ExtendedName, 10> kGreyNavigation = { {
            { "GreyHome", 0x47 },      { "GreyUpArrow", 0x48 },   { "GreyPageUp", 0x49 },
            { "GreyLeftArrow", 0x4B }, { "GreyRightArrow", 0x4D }, { "GreyEnd", 0x4F },
            { "GreyDownArrow", 0x50 }, { "GreyPageDown", 0x51 },  { "GreyInsert", 0x52 },
            { "GreyDelete", 0x53 },
        } };

        inline bool EqualsIgnoreCase(std::string_view a, const char* b) noexcept
        {
            if (!b)
                return false;
            const std::string_view bv(b);
            if (a.size() != bv.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(a[i])) !=
                    std::tolower(static_cast<unsigned char>(bv[i])))
                    return false;
            }
            return true;
        }

        inline std::string_view Trim(std::string_view s) noexcept
        {
            size_t b = 0;
            size_t e = s.size();
            while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
                ++b;
            while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
                --e;
            return s.substr(b, e - b);
        }

        // Splits "+ keyboard Q" into sign, device and key; false otherwise.
        inline bool SplitBindingLine(std::string_view line, char& sign,
                                     std::string_view& device, std::string_view& key) noexcept
        {
            line = Trim(line);
            if (line.empty() || (line[0] != '+' && line[0] != '-'))
                return false;
            sign = line[0];
            line = Trim(line.substr(1));
            size_t i = 0;
            while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i])))
                ++i;
            device = line.substr(0, i);
            key = Trim(line.substr(i));
            // Anything after the key (a trailing comment) is not part of it.
            size_t k = 0;
            while (k < key.size() && !std::isspace(static_cast<unsigned char>(key[k])) && key[k] != '#')
                ++k;
            key = key.substr(0, k);
            return !device.empty();
        }
    }

    // Engine key name -> scancode. False for names this table does not know.
    inline bool TryScancodeForKeyName(std::string_view name, KeyScancode& out) noexcept
    {
        using namespace KeyMapDetail;
        for (size_t code = 1; code < kScancodeNames.size(); ++code)
        {
            if (EqualsIgnoreCase(name, kScancodeNames[code]))
            {
                out = KeyScancode{ static_cast<uint16_t>(code), false };
                return true;
            }
        }
        for (const ExtendedName& ext : kGreyNavigation)
        {
            if (EqualsIgnoreCase(name, ext.name))
            {
                out = KeyScancode{ ext.scancode, true };
                return true;
            }
        }
        return false;
    }

    struct CommandBindingLookup
    {
        bool commandFound = false;   // at least one block of that name
        bool singleKeyFound = false; // a block whose only "+" line is one keyboard key
        std::string keyName;         // that key, as written
    };

    // First single-key block of `command` in input.map text.
    inline CommandBindingLookup FindSingleKeyBinding(std::string_view text, std::string_view command)
    {
        using namespace KeyMapDetail;
        CommandBindingLookup result{};
        bool inBlock = false;
        bool blockMatches = false;
        int plusLines = 0;
        int plusKeyboardLines = 0;
        std::string_view blockKey{};

        size_t pos = 0;
        while (pos <= text.size())
        {
            size_t eol = text.find('\n', pos);
            if (eol == std::string_view::npos)
                eol = text.size();
            std::string_view line = text.substr(pos, eol - pos);
            pos = eol + 1;

            const size_t hash = line.find('#');
            if (hash != std::string_view::npos)
                line = line.substr(0, hash);
            line = Trim(line);
            if (line.empty())
            {
                if (eol == text.size())
                    break;
                continue;
            }

            if (!inBlock)
            {
                const size_t brace = line.find('{');
                if (brace != std::string_view::npos)
                {
                    inBlock = true;
                    blockMatches = Trim(line.substr(0, brace)) == command;
                    plusLines = 0;
                    plusKeyboardLines = 0;
                    blockKey = {};
                }
            }
            else if (line[0] == '}')
            {
                if (blockMatches)
                {
                    result.commandFound = true;
                    if (plusLines == 1 && plusKeyboardLines == 1 && !blockKey.empty())
                    {
                        result.singleKeyFound = true;
                        result.keyName.assign(blockKey.data(), blockKey.size());
                        return result;
                    }
                }
                inBlock = false;
                blockMatches = false;
            }
            else if (blockMatches)
            {
                char sign = 0;
                std::string_view device{};
                std::string_view key{};
                if (SplitBindingLine(line, sign, device, key) && sign == '+')
                {
                    ++plusLines;
                    if (EqualsIgnoreCase(device, "keyboard"))
                    {
                        ++plusKeyboardLines;
                        blockKey = key;
                    }
                }
            }
            if (eol == text.size())
                break;
        }
        return result;
    }

    struct ResolvedMissionKey
    {
        uint32_t bit = 0;
        KeyScancode key{};
        KeySource source = KeySource::Default;
        std::string keyName; // the map's key name when source != Default
    };

    // One entry per kMissionKeyDefs row, same order. Without map text every
    // action keeps its stock default.
    inline std::array<ResolvedMissionKey, kMissionKeyDefs.size()>
    ResolveMissionKeys(const std::string_view* mapText)
    {
        std::array<ResolvedMissionKey, kMissionKeyDefs.size()> out{};
        for (size_t i = 0; i < kMissionKeyDefs.size(); ++i)
        {
            const MissionKeyDef& def = kMissionKeyDefs[i];
            ResolvedMissionKey& r = out[i];
            r.bit = def.bit;
            r.key = def.defaultKey;
            r.source = KeySource::Default;
            if (!mapText || !def.command)
                continue;
            const CommandBindingLookup lookup = FindSingleKeyBinding(*mapText, def.command);
            if (!lookup.commandFound)
                continue;
            r.keyName = lookup.keyName;
            KeyScancode key{};
            if (lookup.singleKeyFound && TryScancodeForKeyName(lookup.keyName, key))
            {
                r.key = key;
                r.source = KeySource::InputMap;
            }
            else
            {
                // The player bound this action to a chord, a mouse button or
                // a key this table cannot name: send nothing rather than the
                // stock key, which may now belong to another action.
                r.key = KeyScancode{};
                r.source = KeySource::Unbound;
            }
        }
        return out;
    }
}
