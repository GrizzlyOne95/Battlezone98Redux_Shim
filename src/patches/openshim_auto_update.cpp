#include "openshim_auto_update.h"

namespace BZROpenShim
{
    namespace
    {
        // PowerShell treats the typographic single quotes as quote
        // characters too, so a path containing one would end the literal.
        bool IsPowerShellSingleQuote(wchar_t ch)
        {
            return ch == L'\'' || ch == 0x2018 || ch == 0x2019 ||
                ch == 0x201A || ch == 0x201B;
        }

        bool IsAbsoluteWindowsPath(const std::wstring& path)
        {
            if (path.size() >= 3 && path[1] == L':' &&
                (path[2] == L'\\' || path[2] == L'/') &&
                ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')))
                return true;
            return path.size() >= 3 && path[0] == L'\\' && path[1] == L'\\' &&
                path[2] != L'\\';
        }
    }

    std::string FormatAutoStageNotice(const std::string& version)
    {
        return "Version " + version + " installs when you quit the game.";
    }

    namespace
    {
        // Campaign Reimagined's Workshop item, which carries the OpenShim suite.
        constexpr char kStableWorkshopItemId[] = "3686673790";
        // No test item exists yet. When it does, put its id here (and in CR's
        // upload target list); until then the test channel stages from stable.
        constexpr const char* kTestWorkshopItemId = nullptr;

        std::string TrimLowerAscii(const std::string& text)
        {
            size_t begin = 0;
            size_t end = text.size();
            while (begin < end && (text[begin] == ' ' || text[begin] == '\t'))
                ++begin;
            while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                                   text[end - 1] == '\r' || text[end - 1] == '\n'))
                --end;
            std::string out = text.substr(begin, end - begin);
            for (char& ch : out)
            {
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            }
            return out;
        }
    }

    UpdateChannel ParseUpdateChannel(const std::string& text, bool* recognized)
    {
        const std::string value = TrimLowerAscii(text);
        const bool known = value == "stable" || value == "test";
        if (recognized)
            *recognized = known;
        return value == "test" ? UpdateChannel::Test : UpdateChannel::Stable;
    }

    const char* UpdateChannelName(UpdateChannel channel)
    {
        return channel == UpdateChannel::Test ? "test" : "stable";
    }

    const char* WorkshopItemForChannel(UpdateChannel channel)
    {
        return channel == UpdateChannel::Test ? kTestWorkshopItemId : kStableWorkshopItemId;
    }

    const char* ResolveWorkshopItem(UpdateChannel channel, bool& usedStableFallback)
    {
        const char* item = WorkshopItemForChannel(channel);
        usedStableFallback = item == nullptr || *item == '\0';
        return usedStableFallback ? kStableWorkshopItemId : item;
    }

    std::string FormatNoDowngradeNotice(const std::string& installedVersion,
                                        const std::string& workshopVersion,
                                        UpdateChannel channel)
    {
        return "Installed OpenShim " + installedVersion + " is newer than the " +
            UpdateChannelName(channel) + " channel's " + workshopVersion +
            "; nothing was staged. It stays installed until the " + UpdateChannelName(channel) +
            " channel passes it.";
    }

    bool BuildUpdateRestartWatcherScript(const std::wstring& statusFile,
                                         const std::wstring& appId,
                                         unsigned timeoutSeconds,
                                         std::wstring& script)
    {
        script.clear();
        if (!IsAbsoluteWindowsPath(statusFile) || appId.empty() || timeoutSeconds == 0)
            return false;
        for (const wchar_t ch : appId)
        {
            if (ch < L'0' || ch > L'9')
                return false;
        }
        std::wstring literal;
        for (const wchar_t ch : statusFile)
        {
            if (ch < 0x20 || ch == 0x7F)
                return false;
            literal.push_back(ch);
            if (IsPowerShellSingleQuote(ch))
                literal.push_back(ch);
        }

        script = L"$p='" + literal + L"';"
            L"$e=(Get-Date).AddSeconds(" + std::to_wstring(timeoutSeconds) + L");"
            L"while((Get-Date) -lt $e){"
            L"$t='';"
            L"if(Test-Path -LiteralPath $p){"
            L"$t=[string](Get-Content -LiteralPath $p -Raw -ErrorAction SilentlyContinue)};"
            L"if($t -match '(?m)^state=complete\\s*$'){"
            L"Start-Process 'steam://rungameid/" + appId + L"';break};"
            L"if($t -match '(?m)^state=failed\\s*$'){break};"
            L"Start-Sleep -Milliseconds 500}";
        return true;
    }
}
