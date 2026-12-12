#include "openshim_auto_update.h"
#include "test_check.h"

#include <cstring>

using namespace BZROpenShim;
using OpenShimTest::Check;

int main()
{
    AutoStageInputs in;
    in.steamBuild = true;
    Check(ShouldAutoStageUpdate(in), "default config on a Steam build stages");

    AutoStageInputs off = in;
    off.configEnabled = false;
    Check(!ShouldAutoStageUpdate(off), "AutoStage = 0 disables the check");

    AutoStageInputs nonSteam = in;
    nonSteam.steamBuild = false;
    Check(!ShouldAutoStageUpdate(nonSteam), "non-Steam builds never auto-check");

    AutoStageInputs net = in;
    net.inNetworkSession = true;
    Check(!ShouldAutoStageUpdate(net), "no auto-check in a network session");

    AutoStageInputs again = in;
    again.alreadyRanThisProcess = true;
    Check(!ShouldAutoStageUpdate(again), "only once per process");

    Check(FormatAutoStageNotice("1.2.3.4") ==
              "Version 1.2.3.4 installs when you quit the game.",
          "notice text");

    // [Updater] Channel (#1310).
    bool recognized = false;
    Check(ParseUpdateChannel("stable", &recognized) == UpdateChannel::Stable && recognized, "stable parses");
    Check(ParseUpdateChannel("  Test\r\n", &recognized) == UpdateChannel::Test && recognized,
          "test parses, case and blanks ignored");
    Check(ParseUpdateChannel("beta", &recognized) == UpdateChannel::Stable && !recognized,
          "an unknown channel is stable and reported");
    Check(ParseUpdateChannel("", &recognized) == UpdateChannel::Stable && !recognized, "empty is stable");
    Check(ParseUpdateChannel("testing") == UpdateChannel::Stable, "no prefix match");
    Check(std::strcmp(UpdateChannelName(UpdateChannel::Stable), "stable") == 0 &&
              std::strcmp(UpdateChannelName(UpdateChannel::Test), "test") == 0,
          "channel names round-trip");

    const char* stableItem = WorkshopItemForChannel(UpdateChannel::Stable);
    Check(stableItem && std::strcmp(stableItem, "3686673790") == 0,
          "stable is the Workshop item every player already stages from");
    bool fallback = true;
    Check(ResolveWorkshopItem(UpdateChannel::Stable, fallback) == stableItem && !fallback,
          "stable resolves to itself");
    const char* testItem = WorkshopItemForChannel(UpdateChannel::Test);
    const char* resolvedTest = ResolveWorkshopItem(UpdateChannel::Test, fallback);
    if (!testItem)
    {
        Check(resolvedTest == stableItem && fallback, "test without its own item stages from stable");
    }
    else
    {
        bool digits = *testItem != '\0';
        for (const char* p = testItem; *p; ++p)
            digits = digits && *p >= '0' && *p <= '9';
        Check(digits, "test item id is decimal digits");
        Check(std::strcmp(testItem, stableItem) != 0, "test item differs from stable");
        Check(resolvedTest == testItem && !fallback, "test resolves to its own item");
    }

    Check(FormatNoDowngradeNotice("1.0.0.94", "1.0.0.93", UpdateChannel::Stable) ==
              "Installed OpenShim 1.0.0.94 is newer than the stable channel's 1.0.0.93; nothing was staged. "
              "It stays installed until the stable channel passes it.",
          "no-downgrade notice names the channel");

    std::wstring script;
    Check(BuildUpdateRestartWatcherScript(
              L"C:\\Games\\Battlezone 98 Redux\\openshim_update.status", L"301650", 180, script),
          "valid watcher script builds");
    Check(script.find(L"$p='C:\\Games\\Battlezone 98 Redux\\openshim_update.status';") == 0,
          "path is a single-quoted literal");
    Check(script.find(L"AddSeconds(180)") != std::wstring::npos, "timeout embedded");
    Check(script.find(L"steam://rungameid/301650") != std::wstring::npos, "launch uri");
    Check(script.find(L'"') == std::wstring::npos, "no double quotes to break the command line");

    // Injection attempts: quotes are doubled, control characters refused.
    Check(BuildUpdateRestartWatcherScript(L"C:\\a'; calc; '\\x", L"301650", 180, script) &&
              script.find(L"$p='C:\\a''; calc; ''\\x';") == 0,
          "ASCII quote is doubled");
    Check(BuildUpdateRestartWatcherScript(L"C:\\a\u2019; calc\\x", L"301650", 180, script) &&
              script.find(L"$p='C:\\a\u2019\u2019; calc\\x';") == 0,
          "typographic quote is doubled");
    Check(!BuildUpdateRestartWatcherScript(L"C:\\a\nb", L"301650", 180, script) && script.empty(),
          "newline refused");
    Check(!BuildUpdateRestartWatcherScript(L"relative\\status", L"301650", 180, script),
          "relative path refused");
    Check(!BuildUpdateRestartWatcherScript(L"C:\\a", L"301650;calc", 180, script),
          "non-numeric app id refused");
    Check(!BuildUpdateRestartWatcherScript(L"C:\\a", L"301650", 0, script),
          "zero timeout refused");
    return OpenShimTest::ExitCode();
}
