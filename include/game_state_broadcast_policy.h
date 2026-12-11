#pragma once

// Pure rules for the spectator game-state broadcast (game_state_broadcast.cpp):
// which objects a snapshot may carry and how long it is held back before it
// is sent. Kept engine-free so tests/game_state_broadcast_policy_tests.cpp can
// check them on any platform.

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
}
