#pragma once

#include <string>

// Engine-independent halves of the automatic update staging: the go/no-go
// decision and the text handed to the "Restart now" watcher. The Win32 side
// lives in openshim_updater.cpp.
namespace BZROpenShim
{
    struct AutoStageInputs
    {
        bool configEnabled = true;       // [Updater] AutoStage (default on)
        bool steamBuild = false;         // only Steam has the Workshop manager
        bool inNetworkSession = false;   // never touch the network mid-match
        bool alreadyRanThisProcess = false;
    };

    inline bool ShouldAutoStageUpdate(const AutoStageInputs& in)
    {
        return in.configEnabled && in.steamBuild && !in.inNetworkSession &&
            !in.alreadyRanThisProcess;
    }

    // "OpenShim <version> is ready and will install when you quit the game."
    std::string FormatAutoStageNotice(const std::string& version);

    // [Updater] Channel (#1310). Stable is Workshop item 3686673790, the one
    // every player has always staged from. Test is an opt-in item for fast
    // builds; it has no Workshop item yet (WorkshopItemForChannel returns
    // nullptr), and until it has one a test-channel player stages from stable.
    enum class UpdateChannel
    {
        Stable,
        Test,
    };

    // "stable" or "test", ASCII case-insensitive, surrounding blanks ignored.
    // Anything else, including an empty value, is Stable with *recognized set
    // to false, so a typo never moves a player off the stable channel.
    UpdateChannel ParseUpdateChannel(const std::string& text, bool* recognized = nullptr);
    const char* UpdateChannelName(UpdateChannel channel);

    // The channel's Workshop item id (decimal digits), or nullptr when the
    // channel has none.
    const char* WorkshopItemForChannel(UpdateChannel channel);

    // The item to stage from: the channel's own, else stable's
    // (usedStableFallback says which). Never nullptr.
    const char* ResolveWorkshopItem(UpdateChannel channel, bool& usedStableFallback);

    // Status text when the installed build is newer than the channel's
    // Workshop build. Nothing is ever downgraded, so a player who leaves the
    // test channel keeps their build until stable passes it.
    std::string FormatNoDowngradeNotice(const std::string& installedVersion,
                                        const std::string& workshopVersion,
                                        UpdateChannel channel);

    // PowerShell script for the detached restart watcher: wait up to
    // timeoutSeconds for `statusFile` to contain state=complete, then start
    // steam://rungameid/<appId>; do nothing on state=failed or timeout.
    // `statusFile` must be an absolute path without control characters and
    // `appId` must be decimal digits, otherwise false is returned and the
    // script is left empty. The path is embedded as a single-quoted
    // PowerShell literal (every quote character doubled), so it cannot end
    // the literal and inject code.
    bool BuildUpdateRestartWatcherScript(const std::wstring& statusFile,
                                         const std::wstring& appId,
                                         unsigned timeoutSeconds,
                                         std::wstring& script);
}
