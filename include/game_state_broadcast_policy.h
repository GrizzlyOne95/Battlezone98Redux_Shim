#pragma once

// Pure rules for the spectator game-state broadcast (game_state_broadcast.cpp):
// which objects a snapshot may carry and how long it is held back before it
// is sent. Kept engine-free so tests/game_state_broadcast_policy_tests.cpp can
// check them on any platform.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace BZROpenShim::GameStateBroadcastPolicy
{
    // Multiplayer full view: every team is sent only behind a delay, and the
    // delay has a floor so a live all-teams feed (a wallhack) cannot be
    // configured. The ceiling bounds the history the delay keeps in memory.
    inline constexpr uint32_t kMinMultiplayerDelaySec = 30;
    inline constexpr uint32_t kMaxMultiplayerDelaySec = 600;
    inline constexpr uint32_t kDefaultMultiplayerDelaySec = kMinMultiplayerDelaySec;

    // Snapshots kept for a delayed feed: at most this many, so a longer delay
    // samples less often instead of holding more frames.
    inline constexpr uint64_t kMaxDelayedFrames = 300;
    inline constexpr uint64_t kBaseSampleIntervalMs = 100;

    // The highest real team number (0 is neutral).
    inline constexpr int kMaxTeam = 15;

    enum class View : uint8_t
    {
        AllTeams,
        OwnTeam,
    };

    struct Plan
    {
        View view = View::OwnTeam;
        uint32_t delayMs = 0;
    };

    inline bool operator==(const Plan& a, const Plan& b)
    {
        return a.view == b.view && a.delayMs == b.delayMs;
    }
    inline bool operator!=(const Plan& a, const Plan& b) { return !(a == b); }

    inline const char* ViewName(View view) { return view == View::AllTeams ? "all_teams" : "own_team"; }

    // Rewrites a ws:// or wss:// address to http:// or https://, the only
    // schemes WinHttpCrackUrl accepts (#1856). False for any other scheme.
    inline bool WebSocketUrlToHttp(const std::wstring& url, std::wstring& httpUrl, bool& secure)
    {
        const size_t colon = url.find(L"://");
        if (colon != 2 && colon != 3)
            return false;
        const auto is = [&url](size_t i, wchar_t lower) { return url[i] == lower || url[i] == lower - 32; };
        if (!is(0, L'w') || !is(colon - 1, L's') || (colon == 3 && !is(1, L's')))
            return false;
        secure = colon == 3;
        httpUrl = (secure ? L"https" : L"http") + url.substr(colon);
        return true;
    }

    // Raises a configured delay to the floor and caps it at the ceiling.
    inline uint32_t ClampMultiplayerDelaySec(long long seconds)
    {
        if (seconds < static_cast<long long>(kMinMultiplayerDelaySec))
            return kMinMultiplayerDelaySec;
        if (seconds > static_cast<long long>(kMaxMultiplayerDelaySec))
            return kMaxMultiplayerDelaySec;
        return static_cast<uint32_t>(seconds);
    }

    // Reads a whole number of seconds (surrounding spaces allowed). Anything
    // else, an empty value included, is refused and the default stays.
    inline bool ParseDelaySeconds(const std::string& text, long long& seconds)
    {
        size_t begin = text.find_first_not_of(" \t");
        if (begin == std::string::npos)
            return false;
        size_t end = text.find_last_not_of(" \t");
        const std::string trimmed = text.substr(begin, end - begin + 1);
        char* stop = nullptr;
        const long long value = std::strtoll(trimmed.c_str(), &stop, 10);
        if (!stop || *stop != '\0' || stop == trimmed.c_str())
            return false;
        seconds = value;
        return true;
    }

    // Single player: every team, sent at once. Multiplayer: only the local
    // player's team, sent at once, unless the full view is turned on, which
    // sends every team behind the (clamped) delay. An unreadable session
    // counts as multiplayer (IsSinglePlayerSession returns false then).
    inline Plan ChoosePlan(bool singlePlayer, bool multiplayerAllTeams, uint32_t multiplayerDelaySec)
    {
        if (singlePlayer)
            return { View::AllTeams, 0 };
        if (!multiplayerAllTeams)
            return { View::OwnTeam, 0 };
        return { View::AllTeams, ClampMultiplayerDelaySec(multiplayerDelaySec) * 1000u };
    }

    inline bool IsRealTeam(int team) { return team >= 1 && team <= kMaxTeam; }

    // With the own-team view an object is sent only when the local team is
    // known and the object is on it, so a missing player object sends nothing.
    inline bool IncludeObject(View view, int objectTeam, int localTeam)
    {
        if (view == View::AllTeams)
            return true;
        return IsRealTeam(localTeam) && objectTeam == localTeam;
    }

    // How often a delayed feed samples: 10 Hz up to the frame budget, slower
    // past it.
    inline uint64_t DelayedSampleIntervalMs(uint32_t delayMs)
    {
        const uint64_t spread = delayMs / kMaxDelayedFrames;
        return spread > kBaseSampleIntervalMs ? spread : kBaseSampleIntervalMs;
    }

    // A held snapshot goes out once its delay has fully passed.
    inline bool DueForSend(uint64_t sampledMs, uint64_t nowMs, uint32_t delayMs)
    {
        return nowMs >= sampledMs && nowMs - sampledMs >= delayMs;
    }

    // ---- Frame fields added for viewers (#1282) ----------------------------

    // Copies a map or ODF name into out[] for the JSON: letters, digits and
    // _ . - only, stopping at the first other character, so engine text can
    // never break the frame. False (and out empty) when nothing usable is left.
    inline bool CopyToken(const char* in, char* out, size_t outSize)
    {
        if (!out || outSize == 0)
            return false;
        out[0] = '\0';
        if (!in)
            return false;
        size_t n = 0;
        for (; in[n] && n + 1 < outSize; ++n)
        {
            const char c = in[n];
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                            c == '_' || c == '.' || c == '-';
            if (!ok)
                break;
            out[n] = c;
        }
        out[n] = '\0';
        return n != 0;
    }

    // The engine's mission-name buffer may hold "misn04" or "misn04.bzn";
    // frames carry the stem. Works in place on a CopyToken result.
    inline void StripBznSuffix(char* name)
    {
        if (!name)
            return;
        size_t len = 0;
        while (name[len])
            ++len;
        if (len > 4 && name[len - 4] == '.' &&
            (name[len - 3] | 0x20) == 'b' && (name[len - 2] | 0x20) == 'z' && (name[len - 1] | 0x20) == 'n')
            name[len - 4] = '\0';
    }

    // GameObject healthRatio as sent: clamped to 0..1 (a dying object reads
    // below 0). False when the value is not a finite number.
    inline bool HealthFraction(float raw, float& out)
    {
        if (!std::isfinite(raw))
            return false;
        out = raw < 0.0f ? 0.0f : (raw > 1.0f ? 1.0f : raw);
        return true;
    }

    // ---- Optional JSON Lines file sink (#1282) -----------------------------

    // The file sink starts a new file past this size and keeps one previous
    // file (".1"), so a long session holds at most twice this on disk.
    inline constexpr uint64_t kMaxFileSinkBytes = 64ull * 1024ull * 1024ull;

    inline bool ShouldRotateFile(uint64_t currentBytes, uint64_t lineBytes, uint64_t maxBytes)
    {
        return currentBytes != 0 && currentBytes + lineBytes > maxBytes;
    }

    // WebSocket reconnect wait: doubles from 1 s up to 30 s.
    inline constexpr uint32_t kFirstReconnectDelayMs = 1000;
    inline constexpr uint32_t kMaxReconnectDelayMs = 30000;
    inline uint32_t NextReconnectDelayMs(uint32_t currentMs)
    {
        if (currentMs < kFirstReconnectDelayMs)
            return kFirstReconnectDelayMs;
        return currentMs >= kMaxReconnectDelayMs / 2 ? kMaxReconnectDelayMs : currentMs * 2;
    }

    // The stream_start frame: sent first on every connection and written
    // first in every sink file. map is omitted when unknown.
    inline std::string FormatStreamStart(unsigned long pid, const char* map)
    {
        std::string out = "{\"schema\":\"openshim.game_state\",\"version\":1,\"kind\":\"stream_start\",\"pid\":";
        out += std::to_string(pid);
        char token[64] = {};
        if (CopyToken(map, token, sizeof(token)))
        {
            out += ",\"map\":\"";
            out += token;
            out += '"';
        }
        out += '}';
        return out;
    }
}
