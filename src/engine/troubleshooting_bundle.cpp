// troubleshooting_bundle.cpp
// BZR Open Shim - the Options "Build Troubleshooting Bundle" action.
//
// Kernel32 only (plus ntdll by GetProcAddress), so it adds no import and works
// the same under Wine/Proton. See troubleshooting_bundle.h for the contract.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "troubleshooting_bundle.h"
#include "startup_preflight_policy.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string_view>

namespace BZROpenShim
{
    namespace
    {
        constexpr uint64_t kMaxLogBytes = 64ull * 1024 * 1024;
        constexpr uint64_t kMaxDumpBytes = 256ull * 1024 * 1024;
        // Leaves the archive well inside the 4 GB stored-zip limit.
        constexpr uint64_t kMaxBundleBytes = 768ull * 1024 * 1024;

        // Files beside the exe that describe the install and its settings.
        const wchar_t* const kRootFiles[] = {
            L"openshim\\openshim.ini", L"net.ini", L"multi.ini", L"Ogre.cfg", L"bz_plugins.cfg",
            L"bz_resources.cfg", L"netcode_manifest.json",
            L"campaignReimagined_settings.cfg", L"openshim\\patches.json",
        };

        // Text logs in logs\ are included by extension; dumps are picked separately.
        const wchar_t* const kLogExtensions[] = { L".log", L".txt", L".json", L".jsonl", L".csv" };

        bool EndsWithNoCase(const std::wstring& text, const wchar_t* suffix)
        {
            const size_t n = std::wcslen(suffix);
            return text.size() >= n && _wcsicmp(text.c_str() + text.size() - n, suffix) == 0;
        }

        std::string Narrow(const std::wstring& text)
        {
            if (text.empty())
                return {};
            const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                                   nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<size_t>(std::max(length, 0)), '\0');
            if (length > 0)
                WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                                    length, nullptr, nullptr);
            return out;
        }

        std::string ZipName(const std::wstring& relative)
        {
            std::string name = Narrow(relative);
            std::replace(name.begin(), name.end(), '\\', '/');
            return name;
        }

        void AppendF(std::string& out, const char* fmt, ...)
        {
            char buffer[1024];
            va_list args;
            va_start(args, fmt);
            const int n = std::vsnprintf(buffer, sizeof(buffer), fmt, args);
            va_end(args);
            if (n > 0)
                out.append(buffer, static_cast<size_t>(std::min(n, static_cast<int>(sizeof(buffer) - 1))));
        }

        std::wstring GameRoot()
        {
            wchar_t path[MAX_PATH] = {};
            const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
            if (length == 0 || length >= MAX_PATH)
                return {};
            wchar_t* slash = std::wcsrchr(path, L'\\');
            if (!slash)
                return {};
            slash[1] = L'\0';
            return path;
        }

        bool QueryFile(const std::wstring& path, uint64_t& size, FILETIME& written)
        {
            WIN32_FILE_ATTRIBUTE_DATA data = {};
            if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) ||
                (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                return false;
            size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            written = data.ftLastWriteTime;
            return true;
        }

        std::string FormatFileTime(const FILETIME& time)
        {
            SYSTEMTIME utc = {};
            if (!FileTimeToSystemTime(&time, &utc))
                return "?";
            char text[32];
            std::snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u:%02u UTC", utc.wYear, utc.wMonth,
                          utc.wDay, utc.wHour, utc.wMinute, utc.wSecond);
            return text;
        }

        void AppendSystemInfo(std::string& out, const std::wstring& root, const SanitizeContext& context)
        {
            using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
            using WineGetVersionFn = const char*(__cdecl*)();
            HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            OSVERSIONINFOW version = { sizeof(version) };
            const auto rtlGetVersion =
                ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
            if (rtlGetVersion && rtlGetVersion(&version) == 0)
                AppendF(out, "Windows: %lu.%lu build %lu\n", version.dwMajorVersion, version.dwMinorVersion,
                        version.dwBuildNumber);
            const auto wineGetVersion =
                ntdll ? reinterpret_cast<WineGetVersionFn>(GetProcAddress(ntdll, "wine_get_version")) : nullptr;
            AppendF(out, "Wine/Proton: %s\n", wineGetVersion ? wineGetVersion() : "no");
            AppendF(out, "Game folder: %s\n", SanitizeLogText(Narrow(root), context).c_str());
            AppendF(out, "Command line: %s\n", SanitizeCommandLine(Narrow(GetCommandLineW()), context).c_str());

            // Identity of the shim and loader on disk: a stale copy is a common cause.
            const wchar_t* const binaries[] = { L"winmm.dll", L"bzloader.dll", L"battlezone98redux.exe" };
            for (const wchar_t* binary : binaries)
            {
                uint64_t size = 0;
                FILETIME written = {};
                if (QueryFile(root + binary, size, written))
                    AppendF(out, "%s: %llu bytes, modified %s\n", Narrow(binary).c_str(),
                            static_cast<unsigned long long>(size), FormatFileTime(written).c_str());
                else
                    AppendF(out, "%s: not found\n", Narrow(binary).c_str());
            }
        }

        char LowerAscii(char c)
        {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }

        bool IsAlphaAscii(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }
        bool IsDigitAscii(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
        bool IsHexAscii(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }
        bool IsAlnumAscii(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }
        bool IsSpaceAscii(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }
        bool IsWordChar(char c) { return IsAlnumAscii(c) || c == '_'; }

        bool EqualsNoCase(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (LowerAscii(a[i]) != LowerAscii(b[i]))
                    return false;
            }
            return true;
        }

        bool StartsWithNoCase(std::string_view text, size_t pos, std::string_view prefix)
        {
            if (pos + prefix.size() > text.size())
                return false;
            return EqualsNoCase(text.substr(pos, prefix.size()), prefix);
        }

        bool IsGenericWord(std::string_view name)
        {
            static constexpr const char* kGeneric[] = {
                "user", "player", "admin", "administrator", "default", "none",
                "null", "auto", "localhost", "guest", "public", "system", "local",
            };
            for (const char* word : kGeneric)
            {
                if (EqualsNoCase(name, word))
                    return true;
            }
            return false;
        }

        std::string ReadEnvUtf8(const wchar_t* name)
        {
            wchar_t stackBuf[256] = {};
            const DWORD len = GetEnvironmentVariableW(name, stackBuf, static_cast<DWORD>(std::size(stackBuf)));
            if (len > 0 && len < std::size(stackBuf))
                return Narrow(std::wstring(stackBuf, len));
            if (len >= std::size(stackBuf))
            {
                std::wstring dyn(len, L'\0');
                const DWORD actual = GetEnvironmentVariableW(name, dyn.data(), len);
                if (actual > 0 && actual < len)
                {
                    dyn.resize(actual);
                    return Narrow(dyn);
                }
            }
            return {};
        }

        void AddExtraName(std::vector<std::string>& out, std::string_view raw)
        {
            while (!raw.empty() && (IsSpaceAscii(raw.front()) || raw.front() == '"' || raw.front() == '\''))
                raw.remove_prefix(1);
            while (!raw.empty() && (IsSpaceAscii(raw.back()) || raw.back() == '"' || raw.back() == '\''))
                raw.remove_suffix(1);
            if (raw.size() < 3 || IsGenericWord(raw))
                return;
            for (const std::string& existing : out)
            {
                if (EqualsNoCase(existing, raw))
                    return;
            }
            out.emplace_back(raw);
        }

        void CollectIniIdentityValues(const std::wstring& path, std::vector<std::string>& out)
        {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return;
            char buf[65536];
            DWORD read = 0;
            const BOOL ok = ReadFile(file, buf, sizeof(buf), &read, nullptr);
            CloseHandle(file);
            if (!ok || read == 0)
                return;

            static constexpr const char* kKeys[] = {
                "name", "player", "playername", "player_name", "nickname", "nick",
                "username", "user_name", "displayname", "display_name", "personaname",
                "steamtunnelhost", "tunneludpbridge",
            };
            std::string_view text(buf, read);
            size_t pos = 0;
            while (pos < text.size())
            {
                const size_t eol = text.find('\n', pos);
                std::string_view line = text.substr(pos, eol == std::string_view::npos ? text.size() - pos : eol - pos);
                pos = (eol == std::string_view::npos) ? text.size() : eol + 1;
                while (!line.empty() && (line.back() == '\r' || IsSpaceAscii(line.back())))
                    line.remove_suffix(1);
                while (!line.empty() && IsSpaceAscii(line.front()))
                    line.remove_prefix(1);
                if (line.empty() || line.front() == ';' || line.front() == '#' || line.front() == '[')
                    continue;
                const size_t eq = line.find('=');
                if (eq == std::string_view::npos)
                    continue;
                std::string_view key = line.substr(0, eq);
                while (!key.empty() && IsSpaceAscii(key.back()))
                    key.remove_suffix(1);
                std::string_view val = line.substr(eq + 1);
                for (const char* k : kKeys)
                {
                    if (EqualsNoCase(key, k))
                    {
                        AddExtraName(out, val);
                        break;
                    }
                }
            }
        }

        std::string SanitizeUserPaths(const std::string& input)
        {
            std::string out;
            out.reserve(input.size());
            size_t i = 0;
            while (i < input.size())
            {
                // Windows: X:\Users\<user>, X:/Users/<user>, X:\\Users\\<user>, or Documents and Settings
                if (i + 9 < input.size() && IsAlphaAscii(input[i]) && input[i + 1] == ':')
                {
                    const char sep1 = input[i + 2];
                    if (sep1 == '\\' || sep1 == '/')
                    {
                        const bool doubled = (sep1 == '\\' && i + 3 < input.size() && input[i + 3] == '\\');
                        const size_t dirStart = i + 2 + (doubled ? 2 : 1);
                        const char* folders[] = { "Users", "Documents and Settings" };
                        bool matched = false;
                        for (const char* folder : folders)
                        {
                            const std::string_view fv(folder);
                            if (StartsWithNoCase(input, dirStart, fv))
                            {
                                const size_t afterFolder = dirStart + fv.size();
                                if (afterFolder < input.size() && (input[afterFolder] == '\\' || input[afterFolder] == '/'))
                                {
                                    const bool doubled2 = (input[afterFolder] == '\\' && afterFolder + 1 < input.size() &&
                                                           input[afterFolder + 1] == '\\');
                                    const size_t userStart = afterFolder + (doubled2 ? 2 : 1);
                                    size_t userEnd = userStart;
                                    while (userEnd < input.size() && input[userEnd] != '\\' && input[userEnd] != '/' &&
                                           input[userEnd] != '"' && input[userEnd] != '\'' && !IsSpaceAscii(input[userEnd]))
                                    {
                                        ++userEnd;
                                    }
                                    if (userEnd > userStart)
                                    {
                                        out.append(input, i, userStart - i);
                                        out.append("[USER]");
                                        i = userEnd;
                                        matched = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (matched)
                            continue;
                    }
                }

                // Unix / Wine / Proton: /home/<user> or /Users/<user>
                if (input[i] == '/' && (i == 0 || !IsAlnumAscii(input[i - 1])))
                {
                    const char* prefixes[] = { "/home/", "/Users/" };
                    bool matched = false;
                    for (const char* prefix : prefixes)
                    {
                        const std::string_view pv(prefix);
                        if (StartsWithNoCase(input, i, pv))
                        {
                            const size_t userStart = i + pv.size();
                            size_t userEnd = userStart;
                            while (userEnd < input.size() && input[userEnd] != '/' && input[userEnd] != '\\' &&
                                   input[userEnd] != '"' && input[userEnd] != '\'' && !IsSpaceAscii(input[userEnd]))
                            {
                                ++userEnd;
                            }
                            if (userEnd > userStart)
                            {
                                out.append(input, i, pv.size());
                                out.append("[USER]");
                                i = userEnd;
                                matched = true;
                                break;
                            }
                        }
                    }
                    if (matched)
                        continue;
                }

                out.push_back(input[i]);
                ++i;
            }
            return out;
        }

        enum class KeyRedactKind
        {
            None,
            Token,
            Id,
            Name,
            Generic,
        };

        KeyRedactKind ClassifyKey(std::string_view key, bool redactIniIdentityKeys)
        {
            static constexpr const char* kTokenKeys[] = {
                "token", "access_token", "refresh_token", "auth_token", "session_token", "id_token",
                "secret", "client_secret", "api_key", "apikey", "auth_key", "community_key",
                "session_key", "private_key", "secret_key", "encryption_key", "license_key",
                "password", "passwd", "pass", "pwd", "passphrase",
                "auth_ticket", "steam_ticket", "ticket", "session_id", "sessionid", "cookie", "set-cookie",
            };
            for (const char* k : kTokenKeys)
            {
                if (EqualsNoCase(key, k))
                    return KeyRedactKind::Token;
            }

            static constexpr const char* kIdKeys[] = {
                "steamid", "steam_id", "gogid", "gog_id", "galaxyid", "galaxy_id",
                "accountid", "account_id", "userid", "user_id", "discordid", "discord_id",
            };
            for (const char* k : kIdKeys)
            {
                if (EqualsNoCase(key, k))
                    return KeyRedactKind::Id;
            }

            static constexpr const char* kNameKeys[] = {
                "nickname", "nick", "playername", "player_name", "username", "user_name",
                "displayname", "display_name", "personaname", "persona_name", "accountname",
                "account_name", "gamertag", "callsign", "lobbyname", "lobby_name",
                "steam_name", "gog_name", "multiplayer_name",
            };
            for (const char* k : kNameKeys)
            {
                if (EqualsNoCase(key, k))
                    return KeyRedactKind::Name;
            }

            static constexpr const char* kNetKeys[] = {
                "tunneludpbridge", "steamtunnelhost", "relay_host", "server_ip", "host_ip",
                "peer_ip", "remote_ip", "local_ip", "external_ip", "public_ip",
            };
            for (const char* k : kNetKeys)
            {
                if (EqualsNoCase(key, k))
                    return KeyRedactKind::Generic;
            }

            if (redactIniIdentityKeys)
            {
                static constexpr const char* kIniKeys[] = { "name", "player", "host", "server", "address", "ip" };
                for (const char* k : kIniKeys)
                {
                    if (EqualsNoCase(key, k))
                        return KeyRedactKind::Generic;
                }
            }
            return KeyRedactKind::None;
        }

        const char* RedactPlaceholder(KeyRedactKind kind)
        {
            switch (kind)
            {
            case KeyRedactKind::Token: return "[REDACTED_TOKEN]";
            case KeyRedactKind::Id: return "[REDACTED_ID]";
            case KeyRedactKind::Name: return "[REDACTED_NAME]";
            case KeyRedactKind::Generic: return "[REDACTED]";
            case KeyRedactKind::None: default: return "";
            }
        }

        std::string SanitizeKeyValuesAndAuth(const std::string& input, bool redactIniIdentityKeys)
        {
            std::string out;
            out.reserve(input.size());
            size_t i = 0;
            while (i < input.size())
            {
                // Authorization: Bearer <tok> / Bearer <tok>
                if ((i == 0 || !IsWordChar(input[i - 1])) &&
                    (StartsWithNoCase(input, i, "Bearer ") || StartsWithNoCase(input, i, "Basic ")))
                {
                    const size_t schemeLen = StartsWithNoCase(input, i, "Bearer ") ? 7 : 6;
                    size_t valStart = i + schemeLen;
                    while (valStart < input.size() && input[valStart] == ' ')
                        ++valStart;
                    size_t valEnd = valStart;
                    while (valEnd < input.size() && !IsSpaceAscii(input[valEnd]) &&
                           input[valEnd] != '"' && input[valEnd] != '\'' && input[valEnd] != ',')
                    {
                        ++valEnd;
                    }
                    if (valEnd > valStart)
                    {
                        out.append(input, i, valStart - i);
                        out.append("[REDACTED_TOKEN]");
                        i = valEnd;
                        continue;
                    }
                }

                // Key-value pairs: key=val, key = val, "key": "val"
                if (IsAlphaAscii(input[i]) || input[i] == '_')
                {
                    const bool quotedKey = (i > 0 && (input[i - 1] == '"' || input[i - 1] == '\''));
                    const bool validBoundary = (i == 0 || !IsWordChar(input[i - 1]));
                    if (validBoundary)
                    {
                        size_t keyEnd = i;
                        while (keyEnd < input.size() && (IsWordChar(input[keyEnd]) || input[keyEnd] == '-'))
                            ++keyEnd;
                        const std::string_view key(input.data() + i, keyEnd - i);
                        const KeyRedactKind kind = ClassifyKey(key, redactIniIdentityKeys);
                        if (kind != KeyRedactKind::None)
                        {
                            size_t sep = keyEnd;
                            if (quotedKey && sep < input.size() && (input[sep] == '"' || input[sep] == '\''))
                                ++sep;
                            while (sep < input.size() && (input[sep] == ' ' || input[sep] == '\t'))
                                ++sep;
                            if (sep < input.size() && (input[sep] == '=' || input[sep] == ':'))
                            {
                                ++sep;
                                while (sep < input.size() && (input[sep] == ' ' || input[sep] == '\t'))
                                    ++sep;
                                if (sep < input.size() && input[sep] != '\r' && input[sep] != '\n')
                                {
                                    if (input[sep] == '"' || input[sep] == '\'')
                                    {
                                        const char quote = input[sep];
                                        const size_t valStart = sep + 1;
                                        size_t valEnd = valStart;
                                        while (valEnd < input.size() && input[valEnd] != quote &&
                                               input[valEnd] != '\r' && input[valEnd] != '\n')
                                        {
                                            ++valEnd;
                                        }
                                        if (valEnd > valStart)
                                        {
                                            out.append(input, i, valStart - i);
                                            out.append(RedactPlaceholder(kind));
                                            i = valEnd;
                                            continue;
                                        }
                                    }
                                    else
                                    {
                                        const size_t valStart = sep;
                                        size_t valEnd = valStart;
                                        while (valEnd < input.size() && !IsSpaceAscii(input[valEnd]) &&
                                               input[valEnd] != '&' && input[valEnd] != ',' &&
                                               input[valEnd] != ';' && input[valEnd] != ')' &&
                                               input[valEnd] != ']' && input[valEnd] != '}')
                                        {
                                            ++valEnd;
                                        }
                                        if (valEnd > valStart &&
                                            !StartsWithNoCase(input, valStart, "[REDACTED"))
                                        {
                                            out.append(input, i, valStart - i);
                                            out.append(RedactPlaceholder(kind));
                                            i = valEnd;
                                            continue;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                out.push_back(input[i]);
                ++i;
            }
            return out;
        }

        bool IsEmailChar(char c)
        {
            return IsAlnumAscii(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-';
        }

        std::string SanitizeEmailsAndIds(const std::string& input)
        {
            std::string out;
            out.reserve(input.size());
            size_t i = 0;
            while (i < input.size())
            {
                // SteamID64: 7656119 + 10 digits (17 digits total)
                if ((i == 0 || !IsDigitAscii(input[i - 1])) &&
                    i + 17 <= input.size() && std::memcmp(input.data() + i, "7656119", 7) == 0)
                {
                    bool allDigits = true;
                    for (size_t k = 7; k < 17; ++k)
                    {
                        if (!IsDigitAscii(input[i + k]))
                        {
                            allDigits = false;
                            break;
                        }
                    }
                    if (allDigits && (i + 17 == input.size() || !IsDigitAscii(input[i + 17])))
                    {
                        out.append("[REDACTED_STEAM_ID]");
                        i += 17;
                        continue;
                    }
                }

                // Email: local@domain.tld
                if (IsEmailChar(input[i]) && (i == 0 || !IsEmailChar(input[i - 1])))
                {
                    size_t scan = i;
                    while (scan < input.size() && IsEmailChar(input[scan]))
                        ++scan;
                    if (scan > i && scan + 3 < input.size() && input[scan] == '@')
                    {
                        const size_t domStart = scan + 1;
                        size_t domEnd = domStart;
                        bool sawDot = false;
                        while (domEnd < input.size() &&
                               (IsAlnumAscii(input[domEnd]) || input[domEnd] == '.' || input[domEnd] == '-'))
                        {
                            if (input[domEnd] == '.')
                                sawDot = true;
                            ++domEnd;
                        }
                        if (sawDot && domEnd > domStart + 2 && input[domEnd - 1] != '.' && input[domStart] != '.')
                        {
                            out.append("[REDACTED_EMAIL]");
                            i = domEnd;
                            continue;
                        }
                    }
                }

                out.push_back(input[i]);
                ++i;
            }
            return out;
        }

        bool IsVersionContext(std::string_view input, size_t ipStart, size_t ipEnd, unsigned a, unsigned b, unsigned c)
        {
            if (ipEnd + 1 < input.size() && input[ipEnd] == ':' && IsDigitAscii(input[ipEnd + 1]))
                return false;

            // Check preceding keyword (e.g. "version=1.0.0.83", "OpenShim 1.0.0.83", "v1.0.0.83")
            size_t p = ipStart;
            while (p > 0 && (input[p - 1] == ' ' || input[p - 1] == '=' || input[p - 1] == ':' || input[p - 1] == '-'))
                --p;
            if (p > 0)
            {
                if ((input[p - 1] == 'v' || input[p - 1] == 'V') && (p == 1 || !IsAlphaAscii(input[p - 2])))
                    return true;
                size_t wordStart = p;
                while (wordStart > 0 && IsAlphaAscii(input[wordStart - 1]))
                    --wordStart;
                const std::string_view prevWord(input.data() + wordStart, p - wordStart);
                static constexpr const char* kVerWords[] = {
                    "ver", "version", "build", "openshim", "exu", "ogre", "windows", "win", "dx", "release", "sdk",
                };
                for (const char* w : kVerWords)
                {
                    if (EqualsNoCase(prevWord, w))
                        return true;
                }
                static constexpr const char* kIpWords[] = {
                    "ip", "addr", "address", "remote", "local", "endpoint", "host", "server", "peer", "client", "to", "from",
                };
                for (const char* w : kIpWords)
                {
                    if (EqualsNoCase(prevWord, w))
                        return false;
                }
            }

            // OpenShim version strings like 1.0.0.83 when not in an explicit IP context.
            if (a == 1 && b == 0 && c == 0)
                return true;

            return false;
        }

        std::string SanitizeNetworkAddresses(const std::string& input)
        {
            std::string out;
            out.reserve(input.size());
            size_t i = 0;
            while (i < input.size())
            {
                // Bracketed IPv6: [fe80::1] or [2001:db8::1]
                if (input[i] == '[')
                {
                    size_t end = i + 1;
                    int colons = 0;
                    bool valid = true;
                    while (end < input.size() && input[end] != ']')
                    {
                        const char ch = input[end];
                        if (ch == ':')
                            ++colons;
                        else if (!IsHexAscii(ch) && ch != '.' && ch != '%')
                        {
                            valid = false;
                            break;
                        }
                        ++end;
                    }
                    if (valid && end < input.size() && input[end] == ']' && colons >= 2)
                    {
                        out.append("[REDACTED_IPV6]");
                        i = end + 1;
                        continue;
                    }
                }

                // MAC address: XX:XX:XX:XX:XX:XX or XX-XX-XX-XX-XX-XX
                if (i + 17 <= input.size() && (i == 0 || !IsHexAscii(input[i - 1])) &&
                    IsHexAscii(input[i]) && IsHexAscii(input[i + 1]) &&
                    (input[i + 2] == ':' || input[i + 2] == '-'))
                {
                    const char sep = input[i + 2];
                    bool isMac = true;
                    for (int g = 0; g < 6; ++g)
                    {
                        const size_t base = i + static_cast<size_t>(g) * 3;
                        if (!IsHexAscii(input[base]) || !IsHexAscii(input[base + 1]))
                        {
                            isMac = false;
                            break;
                        }
                        if (g < 5 && input[base + 2] != sep)
                        {
                            isMac = false;
                            break;
                        }
                    }
                    if (isMac && (i + 17 == input.size() || (!IsHexAscii(input[i + 17]) && input[i + 17] != sep)))
                    {
                        out.append("[REDACTED_MAC]");
                        i += 17;
                        continue;
                    }
                }

                // Unbracketed IPv6. The candidate is a maximal run of hex digits
                // and colons, so it is judged once and never re-entered part way
                // through (a C++ ::-qualified name next to a hex letter, e.g.
                // GameObject::Arena or Node::Add, must stay readable: #1441).
                if ((IsHexAscii(input[i]) || input[i] == ':') &&
                    (i == 0 || (!IsHexAscii(input[i - 1]) && input[i - 1] != ':')))
                {
                    size_t runEnd = i;
                    while (runEnd < input.size() && (IsHexAscii(input[runEnd]) || input[runEnd] == ':'))
                        ++runEnd;

                    // A run glued to a word ("addr:2001:db8::1", "peer:fe80::1")
                    // is a label plus one colon plus the address: the address
                    // starts after that single colon. A "::" straight after the
                    // word is a scope operator, not an address.
                    size_t start = i;
                    bool candidate = true;
                    if (i > 0 && IsWordChar(input[i - 1]))
                    {
                        while (start < runEnd && input[start] != ':')
                            ++start;
                        if (start < runEnd && (start + 1 >= runEnd || input[start + 1] != ':'))
                            ++start;
                        else
                            candidate = false;
                    }

                    if (candidate && start < runEnd)
                    {
                        int colons = 0;
                        int groups = 0;
                        size_t groupLen = 0;
                        size_t lastGroupStart = start;
                        bool hasDoubleColon = false;
                        bool hasDigit = false;
                        bool groupsFit = true;
                        bool lastGroupDecimal = true;
                        for (size_t k = start; k < runEnd; ++k)
                        {
                            if (input[k] == ':')
                            {
                                ++colons;
                                if (k + 1 < runEnd && input[k + 1] == ':')
                                    hasDoubleColon = true;
                                groupLen = 0;
                                lastGroupStart = k + 1;
                                lastGroupDecimal = true;
                                continue;
                            }
                            if (groupLen == 0)
                                ++groups;
                            if (++groupLen > 4)
                                groupsFit = false;
                            if (IsDigitAscii(input[k]))
                                hasDigit = true;
                            else
                                lastGroupDecimal = false;
                        }

                        // Compressed form: needs "::" and a digit. Every real
                        // address has one (fe80::, 2001:, ::1), while a name made
                        // only of the letters a-f (Face::Add) does not.
                        const bool compressed = hasDoubleColon && hasDigit && colons >= 2;
                        // Full form: eight groups of one to four hex digits.
                        const bool fullForm = !hasDoubleColon && colons == 7 && groups == 8 && groupsFit;

                        if (compressed || fullForm)
                        {
                            size_t end = runEnd;
                            // IPv4-mapped tail (::ffff:192.168.1.5): take the dotted
                            // quad with the address instead of leaving ".168.1.5".
                            if (compressed && lastGroupDecimal && lastGroupStart < runEnd &&
                                runEnd - lastGroupStart <= 3)
                            {
                                size_t cur = runEnd;
                                int octets = 0;
                                while (octets < 3 && cur + 1 < input.size() && input[cur] == '.' &&
                                       IsDigitAscii(input[cur + 1]))
                                {
                                    size_t digitEnd = cur + 1;
                                    while (digitEnd < input.size() && IsDigitAscii(input[digitEnd]))
                                        ++digitEnd;
                                    if (digitEnd - (cur + 1) > 3)
                                        break;
                                    cur = digitEnd;
                                    ++octets;
                                }
                                if (octets == 3)
                                    end = cur;
                            }

                            if (end >= input.size() || !IsWordChar(input[end]))
                            {
                                out.append(input, i, start - i);
                                out.append("[REDACTED_IPV6]");
                                i = end;
                                continue;
                            }
                        }
                    }
                }

                // IPv4: a.b.c.d
                if (IsDigitAscii(input[i]) && (i == 0 || (!IsDigitAscii(input[i - 1]) && input[i - 1] != '.')))
                {
                    size_t cur = i;
                    unsigned octets[4] = {};
                    bool ok = true;
                    for (int part = 0; part < 4; ++part)
                    {
                        if (cur >= input.size() || !IsDigitAscii(input[cur]))
                        {
                            ok = false;
                            break;
                        }
                        unsigned val = 0;
                        int digits = 0;
                        while (cur < input.size() && IsDigitAscii(input[cur]) && digits < 4)
                        {
                            val = val * 10u + static_cast<unsigned>(input[cur] - '0');
                            ++cur;
                            ++digits;
                        }
                        if (digits > 3 || val > 255u)
                        {
                            ok = false;
                            break;
                        }
                        octets[part] = val;
                        if (part < 3)
                        {
                            if (cur >= input.size() || input[cur] != '.')
                            {
                                ok = false;
                                break;
                            }
                            ++cur;
                        }
                    }
                    if (ok && (cur == input.size() || (!IsDigitAscii(input[cur]) && input[cur] != '.')))
                    {
                        if (!IsVersionContext(input, i, cur, octets[0], octets[1], octets[2]))
                        {
                            out.append("[REDACTED_IP]");
                            i = cur;
                            continue;
                        }
                    }
                }

                out.push_back(input[i]);
                ++i;
            }
            return out;
        }

        std::string ReplaceWordNoCase(const std::string& input, std::string_view needle, std::string_view replacement)
        {
            if (needle.size() < 3 || IsGenericWord(needle))
                return input;
            std::string out;
            out.reserve(input.size());
            size_t i = 0;
            while (i < input.size())
            {
                if (i + needle.size() <= input.size() &&
                    (i == 0 || !IsWordChar(input[i - 1])) &&
                    (i + needle.size() == input.size() || !IsWordChar(input[i + needle.size()])) &&
                    EqualsNoCase(std::string_view(input.data() + i, needle.size()), needle))
                {
                    out.append(replacement);
                    i += needle.size();
                    continue;
                }
                out.push_back(input[i]);
                ++i;
            }
            return out;
        }

        // The path and key=value passes stop at a space, so a name with one must
        // go whole before they run or its second word stays in the log. Plain
        // names wait for the last pass, where they cannot eat a key name.
        std::string ReplaceSpacedNames(const std::string& input, const SanitizeContext& context)
        {
            const auto replace = [](const std::string& text, const std::string& name, const char* mark)
            {
                return name.find(' ') == std::string::npos ? text : ReplaceWordNoCase(text, name, mark);
            };
            std::string s = replace(input, context.username, "[REDACTED_USER]");
            s = replace(s, context.computerName, "[REDACTED_HOST]");
            for (const std::string& extra : context.extraNames)
                s = replace(s, extra, "[REDACTED_NAME]");
            return s;
        }
    }

    SanitizeContext BuildDefaultSanitizeContext(const std::wstring& gameRoot)
    {
        SanitizeContext ctx;
        ctx.username = ReadEnvUtf8(L"USERNAME");
        if (ctx.username.empty())
            ctx.username = ReadEnvUtf8(L"USER");

        wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD compLen = static_cast<DWORD>(std::size(comp));
        if (GetComputerNameW(comp, &compLen) && compLen > 0)
            ctx.computerName = Narrow(std::wstring(comp, compLen));
        else
            ctx.computerName = ReadEnvUtf8(L"COMPUTERNAME");

        const std::string profile = ReadEnvUtf8(L"USERPROFILE");
        if (!profile.empty())
        {
            const size_t slash = profile.find_last_of("\\/");
            if (slash != std::string::npos && slash + 1 < profile.size())
                AddExtraName(ctx.extraNames, std::string_view(profile).substr(slash + 1));
        }

        if (!gameRoot.empty())
        {
            CollectIniIdentityValues(gameRoot + L"multi.ini", ctx.extraNames);
            CollectIniIdentityValues(gameRoot + L"net.ini", ctx.extraNames);
            CollectIniIdentityValues(gameRoot + L"openshim\\openshim.ini", ctx.extraNames);
        }
        return ctx;
    }

    std::string SanitizeLogText(const std::string& text, const SanitizeContext& context, bool redactIniIdentityKeys)
    {
        std::string s = SanitizeUserPaths(ReplaceSpacedNames(text, context));
        s = SanitizeKeyValuesAndAuth(s, redactIniIdentityKeys);
        s = SanitizeEmailsAndIds(s);
        s = SanitizeNetworkAddresses(s);
        s = ReplaceWordNoCase(s, context.username, "[REDACTED_USER]");
        s = ReplaceWordNoCase(s, context.computerName, "[REDACTED_HOST]");
        for (const std::string& extra : context.extraNames)
            s = ReplaceWordNoCase(s, extra, "[REDACTED_NAME]");
        return s;
    }

    std::string SanitizeCommandLine(const std::string& rawCommandLine, const SanitizeContext& context)
    {
        const std::string commandLine = ReplaceSpacedNames(rawCommandLine, context);
        static constexpr const char* kSensitiveFlags[] = {
            "connect", "ip", "server", "host", "password", "pass", "pwd",
            "token", "auth", "key", "secret", "name", "player", "nickname",
            "nick", "user", "username",
        };
        std::string out;
        out.reserve(commandLine.size());
        size_t i = 0;
        while (i < commandLine.size())
        {
            if ((commandLine[i] == '-' || commandLine[i] == '+' || commandLine[i] == '/') &&
                (i == 0 || IsSpaceAscii(commandLine[i - 1])))
            {
                size_t flagStart = i + 1;
                if (commandLine[i] == '-' && flagStart < commandLine.size() && commandLine[flagStart] == '-')
                    ++flagStart;
                size_t flagEnd = flagStart;
                while (flagEnd < commandLine.size() && (IsAlnumAscii(commandLine[flagEnd]) || commandLine[flagEnd] == '_' || commandLine[flagEnd] == '-'))
                    ++flagEnd;
                const std::string_view flag(commandLine.data() + flagStart, flagEnd - flagStart);
                bool sensitive = false;
                for (const char* f : kSensitiveFlags)
                {
                    if (EqualsNoCase(flag, f))
                    {
                        sensitive = true;
                        break;
                    }
                }
                if (sensitive && flagEnd < commandLine.size())
                {
                    if (commandLine[flagEnd] == '=' || commandLine[flagEnd] == ':')
                    {
                        size_t valStart = flagEnd + 1;
                        size_t valEnd = valStart;
                        if (valStart < commandLine.size() && (commandLine[valStart] == '"' || commandLine[valStart] == '\''))
                        {
                            const char q = commandLine[valStart];
                            ++valStart;
                            valEnd = valStart;
                            while (valEnd < commandLine.size() && commandLine[valEnd] != q)
                                ++valEnd;
                        }
                        else
                        {
                            while (valEnd < commandLine.size() && !IsSpaceAscii(commandLine[valEnd]))
                                ++valEnd;
                        }
                        out.append(commandLine, i, valStart - i);
                        out.append("[REDACTED]");
                        i = valEnd;
                        continue;
                    }
                    if (IsSpaceAscii(commandLine[flagEnd]))
                    {
                        size_t valStart = flagEnd;
                        while (valStart < commandLine.size() && IsSpaceAscii(commandLine[valStart]))
                            ++valStart;
                        if (valStart < commandLine.size() &&
                            commandLine[valStart] != '-' && commandLine[valStart] != '+' && commandLine[valStart] != '/')
                        {
                            size_t valEnd = valStart;
                            if (commandLine[valStart] == '"' || commandLine[valStart] == '\'')
                            {
                                const char q = commandLine[valStart];
                                ++valStart;
                                valEnd = valStart;
                                while (valEnd < commandLine.size() && commandLine[valEnd] != q)
                                    ++valEnd;
                            }
                            else
                            {
                                while (valEnd < commandLine.size() && !IsSpaceAscii(commandLine[valEnd]))
                                    ++valEnd;
                            }
                            out.append(commandLine, i, valStart - i);
                            out.append("[REDACTED]");
                            i = valEnd;
                            continue;
                        }
                    }
                }
            }
            out.push_back(commandLine[i]);
            ++i;
        }
        return SanitizeLogText(out, context);
    }

    uint32_t Crc32Update(uint32_t crc, const void* data, size_t length)
    {
        static uint32_t table[256] = {};
        static const bool built = [] {
            for (uint32_t i = 0; i < 256; ++i)
            {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[i] = c;
            }
            return true;
        }();
        (void)built;
        const auto* bytes = static_cast<const unsigned char*>(data);
        crc = ~crc;
        for (size_t i = 0; i < length; ++i)
            crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
        return ~crc;
    }

    StoreZipWriter::~StoreZipWriter()
    {
        if (m_file != INVALID_HANDLE_VALUE)
            CloseHandle(m_file);
    }

    bool StoreZipWriter::Open(const std::wstring& path)
    {
        m_file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
        if (m_file == INVALID_HANDLE_VALUE)
            return false;
        SYSTEMTIME now = {};
        GetLocalTime(&now);
        m_dosTime = static_cast<uint16_t>((now.wHour << 11) | (now.wMinute << 5) | (now.wSecond / 2));
        m_dosDate = static_cast<uint16_t>(((std::max<int>(now.wYear, 1980) - 1980) << 9) | (now.wMonth << 5) |
                                          now.wDay);
        return true;
    }

    bool StoreZipWriter::Write(const void* data, size_t length)
    {
        if (m_failed)
            return false;
        DWORD written = 0;
        if (!WriteFile(m_file, data, static_cast<DWORD>(length), &written, nullptr) || written != length)
        {
            m_failed = true;
            return false;
        }
        m_offset += length;
        return true;
    }

    namespace
    {
        void Put16(unsigned char* p, uint16_t v) { p[0] = static_cast<unsigned char>(v); p[1] = static_cast<unsigned char>(v >> 8); }
        void Put32(unsigned char* p, uint32_t v)
        {
            for (int i = 0; i < 4; ++i)
                p[i] = static_cast<unsigned char>(v >> (8 * i));
        }
    }

    bool StoreZipWriter::BeginEntry(const std::string& name, Entry& entry)
    {
        if (m_file == INVALID_HANDLE_VALUE || m_failed || name.empty() || name.size() > 0xFFFF ||
            m_offset > 0xFFFFFFFFull)
            return false;
        entry.name = name;
        entry.offset = static_cast<uint32_t>(m_offset);
        unsigned char header[30] = {};
        Put32(header, 0x04034B50u);
        Put16(header + 4, 10);  // version needed: stored
        Put16(header + 6, 0x0800);  // UTF-8 names
        Put16(header + 10, m_dosTime);
        Put16(header + 12, m_dosDate);
        Put16(header + 26, static_cast<uint16_t>(name.size()));
        return Write(header, sizeof(header)) && Write(name.data(), name.size());
    }

    bool StoreZipWriter::FinishEntry(Entry& entry)
    {
        if (m_failed || m_offset > 0xFFFFFFFFull)
        {
            m_failed = true;
            return false;
        }
        // Patch crc and sizes into the local header, then return to the end.
        unsigned char fields[12];
        Put32(fields, entry.crc);
        Put32(fields + 4, entry.size);
        Put32(fields + 8, entry.size);
        LARGE_INTEGER at = {};
        at.QuadPart = static_cast<LONGLONG>(entry.offset) + 14;
        DWORD written = 0;
        LARGE_INTEGER end = {};
        end.QuadPart = static_cast<LONGLONG>(m_offset);
        if (!SetFilePointerEx(m_file, at, nullptr, FILE_BEGIN) ||
            !WriteFile(m_file, fields, sizeof(fields), &written, nullptr) || written != sizeof(fields) ||
            !SetFilePointerEx(m_file, end, nullptr, FILE_BEGIN))
        {
            m_failed = true;
            return false;
        }
        m_entries.push_back(entry);
        return true;
    }

    bool StoreZipWriter::AddBytes(const std::string& name, const void* data, size_t length)
    {
        Entry entry;
        if (!BeginEntry(name, entry) || !Write(data, length))
            return false;
        entry.crc = Crc32Update(0, data, length);
        entry.size = static_cast<uint32_t>(length);
        return FinishEntry(entry);
    }

    bool StoreZipWriter::AddFile(const std::string& name, const std::wstring& source, uint64_t maxBytes,
                                 uint64_t& copiedBytes, uint64_t& sourceBytes)
    {
        copiedBytes = 0;
        sourceBytes = 0;
        // Share everything: the shim log and the engine logs are still open for writing.
        HANDLE input = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (input == INVALID_HANDLE_VALUE)
            return false;
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(input, &size))
        {
            CloseHandle(input);
            return false;
        }
        sourceBytes = static_cast<uint64_t>(size.QuadPart);
        const uint64_t want = std::min(sourceBytes, maxBytes);
        if (want < sourceBytes)
        {
            LARGE_INTEGER start = {};
            start.QuadPart = static_cast<LONGLONG>(sourceBytes - want);
            if (!SetFilePointerEx(input, start, nullptr, FILE_BEGIN))
            {
                CloseHandle(input);
                return false;
            }
        }

        Entry entry;
        bool ok = BeginEntry(name, entry);
        std::vector<unsigned char> buffer(1 << 20);
        uint32_t crc = 0;
        while (ok && copiedBytes < want)
        {
            const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(buffer.size(), want - copiedBytes));
            DWORD read = 0;
            if (!ReadFile(input, buffer.data(), chunk, &read, nullptr) || read == 0)
                break;  // the file shrank while we read it; keep what we have
            crc = Crc32Update(crc, buffer.data(), read);
            ok = Write(buffer.data(), read);
            copiedBytes += read;
        }
        CloseHandle(input);
        if (!ok)
            return false;
        entry.crc = crc;
        entry.size = static_cast<uint32_t>(copiedBytes);
        return FinishEntry(entry);
    }

    bool StoreZipWriter::AddSanitizedFile(const std::string& name, const std::wstring& source, uint64_t maxBytes,
                                          const SanitizeContext& context, uint64_t& copiedBytes,
                                          uint64_t& sourceBytes, bool redactIniIdentityKeys)
    {
        copiedBytes = 0;
        sourceBytes = 0;
        HANDLE input = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (input == INVALID_HANDLE_VALUE)
            return false;
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(input, &size))
        {
            CloseHandle(input);
            return false;
        }
        sourceBytes = static_cast<uint64_t>(size.QuadPart);
        const uint64_t want = std::min(sourceBytes, maxBytes);
        if (want < sourceBytes)
        {
            LARGE_INTEGER start = {};
            start.QuadPart = static_cast<LONGLONG>(sourceBytes - want);
            if (!SetFilePointerEx(input, start, nullptr, FILE_BEGIN))
            {
                CloseHandle(input);
                return false;
            }
        }

        Entry entry;
        bool ok = BeginEntry(name, entry);
        std::vector<char> buffer(64 * 1024);
        std::string pending;
        uint32_t crc = 0;
        uint64_t writtenBytes = 0;

        auto flushLine = [&](const std::string& line) {
            const std::string clean = SanitizeLogText(line, context, redactIniIdentityKeys);
            if (!clean.empty())
            {
                crc = Crc32Update(crc, clean.data(), clean.size());
                ok = Write(clean.data(), clean.size());
                writtenBytes += clean.size();
            }
        };

        while (ok && copiedBytes < want)
        {
            const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(buffer.size(), want - copiedBytes));
            DWORD read = 0;
            if (!ReadFile(input, buffer.data(), chunk, &read, nullptr) || read == 0)
                break;
            copiedBytes += read;
            pending.append(buffer.data(), read);

            size_t lineStart = 0;
            while (ok)
            {
                const size_t nl = pending.find('\n', lineStart);
                if (nl == std::string::npos)
                    break;
                flushLine(pending.substr(lineStart, nl - lineStart + 1));
                lineStart = nl + 1;
            }
            if (lineStart > 0)
                pending.erase(0, lineStart);
        }
        CloseHandle(input);
        if (ok && !pending.empty())
            flushLine(pending);
        if (!ok || writtenBytes > 0xFFFFFFFFull)
            return false;
        entry.crc = crc;
        entry.size = static_cast<uint32_t>(writtenBytes);
        return FinishEntry(entry);
    }

    bool StoreZipWriter::Close()
    {
        if (m_file == INVALID_HANDLE_VALUE)
            return false;
        const uint64_t directoryStart = m_offset;
        for (const Entry& entry : m_entries)
        {
            unsigned char header[46] = {};
            Put32(header, 0x02014B50u);
            Put16(header + 4, 20);
            Put16(header + 6, 10);
            Put16(header + 8, 0x0800);
            Put16(header + 12, m_dosTime);
            Put16(header + 14, m_dosDate);
            Put32(header + 16, entry.crc);
            Put32(header + 20, entry.size);
            Put32(header + 24, entry.size);
            Put16(header + 28, static_cast<uint16_t>(entry.name.size()));
            Put32(header + 42, entry.offset);
            if (!Write(header, sizeof(header)) || !Write(entry.name.data(), entry.name.size()))
                break;
        }
        const uint64_t directoryBytes = m_offset - directoryStart;
        bool ok = !m_failed && m_entries.size() <= 0xFFFF && m_offset <= 0xFFFFFFFFull;
        if (ok)
        {
            unsigned char end[22] = {};
            Put32(end, 0x06054B50u);
            Put16(end + 8, static_cast<uint16_t>(m_entries.size()));
            Put16(end + 10, static_cast<uint16_t>(m_entries.size()));
            Put32(end + 12, static_cast<uint32_t>(directoryBytes));
            Put32(end + 16, static_cast<uint32_t>(directoryStart));
            ok = Write(end, sizeof(end));
        }
        CloseHandle(m_file);
        m_file = INVALID_HANDLE_VALUE;
        return ok;
    }

    TroubleshootingBundleResult BuildTroubleshootingBundle()
    {
        TroubleshootingBundleResult result;
        const std::wstring root = GameRoot();
        if (root.empty())
        {
            result.error = "could not find the game folder";
            return result;
        }
        const std::wstring logs = root + L"logs\\";
        CreateDirectoryW(logs.c_str(), nullptr);

        SYSTEMTIME now = {};
        GetLocalTime(&now);
        wchar_t stamp[32];
        std::swprintf(stamp, 32, L"%04u%02u%02u_%02u%02u%02u", now.wYear, now.wMonth, now.wDay, now.wHour,
                      now.wMinute, now.wSecond);
        result.zipPath = logs + L"OpenShim_Troubleshooting_" + stamp + L".zip";
        const std::wstring partial = result.zipPath + L".partial";

        StoreZipWriter zip;
        if (!zip.Open(partial))
        {
            result.error = "could not create the zip in logs\\ (error " + std::to_string(GetLastError()) + ")";
            return result;
        }

        const SanitizeContext sanitizeCtx = BuildDefaultSanitizeContext(root);

        std::string manifest;
        AppendF(manifest, "OpenShim troubleshooting bundle, %04u-%02u-%02u %02u:%02u:%02u local\n\n", now.wYear,
                now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
        {
            char compatBuf[512] = {};
            const DWORD compatLen =
                GetEnvironmentVariableA("__COMPAT_LAYER", compatBuf, static_cast<DWORD>(sizeof(compatBuf)));
            if (compatLen > 0 && compatLen < sizeof(compatBuf))
            {
                const auto legacy =
                    StartupPreflight::FindLegacyCompatLayerTokens(std::string_view(compatBuf, compatLen));
                const std::string warningLine = StartupPreflight::FormatCompatLayerWarningLine(legacy);
                if (!warningLine.empty())
                {
                    manifest += "WARNING: ";
                    manifest += warningLine;
                    manifest += "\n\n";
                }
            }
        }
        AppendSystemInfo(manifest, root, sanitizeCtx);
        manifest += "\nFiles:\n";

        auto add = [&](const std::wstring& relative, uint64_t cap, bool sanitize, bool redactIniIdentityKeys) {
            const std::wstring source = root + relative;
            uint64_t size = 0;
            FILETIME written = {};
            if (!QueryFile(source, size, written))
                return;
            if (zip.BytesWritten() + std::min(size, cap) > kMaxBundleBytes)
            {
                AppendF(manifest, "  SKIPPED (bundle size cap) %s, %llu bytes\n", ZipName(relative).c_str(),
                        static_cast<unsigned long long>(size));
                return;
            }
            uint64_t copied = 0;
            uint64_t total = 0;
            const bool added = sanitize
                ? zip.AddSanitizedFile(ZipName(relative), source, cap, sanitizeCtx, copied, total, redactIniIdentityKeys)
                : zip.AddFile(ZipName(relative), source, cap, copied, total);
            if (added)
            {
                ++result.fileCount;
                AppendF(manifest, "  %s, %llu bytes, modified %s%s\n", ZipName(relative).c_str(),
                        static_cast<unsigned long long>(total), FormatFileTime(written).c_str(),
                        copied == total ? "" : copied < std::min(total, cap) ? " (SHORT: file shrank while read)"
                                                                             : " (TRUNCATED: last part only)");
            }
            else if (!zip.Failed())
            {
                AppendF(manifest, "  UNREADABLE %s (error %lu)\n", ZipName(relative).c_str(), GetLastError());
            }
        };

        for (const wchar_t* file : kRootFiles)
        {
            const bool isNetOrMulti = (_wcsicmp(file, L"net.ini") == 0 || _wcsicmp(file, L"multi.ini") == 0);
            add(file, kMaxLogBytes, true, isNetOrMulti);
        }

        // logs\: every text log, plus only the newest crash dump (dumps run
        // to hundreds of MB each and older ones rarely matter).
        std::wstring newestDump;
        FILETIME newestDumpTime = {};
        uint64_t olderDumps = 0;
        WIN32_FIND_DATAW found = {};
        HANDLE search = FindFirstFileW((logs + L"*").c_str(), &found);
        if (search != INVALID_HANDLE_VALUE)
        {
            do
            {
                if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                    continue;
                const std::wstring name = found.cFileName;
                if (EndsWithNoCase(name, L".dmp"))
                {
                    if (newestDump.empty() || CompareFileTime(&found.ftLastWriteTime, &newestDumpTime) > 0)
                    {
                        if (!newestDump.empty())
                            ++olderDumps;
                        newestDump = name;
                        newestDumpTime = found.ftLastWriteTime;
                    }
                    else
                    {
                        ++olderDumps;
                    }
                    continue;
                }
                for (const wchar_t* extension : kLogExtensions)
                {
                    if (EndsWithNoCase(name, extension))
                    {
                        add(L"logs\\" + name, kMaxLogBytes, true, false);
                        break;
                    }
                }
            } while (!zip.Failed() && FindNextFileW(search, &found));
            FindClose(search);
        }

        if (!newestDump.empty())
        {
            uint64_t size = 0;
            FILETIME written = {};
            if (QueryFile(logs + newestDump, size, written) && size > kMaxDumpBytes)
                AppendF(manifest, "  SKIPPED (over %llu MB) logs/%s, %llu bytes\n",
                        static_cast<unsigned long long>(kMaxDumpBytes >> 20), Narrow(newestDump).c_str(),
                        static_cast<unsigned long long>(size));
            else
                add(L"logs\\" + newestDump, kMaxDumpBytes, false, false);
        }
        if (olderDumps > 0)
            AppendF(manifest, "  (%llu older crash dump(s) left out)\n", static_cast<unsigned long long>(olderDumps));

        const std::string cleanManifest = SanitizeLogText(manifest, sanitizeCtx);
        const bool manifestOk = zip.AddBytes("summary.txt", cleanManifest.data(), cleanManifest.size());
        result.zipBytes = zip.BytesWritten();
        if (!zip.Close() || !manifestOk)
        {
            result.error = "writing the zip failed (disk full?)";
            DeleteFileW(partial.c_str());
            return result;
        }
        if (!MoveFileExW(partial.c_str(), result.zipPath.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            result.error = "could not finish the zip (error " + std::to_string(GetLastError()) + ")";
            DeleteFileW(partial.c_str());
            return result;
        }
        result.ok = true;
        return result;
    }

    bool RunningUnderWine()
    {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr;
    }

    std::string HostPathForDisplay(const std::wstring& path)
    {
        // Wine's kernel32 export; the result is allocated on the process heap.
        using WineGetUnixFileNameFn = char*(__cdecl*)(const wchar_t*);
        HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        const auto toUnix = kernel ? reinterpret_cast<WineGetUnixFileNameFn>(
                                         GetProcAddress(kernel, "wine_get_unix_file_name"))
                                   : nullptr;
        if (!toUnix)
            return {};
        char* unixPath = toUnix(path.c_str());
        if (!unixPath)
            return {};
        std::string out = unixPath;
        HeapFree(GetProcessHeap(), 0, unixPath);
        return out;
    }

    void RevealTroubleshootingBundle(const std::wstring& zipPath)
    {
        if (RunningUnderWine())
            return;
        // Explorer taking focus from a fullscreen game can minimize it or lose
        // the D3D device; the status line already names the file.
        HWND foreground = GetForegroundWindow();
        DWORD owner = 0;
        if (foreground)
            GetWindowThreadProcessId(foreground, &owner);
        if (owner == GetCurrentProcessId())
        {
            RECT window = {};
            MONITORINFO monitor = { sizeof(monitor) };
            if (GetWindowRect(foreground, &window) &&
                GetMonitorInfoW(MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST), &monitor) &&
                EqualRect(&window, &monitor.rcMonitor))
                return;
        }
        wchar_t windows[MAX_PATH] = {};
        const UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
            return;
        const std::wstring explorer = std::wstring(windows) + L"\\explorer.exe";
        std::wstring command = L"\"" + explorer + L"\" /select,\"" + zipPath + L"\"";
        STARTUPINFOW startup = { sizeof(startup) };
        PROCESS_INFORMATION process = {};
        if (CreateProcessW(explorer.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                           &startup, &process))
        {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
    }
}
