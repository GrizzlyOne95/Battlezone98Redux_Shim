// discord_presence_policy.h
// BZR Open Shim - Discord Rich Presence: engine-independent rules.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Everything the Discord sampler decides (what the status lines say, which
// planet/faction art to name, which Workshop mod a map path belongs to, the
// IPC JSON, the send-rate gate) lives here so the host tests exercise the
// code the shim runs. No Windows dependency. The transport (named pipe,
// worker thread) is src/engine/discord_ipc.cpp; the engine reads are
// src/patches/discord_presence.cpp.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim::DiscordPresencePolicy
{
    // Discord allows 5 SET_ACTIVITY updates per 20 seconds; sending at most
    // one every 5 s stays inside that with margin, and the worker coalesces
    // state changes that arrive between sends to the latest snapshot.
    inline constexpr uint64_t kMinUpdateIntervalMs = 5000;
    // Discord truncates state/details at 128 bytes.
    inline constexpr size_t kMaxFieldBytes = 128;

    enum class Phase : uint8_t
    {
        Menu,
        Loading,
        Mission,
    };

    struct Config
    {
        bool showVehicle = true;
        bool showMission = true;
        bool showTime = true;
        bool showParty = true;
    };

    // One sampled instant. Strings are in whatever encoding the sampler read
    // (ASCII/UTF-8); the JSON builder escapes controls and passes bytes
    // >= 0x80 through unchanged.
    struct Snapshot
    {
        Phase phase = Phase::Menu;
        bool paused = false;
        bool onFoot = false; // piloting a person (ejected / never embarked)
        bool multiplayer = false;
        bool campaignEntry = false; // a campaign INI names this map
        std::string mapStem;        // e.g. "misn01"
        std::string missionName;    // friendly campaign name, may be empty
        std::string planetCode;     // terrain world code, e.g. "ma"
        std::string vehicleOdf;     // e.g. "avtank"; empty when unknown
        std::string vehicleDisplay; // .inf/ODF display name, may be empty
        std::string modDisplay;     // e.g. "Campaign Reimagined", may be empty
        int players = 0;            // multiplayer only; 0 = unknown
        int maxPlayers = 0;         // multiplayer only; 0 = unknown
        int64_t startEpochSec = 0;  // mission-entry wall clock; 0 = none
    };

    inline bool operator==(const Snapshot& a, const Snapshot& b)
    {
        return a.phase == b.phase && a.paused == b.paused && a.onFoot == b.onFoot &&
               a.multiplayer == b.multiplayer && a.campaignEntry == b.campaignEntry &&
               a.mapStem == b.mapStem && a.missionName == b.missionName &&
               a.planetCode == b.planetCode && a.vehicleOdf == b.vehicleOdf &&
               a.vehicleDisplay == b.vehicleDisplay && a.modDisplay == b.modDisplay &&
               a.players == b.players && a.maxPlayers == b.maxPlayers &&
               a.startEpochSec == b.startEpochSec;
    }
    inline bool operator!=(const Snapshot& a, const Snapshot& b) { return !(a == b); }

    // A Discord application (client) id is a 17-20 digit snowflake.
    inline bool IsValidApplicationId(std::string_view id)
    {
        if (id.size() < 17 || id.size() > 20)
            return false;
        for (const char ch : id)
            if (ch < '0' || ch > '9')
                return false;
        return true;
    }

    // Terrain world codes Redux ships atlases for (planet_environment_core.h)
    // and their display names (dx11_cinematic_look_policy.h).
    inline const char* PlanetDisplayName(std::string_view code)
    {
        if (code == "mn") return "Moon";
        if (code == "ma") return "Mars";
        if (code == "ve") return "Venus";
        if (code == "io") return "Io";
        if (code == "eu") return "Europa";
        if (code == "ti") return "Titan";
        if (code == "ga") return "Ganymede";
        if (code == "ac") return "Achilles";
        if (code == "el") return "Elysium";
        return "";
    }

    // Rich Presence art keys are the app's own uploads, so a key is only
    // named when the code is a real world (an unknown key renders nothing,
    // but naming one for a custom world misleads). Returns "" when unknown.
    inline std::string PlanetAssetKey(std::string_view code)
    {
        if (PlanetDisplayName(code)[0] == '\0')
            return {};
        return "planet_" + std::string(code);
    }

    // BZ1 Redux vehicle ODF prefixes: av = NSDF, sv = CCA, bv = Black Dogs,
    // cv = CRA (CRA = Chinese Red Army). Anything else (pilots, scenery,
    // mod-only prefixes) has no stock faction to claim.
    inline const char* FactionDisplayName(std::string_view odf)
    {
        if (odf.size() < 2)
            return "";
        char prefix[3] = { odf[0], odf[1], '\0' };
        for (char& ch : prefix)
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch - 'A' + 'a');
        const std::string_view lower(prefix, 2);
        if (lower == "av") return "NSDF";
        if (lower == "sv") return "CCA";
        if (lower == "bv") return "Black Dogs";
        if (lower == "cv") return "CRA";
        return "";
    }

    inline std::string FactionAssetKey(std::string_view odf)
    {
        const char* faction = FactionDisplayName(odf);
        if (faction[0] == '\0')
            return {};
        if (faction == std::string_view("NSDF")) return "faction_nsdf";
        if (faction == std::string_view("CCA")) return "faction_cca";
        if (faction == std::string_view("Black Dogs")) return "faction_blackdogs";
        return "faction_cra";
    }

    struct ModRef
    {
        bool found = false;
        std::string segment; // folder/item segment the path named
        std::string display; // shown in the details line
    };

    inline bool EqualNoCase(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            char x = a[i];
            char y = b[i];
            if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
            if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
            if (x != y)
                return false;
        }
        return true;
    }

    inline bool IsAllDigits(std::string_view text)
    {
        if (text.empty())
            return false;
        for (const char ch : text)
            if (ch < '0' || ch > '9')
                return false;
        return true;
    }

    inline std::string ModDisplayForSegment(std::string_view segment)
    {
        // The one item whose friendly name the shim knows by id (the same id
        // global_cr_assets.cpp / openshim_auto_update.cpp use for CR).
        if (segment == "3686673790")
            return "Campaign Reimagined";
        if (IsAllDigits(segment))
            return "Workshop mod " + std::string(segment);
        return std::string(segment);
    }

    // Which mod a full map path belongs to. Mirrors the mod-root rule in
    // mod_subfolders.cpp: the map sits under mods\<segment>\,
    // packaged_mods\<segment>\, addon\<segment>\, or Steam Workshop
    // content …\workshop\content\301650\<item id>\. A map loose in one of
    // those containers (or in the stock tree) belongs to no mod. The file
    // name itself is the last segment and never counts as a mod folder.
    inline ModRef ModFromPath(std::string_view path)
    {
        ModRef out;
        // Split on both separators; keep segment views into `path` by
        // recording spans first (no allocations beyond the results).
        std::string_view segments[64];
        size_t count = 0;
        size_t pos = 0;
        while (pos <= path.size() && count < 64)
        {
            const size_t end = path.find_first_of("/\\", pos);
            const size_t stop = end == std::string_view::npos ? path.size() : end;
            if (stop > pos)
                segments[count++] = path.substr(pos, stop - pos);
            if (end == std::string_view::npos)
                break;
            pos = end + 1;
        }
        if (count < 3)
            return out;
        // Deepest container wins, so scan folder segments from the file
        // backwards. The candidate mod segment segments[i] must be a folder
        // (never the file name itself, segments[count - 1]).
        for (size_t i = count - 1; i-- > 1;)
        {
            const std::string_view candidate = segments[i];
            const std::string_view folder = segments[i - 1];
            bool container = EqualNoCase(folder, "mods") ||
                             EqualNoCase(folder, "packaged_mods") ||
                             EqualNoCase(folder, "addon");
            if (!container && EqualNoCase(folder, "301650") && i >= 2 &&
                EqualNoCase(segments[i - 2], "content") && IsAllDigits(candidate))
            {
                container = true;
            }
            if (!container)
                continue;
            out.found = true;
            out.segment = std::string(candidate);
            out.display = ModDisplayForSegment(candidate);
            return out;
        }
        return out;
    }

    // Cuts to at most maxBytes without splitting a UTF-8 sequence.
    inline std::string TruncateField(std::string_view text, size_t maxBytes = kMaxFieldBytes)
    {
        if (text.size() <= maxBytes)
            return std::string(text);
        size_t cut = maxBytes;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
            --cut;
        return std::string(text.substr(0, cut));
    }

    inline void EscapeJsonInto(std::string& out, std::string_view text)
    {
        static constexpr char kHex[] = "0123456789abcdef";
        for (const char ch : text)
        {
            const unsigned char c = static_cast<unsigned char>(ch);
            switch (c)
            {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20)
                {
                    out += "\\u00";
                    out += kHex[(c >> 4) & 0xF];
                    out += kHex[c & 0xF];
                }
                else
                {
                    out += ch;
                }
                break;
            }
        }
    }

    inline std::string JsonString(std::string_view text)
    {
        std::string out;
        out += '"';
        EscapeJsonInto(out, text);
        out += '"';
        return out;
    }

    inline std::string BuildHandshakeJson(std::string_view applicationId)
    {
        return "{\"v\":1,\"client_id\":" + JsonString(applicationId) + "}";
    }

    // The second line: what the mission is called.
    inline std::string ComposeDetails(const Snapshot& snap, const Config& cfg)
    {
        if (snap.phase == Phase::Menu)
            return "Battlezone 98 Redux";

        std::string name;
        if (cfg.showMission)
        {
            if (snap.campaignEntry && !snap.missionName.empty())
            {
                name = snap.missionName;
            }
            else if (!snap.mapStem.empty())
            {
                name = snap.mapStem;
                const char* planet = PlanetDisplayName(snap.planetCode);
                if (planet[0] != '\0')
                    name += " (" + std::string(planet) + ")";
            }
            else
            {
                name = snap.multiplayer ? "Multiplayer Match" : "Single Player";
            }
        }
        else
        {
            name = snap.multiplayer ? "Multiplayer Match" : "Single Player";
        }

        if (!snap.modDisplay.empty() && cfg.showMission)
            name += " - " + snap.modDisplay;
        return TruncateField(name);
    }

    // The first line: what the player is doing.
    inline std::string ComposeState(const Snapshot& snap, const Config& cfg)
    {
        std::string state;
        if (snap.phase == Phase::Loading)
        {
            state = "Loading Mission";
        }
        else if (snap.phase == Phase::Mission)
        {
            if (cfg.showVehicle && snap.onFoot)
            {
                state = "On Foot";
            }
            else if (cfg.showVehicle && !snap.vehicleOdf.empty())
            {
                const std::string& display =
                    !snap.vehicleDisplay.empty() ? snap.vehicleDisplay : snap.vehicleOdf;
                state = "Piloting " + display;
                const char* faction = FactionDisplayName(snap.vehicleOdf);
                if (faction[0] != '\0')
                    state += " (" + std::string(faction) + ")";
            }
            else
            {
                state = "In Game";
            }
            if (snap.paused)
                state += " (Paused)";
        }
        else
        {
            state = "In Menus";
        }
        return TruncateField(state);
    }

    // The opcode-1 SET_ACTIVITY payload. `pid` is the game process id and
    // `nonce` a per-connection sequence string, both supplied by transport.
    inline std::string BuildSetActivityJson(const Snapshot& snap, const Config& cfg,
                                            uint32_t pid, const std::string& nonce)
    {
        std::string out = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":";
        out += std::to_string(pid);
        out += ",\"activity\":{";
        out += "\"state\":" + JsonString(ComposeState(snap, cfg));
        out += ",\"details\":" + JsonString(ComposeDetails(snap, cfg));

        if (cfg.showTime && snap.phase == Phase::Mission && snap.startEpochSec > 0)
        {
            out += ",\"timestamps\":{\"start\":";
            out += std::to_string(snap.startEpochSec);
            out += "}";
        }

        const std::string planetAsset = PlanetAssetKey(snap.planetCode);
        const std::string factionAsset =
            snap.phase == Phase::Mission ? FactionAssetKey(snap.vehicleOdf) : std::string();
        if (!planetAsset.empty() || !factionAsset.empty())
        {
            out += ",\"assets\":{";
            bool first = true;
            if (!planetAsset.empty())
            {
                out += "\"large_image\":" + JsonString(planetAsset);
                out += ",\"large_text\":" + JsonString(PlanetDisplayName(snap.planetCode));
                first = false;
            }
            if (!factionAsset.empty())
            {
                if (!first)
                    out += ",";
                out += "\"small_image\":" + JsonString(factionAsset);
                out += ",\"small_text\":" + JsonString(FactionDisplayName(snap.vehicleOdf));
            }
            out += "}";
        }

        if (cfg.showParty && snap.multiplayer && snap.players > 0 &&
            snap.maxPlayers >= snap.players && snap.maxPlayers > 0)
        {
            out += ",\"party\":{\"id\":";
            out += JsonString("bzr-" + std::to_string(snap.startEpochSec));
            out += ",\"size\":[";
            out += std::to_string(snap.players);
            out += ",";
            out += std::to_string(snap.maxPlayers);
            out += "]}";
        }

        out += "},\"nonce\":" + JsonString(nonce) + "}";
        return out;
    }

    // Clearing the activity (game exiting a mission for the menu the worker
    // just shows "In Menus" instead, so this is only for transport shutdown).
    inline std::string BuildClearActivityJson(uint32_t pid, const std::string& nonce)
    {
        return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) +
               ",\"activity\":null},\"nonce\":" + JsonString(nonce) + "}";
    }

    inline bool RateGateAllows(uint64_t lastSendMs, uint64_t nowMs)
    {
        if (lastSendMs == 0)
            return true;
        return nowMs >= lastSendMs && (nowMs - lastSendMs) >= kMinUpdateIntervalMs;
    }
}
