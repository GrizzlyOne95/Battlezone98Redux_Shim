#include "game_state_broadcast_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <cstdlib>

namespace
{
    int g_Failures = 0;

    void Check(bool condition, const char* label)
    {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s\n", label);
            ++g_Failures;
        }
    }
}

int main()
{
    using namespace BZROpenShim::GameStateBroadcastPolicy;

    // Plans.
    const Plan single = ChoosePlan(true, false, 0);
    Check(single.view == View::AllTeams && single.delayMs == 0, "single player: all teams, no delay");
    const Plan singleFull = ChoosePlan(true, true, 600);
    Check(singleFull.view == View::AllTeams && singleFull.delayMs == 0,
          "single player ignores the multiplayer full view and delay");
    const Plan mpOwn = ChoosePlan(false, false, 120);
    Check(mpOwn.view == View::OwnTeam && mpOwn.delayMs == 0, "multiplayer: own team, live");
    const Plan mpFull = ChoosePlan(false, true, 120);
    Check(mpFull.view == View::AllTeams && mpFull.delayMs == 120000, "multiplayer full view: all teams, delayed");
    Check(ChoosePlan(false, true, 0).delayMs == kMinMultiplayerDelaySec * 1000u,
          "multiplayer full view: a zero delay is raised to the floor");
    Check(ChoosePlan(false, true, 5).delayMs == kMinMultiplayerDelaySec * 1000u,
          "multiplayer full view: a short delay is raised to the floor");
    Check(ChoosePlan(false, true, 100000).delayMs == kMaxMultiplayerDelaySec * 1000u,
          "multiplayer full view: a long delay is capped");
    Check(mpOwn != mpFull && single != mpOwn && single == ChoosePlan(true, true, 30), "plan comparison");

    // Delay clamp and parsing.
    Check(ClampMultiplayerDelaySec(-5) == kMinMultiplayerDelaySec, "clamp: negative");
    Check(ClampMultiplayerDelaySec(30) == 30, "clamp: floor kept");
    Check(ClampMultiplayerDelaySec(45) == 45, "clamp: in range kept");
    Check(ClampMultiplayerDelaySec(601) == kMaxMultiplayerDelaySec, "clamp: ceiling");
    long long seconds = -1;
    Check(ParseDelaySeconds(" 45 ", seconds) && seconds == 45, "parse: spaces around a number");
    Check(ParseDelaySeconds("0", seconds) && seconds == 0, "parse: zero reads (the clamp raises it)");
    Check(!ParseDelaySeconds("", seconds), "parse: empty refused");
    Check(!ParseDelaySeconds("   ", seconds), "parse: blank refused");
    Check(!ParseDelaySeconds("30s", seconds), "parse: trailing text refused");
    Check(!ParseDelaySeconds("abc", seconds), "parse: not a number refused");

    // Object filter.
    Check(IncludeObject(View::AllTeams, 3, 1), "all teams: another team sent");
    Check(IncludeObject(View::AllTeams, 0, -1), "all teams: neutral sent without a local team");
    Check(IncludeObject(View::OwnTeam, 2, 2), "own team: own object sent");
    Check(!IncludeObject(View::OwnTeam, 3, 2), "own team: enemy object withheld");
    Check(!IncludeObject(View::OwnTeam, 0, 2), "own team: neutral object withheld");
    Check(!IncludeObject(View::OwnTeam, 0, 0), "own team: team 0 is never a local team");
    Check(!IncludeObject(View::OwnTeam, -2147483647 - 1, -2147483647 - 1), "own team: unknown local team sends nothing");
    Check(!IncludeObject(View::OwnTeam, 16, 16), "own team: out-of-range local team sends nothing");

    // Delay timing.
    Check(!DueForSend(1000, 30999, 30000), "due: not before the delay");
    Check(DueForSend(1000, 31000, 30000), "due: at the delay");
    Check(DueForSend(1000, 1000, 0), "due: no delay sends at once");
    Check(!DueForSend(5000, 1000, 0), "due: a clock that went back holds the frame");
    Check(DelayedSampleIntervalMs(30000) == 100, "interval: 30 s keeps 10 Hz");
    Check(DelayedSampleIntervalMs(600000) == 2000, "interval: 600 s samples every 2 s");
    Check(600000 / DelayedSampleIntervalMs(600000) <= kMaxDelayedFrames, "interval: frame budget held at the ceiling");

    // Tokens (map and ODF names) and the map stem.
    char token[16] = {};
    Check(CopyToken("avtank", token, sizeof(token)) && std::strcmp(token, "avtank") == 0, "token: plain ODF kept");
    Check(CopyToken("misn04.bzn", token, sizeof(token)) && std::strcmp(token, "misn04.bzn") == 0,
          "token: dots kept");
    StripBznSuffix(token);
    Check(std::strcmp(token, "misn04") == 0, "stem: .bzn removed");
    Check(CopyToken("MULTST01.BZN", token, sizeof(token)), "token: upper case kept");
    StripBznSuffix(token);
    Check(std::strcmp(token, "MULTST01") == 0, "stem: .BZN removed without case");
    std::memcpy(token, ".bzn", sizeof(".bzn"));
    StripBznSuffix(token);
    Check(std::strcmp(token, ".bzn") == 0, "stem: a bare .bzn is left alone");
    Check(CopyToken("ab\"cd", token, sizeof(token)) && std::strcmp(token, "ab") == 0,
          "token: stops at a quote so the JSON cannot break");
    Check(!CopyToken("\x01junk", token, sizeof(token)) && token[0] == '\0', "token: control character first gives nothing");
    Check(!CopyToken(nullptr, token, sizeof(token)) && token[0] == '\0', "token: null gives nothing");
    char tiny[4] = {};
    Check(CopyToken("abcdef", tiny, sizeof(tiny)) && std::strcmp(tiny, "abc") == 0, "token: cut to the buffer");

    // Health fraction.
    float health = -1.0f;
    Check(HealthFraction(0.75f, health) && health == 0.75f, "health: in range kept");
    Check(HealthFraction(-0.2f, health) && health == 0.0f, "health: below zero (dying) sent as 0");
    Check(HealthFraction(3.0f, health) && health == 1.0f, "health: above one sent as 1");
    Check(!HealthFraction(NAN, health), "health: NaN omitted");
    Check(!HealthFraction(INFINITY, health), "health: infinity omitted");

    // File sink rotation.
    Check(!ShouldRotateFile(0, kMaxFileSinkBytes + 10, kMaxFileSinkBytes), "rotate: an empty file always takes the line");
    Check(!ShouldRotateFile(100, 50, 200), "rotate: under the cap");
    Check(!ShouldRotateFile(150, 50, 200), "rotate: exactly at the cap");
    Check(ShouldRotateFile(151, 50, 200), "rotate: past the cap");

    // Reconnect delay.
    Check(NextReconnectDelayMs(0) == kFirstReconnectDelayMs, "reconnect: starts at 1 s");
    Check(NextReconnectDelayMs(1000) == 2000, "reconnect: doubles");
    Check(NextReconnectDelayMs(16000) == kMaxReconnectDelayMs, "reconnect: capped at 30 s");
    Check(NextReconnectDelayMs(kMaxReconnectDelayMs) == kMaxReconnectDelayMs, "reconnect: stays at 30 s");

    // WebSocket address to the http form WinHTTP parses.
    {
        std::wstring http;
        bool secure = true;
        Check(WebSocketUrlToHttp(L"ws://127.0.0.1:8080/feed?a=1", http, secure) && !secure &&
                  http == L"http://127.0.0.1:8080/feed?a=1", "url: ws");
        Check(WebSocketUrlToHttp(L"WSS://host/x", http, secure) && secure && http == L"https://host/x", "url: wss");
        Check(!WebSocketUrlToHttp(L"http://host", http, secure), "url: http refused");
        Check(!WebSocketUrlToHttp(L"wsx://host", http, secure), "url: other scheme refused");
        Check(!WebSocketUrlToHttp(L"host:80", http, secure) && !WebSocketUrlToHttp(L"", http, secure),
              "url: no scheme refused");
    }

    // stream_start.
    Check(FormatStreamStart(1234, "misn04") ==
              "{\"schema\":\"openshim.game_state\",\"version\":1,\"kind\":\"stream_start\",\"pid\":1234,\"map\":\"misn04\"}",
          "stream_start: map included");
    Check(FormatStreamStart(7, "") ==
              "{\"schema\":\"openshim.game_state\",\"version\":1,\"kind\":\"stream_start\",\"pid\":7}",
          "stream_start: no map, no field");
    Check(FormatStreamStart(7, "a\"b").find("\"map\":\"a\"}") != std::string::npos,
          "stream_start: map cut at a quote");

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "game_state_broadcast_policy_tests: %d failure(s)\n", g_Failures);
        return EXIT_FAILURE;
    }
    std::printf("game_state_broadcast_policy_tests: all checks passed\n");
    return EXIT_SUCCESS;
}
