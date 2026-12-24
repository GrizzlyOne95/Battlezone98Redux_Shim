#include "openshim_updater.h"

#include "BZROpenShim.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "bzr_string.h"
#include "openshim_auto_update.h"
#include "hook_engine.h"
#include "memory_access.h"
#include "openshim_update_internal.h"
#include "openshim_update_manifest.h"
#include "openshim_update_support.h"
#include "openshim_assets.h"
#include "openshim_layout.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <process.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "updater";
        constexpr wchar_t kSteamAppIdW[] = L"301650";
        constexpr ULONGLONG kWorkshopTimeoutMs = 2 * 60 * 1000;
        constexpr ULONGLONG kWorkshopPollIntervalMs = 500;
        constexpr unsigned kReadyPollsRequired = 2;

        using FnGetWorkshopManager = void* (__cdecl*)();
        using FnEnsureWorkshopItem = bool (__thiscall*)(void*, const BzrString*, bool);
        using FnIsWorkshopItemReady = bool (__thiscall*)(void*, const BzrString*);

        struct CryptProvider
        {
            HCRYPTPROV handle = 0;
            ~CryptProvider() { if (handle) CryptReleaseContext(handle, 0); }
        };

        struct CryptHash
        {
            HCRYPTHASH handle = 0;
            ~CryptHash() { if (handle) CryptDestroyHash(handle); }
        };

        struct ScopedFile
        {
            HANDLE handle = INVALID_HANDLE_VALUE;
            ~ScopedFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
        };

        struct RuntimePayload
        {
            const OpenShimUpdatePayloadManifest* manifest = nullptr;
            std::filesystem::path source;
            std::filesystem::path destination;
            std::filesystem::path staged;
            std::filesystem::path backup;
        };

        std::atomic<OpenShimUpdateState> g_State{ OpenShimUpdateState::Idle };
        std::atomic<uint64_t> g_Generation{ 0 };
        std::mutex g_StatusMutex;
        std::string g_StatusMessage;
        std::string g_StagedVersion; // guarded by g_StatusMutex
        std::atomic<bool> g_ShutdownRequested{ false };
        uintptr_t g_WorkerThread = 0;
        ULONGLONG g_CheckStartTick = 0;
        ULONGLONG g_LastWorkshopPollTick = 0;
        unsigned g_ReadyPollCount = 0;

        // [Updater] Channel (#1310), read on every use so a changed ini takes
        // effect at the next check. A missing or unknown value is stable.
        UpdateChannel ReadUpdateChannel()
        {
            std::string text;
            if (!TryGetUserConfigString("Updater", "Channel", text))
                return UpdateChannel::Stable;
            bool recognized = false;
            const UpdateChannel channel = ParseUpdateChannel(text, &recognized);
            static std::atomic<bool> s_Reported{ false };
            if (!recognized && !s_Reported.exchange(true))
                LogShimA(LogLevel::Warn, kComponent,
                         "[Updater] Channel = %s is not stable or test; using stable", text.c_str());
            return channel;
        }

        // The Workshop item this install stages from, as decimal digits.
        std::string ActiveWorkshopItemId()
        {
            const UpdateChannel channel = ReadUpdateChannel();
            bool fallback = false;
            const char* item = ResolveWorkshopItem(channel, fallback);
            static std::atomic<bool> s_Reported{ false };
            if (fallback && channel != UpdateChannel::Stable && !s_Reported.exchange(true))
                LogShimA(LogLevel::Info, kComponent,
                         "[Updater] Channel = %s has no Workshop item yet; staging from stable item %s",
                         UpdateChannelName(channel), item);
            return item;
        }

        std::wstring WidenDigits(const std::string& digits)
        {
            return std::wstring(digits.begin(), digits.end());
        }

        bool IsBusy(OpenShimUpdateState state)
        {
            return state == OpenShimUpdateState::WaitingForWorkshop ||
                state == OpenShimUpdateState::Validating;
        }

        void SetState(OpenShimUpdateState state, std::string message)
        {
            {
                std::lock_guard<std::mutex> lock(g_StatusMutex);
                g_StatusMessage = std::move(message);
            }
            g_State.store(state, std::memory_order_release);
            g_Generation.fetch_add(1, std::memory_order_acq_rel);
        }

        std::filesystem::path GetGameRoot()
        {
            std::wstring path(MAX_PATH, L'\0');
            for (;;)
            {
                const DWORD length = GetModuleFileNameW(
                    nullptr, path.data(), static_cast<DWORD>(path.size()));
                if (length == 0)
                    return {};
                if (length < path.size())
                {
                    path.resize(length);
                    return std::filesystem::path(path).parent_path();
                }
                path.resize(path.size() * 2);
            }
        }

        bool ResolveWorkshopMethods(void*& manager,
                                    FnEnsureWorkshopItem& ensureItem,
                                    FnIsWorkshopItemReady& isReady,
                                    std::string& error)
        {
            manager = nullptr;
            ensureItem = nullptr;
            isReady = nullptr;

            const uint32_t getterAddress =
                HookEngine::ResolveNamedAddress("Workshop::GetManager");
            if (getterAddress == 0 ||
                !BZROpenShim::MemoryAccess::IsExecutable(reinterpret_cast<void*>(getterAddress)))
            {
                error = "the Battlezone Workshop manager could not be resolved";
                return false;
            }

            __try
            {
                manager = reinterpret_cast<FnGetWorkshopManager>(getterAddress)();
                if (!manager)
                {
                    error = "the Battlezone Workshop manager is not initialized";
                    return false;
                }

                void** vtable = *reinterpret_cast<void***>(manager);
                if (!vtable || !BZROpenShim::MemoryAccess::IsExecutable(vtable[1]) ||
                    !BZROpenShim::MemoryAccess::IsExecutable(vtable[3]))
                {
                    error = "the Battlezone Workshop interface failed validation";
                    return false;
                }
                ensureItem = reinterpret_cast<FnEnsureWorkshopItem>(vtable[1]);
                isReady = reinterpret_cast<FnIsWorkshopItemReady>(vtable[3]);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                manager = nullptr;
                ensureItem = nullptr;
                isReady = nullptr;
                error = "the Battlezone Workshop interface raised an exception";
                return false;
            }

            return true;
        }

        // No local with a destructor here: the __try below needs a function
        // without object unwinding (C2712), so the caller owns the id string.
        bool InvokeWorkshopEnsureItem(const std::string& workshopItem,
                                      bool requestDownload,
                                      bool& ready,
                                      std::string& error)
        {
            void* manager = nullptr;
            FnEnsureWorkshopItem ensureItem = nullptr;
            FnIsWorkshopItemReady isReady = nullptr;
            if (!ResolveWorkshopMethods(manager, ensureItem, isReady, error))
                return false;

            BzrString itemId = {};
            BzrStringInitEmpty(&itemId);
            BzrStringAssign(&itemId, workshopItem.c_str(), workshopItem.size());

            bool succeeded = true;
            __try
            {
                if (requestDownload)
                    ensureItem(manager, &itemId, true);
                ready = isReady(manager, &itemId);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                error = "the Battlezone Workshop request raised an exception";
                succeeded = false;
            }
            BzrStringFree(&itemId);
            return succeeded;
        }

        bool InvokeWorkshopEnsure(bool requestDownload,
                                  bool& ready,
                                  std::string& error)
        {
            return InvokeWorkshopEnsureItem(ActiveWorkshopItemId(), requestDownload, ready, error);
        }

        std::wstring ReadRegistryString(HKEY root,
                                        const wchar_t* subKey,
                                        const wchar_t* valueName)
        {
            DWORD type = 0;
            DWORD bytes = 0;
            if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ,
                             &type, nullptr, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t))
                return {};

            std::wstring value(bytes / sizeof(wchar_t), L'\0');
            if (RegGetValueW(root, subKey, valueName, RRF_RT_REG_SZ,
                             &type, value.data(), &bytes) != ERROR_SUCCESS)
                return {};
            while (!value.empty() && value.back() == L'\0')
                value.pop_back();
            return value;
        }

        std::string ReadSmallTextFile(const std::filesystem::path& path,
                                      size_t maximumBytes = 256 * 1024)
        {
            std::ifstream input(path, std::ios::binary);
            if (!input.is_open())
                return {};
            input.seekg(0, std::ios::end);
            const std::streamoff size = input.tellg();
            if (size < 0 || static_cast<uint64_t>(size) > maximumBytes)
                return {};
            input.seekg(0, std::ios::beg);
            std::string text(static_cast<size_t>(size), '\0');
            if (size > 0)
                input.read(text.data(), size);
            return input ? text : std::string();
        }

        std::vector<std::filesystem::path> FindSteamLibraries()
        {
            std::set<std::filesystem::path> libraries;
            const std::filesystem::path gameRoot = GetGameRoot();
            if (!gameRoot.empty())
            {
                const std::filesystem::path steamapps = gameRoot.parent_path().parent_path();
                if (steamapps.filename() == L"steamapps")
                    libraries.insert(steamapps.parent_path());
            }

            std::wstring steamPath = ReadRegistryString(
                HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
            if (!steamPath.empty())
                libraries.insert(std::filesystem::path(steamPath));

            std::vector<std::filesystem::path> roots(libraries.begin(), libraries.end());
            for (size_t index = 0; index < roots.size(); ++index)
            {
                const std::string vdf = ReadSmallTextFile(
                    roots[index] / L"steamapps" / L"libraryfolders.vdf");
                size_t cursor = 0;
                while ((cursor = vdf.find("\"path\"", cursor)) != std::string::npos)
                {
                    const size_t quote = vdf.find('"', cursor + 6);
                    const size_t end = quote == std::string::npos
                        ? std::string::npos : vdf.find('"', quote + 1);
                    if (quote == std::string::npos || end == std::string::npos)
                        break;
                    std::string raw = vdf.substr(quote + 1, end - quote - 1);
                    std::string decoded;
                    decoded.reserve(raw.size());
                    for (size_t rawIndex = 0; rawIndex < raw.size(); ++rawIndex)
                    {
                        if (raw[rawIndex] == '\\' && rawIndex + 1 < raw.size() &&
                            raw[rawIndex + 1] == '\\')
                            ++rawIndex;
                        decoded.push_back(raw[rawIndex]);
                    }
                    if (!decoded.empty())
                        {
                        // Steam writes this file as UTF-8 (#1850). Skip an
                        // entry that does not convert.
                        std::wstring wide;
                        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                            decoded.data(), static_cast<int>(decoded.size()), nullptr, 0);
                        if (length > 0)
                        {
                            wide.resize(static_cast<size_t>(length));
                            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                decoded.data(), static_cast<int>(decoded.size()), wide.data(), length);
                            libraries.insert(std::filesystem::path(wide));
                        }
                    }
                    cursor = end + 1;
                }
            }
            return std::vector<std::filesystem::path>(libraries.begin(), libraries.end());
        }

        bool FindWorkshopItemDirectory(std::filesystem::path& itemDirectory,
                                       std::string& error)
        {
            itemDirectory.clear();
            const std::string workshopItem = ActiveWorkshopItemId();
            const std::wstring workshopItemW = WidenDigits(workshopItem);
            std::filesystem::file_time_type newest =
                std::filesystem::file_time_type::min();
            // GOG has no Workshop client: the item is unpacked into the game's
            // own mods folder, and that copy is the one this install loads, so
            // it wins over any Steam library on the same machine.
            const std::filesystem::path gameRoot = GetGameRoot();
            if (!gameRoot.empty() && gameRoot.parent_path().parent_path().filename() != L"steamapps")
            {
                const std::filesystem::path local = gameRoot / L"mods" / workshopItemW;
                std::error_code localError;
                if (std::filesystem::is_regular_file(local / L"OpenShimManifest.lua", localError) &&
                    !localError)
                {
                    itemDirectory = local;
                    return true;
                }
            }
            for (const auto& library : FindSteamLibraries())
            {
                const std::filesystem::path candidate = library / L"steamapps" /
                    L"workshop" / L"content" / kSteamAppIdW / workshopItemW;
                std::error_code fileError;
                const std::filesystem::path manifest = candidate / L"OpenShimManifest.lua";
                if (!std::filesystem::is_regular_file(manifest, fileError) || fileError)
                    continue;
                const auto modified = std::filesystem::last_write_time(manifest, fileError);
                if (!fileError && (itemDirectory.empty() || modified > newest))
                {
                    itemDirectory = candidate;
                    newest = modified;
                }
            }
            if (itemDirectory.empty())
            {
                error = "Workshop item " + workshopItem +
                    " is not installed in a Steam library or the game's mods folder";
                return false;
            }
            return true;
        }

        // Opens for reading while denying writers and deleters, so the bytes
        // hashed through the handle are the bytes still on disk for as long as
        // the handle stays open.
        bool OpenForHashing(const std::filesystem::path& path,
                            ScopedFile& file,
                            std::string& error)
        {
            file.handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                      nullptr);
            if (file.handle == INVALID_HANDLE_VALUE)
            {
                const DWORD code = GetLastError();
                error = "could not open " + path.filename().string() + ": " +
                    std::error_code(static_cast<int>(code), std::system_category()).message();
                return false;
            }
            return true;
        }

        bool ComputeSha256(HANDLE file,
                           const std::string& name,
                           std::string& output,
                           uint64_t& fileSize,
                           std::string& error)
        {
            output.clear();
            fileSize = 0;
            LARGE_INTEGER size = {};
            LARGE_INTEGER origin = {};
            if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
                !SetFilePointerEx(file, origin, nullptr, FILE_BEGIN))
            {
                error = "could not read " + name + " size";
                return false;
            }
            fileSize = static_cast<uint64_t>(size.QuadPart);

            CryptProvider provider;
            CryptHash hash;
            if (!CryptAcquireContextW(&provider.handle, nullptr, nullptr,
                                      PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
                !CryptCreateHash(provider.handle, CALG_SHA_256, 0, 0, &hash.handle))
            {
                error = "Windows SHA-256 initialization failed";
                return false;
            }

            std::array<BYTE, 64 * 1024> buffer = {};
            uint64_t hashed = 0;
            for (;;)
            {
                DWORD read = 0;
                if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                              &read, nullptr))
                {
                    error = "could not read " + name;
                    return false;
                }
                if (read == 0)
                    break;
                if (!CryptHashData(hash.handle, buffer.data(), read, 0))
                {
                    error = "Windows SHA-256 update failed";
                    return false;
                }
                hashed += read;
            }
            if (hashed != fileSize)
            {
                error = name + " changed while it was being hashed";
                return false;
            }

            std::array<BYTE, 32> digest = {};
            DWORD digestSize = static_cast<DWORD>(digest.size());
            if (!CryptGetHashParam(hash.handle, HP_HASHVAL, digest.data(), &digestSize, 0) ||
                digestSize != digest.size())
            {
                error = "Windows SHA-256 finalization failed";
                return false;
            }
            std::ostringstream text;
            text << std::hex << std::setfill('0');
            for (const BYTE byte : digest)
                text << std::setw(2) << static_cast<unsigned>(byte);
            output = text.str();
            return true;
        }

        bool ComputeSha256(const std::filesystem::path& path,
                           std::string& output,
                           uint64_t& fileSize,
                           std::string& error)
        {
            ScopedFile file;
            if (!OpenForHashing(path, file, error))
                return false;
            return ComputeSha256(file.handle, path.filename().string(),
                                 output, fileSize, error);
        }

        bool ValidateX86Image(const std::filesystem::path& path,
                              bool expectDll,
                              std::string& error)
        {
            const char* const what = expectDll ? "OpenShim payload" : "replacement helper";
            std::ifstream input(path, std::ios::binary);
            IMAGE_DOS_HEADER dos = {};
            input.read(reinterpret_cast<char*>(&dos), sizeof(dos));
            if (!input || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0)
            {
                error = std::string(what) + " has an invalid DOS header";
                return false;
            }
            input.seekg(dos.e_lfanew, std::ios::beg);
            DWORD signature = 0;
            IMAGE_FILE_HEADER file = {};
            input.read(reinterpret_cast<char*>(&signature), sizeof(signature));
            input.read(reinterpret_cast<char*>(&file), sizeof(file));
            const bool isDll = (file.Characteristics & IMAGE_FILE_DLL) != 0;
            if (!input || signature != IMAGE_NT_SIGNATURE ||
                file.Machine != IMAGE_FILE_MACHINE_I386 ||
                (file.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) == 0 ||
                isDll != expectDll)
            {
                error = std::string(what) +
                    (expectDll ? " is not an x86 DLL" : " is not an x86 executable");
                return false;
            }
            return true;
        }

        // PE link time of an x86 image. Builds are not /Brepro, so this is the
        // real build time.
        bool ReadPeTimestamp(const std::filesystem::path& path, DWORD& stamp)
        {
            std::ifstream input(path, std::ios::binary);
            IMAGE_DOS_HEADER dos = {};
            input.read(reinterpret_cast<char*>(&dos), sizeof(dos));
            if (!input || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0)
                return false;
            input.seekg(dos.e_lfanew, std::ios::beg);
            DWORD signature = 0;
            IMAGE_FILE_HEADER file = {};
            input.read(reinterpret_cast<char*>(&signature), sizeof(signature));
            input.read(reinterpret_cast<char*>(&file), sizeof(file));
            if (!input || signature != IMAGE_NT_SIGNATURE)
                return false;
            stamp = file.TimeDateStamp;
            return true;
        }

        bool ReadFileVersion(const std::filesystem::path& path, std::string& version)
        {
            DWORD ignored = 0;
            const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
            if (size == 0)
                return false;
            std::vector<BYTE> data(size);
            if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()))
                return false;
            VS_FIXEDFILEINFO* info = nullptr;
            UINT infoSize = 0;
            if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info),
                                &infoSize) || !info || infoSize < sizeof(*info))
                return false;
            std::ostringstream text;
            text << HIWORD(info->dwFileVersionMS) << '.' << LOWORD(info->dwFileVersionMS)
                 << '.' << HIWORD(info->dwFileVersionLS) << '.' << LOWORD(info->dwFileVersionLS);
            version = text.str();
            return true;
        }

        std::wstring QuoteCommandLineArgument(const std::wstring& value)
        {
            if (value.empty())
                return L"\"\"";
            if (value.find_first_of(L" \t\n\v\"") == std::wstring::npos)
                return value;

            std::wstring quoted(1, L'"');
            size_t backslashes = 0;
            for (const wchar_t ch : value)
            {
                if (ch == L'\\')
                {
                    ++backslashes;
                    continue;
                }
                if (ch == L'"')
                {
                    quoted.append(backslashes * 2 + 1, L'\\');
                    quoted.push_back(ch);
                    backslashes = 0;
                    continue;
                }
                quoted.append(backslashes, L'\\');
                backslashes = 0;
                quoted.push_back(ch);
            }
            quoted.append(backslashes * 2, L'\\');
            quoted.push_back(L'"');
            return quoted;
        }

        // systemTool: a Windows console program (powershell.exe) that has to
        // outlive the game. It exits at once when started DETACHED_PROCESS (no
        // console at all), so it gets a hidden console from CREATE_NO_WINDOW.
        // It must also not inherit winmm.dll's SetDllDirectory(<game dir>):
        // with it, a 32-bit powershell maps OpenShim's proxy winmm.dll from the
        // game folder and holds it open while the helper tries to replace it.
        bool LaunchHiddenProcess(const std::filesystem::path& executable,
                                 const std::vector<std::wstring>& arguments,
                                 std::string& error,
                                 bool systemTool = false)
        {
            std::wstring commandLine = QuoteCommandLineArgument(executable.wstring());
            for (const auto& argument : arguments)
            {
                commandLine.push_back(L' ');
                commandLine += QuoteCommandLineArgument(argument);
            }
            std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
            mutableCommand.push_back(L'\0');

            STARTUPINFOW startup = {};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESHOWWINDOW;
            startup.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION process = {};
            std::wstring savedDllDirectory;
            std::wstring workingDirectory;
            if (systemTool)
            {
                // Child processes inherit the DLL directory, so clear it just
                // for the CreateProcess call and put it back straight after.
                wchar_t buffer[MAX_PATH] = {};
                const DWORD length = GetDllDirectoryW(MAX_PATH, buffer);
                if (length > 0 && length < MAX_PATH)
                    savedDllDirectory.assign(buffer, length);
                SetDllDirectoryW(nullptr);
                workingDirectory = executable.parent_path().wstring();
            }
            const BOOL created = CreateProcessW(executable.c_str(), mutableCommand.data(),
                nullptr, nullptr, FALSE,
                (systemTool ? CREATE_NO_WINDOW : CREATE_NO_WINDOW | DETACHED_PROCESS) |
                    CREATE_BREAKAWAY_FROM_JOB,
                nullptr, workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
                &startup, &process);
            const DWORD createError = GetLastError();
            if (systemTool && !savedDllDirectory.empty())
                SetDllDirectoryW(savedDllDirectory.c_str());
            if (!created)
            {
                error = std::error_code(static_cast<int>(createError),
                                        std::system_category()).message();
                return false;
            }
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return true;
        }

        void WriteInstallerStatus(const std::filesystem::path& path,
                                  const char* state,
                                  const std::string& hash,
                                  const char* detail)
        {
            std::ofstream output(path, std::ios::trunc);
            if (output.is_open())
                output << "state=" << state << "\nexpected_sha256=" << hash
                       << "\ndetail=" << detail << "\n";
        }

        bool ValidatePayload(const RuntimePayload& payload, std::string& error)
        {
            std::string hash;
            uint64_t size = 0;
            if (!ComputeSha256(payload.source, hash, size, error))
                return false;
            if (hash != payload.manifest->sha256 || size != payload.manifest->size)
            {
                error = payload.source.filename().string() +
                    " does not match the Workshop manifest metadata";
                return false;
            }
            return true;
        }

        bool InstalledPayloadMatches(const RuntimePayload& payload)
        {
            std::string hash;
            uint64_t size = 0;
            std::string ignored;
            return ComputeSha256(payload.destination, hash, size, ignored) &&
                hash == payload.manifest->sha256 && size == payload.manifest->size;
        }

        bool HelperMatchesManifest(HANDLE file,
                                   const RuntimePayload& helper,
                                   std::string& error)
        {
            std::string hash;
            uint64_t size = 0;
            if (!ComputeSha256(file, helper.source.filename().string(), hash, size, error))
                return false;
            if (hash != helper.manifest->sha256 || size != helper.manifest->size)
            {
                error = helper.source.filename().string() +
                    " does not match the Workshop manifest metadata";
                return false;
            }
            return true;
        }

        bool StageSuite(const std::filesystem::path& itemDirectory,
                        const OpenShimUpdateManifest& manifest,
                        std::array<RuntimePayload, 5>& payloads,
                        const RuntimePayload& helper,
                        std::string& error)
        {
            // The helper is the process that will rewrite winmm.dll, so the
            // bytes verified here must be the bytes that run. The handle
            // denies writers and deleters from this hash until CreateProcess
            // has mapped the image; it closes when this function returns.
            ScopedFile helperFile;
            if (!OpenForHashing(helper.source, helperFile, error) ||
                !HelperMatchesManifest(helperFile.handle, helper, error))
                return false;

            std::error_code fileError;
            HANDLE existingMutex = OpenMutexW(SYNCHRONIZE, FALSE,
                                                L"Local\\BZR_OpenShim_Update");
            if (existingMutex)
            {
                CloseHandle(existingMutex);
                SetState(OpenShimUpdateState::Staged,
                         "An OpenShim update is already staged. Close and restart Battlezone to install it.");
                return true;
            }

            for (size_t index = 0; index < payloads.size(); ++index)
            {
                const std::wstring prefix(payloads[index].manifest->sha256.begin(),
                                          payloads[index].manifest->sha256.begin() + 12);
                payloads[index].staged = itemDirectory /
                    (L"openshim_suite_" + std::to_wstring(index + 1) +
                     L".pending." + prefix);
                fileError.clear();
                std::filesystem::copy_file(payloads[index].source,
                    payloads[index].staged,
                    std::filesystem::copy_options::overwrite_existing, fileError);
                if (fileError)
                {
                    for (size_t cleanup = 0; cleanup <= index; ++cleanup)
                    {
                        std::error_code ignored;
                        std::filesystem::remove(payloads[cleanup].staged, ignored);
                    }
                    error = "could not stage " + payloads[index].source.filename().string() +
                        ": " + fileError.message();
                    return false;
                }
            }

            const std::filesystem::path gameRoot = GetGameRoot();
            const std::filesystem::path status = Layout::StatePath(L"openshim_update.status");
            const std::filesystem::path log = GetGameLogPath("openshim_update.log");
            // Keep the player's untouched net.ini once before the helper
            // replaces it (never overwrites an existing stock backup).
            // A net.ini.previous means an earlier update already replaced it,
            // so the live file is OpenShim's, not stock.
            std::error_code previousError;
            if (!std::filesystem::exists(gameRoot / L"net.ini.previous", previousError))
                Layout::BackupStockFileOnce(gameRoot / L"net.ini");
            Layout::DrainMigrationLog([](const char* line) {
                LogShimA(LogLevel::Info, "updater", "%s", line);
            });
            std::vector<std::wstring> arguments = {
                L"--suite-v3", std::to_wstring(GetCurrentProcessId()),
                log.wstring(), status.wstring()
            };
            for (const auto& payload : payloads)
            {
                arguments.push_back(payload.staged.wstring());
                arguments.push_back(payload.destination.wstring());
                arguments.emplace_back(payload.manifest->sha256.begin(),
                                       payload.manifest->sha256.end());
                arguments.push_back(payload.backup.wstring());
            }

            WriteInstallerStatus(status, "staged", manifest.sha256, "suite verified by OpenShim");
            if (!LaunchHiddenProcess(helper.source, arguments, error))
            {
                for (const auto& payload : payloads)
                {
                    std::error_code ignored;
                    std::filesystem::remove(payload.staged, ignored);
                }
                WriteInstallerStatus(status, "failed", manifest.sha256,
                                     "could not launch replacement helper");
                return false;
            }
            return true;
        }

        void RunValidation()
        {
            std::filesystem::path itemDirectory;
            std::string error;
            if (!FindWorkshopItemDirectory(itemDirectory, error))
            {
                SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                return;
            }

            const std::string manifestText =
                ReadSmallTextFile(itemDirectory / L"OpenShimManifest.lua", 64 * 1024);
            OpenShimUpdateManifest manifest;
            if (manifestText.empty() ||
                !ParseOpenShimUpdateManifest(manifestText, manifest, error))
            {
                if (manifestText.empty())
                    error = "the Workshop OpenShim manifest is missing or unreadable";
                SetState(OpenShimUpdateState::Failed,
                         "Update check failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent,
                         "Manifest validation failed at %ls: %s",
                         itemDirectory.c_str(), error.c_str());
                return;
            }
            LogShimA(LogLevel::Info, kComponent,
                     "Workshop manifest offers OpenShim %s (winmm %.12s, helper %.12s)",
                     manifest.version.c_str(), manifest.sha256.c_str(),
                     manifest.helper.sha256.c_str());

            const std::filesystem::path gameRoot = GetGameRoot();
            std::array<RuntimePayload, 5> payloads = {{
                { &manifest.winmm, itemDirectory / L"winmm.dll",
                  gameRoot / L"winmm.dll", {}, gameRoot / L"winmm.dll.previous" },
                { &manifest.network, itemDirectory / L"openshim_net.ini.payload",
                  gameRoot / L"net.ini", {}, gameRoot / L"net.ini.previous" },
                { &manifest.patches, itemDirectory / L"openshim_patches.json.payload",
                  Layout::PatchesJsonPath(), {},
                  Layout::OpenShimDirectory() / L"patches.json.previous" },
                { &manifest.loader, itemDirectory / L"bzloader.dll",
                  gameRoot / L"bzloader.dll", {}, gameRoot / L"bzloader.dll.previous" },
                { &manifest.plugin, itemDirectory / L"openshim.dll",
                  gameRoot / L"plugins" / L"openshim.dll", {},
                  gameRoot / L"plugins" / L"openshim.dll.previous" },
            }};

            const RuntimePayload helper = {
                &manifest.helper, itemDirectory / L"bzfile_replace_helper.exe", {}, {}, {} };

            for (const auto& payload : payloads)
            {
                if (g_ShutdownRequested.load(std::memory_order_acquire))
                    return;
                if (!ValidatePayload(payload, error))
                {
                    SetState(OpenShimUpdateState::Failed,
                             "Update check failed: " + error + ".");
                    LogShimA(LogLevel::Error, kComponent, "%s", error.c_str());
                    return;
                }
            }
            if (!ValidatePayload(helper, error) ||
                !ValidateX86Image(payloads[0].source, true, error) ||
                !ValidateX86Image(payloads[3].source, true, error) ||
                !ValidateX86Image(payloads[4].source, true, error) ||
                !ValidateX86Image(helper.source, false, error))
            {
                SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent, "%s", error.c_str());
                return;
            }

            // The manifest's version string is only trusted once the payload
            // DLL's own version resource says the same thing; otherwise the
            // downgrade guard below would be comparing against a free-form
            // string.
            std::string payloadVersion;
            int order = 0;
            if (!ReadFileVersion(payloads[0].source, payloadVersion))
            {
                error = "the Workshop winmm.dll has no readable version resource";
                SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent, "%s", error.c_str());
                return;
            }
            if (!CompareOpenShimVersions(payloadVersion, manifest.version, order) || order != 0)
            {
                error = "the Workshop winmm.dll reports version " + payloadVersion +
                    " but its manifest says " + manifest.version;
                SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent, "%s", error.c_str());
                return;
            }

            for (size_t index : { size_t(3), size_t(4) })
            {
                if (!ReadFileVersion(payloads[index].source, payloadVersion) ||
                    !CompareOpenShimVersions(payloadVersion, manifest.version, order) || order != 0)
                {
                    error = "the Workshop load-chain DLL version does not match its manifest";
                    SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                    return;
                }
            }

            // net.ini and scripts/patches.json are player-editable (the
            // connection guide tells players to blank a net.ini key), so an
            // edited copy is not "out of date": only a missing one is. Counting
            // a hash difference here re-staged the whole suite at the same
            // version and reverted the edit on exit.
            const auto payloadCurrent = [&payloads](size_t index)
            {
                if (index == 1 || index == 2)
                {
                    std::error_code existsError;
                    return std::filesystem::exists(payloads[index].destination, existsError) && !existsError;
                }
                return InstalledPayloadMatches(payloads[index]);
            };
            bool allCurrent = true;
            for (size_t index = 0; index < payloads.size(); ++index)
                allCurrent = allCurrent && payloadCurrent(index);

            // Downgrade guard. Both versions must parse, or nothing is staged:
            // an unreadable installed version is not a licence to overwrite it.
            std::string installedVersion;
            if (!ReadFileVersion(payloads[0].destination, installedVersion))
            {
                error = "the installed winmm.dll has no readable version resource; nothing was staged over it";
                SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent, "%s", error.c_str());
                return;
            }
            if (!CompareOpenShimVersions(installedVersion, manifest.version, order))
            {
                error = "installed OpenShim " + installedVersion + " and Workshop " +
                    manifest.version + " could not be compared; nothing was staged";
                SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent, "%s", error.c_str());
                return;
            }
            if (order > 0)
            {
                SetState(OpenShimUpdateState::UpToDate,
                         FormatNoDowngradeNotice(installedVersion, manifest.version, ReadUpdateChannel()));
                return;
            }

            bool supportChanged = false;
            const auto verifySupport = [](const std::filesystem::path& path,
                                          const OpenShimUpdatePayloadManifest& metadata,
                                          std::string& reason)
            {
                return ValidatePayload({ &metadata, path, {}, {}, {} }, reason);
            };
            if (!RepairOpenShimUpdateSupport(itemDirectory, gameRoot, manifest,
                                             verifySupport, supportChanged, error))
            {
                SetState(OpenShimUpdateState::Failed, "Update repair failed: " + error + ".");
                LogShimA(LogLevel::Error, kComponent, "Support-file repair failed: %s", error.c_str());
                return;
            }
            Assets::RefreshAssetCapabilities();
            if (supportChanged)
                LogShimA(LogLevel::Info, kComponent, "OpenShim support files repaired; player settings preserved");
            if (allCurrent)
            {
                SetState(OpenShimUpdateState::UpToDate,
                         "OpenShim " + manifest.version + (supportChanged
                             ? " is up to date; support files repaired." : " is up to date."));
                return;
            }

            // Same version, different bytes: a build made after the Workshop
            // one (a local or hotfix build not yet version-bumped) is kept.
            // Staging it over would undo it on exit and pair the older DLLs
            // with the newer build's patch data (#1667). Every installed DLL
            // must read as newer, so a damaged or partial install is still
            // repaired.
            if (order == 0)
            {
                bool installedNewer = true;
                for (size_t index : { size_t(0), size_t(3), size_t(4) })
                {
                    DWORD installedStamp = 0, payloadStamp = 0;
                    installedNewer = installedNewer &&
                        ReadPeTimestamp(payloads[index].destination, installedStamp) &&
                        ReadPeTimestamp(payloads[index].source, payloadStamp) &&
                        installedStamp > payloadStamp;
                }
                if (installedNewer)
                {
                    SetState(OpenShimUpdateState::UpToDate,
                             "OpenShim " + installedVersion +
                             " is a newer build than the Workshop copy; nothing was staged.");
                    LogShimA(LogLevel::Info, kComponent,
                             "Installed OpenShim %s was built after the Workshop payload of the same version; kept",
                             installedVersion.c_str());
                    return;
                }
            }

            {
                std::lock_guard<std::mutex> lock(g_StatusMutex);
                g_StagedVersion = manifest.version;
            }
            if (!StageSuite(itemDirectory, manifest, payloads, helper, error))
            {
                SetState(OpenShimUpdateState::Failed,
                         "Update staging failed: " + error + ". See openshim_update.log.");
                LogShimA(LogLevel::Error, kComponent, "Suite staging failed: %s", error.c_str());
                return;
            }

            if (g_State.load(std::memory_order_acquire) != OpenShimUpdateState::Staged)
            {
                SetState(OpenShimUpdateState::Staged,
                         "OpenShim " + manifest.version +
                         " is staged. Close and restart Battlezone to install it.");
            }
            LogShimA(LogLevel::Info, kComponent,
                     "OpenShim suite %s staged from Workshop item %s",
                     manifest.version.c_str(), ActiveWorkshopItemId().c_str());
        }

        // The worker parses untrusted text with std::regex, builds paths and
        // copies files; any C++ exception that escaped would take the game
        // down. Nothing here touches engine memory, so a C++ barrier is the
        // right shape (an SEH fault would still be a bug, not a bad package).
        unsigned __stdcall ValidationThreadProc(void*)
        {
            const HookEngine::CodeHoldExclusion holdExclusion; // package files only
            try
            {
                RunValidation();
            }
            catch (const std::exception& e)
            {
                LogShimA(LogLevel::Error, kComponent,
                         "Validation worker raised a C++ exception: %s", e.what());
                SetState(OpenShimUpdateState::Failed,
                         "Update check failed: internal error. See openshim.log.");
            }
            catch (...)
            {
                LogShimA(LogLevel::Error, kComponent,
                         "Validation worker raised an unknown C++ exception");
                SetState(OpenShimUpdateState::Failed,
                         "Update check failed: internal error. See openshim.log.");
            }
            return 0;
        }

        void CloseFinishedWorker()
        {
            if (!g_WorkerThread)
                return;
            HANDLE thread = reinterpret_cast<HANDLE>(g_WorkerThread);
            if (WaitForSingleObject(thread, 0) == WAIT_OBJECT_0)
            {
                CloseHandle(thread);
                g_WorkerThread = 0;
            }
        }

        bool StartValidationWorker()
        {
            CloseFinishedWorker();
            if (g_WorkerThread)
                return true;
            SetState(OpenShimUpdateState::Validating,
                     "Workshop download is ready. Verifying the OpenShim update...");
            g_WorkerThread = _beginthreadex(nullptr, 0, ValidationThreadProc,
                                            nullptr, 0, nullptr);
            if (!g_WorkerThread)
            {
                SetState(OpenShimUpdateState::Failed,
                         "Update check failed: could not start the validation worker.");
                return false;
            }
            return true;
        }
    }

    bool BeginOpenShimUpdateCheck()
    {
        CloseFinishedWorker();
        if (IsBusy(g_State.load(std::memory_order_acquire)))
            return false;
        if (!HookEngine::IsKnownBuild() || !IsPatchingComplete())
        {
            SetState(OpenShimUpdateState::Unsupported,
                     "Update checking is unavailable on an unsupported Battlezone build.");
            return false;
        }
        if (GetBzrDistribution() != BzrDistribution::Steam)
        {
            SetState(OpenShimUpdateState::Unsupported,
                     "Steam Workshop update checks are available in the Steam build of Battlezone.");
            return false;
        }

        bool ready = false;
        std::string error;
        if (!InvokeWorkshopEnsure(true, ready, error))
        {
            SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
            LogShimA(LogLevel::Error, kComponent, "Workshop request failed: %s", error.c_str());
            return false;
        }

        g_CheckStartTick = GetTickCount64();
        g_LastWorkshopPollTick = 0;
        g_ReadyPollCount = ready ? 1u : 0u;
        SetState(OpenShimUpdateState::WaitingForWorkshop,
                 ready ? "Checking Steam Workshop for OpenShim updates..."
                       : "Downloading the latest OpenShim package from Steam Workshop...");
        LogShimA(LogLevel::Info, kComponent,
                 "Requested Workshop item %s (%s channel); initiallyReady=%u",
                 ActiveWorkshopItemId().c_str(), UpdateChannelName(ReadUpdateChannel()), ready ? 1u : 0u);
        return true;
    }

    void PollOpenShimUpdateCheck()
    {
        if (g_State.load(std::memory_order_acquire) !=
            OpenShimUpdateState::WaitingForWorkshop)
            return;

        const ULONGLONG now = GetTickCount64();
        if (now - g_CheckStartTick >= kWorkshopTimeoutMs)
        {
            SetState(OpenShimUpdateState::Failed,
                     "Steam Workshop did not finish the update check in time. Try Refresh in New Game, then retry.");
            return;
        }
        if (g_LastWorkshopPollTick != 0 &&
            now - g_LastWorkshopPollTick < kWorkshopPollIntervalMs)
            return;
        g_LastWorkshopPollTick = now;

        bool ready = false;
        std::string error;
        if (!InvokeWorkshopEnsure(false, ready, error))
        {
            SetState(OpenShimUpdateState::Failed, "Update check failed: " + error + ".");
            return;
        }
        if (!ready)
        {
            g_ReadyPollCount = 0;
            return;
        }
        if (++g_ReadyPollCount >= kReadyPollsRequired)
            StartValidationWorker();
    }

    OpenShimUpdateSnapshot GetOpenShimUpdateSnapshot()
    {
        OpenShimUpdateSnapshot snapshot;
        snapshot.state = g_State.load(std::memory_order_acquire);
        snapshot.generation = g_Generation.load(std::memory_order_acquire);
        snapshot.busy = IsBusy(snapshot.state);
        std::lock_guard<std::mutex> lock(g_StatusMutex);
        snapshot.message = g_StatusMessage;
        if (snapshot.state == OpenShimUpdateState::Staged)
            snapshot.stagedVersion = g_StagedVersion;
        return snapshot;
    }

    void CancelOpenShimUpdateCheck(const char* reason)
    {
        if (g_State.load(std::memory_order_acquire) ==
            OpenShimUpdateState::WaitingForWorkshop)
        {
            SetState(OpenShimUpdateState::Failed,
                     reason && *reason ? reason : "The update check was cancelled.");
        }
    }

    namespace
    {
        // ---- automatic staging (UI thread only) ---------------------------
        bool g_AutoStageRan = false;
        UINT_PTR g_AutoStageTimer = 0;
        OpenShimNoticeCallback g_AutoStageNoticeCallback = nullptr;
        std::string g_AutoStageNotice;
        bool g_RestartRequested = false;
        constexpr unsigned kRestartWatcherTimeoutSeconds = 180;

        // Same sources the rest of the shim treats as "a multiplayer session":
        // the local player's net id and the engine's multiplayer byte. An
        // unreadable value counts as in-session so the check fails closed.
        bool ReadNetGameByte(uint32_t address)
        {
            __try
            {
                return *reinterpret_cast<volatile const uint8_t*>(address) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return true;
            }
        }

        bool InNetworkSession()
        {
            if (Hooks::ReadLocalPlayerNetIdValue() != 0)
                return true;
            // The multiplayer byte is a patches.json data row; without it, fail closed.
            const uint32_t netGameFlag = HookEngine::EngineAddress("IsNetGameFlag");
            if (netGameFlag == 0)
                return true;
            return ReadNetGameByte(netGameFlag);
        }

        void CALLBACK AutoStageTimerProc(HWND, UINT, UINT_PTR, DWORD)
        {
            PollOpenShimUpdateCheck();
            const OpenShimUpdateSnapshot update = GetOpenShimUpdateSnapshot();
            if (update.busy)
                return;
            KillTimer(nullptr, g_AutoStageTimer);
            g_AutoStageTimer = 0;
            LogShimA(LogLevel::Info, kComponent, "Automatic update check finished: %s",
                     update.message.c_str());
            if (update.state != OpenShimUpdateState::Staged)
                return;
            g_AutoStageNotice = FormatAutoStageNotice(
                update.stagedVersion.empty() ? std::string("update") : update.stagedVersion);
            if (g_AutoStageNoticeCallback)
                g_AutoStageNoticeCallback();
        }

        BOOL CALLBACK FindGameWindowProc(HWND window, LPARAM param)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            if (pid != GetCurrentProcessId() || !IsWindowVisible(window) ||
                GetWindow(window, GW_OWNER) != nullptr)
                return TRUE;
            *reinterpret_cast<HWND*>(param) = window;
            return FALSE;
        }
    }

    void TickOpenShimAutoStage(OpenShimNoticeCallback onNotice)
    {
        if (g_AutoStageRan)
            return;
        g_AutoStageNoticeCallback = onNotice;

        AutoStageInputs inputs;
        inputs.configEnabled = true;
        TryGetUserConfigBool("Updater", "AutoStage", inputs.configEnabled);
        inputs.steamBuild = GetBzrDistribution() == BzrDistribution::Steam;
        inputs.alreadyRanThisProcess = g_AutoStageRan;
        if (!inputs.configEnabled || !inputs.steamBuild)
        {
            g_AutoStageRan = true; // a final answer for this process
            LogShimA(LogLevel::Info, kComponent, "Automatic update check skipped (%s)",
                     inputs.configEnabled ? "not a Steam build" : "[Updater] AutoStage = 0");
            return;
        }
        // Not latched: the title screen can return once the session is over.
        inputs.inNetworkSession = InNetworkSession();
        if (!ShouldAutoStageUpdate(inputs))
            return;

        g_AutoStageRan = true;
        if (!BeginOpenShimUpdateCheck())
        {
            LogShimA(LogLevel::Info, kComponent, "Automatic update check not started: %s",
                     GetOpenShimUpdateSnapshot().message.c_str());
            return;
        }
        g_AutoStageTimer = SetTimer(nullptr, 0, 250, AutoStageTimerProc);
        if (g_AutoStageTimer == 0)
            CancelOpenShimUpdateCheck("Automatic update check could not schedule Workshop polling.");
    }

    bool GetOpenShimAutoStageNotice(std::string& text)
    {
        text = g_AutoStageNotice;
        return !text.empty();
    }

    bool CanRestartForOpenShimUpdate()
    {
        return !g_RestartRequested && GetBzrDistribution() == BzrDistribution::Steam &&
            g_State.load(std::memory_order_acquire) == OpenShimUpdateState::Staged;
    }

    bool RestartGameForOpenShimUpdate(std::string& error)
    {
        if (!CanRestartForOpenShimUpdate())
        {
            error = "no staged update to restart for";
            return false;
        }
        HWND gameWindow = nullptr;
        EnumWindows(FindGameWindowProc, reinterpret_cast<LPARAM>(&gameWindow));
        if (!gameWindow)
        {
            error = "could not find the game window";
            return false;
        }

        std::wstring script;
        if (!BuildUpdateRestartWatcherScript(
                Layout::StatePath(L"openshim_update.status").wstring(), kSteamAppIdW,
                kRestartWatcherTimeoutSeconds, script))
        {
            error = "could not build the restart watcher";
            return false;
        }
        wchar_t systemDirectory[MAX_PATH] = {};
        const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
        {
            error = "could not locate Windows PowerShell";
            return false;
        }
        const std::filesystem::path powershell = std::filesystem::path(systemDirectory) /
            L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
        if (!LaunchHiddenProcess(powershell,
                { L"-NoProfile", L"-WindowStyle", L"Hidden", L"-ExecutionPolicy", L"Bypass",
                  L"-Command", script }, error, true))
            return false;

        g_RestartRequested = true;
        LogShimA(LogLevel::Info, kComponent,
                 "Restart watcher started; asking the game to close for the update");
        PostMessageW(gameWindow, WM_CLOSE, 0, 0);
        return true;
    }

    void ShutdownOpenShimUpdater()
    {
        g_ShutdownRequested.store(true, std::memory_order_release);
        if (g_WorkerThread)
        {
            HANDLE thread = reinterpret_cast<HANDLE>(g_WorkerThread);
            // Shutdown() is explicitly a normal-thread, fully joined teardown.
            // Do not leave updater code executing after its handle is closed.
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
            g_WorkerThread = 0;
        }
        SetState(OpenShimUpdateState::Idle, {});
    }

    // The asset-set sync (openshim_asset_sync.cpp) shares these.
    namespace UpdaterDetail
    {
        std::filesystem::path GetGameRoot()
        {
            return ::BZROpenShim::GetGameRoot();
        }

        bool FindWorkshopItemDirectory(std::filesystem::path& itemDirectory, std::string& error)
        {
            return ::BZROpenShim::FindWorkshopItemDirectory(itemDirectory, error);
        }

        bool ReadFileVersion(const std::filesystem::path& path, std::string& version)
        {
            return ::BZROpenShim::ReadFileVersion(path, version);
        }

        std::wstring ActiveWorkshopItemIdW()
        {
            return WidenDigits(::BZROpenShim::ActiveWorkshopItemId());
        }
    }
}
