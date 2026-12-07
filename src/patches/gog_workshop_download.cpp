// gog_workshop_download.cpp
// BZR Open Shim - GOG Steam Workshop auto-download (opt-in, default off).
//
// When a GOG player joins a lobby whose host uses a Steam Workshop map (or
// anything else invokes cWorkshopGoG::ensureItem with download=true), the
// stock cWorkshopGoG stubs return true without fetching the mod. With
// [Mods] GogWorkshopAutoDownload = 1, this replaces cWorkshopGoG's vtable
// slots 1 (ensureItem) and 3 (isReady):
//   - If mods\<id> already exists and is non-empty, returns ready (true).
//   - Otherwise queues an asynchronous anonymous SteamCMD download on a single
//     background worker thread and returns not ready (false).
//   - On first use, if no steamcmd.exe is configured or present under
//     openshim\tools\steamcmd\steamcmd.exe, downloads steamcmd.zip from Valve
//     over HTTPS (dynamically loaded winhttp.dll) and extracts steamcmd.exe
//     using the built-in ZIP/Deflate extractor (CRC32-verified).
//   - Stages the downloaded mod into mods\<id> and sets workshop+0x7C = 2 so
//     the engine's own tick (FUN_0076EE40) rescans the map list and rechecks
//     lobby readiness without a restart.
//
// Steam builds instantiate cWorkshopSteam (0x0089D054) and never execute
// cWorkshopGoG's vtable, so Steam's native Workshop path is untouched.
//
// Config: [Mods] GogWorkshopAutoDownload = 0 (default off).
// Optional: [Mods] SteamCmdPath = <path to existing steamcmd.exe>.
// Kill switch: OPENSHIM_DISABLE_GOG_WORKSHOP_AUTODOWNLOAD=1.

#include "gog_workshop_download.h"

#include "bool_token.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "gog_workshop_download_policy.h"
#include "hook_engine.h"
#include "memory_access.h"
#include "openshim_layout.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <process.h>
#include <winhttp.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr const char* kComponent = "gog-workshop";
            constexpr size_t kSlotEnsureItem = 1;
            constexpr size_t kSlotIsReady = 3;
            constexpr uintptr_t kWorkshopPendingFlagOffset = 0x7C;
            constexpr int kPendingRecheckOnly = 1;
            constexpr int kPendingRescanAndRecheck = 2;

            using FnGoGEnsureItem = bool(__fastcall*)(void* self, void* edx, const void* idString, uint32_t download);
            using FnGoGIsReady = bool(__fastcall*)(void* self, void* edx, const void* idString);

            // Dynamically loaded winhttp.dll entry points (no static import).
            struct WinHttpApi
            {
                HMODULE module = nullptr;
                decltype(&WinHttpOpen) open = nullptr;
                decltype(&WinHttpConnect) connect = nullptr;
                decltype(&WinHttpOpenRequest) openRequest = nullptr;
                decltype(&WinHttpSendRequest) sendRequest = nullptr;
                decltype(&WinHttpReceiveResponse) receiveResponse = nullptr;
                decltype(&WinHttpQueryHeaders) queryHeaders = nullptr;
                decltype(&WinHttpQueryDataAvailable) queryDataAvailable = nullptr;
                decltype(&WinHttpReadData) readData = nullptr;
                decltype(&WinHttpCloseHandle) closeHandle = nullptr;
                decltype(&WinHttpSetTimeouts) setTimeouts = nullptr;

                bool Load()
                {
                    if (module)
                        return open != nullptr;
                    module = LoadLibraryW(L"winhttp.dll");
                    if (!module)
                        return false;
                    open = reinterpret_cast<decltype(&WinHttpOpen)>(GetProcAddress(module, "WinHttpOpen"));
                    connect = reinterpret_cast<decltype(&WinHttpConnect)>(GetProcAddress(module, "WinHttpConnect"));
                    openRequest = reinterpret_cast<decltype(&WinHttpOpenRequest)>(GetProcAddress(module, "WinHttpOpenRequest"));
                    sendRequest = reinterpret_cast<decltype(&WinHttpSendRequest)>(GetProcAddress(module, "WinHttpSendRequest"));
                    receiveResponse = reinterpret_cast<decltype(&WinHttpReceiveResponse)>(GetProcAddress(module, "WinHttpReceiveResponse"));
                    queryHeaders = reinterpret_cast<decltype(&WinHttpQueryHeaders)>(GetProcAddress(module, "WinHttpQueryHeaders"));
                    queryDataAvailable = reinterpret_cast<decltype(&WinHttpQueryDataAvailable)>(GetProcAddress(module, "WinHttpQueryDataAvailable"));
                    readData = reinterpret_cast<decltype(&WinHttpReadData)>(GetProcAddress(module, "WinHttpReadData"));
                    closeHandle = reinterpret_cast<decltype(&WinHttpCloseHandle)>(GetProcAddress(module, "WinHttpCloseHandle"));
                    setTimeouts = reinterpret_cast<decltype(&WinHttpSetTimeouts)>(GetProcAddress(module, "WinHttpSetTimeouts"));
                    return open && connect && openRequest && sendRequest && receiveResponse &&
                           queryHeaders && queryDataAvailable && readData && closeHandle;
                }
            };

            struct ScopedWinHttpHandle
            {
                const WinHttpApi* api = nullptr;
                HINTERNET handle = nullptr;
                ~ScopedWinHttpHandle()
                {
                    if (handle && api && api->closeHandle)
                        api->closeHandle(handle);
                }
            };

            bool g_InstallAttempted = false;
            bool g_Installed = false;
            FnGoGEnsureItem g_OrigEnsureItem = nullptr;
            FnGoGIsReady g_OrigIsReady = nullptr;

            std::mutex g_StateMutex;
            std::deque<std::string> g_Queue;
            std::string g_ActiveItem;
            std::unordered_map<std::string, uint64_t> g_LastFailureMs;
            void* g_WorkshopSingleton = nullptr;
            HANDLE g_WakeEvent = nullptr;
            HANDLE g_WorkerThread = nullptr;
            std::atomic<bool> g_StopRequested{ false };

            bool IsKillSwitchSet()
            {
                char value[16] = {};
                const DWORD n = GetEnvironmentVariableA(
                    "OPENSHIM_DISABLE_GOG_WORKSHOP_AUTODOWNLOAD", value,
                    static_cast<DWORD>(sizeof(value)));
                return n > 0 && n < sizeof(value) && BoolToken::IsTruthy(value, n);
            }

            bool IsFeatureEnabled()
            {
                if (g_IsSteamExe || IsKillSwitchSet())
                    return false;
                bool enabled = false;
                return TryGetUserConfigBool("Mods", "GogWorkshopAutoDownload", enabled) && enabled;
            }

            // MSVC 32-bit std::string: 16-byte SSO buffer, size at +0x10, capacity at +0x14.
            bool ReadStdString(const void* str, std::string& out)
            {
                out.clear();
                __try
                {
                    if (!str)
                        return false;
                    const uint8_t* bytes = static_cast<const uint8_t*>(str);
                    const size_t length = *reinterpret_cast<const size_t*>(bytes + 0x10);
                    const size_t capacity = *reinterpret_cast<const size_t*>(bytes + 0x14);
                    if (length > capacity || capacity > 0x10000)
                        return false;
                    const char* chars = capacity < 16
                        ? reinterpret_cast<const char*>(bytes)
                        : *reinterpret_cast<const char* const*>(bytes);
                    if (!chars)
                        return false;
                    out.assign(chars, length);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out.clear();
                    return false;
                }
            }

            std::filesystem::path GetGameRoot()
            {
                std::wstring buf(MAX_PATH, L'\0');
                for (;;)
                {
                    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
                    if (len == 0)
                        return {};
                    if (len < buf.size())
                    {
                        buf.resize(len);
                        return std::filesystem::path(buf).parent_path();
                    }
                    buf.resize(buf.size() * 2);
                }
            }

            std::wstring AsciiToWide(const std::string& text)
            {
                std::wstring out;
                out.reserve(text.size());
                for (char c : text)
                    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
                return out;
            }

            std::string WideToUtf8(const std::wstring& wide)
            {
                if (wide.empty())
                    return {};
                const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
                                                       static_cast<int>(wide.size()),
                                                       nullptr, 0, nullptr, nullptr);
                if (needed <= 0)
                    return {};
                std::string out(static_cast<size_t>(needed), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                    out.data(), needed, nullptr, nullptr);
                return out;
            }

            bool DirectoryHasAnyEntry(const std::filesystem::path& dir)
            {
                std::error_code ec;
                if (!std::filesystem::is_directory(dir, ec))
                    return false;
                std::filesystem::directory_iterator it(dir, ec);
                return !ec && it != std::filesystem::directory_iterator();
            }

            bool IsModInstalledLocally(const std::string& itemId)
            {
                const std::filesystem::path root = GetGameRoot();
                if (root.empty())
                    return false;
                return DirectoryHasAnyEntry(root / L"mods" / AsciiToWide(itemId));
            }

            std::filesystem::path ReadConfiguredSteamCmdPath()
            {
                const std::filesystem::path ini = Layout::OpenShimIniPath();
                if (ini.empty())
                    return {};
                std::wstring buf(1024, L'\0');
                const DWORD n = GetPrivateProfileStringW(
                    L"Mods", L"SteamCmdPath", L"", buf.data(),
                    static_cast<DWORD>(buf.size()), ini.c_str());
                if (n == 0)
                    return {};
                buf.resize(n);
                // Trim whitespace and optional surrounding quotes.
                while (!buf.empty() && (buf.front() == L' ' || buf.front() == L'\t' || buf.front() == L'"'))
                    buf.erase(buf.begin());
                while (!buf.empty() && (buf.back() == L' ' || buf.back() == L'\t' || buf.back() == L'"'))
                    buf.pop_back();
                if (buf.empty())
                    return {};
                return std::filesystem::path(buf);
            }

            bool DownloadHttpsBytes(WinHttpApi& http,
                                    const wchar_t* host,
                                    const wchar_t* path,
                                    std::vector<uint8_t>& outBytes,
                                    std::string& error)
            {
                outBytes.clear();
                error.clear();

                ScopedWinHttpHandle session{ &http, http.open(
                    L"BZR-OpenShim/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0) };
                if (!session.handle)
                {
                    // Fallback for older Windows/Wine builds without AUTOMATIC_PROXY.
                    session.handle = http.open(
                        L"BZR-OpenShim/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                }
                if (!session.handle)
                {
                    error = "WinHttpOpen failed (err=" + std::to_string(GetLastError()) + ")";
                    return false;
                }
                if (http.setTimeouts)
                    http.setTimeouts(session.handle, 15000, 15000, 30000, 60000);

                ScopedWinHttpHandle conn{ &http, http.connect(session.handle, host, INTERNET_DEFAULT_HTTPS_PORT, 0) };
                if (!conn.handle)
                {
                    error = "WinHttpConnect failed (err=" + std::to_string(GetLastError()) + ")";
                    return false;
                }

                ScopedWinHttpHandle req{ &http, http.openRequest(
                    conn.handle, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) };
                if (!req.handle)
                {
                    error = "WinHttpOpenRequest failed (err=" + std::to_string(GetLastError()) + ")";
                    return false;
                }

                if (!http.sendRequest(req.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                    !http.receiveResponse(req.handle, nullptr))
                {
                    error = "WinHttp request failed (err=" + std::to_string(GetLastError()) + ")";
                    return false;
                }

                DWORD statusCode = 0;
                DWORD statusSize = sizeof(statusCode);
                if (!http.queryHeaders(req.handle,
                                       WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                       WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                                       WINHTTP_NO_HEADER_INDEX) ||
                    statusCode != 200)
                {
                    error = "HTTP status " + std::to_string(statusCode);
                    return false;
                }

                for (;;)
                {
                    if (g_StopRequested.load(std::memory_order_acquire))
                    {
                        error = "cancelled during shutdown";
                        return false;
                    }
                    DWORD avail = 0;
                    if (!http.queryDataAvailable(req.handle, &avail))
                    {
                        error = "WinHttpQueryDataAvailable failed (err=" + std::to_string(GetLastError()) + ")";
                        return false;
                    }
                    if (avail == 0)
                        break;
                    if (outBytes.size() + avail > GogWorkshopPolicy::kMaxSteamCmdZipBytes)
                    {
                        error = "downloaded archive exceeds size limit";
                        return false;
                    }
                    const size_t prev = outBytes.size();
                    outBytes.resize(prev + avail);
                    DWORD read = 0;
                    if (!http.readData(req.handle, outBytes.data() + prev, avail, &read))
                    {
                        error = "WinHttpReadData failed (err=" + std::to_string(GetLastError()) + ")";
                        return false;
                    }
                    outBytes.resize(prev + read);
                    if (read == 0)
                        break;
                }

                if (outBytes.empty())
                {
                    error = "empty response body";
                    return false;
                }
                return true;
            }

            bool EnsureSteamCmdExe(const std::filesystem::path& gameRoot,
                                   std::filesystem::path& outExePath,
                                   std::string& error)
            {
                outExePath.clear();
                error.clear();

                // 1. Respect an explicitly configured SteamCmdPath in openshim.ini.
                const std::filesystem::path configured = ReadConfiguredSteamCmdPath();
                if (!configured.empty())
                {
                    std::error_code ec;
                    if (std::filesystem::is_regular_file(configured, ec))
                    {
                        outExePath = configured;
                        return true;
                    }
                    LogShimA(LogLevel::Warn, kComponent,
                             "[GOG-WSDL] configured [Mods] SteamCmdPath not found (%s); falling back to managed copy",
                             WideToUtf8(configured.native()).c_str());
                }

                // 2. Check OpenShim's managed tools\steamcmd\steamcmd.exe.
                const std::filesystem::path steamCmdDir = gameRoot / L"openshim" / L"tools" / L"steamcmd";
                const std::filesystem::path managedExe = steamCmdDir / L"steamcmd.exe";
                {
                    std::error_code ec;
                    if (std::filesystem::is_regular_file(managedExe, ec))
                    {
                        outExePath = managedExe;
                        return true;
                    }
                }

                // 3. Provision SteamCMD from Valve on first use.
                WinHttpApi http;
                if (!http.Load())
                {
                    error = "winhttp.dll is unavailable";
                    return false;
                }

                LogShimA(LogLevel::Info, kComponent,
                         "[GOG-WSDL] steamcmd.exe not found; downloading bootstrapper from Valve...");

                std::vector<uint8_t> zipBytes;
                std::string primaryErr;
                if (!DownloadHttpsBytes(http,
                                        GogWorkshopPolicy::kSteamCmdPrimaryHost,
                                        GogWorkshopPolicy::kSteamCmdPrimaryPath,
                                        zipBytes, primaryErr))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[GOG-WSDL] primary SteamCMD download failed (%s); trying fallback CDN...",
                             primaryErr.c_str());
                    std::string fallbackErr;
                    if (!DownloadHttpsBytes(http,
                                            GogWorkshopPolicy::kSteamCmdFallbackHost,
                                            GogWorkshopPolicy::kSteamCmdFallbackPath,
                                            zipBytes, fallbackErr))
                    {
                        error = "SteamCMD download failed (primary: " + primaryErr + "; fallback: " + fallbackErr + ")";
                        return false;
                    }
                }

                std::vector<uint8_t> exeBytes;
                std::string zipErr;
                if (!GogWorkshopPolicy::ExtractSingleFileFromZip(
                        zipBytes.data(), zipBytes.size(), "steamcmd.exe", exeBytes, zipErr))
                {
                    error = "failed to extract steamcmd.exe: " + zipErr;
                    return false;
                }

                std::error_code ec;
                std::filesystem::create_directories(steamCmdDir, ec);
                if (ec)
                {
                    error = "failed to create steamcmd directory: " + ec.message();
                    return false;
                }

                const std::filesystem::path partialExe = steamCmdDir / L"steamcmd.exe.partial";
                {
                    std::ofstream out(partialExe, std::ios::binary | std::ios::trunc);
                    if (!out.is_open())
                    {
                        error = "failed to open steamcmd.exe.partial for writing";
                        return false;
                    }
                    out.write(reinterpret_cast<const char*>(exeBytes.data()),
                              static_cast<std::streamsize>(exeBytes.size()));
                    if (!out.good())
                    {
                        error = "failed while writing steamcmd.exe.partial";
                        return false;
                    }
                }

                if (!MoveFileExW(partialExe.c_str(), managedExe.c_str(), MOVEFILE_REPLACE_EXISTING))
                {
                    const DWORD err = GetLastError();
                    DeleteFileW(partialExe.c_str());
                    error = "MoveFileExW failed for steamcmd.exe (err=" + std::to_string(err) + ")";
                    return false;
                }

                LogShimA(LogLevel::Info, kComponent,
                         "[GOG-WSDL] provisioned steamcmd.exe (%zu bytes) at %s",
                         exeBytes.size(), WideToUtf8(managedExe.native()).c_str());
                outExePath = managedExe;
                return true;
            }

            enum class SteamCmdRunResult
            {
                Succeeded,
                SelfUpdatedNeedsRetry,
                Failed
            };

            SteamCmdRunResult RunSteamCmdOnce(const std::filesystem::path& steamCmdExe,
                                              const std::filesystem::path& stagingDir,
                                              const std::string& itemId,
                                              std::string& error)
            {
                error.clear();
                std::error_code ec;
                std::filesystem::create_directories(stagingDir, ec);

                std::wstring cmdLine = GogWorkshopPolicy::BuildSteamCmdCommandLine(
                    steamCmdExe.native(), stagingDir.native(), itemId);
                if (cmdLine.empty())
                {
                    error = "invalid SteamCMD command line";
                    return SteamCmdRunResult::Failed;
                }

                // Redirect stdout/stderr to a pipe so SteamCMD never opens a console
                // window and we can capture diagnostic output on failure.
                SECURITY_ATTRIBUTES sa = {};
                sa.nLength = sizeof(sa);
                sa.bInheritHandle = TRUE;
                HANDLE readPipe = nullptr;
                HANDLE writePipe = nullptr;
                if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
                {
                    error = "CreatePipe failed (err=" + std::to_string(GetLastError()) + ")";
                    return SteamCmdRunResult::Failed;
                }
                SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

                STARTUPINFOW si = {};
                si.cb = sizeof(si);
                si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
                si.wShowWindow = SW_HIDE;
                si.hStdOutput = writePipe;
                si.hStdError = writePipe;
                si.hStdInput = nullptr;

                PROCESS_INFORMATION pi = {};
                const std::wstring workDir = steamCmdExe.parent_path().native();
                std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
                mutableCmd.push_back(L'\0');

                const BOOL started = CreateProcessW(
                    steamCmdExe.c_str(),
                    mutableCmd.data(),
                    nullptr, nullptr,
                    TRUE,
                    CREATE_NO_WINDOW,
                    nullptr,
                    workDir.empty() ? nullptr : workDir.c_str(),
                    &si, &pi);

                CloseHandle(writePipe);

                if (!started)
                {
                    const DWORD err = GetLastError();
                    CloseHandle(readPipe);
                    error = "CreateProcessW(steamcmd.exe) failed (err=" + std::to_string(err) + ")";
                    return SteamCmdRunResult::Failed;
                }

                // Drain pipe output while polling for process exit, timeout, or shutdown.
                std::string outputTail;
                constexpr size_t kMaxOutputKeep = 2048;
                const ULONGLONG startTick = GetTickCount64();
                bool timedOut = false;
                bool cancelled = false;

                for (;;)
                {
                    DWORD avail = 0;
                    if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0)
                    {
                        char chunk[512];
                        DWORD toRead = avail < sizeof(chunk) ? avail : static_cast<DWORD>(sizeof(chunk));
                        DWORD didRead = 0;
                        if (ReadFile(readPipe, chunk, toRead, &didRead, nullptr) && didRead > 0)
                        {
                            outputTail.append(chunk, didRead);
                            if (outputTail.size() > kMaxOutputKeep)
                                outputTail.erase(0, outputTail.size() - kMaxOutputKeep);
                        }
                    }

                    const DWORD wait = WaitForSingleObject(pi.hProcess, 100);
                    if (wait == WAIT_OBJECT_0)
                        break;

                    if (g_StopRequested.load(std::memory_order_acquire))
                    {
                        cancelled = true;
                        TerminateProcess(pi.hProcess, 1);
                        WaitForSingleObject(pi.hProcess, 2000);
                        break;
                    }
                    if (GetTickCount64() - startTick >= GogWorkshopPolicy::kSteamCmdTimeoutMs)
                    {
                        timedOut = true;
                        TerminateProcess(pi.hProcess, 1);
                        WaitForSingleObject(pi.hProcess, 2000);
                        break;
                    }
                }

                // Drain any remaining bytes after exit.
                for (;;)
                {
                    DWORD avail = 0;
                    if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0)
                        break;
                    char chunk[512];
                    DWORD toRead = avail < sizeof(chunk) ? avail : static_cast<DWORD>(sizeof(chunk));
                    DWORD didRead = 0;
                    if (!ReadFile(readPipe, chunk, toRead, &didRead, nullptr) || didRead == 0)
                        break;
                    outputTail.append(chunk, didRead);
                    if (outputTail.size() > kMaxOutputKeep)
                        outputTail.erase(0, outputTail.size() - kMaxOutputKeep);
                }

                DWORD exitCode = 1;
                GetExitCodeProcess(pi.hProcess, &exitCode);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                CloseHandle(readPipe);

                if (cancelled)
                {
                    error = "SteamCMD cancelled during shutdown";
                    return SteamCmdRunResult::Failed;
                }
                if (timedOut)
                {
                    error = "SteamCMD timed out after 300 s";
                    return SteamCmdRunResult::Failed;
                }
                // SteamCMD exits with code 7 right after completing its first-run
                // bootstrapper self-update; the caller should re-run once.
                if (exitCode == 7)
                {
                    return SteamCmdRunResult::SelfUpdatedNeedsRetry;
                }
                if (exitCode != 0)
                {
                    // Flatten a short tail snippet for the log.
                    std::string tailSnippet;
                    if (!outputTail.empty())
                    {
                        const size_t start = outputTail.size() > 240 ? outputTail.size() - 240 : 0;
                        tailSnippet = outputTail.substr(start);
                        for (char& c : tailSnippet)
                        {
                            if (c == '\r' || c == '\n' || c == '\t')
                                c = ' ';
                        }
                    }
                    if (outputTail.find("No subscription") != std::string::npos)
                        error = "SteamCMD failed: No subscription (item requires Steam ownership/login)";
                    else
                        error = "SteamCMD exited with code " + std::to_string(exitCode) +
                                (tailSnippet.empty() ? "" : (" [" + tailSnippet + "]"));
                    return SteamCmdRunResult::Failed;
                }
                return SteamCmdRunResult::Succeeded;
            }

            bool RunSteamCmdDownload(const std::filesystem::path& steamCmdExe,
                                     const std::filesystem::path& stagingDir,
                                     const std::string& itemId,
                                     std::string& error)
            {
                const SteamCmdRunResult first = RunSteamCmdOnce(steamCmdExe, stagingDir, itemId, error);
                if (first == SteamCmdRunResult::Succeeded)
                    return true;
                if (first == SteamCmdRunResult::SelfUpdatedNeedsRetry)
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "[GOG-WSDL] SteamCMD completed self-update (exit code 7); retrying download for item %s...",
                             itemId.c_str());
                    const SteamCmdRunResult second = RunSteamCmdOnce(steamCmdExe, stagingDir, itemId, error);
                    if (second == SteamCmdRunResult::Succeeded)
                        return true;
                    if (second == SteamCmdRunResult::SelfUpdatedNeedsRetry)
                        error = "SteamCMD exited with code 7 twice";
                }
                return false;
            }

            bool StageDownloadedMod(const std::filesystem::path& gameRoot,
                                    const std::filesystem::path& steamCmdExe,
                                    const std::filesystem::path& stagingDir,
                                    const std::string& itemId,
                                    std::string& error)
            {
                error.clear();
                const std::wstring wideId = AsciiToWide(itemId);
                const std::filesystem::path relContent =
                    std::filesystem::path(L"steamapps") / L"workshop" / L"content" / L"301650" / wideId;

                std::filesystem::path sourceDir = stagingDir / relContent;
                if (!DirectoryHasAnyEntry(sourceDir))
                {
                    // Some SteamCMD builds ignore +force_install_dir for Workshop
                    // content and write under steamcmd.exe's own directory.
                    const std::filesystem::path altSource = steamCmdExe.parent_path() / relContent;
                    if (DirectoryHasAnyEntry(altSource))
                        sourceDir = altSource;
                    else
                    {
                        error = "SteamCMD completed but workshop content directory is missing or empty";
                        return false;
                    }
                }

                const std::filesystem::path modsRoot = gameRoot / L"mods";
                const std::filesystem::path finalDir = modsRoot / wideId;
                const std::filesystem::path tempDir = modsRoot / (wideId + L".staging");

                std::error_code ec;
                std::filesystem::create_directories(modsRoot, ec);
                if (ec)
                {
                    error = "failed to create mods directory: " + ec.message();
                    return false;
                }

                std::filesystem::remove_all(tempDir, ec);
                ec.clear();

                // Try a fast same-volume move first; fall back to recursive copy.
                std::filesystem::rename(sourceDir, tempDir, ec);
                if (ec)
                {
                    ec.clear();
                    std::filesystem::copy(sourceDir, tempDir,
                                          std::filesystem::copy_options::recursive |
                                          std::filesystem::copy_options::overwrite_existing,
                                          ec);
                    if (ec)
                    {
                        std::error_code cleanupEc;
                        std::filesystem::remove_all(tempDir, cleanupEc);
                        error = "failed to stage mod files: " + ec.message();
                        return false;
                    }
                    std::error_code cleanupEc;
                    std::filesystem::remove_all(sourceDir, cleanupEc);
                }

                if (std::filesystem::exists(finalDir, ec))
                {
                    ec.clear();
                    std::filesystem::remove_all(finalDir, ec);
                }
                ec.clear();
                std::filesystem::rename(tempDir, finalDir, ec);
                if (ec)
                {
                    std::error_code cleanupEc;
                    std::filesystem::remove_all(tempDir, cleanupEc);
                    error = "failed to move staged mod into mods\\" + itemId + ": " + ec.message();
                    return false;
                }

                return DirectoryHasAnyEntry(finalDir);
            }

            void SetWorkshopPendingFlag(void* workshop, int value)
            {
                if (!workshop)
                    return;
                __try
                {
                    volatile int* flag = reinterpret_cast<volatile int*>(
                        static_cast<uint8_t*>(workshop) + kWorkshopPendingFlagOffset);
                    if (*flag < value)
                        *flag = value;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            unsigned __stdcall WorkerThreadProc(void*)
            {
                while (!g_StopRequested.load(std::memory_order_acquire))
                {
                    std::string itemId;
                    void* workshop = nullptr;
                    {
                        std::lock_guard<std::mutex> lock(g_StateMutex);
                        if (!g_Queue.empty())
                        {
                            itemId = std::move(g_Queue.front());
                            g_Queue.pop_front();
                            g_ActiveItem = itemId;
                            workshop = g_WorkshopSingleton;
                        }
                    }

                    if (itemId.empty())
                    {
                        WaitForSingleObject(g_WakeEvent, 500);
                        continue;
                    }

                    bool succeeded = false;
                    std::string error;

                    if (IsModInstalledLocally(itemId))
                    {
                        succeeded = true;
                    }
                    else
                    {
                        const std::filesystem::path gameRoot = GetGameRoot();
                        std::filesystem::path steamCmdExe;
                        if (gameRoot.empty())
                        {
                            error = "could not resolve game root";
                        }
                        else if (EnsureSteamCmdExe(gameRoot, steamCmdExe, error))
                        {
                            const std::filesystem::path stagingDir =
                                gameRoot / L"openshim" / L"tools" / L"steamcmd" / L"staging";
                            LogShimA(LogLevel::Info, kComponent,
                                     "[GOG-WSDL] downloading Workshop item %s anonymously via SteamCMD...",
                                     itemId.c_str());
                            if (RunSteamCmdDownload(steamCmdExe, stagingDir, itemId, error) &&
                                StageDownloadedMod(gameRoot, steamCmdExe, stagingDir, itemId, error))
                            {
                                succeeded = true;
                            }
                        }
                    }

                    {
                        std::lock_guard<std::mutex> lock(g_StateMutex);
                        if (g_ActiveItem == itemId)
                            g_ActiveItem.clear();
                        if (succeeded)
                            g_LastFailureMs.erase(itemId);
                        else
                            g_LastFailureMs[itemId] = GetTickCount64();
                        if (!workshop)
                            workshop = g_WorkshopSingleton;
                    }

                    if (succeeded)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "[GOG-WSDL] Workshop item %s installed to mods\\%s; triggering map rescan + lobby recheck",
                                 itemId.c_str(), itemId.c_str());
                        SetWorkshopPendingFlag(workshop, kPendingRescanAndRecheck);
                    }
                    else
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[GOG-WSDL] Workshop item %s download failed: %s (next retry after 300 s)",
                                 itemId.c_str(), error.c_str());
                        SetWorkshopPendingFlag(workshop, kPendingRecheckOnly);
                    }
                }
                return 0;
            }

            bool EnsureWorkerStartedLocked()
            {
                if (g_WorkerThread)
                    return true;
                if (!g_WakeEvent)
                {
                    g_WakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                    if (!g_WakeEvent)
                        return false;
                }
                g_StopRequested.store(false, std::memory_order_release);
                const uintptr_t handle = _beginthreadex(nullptr, 0, WorkerThreadProc, nullptr, 0, nullptr);
                if (!handle)
                    return false;
                g_WorkerThread = reinterpret_cast<HANDLE>(handle);
                return true;
            }

            bool IsItemQueuedOrActiveLocked(const std::string& itemId)
            {
                if (g_ActiveItem == itemId)
                    return true;
                for (const auto& queued : g_Queue)
                {
                    if (queued == itemId)
                        return true;
                }
                return false;
            }

            bool __fastcall HookGoGEnsureItem(void* self, void* edx, const void* idString, uint32_t download)
            {
                if (!IsFeatureEnabled())
                    return g_OrigEnsureItem ? g_OrigEnsureItem(self, edx, idString, download) : true;

                std::string itemId;
                if (!ReadStdString(idString, itemId) || !GogWorkshopPolicy::IsValidWorkshopItemId(itemId))
                    return g_OrigEnsureItem ? g_OrigEnsureItem(self, edx, idString, download) : true;

                if (IsModInstalledLocally(itemId))
                    return true;

                const bool wantDownload = (download & 0xFFu) != 0;
                if (wantDownload)
                {
                    std::lock_guard<std::mutex> lock(g_StateMutex);
                    g_WorkshopSingleton = self;
                    if (!IsItemQueuedOrActiveLocked(itemId))
                    {
                        const uint64_t now = GetTickCount64();
                        const auto it = g_LastFailureMs.find(itemId);
                        const uint64_t lastFail = it != g_LastFailureMs.end() ? it->second : 0;
                        if (!GogWorkshopPolicy::ShouldThrottleRetry(now, lastFail))
                        {
                            if (EnsureWorkerStartedLocked())
                            {
                                g_Queue.push_back(itemId);
                                SetEvent(g_WakeEvent);
                                LogShimA(LogLevel::Info, kComponent,
                                         "[GOG-WSDL] queued Workshop item %s for anonymous download",
                                         itemId.c_str());
                            }
                        }
                    }
                }
                return false;
            }

            bool __fastcall HookGoGIsReady(void* self, void* edx, const void* idString)
            {
                if (!IsFeatureEnabled())
                    return g_OrigIsReady ? g_OrigIsReady(self, edx, idString) : true;

                std::string itemId;
                if (!ReadStdString(idString, itemId) || !GogWorkshopPolicy::IsValidWorkshopItemId(itemId))
                    return g_OrigIsReady ? g_OrigIsReady(self, edx, idString) : true;

                {
                    std::lock_guard<std::mutex> lock(g_StateMutex);
                    if (IsItemQueuedOrActiveLocked(itemId))
                        return false;
                }
                return IsModInstalledLocally(itemId);
            }

            bool PatchVtableSlot(void** vtable, size_t slot, void* replacement, void** outOriginal)
            {
                if (!vtable || !outOriginal)
                    return false;
                void* current = vtable[slot];
                if (!MemoryAccess::IsExecutable(current))
                    return false;
                DWORD oldProtect = 0;
                if (!VirtualProtect(&vtable[slot], sizeof(void*), PAGE_READWRITE, &oldProtect))
                    return false;
                *outOriginal = current;
                vtable[slot] = replacement;
                DWORD dummy = 0;
                VirtualProtect(&vtable[slot], sizeof(void*), oldProtect, &dummy);
                return true;
            }
        }

        bool IsGogWorkshopItemBusy(uint64_t itemId)
        {
            if (g_IsSteamExe || itemId == 0)
                return false;
            const std::string idStr = std::to_string(itemId);
            std::lock_guard<std::mutex> lock(g_StateMutex);
            return IsItemQueuedOrActiveLocked(idStr);
        }

        void InstallGogWorkshopDownloadIfPossible()
        {
            if (g_InstallAttempted)
                return;
            g_InstallAttempted = true;

            if (g_IsSteamExe)
            {
                LogShimA(LogLevel::Info, kComponent,
                         "[GOG-WSDL] Steam build detected; standing down (Steam handles Workshop natively)");
                return;
            }

            if (IsKillSwitchSet())
            {
                LogShimA(LogLevel::Info, kComponent,
                         "[GOG-WSDL] disabled by OPENSHIM_DISABLE_GOG_WORKSHOP_AUTODOWNLOAD");
                return;
            }

            uint32_t vtableAddr = 0;
            uint32_t expectedEnsure = 0;
            uint32_t expectedReady = 0;
            const HookEngine::EngineRow rows[] = {
                { "WorkshopGoGVtable", &vtableAddr },
                { "WorkshopGoGEnsureItem", &expectedEnsure },
                { "WorkshopGoGIsReady", &expectedReady },
            };
            if (!HookEngine::BindEngineRows("GOG Workshop auto-download", rows))
                return;

            void** vtable = reinterpret_cast<void**>(static_cast<uintptr_t>(vtableAddr));
            if (!MemoryAccess::IsReadable(vtable, 4 * sizeof(void*)))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[GOG-WSDL] cWorkshopGoG vtable 0x%08X is not readable; not installed", vtableAddr);
                return;
            }

            if (reinterpret_cast<uintptr_t>(vtable[kSlotEnsureItem]) != expectedEnsure ||
                reinterpret_cast<uintptr_t>(vtable[kSlotIsReady]) != expectedReady)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[GOG-WSDL] cWorkshopGoG vtable slots mismatch (got 0x%08X/0x%08X, expected 0x%08X/0x%08X); not installed",
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vtable[kSlotEnsureItem])),
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(vtable[kSlotIsReady])),
                         expectedEnsure, expectedReady);
                return;
            }

            void* origEnsure = nullptr;
            void* origReady = nullptr;
            if (!PatchVtableSlot(vtable, kSlotEnsureItem, reinterpret_cast<void*>(&HookGoGEnsureItem), &origEnsure) ||
                !PatchVtableSlot(vtable, kSlotIsReady, reinterpret_cast<void*>(&HookGoGIsReady), &origReady))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[GOG-WSDL] failed to patch cWorkshopGoG vtable slots; not installed");
                return;
            }

            g_OrigEnsureItem = reinterpret_cast<FnGoGEnsureItem>(origEnsure);
            g_OrigIsReady = reinterpret_cast<FnGoGIsReady>(origReady);
            g_Installed = true;
            LogShimA(LogLevel::Info, kComponent,
                     "[GOG-WSDL] installed on cWorkshopGoG vtable 0x%08X (GogWorkshopAutoDownload=%s)",
                     vtableAddr, IsFeatureEnabled() ? "on" : "off");
        }

        void ShutdownGogWorkshopDownload()
        {
            g_StopRequested.store(true, std::memory_order_release);
            HANDLE thread = nullptr;
            HANDLE wake = nullptr;
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                g_Queue.clear();
                thread = g_WorkerThread;
                wake = g_WakeEvent;
            }
            if (wake)
                SetEvent(wake);
            if (thread)
            {
                WaitForSingleObject(thread, 3000);
                CloseHandle(thread);
            }
            if (wake)
                CloseHandle(wake);
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                g_WorkerThread = nullptr;
                g_WakeEvent = nullptr;
                g_ActiveItem.clear();
            }
        }
    }
}
