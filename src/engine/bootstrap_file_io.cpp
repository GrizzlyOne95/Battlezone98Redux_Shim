// bootstrap_file_io.cpp
// BZR Open Shim - the permanent bootstrap file-I/O seam. See the header for
// why the hook is permanent and the policy is not.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "bootstrap_file_io.h"
#include "early_addresses.h"
#include "game_log_path.h"
#include "iat_patch.h"
#include "reference_build.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>

#include <intrin.h>

namespace BZROpenShim::BootstrapFileIo
{
    using PFN_CreateFileA = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    using PFN_CreateFileW = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

    namespace
    {
        PFN_CreateFileA g_RealCreateFileA = nullptr;
        PFN_CreateFileW g_RealCreateFileW = nullptr;

        // Release/acquire so a thread that sees the pointer also sees the
        // fully written table behind it. Read once per call into a local:
        // reading the atomic twice could route a path through one provider
        // and report the open to another.
        std::atomic<const Provider*> g_Provider{nullptr};

        // Rewritten into the executable's push operands, so the storage has
        // to outlive every caller and stay writable-by-address. Non-const and
        // file-scope for exactly that reason.
        char g_BzLoggerPath[] = "logs\\BZLogger.txt";
        char g_BzOgreLogPath[] = "logs\\BZOgreLogfile.log";
        char g_Crc32HostLogPath[] = "logs\\crc32host.log";
        char g_Crc32MissionLogPath[] = "logs\\crc32mission.log";

        template <typename CharT>
        CharT LowerAscii(CharT ch)
        {
            return (ch >= CharT('A') && ch <= CharT('Z'))
                       ? static_cast<CharT>(ch + (CharT('a') - CharT('A')))
                       : ch;
        }

        // The stock-log test, run on every CreateFile the game makes. It
        // allocates nothing and cannot throw: a bare name (no directory
        // separator, no drive) whose extension is ".log", or BZLogger.txt,
        // case-insensitively. This is what std::filesystem::path answered
        // before, minus the four to six allocations and the exceptions a
        // path conversion or an exhausted heap could raise inside the
        // game's own call.
        template <typename CharT>
        bool IsBareGameLogNameImpl(const CharT* name)
        {
            if (name == nullptr || *name == 0)
                return false;
            size_t length = 0;
            size_t lastDot = SIZE_MAX;
            for (; name[length] != 0; ++length)
            {
                const CharT ch = name[length];
                if (ch == CharT('\\') || ch == CharT('/') || ch == CharT(':'))
                    return false;
                if (ch == CharT('.'))
                    lastDot = length;
            }
            constexpr char kLogger[] = "bzlogger.txt";
            constexpr size_t kLoggerLength = sizeof(kLogger) - 1;
            if (length == kLoggerLength)
            {
                bool same = true;
                for (size_t i = 0; i < length && same; ++i)
                    same = LowerAscii(name[i]) == static_cast<CharT>(kLogger[i]);
                if (same)
                    return true;
            }
            // As std::filesystem::path::extension() has it: a leading dot is
            // not an extension, so ".log" on its own is not a log.
            if (lastDot == SIZE_MAX || lastDot == 0 || length - lastDot != 4)
                return false;
            return LowerAscii(name[lastDot + 1]) == CharT('l') &&
                   LowerAscii(name[lastDot + 2]) == CharT('o') &&
                   LowerAscii(name[lastDot + 3]) == CharT('g');
        }

        // Only a stock log pays for the conversion and the directory probe.
        // A failure there (a conversion error, an exhausted heap) leaves the
        // caller's own name in force instead of leaving the game's CreateFile
        // through a C++ exception. `out` is written only on success.
        bool RouteGameLogPath(LPCSTR fileName, std::optional<std::string>& out)
        {
            if (!IsBareGameLogNameImpl(fileName))
                return false;
            try
            {
                std::string routed = GetGameLogPath(fileName);
                if (routed.empty())
                    return false;
                out.emplace(std::move(routed));
                return true;
            }
            catch (...)
            {
                out.reset();
                return false;
            }
        }

        bool RouteGameLogPath(LPCWSTR fileName, std::optional<std::wstring>& out)
        {
            if (!IsBareGameLogNameImpl(fileName))
                return false;
            try
            {
                const int byteCount = WideCharToMultiByte(
                    CP_UTF8, 0, fileName, -1, nullptr, 0, nullptr, nullptr);
                if (byteCount <= 1)
                    return false;

                std::string utf8(static_cast<size_t>(byteCount), '\0');
                WideCharToMultiByte(
                    CP_UTF8, 0, fileName, -1, utf8.data(), byteCount, nullptr, nullptr);
                utf8.pop_back();
                const std::string routed = GetGameLogPath(utf8.c_str());

                const int wideCount = MultiByteToWideChar(
                    CP_UTF8, 0, routed.c_str(), -1, nullptr, 0);
                if (wideCount <= 1)
                    return false;

                out.emplace(static_cast<size_t>(wideCount), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, routed.c_str(), -1, out->data(), wideCount);
                out->pop_back();
                return true;
            }
            catch (...)
            {
                out.reset();
                return false;
            }
        }

        template <typename Fn>
        bool ProviderHas(const Provider* provider, Fn Provider::*member, size_t fieldEnd)
        {
            return provider && provider->structSize >= fieldEnd &&
                   (provider->*member) != nullptr;
        }

        // A provider promises not to throw. One that does anyway is treated
        // as having declined, the count is kept for the tests and for a
        // later diagnostic, and the game's CreateFile never sees the throw.
        std::atomic<uint32_t> g_ProviderExceptions{0};

        void NoteProviderException()
        {
            g_ProviderExceptions.fetch_add(1, std::memory_order_relaxed);
        }

        // The caller has matched the whole `68 <string VA> ...` guard first.
        bool PatchPushStringOperand(uintptr_t instructionAddress, const char* replacement)
        {
            if (!replacement)
                return false;

            __try
            {
                auto* instruction = reinterpret_cast<uint8_t*>(instructionAddress);
                auto* operand = reinterpret_cast<uint32_t*>(instruction + 1);

                DWORD oldProtect = 0;
                if (!VirtualProtect(operand, sizeof(*operand), PAGE_EXECUTE_READWRITE, &oldProtect))
                    return false;
                *operand = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(replacement));
                FlushInstructionCache(GetCurrentProcess(), operand, sizeof(*operand));
                DWORD ignored = 0;
                VirtualProtect(operand, sizeof(*operand), oldProtect, &ignored);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        HANDLE WINAPI CreateFileWWrapper(
            LPCWSTR fileName,
            DWORD desiredAccess,
            DWORD shareMode,
            LPSECURITY_ATTRIBUTES securityAttributes,
            DWORD creationDisposition,
            DWORD flagsAndAttributes,
            HANDLE templateFile)
        {
            const PFN_CreateFileW real = g_RealCreateFileW;
            if (!real)
                return INVALID_HANDLE_VALUE;

            // Bootstrap-owned and unconditional: the stock logs have to reach
            // logs\ whether or not OpenShim ever loads. Nothing is allocated
            // unless the name is a stock log; every other open passes the
            // caller's own pointer straight through.
            const wchar_t* path = fileName ? fileName : L"";
            // Defer constructing std::wstring until a bare log name matches:
            // MSVC Debug (_ITERATOR_DEBUG_LEVEL == 2) allocates a container
            // proxy on default construction, which would otherwise allocate on
            // every non-log CreateFile call.
            std::optional<std::wstring> logRouted;
            if (RouteGameLogPath(fileName, logRouted))
                path = logRouted->c_str();

            // One load. Everything below uses this same provider instance.
            const Provider* provider = g_Provider.load(std::memory_order_acquire);

            if (ProviderHas(provider, &Provider::routePathW,
                            offsetof(Provider, routePathW) + sizeof(provider->routePathW)))
            {
                try
                {
                    if (const wchar_t* routed =
                            provider->routePathW(path, desiredAccess, creationDisposition))
                        path = routed;
                }
                catch (...)
                {
                    NoteProviderException();
                }
            }

            const HANDLE handle = real(
                path, desiredAccess, shareMode, securityAttributes,
                creationDisposition, flagsAndAttributes, templateFile);
            const DWORD openError = GetLastError();

            if (handle != INVALID_HANDLE_VALUE &&
                ProviderHas(provider, &Provider::onOpenedW,
                            offsetof(Provider, onOpenedW) + sizeof(provider->onOpenedW)))
            {
                try
                {
                    provider->onOpenedW(handle, fileName ? fileName : L"", path,
                                        desiredAccess, creationDisposition);
                }
                catch (...)
                {
                    NoteProviderException();
                }
            }

            SetLastError(openError);
            return handle;
        }

        HANDLE WINAPI CreateFileAWrapper(
            LPCSTR fileName,
            DWORD desiredAccess,
            DWORD shareMode,
            LPSECURITY_ATTRIBUTES securityAttributes,
            DWORD creationDisposition,
            DWORD flagsAndAttributes,
            HANDLE templateFile)
        {
            const PFN_CreateFileA real = g_RealCreateFileA;
            if (!real)
                return INVALID_HANDLE_VALUE;

            const char* path = fileName ? fileName : "";
            std::optional<std::string> logRouted;
            if (RouteGameLogPath(fileName, logRouted))
                path = logRouted->c_str();

            const Provider* provider = g_Provider.load(std::memory_order_acquire);

            if (ProviderHas(provider, &Provider::routePathA,
                            offsetof(Provider, routePathA) + sizeof(provider->routePathA)))
            {
                try
                {
                    if (const char* routed =
                            provider->routePathA(path, desiredAccess, creationDisposition))
                        path = routed;
                }
                catch (...)
                {
                    NoteProviderException();
                }
            }

            const HANDLE handle = real(
                path, desiredAccess, shareMode, securityAttributes,
                creationDisposition, flagsAndAttributes, templateFile);
            const DWORD openError = GetLastError();

            if (handle != INVALID_HANDLE_VALUE &&
                ProviderHas(provider, &Provider::onOpenedA,
                            offsetof(Provider, onOpenedA) + sizeof(provider->onOpenedA)))
            {
                try
                {
                    provider->onOpenedA(handle, fileName ? fileName : "", path,
                                        desiredAccess, creationDisposition);
                }
                catch (...)
                {
                    NoteProviderException();
                }
            }

            SetLastError(openError);
            return handle;
        }
    }

    bool IsBareGameLogNameW(const wchar_t* fileName)
    {
        return IsBareGameLogNameImpl(fileName);
    }

    bool IsBareGameLogNameA(const char* fileName)
    {
        return IsBareGameLogNameImpl(fileName);
    }

    uint32_t ProviderExceptionCount()
    {
        return g_ProviderExceptions.load(std::memory_order_relaxed);
    }

    bool PatchIATByFuncName(HMODULE targetModule, const char* funcName, void* newFunc, void** oldFunc)
    {
        if (!targetModule || !funcName || !*funcName || !newFunc)
            return false;

        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(targetModule);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;

        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(
            reinterpret_cast<uint8_t*>(targetModule) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;

        const DWORD importRva =
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        if (!importRva)
            return false;

        auto* importDesc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
            reinterpret_cast<uint8_t*>(targetModule) + importRva);
        while (importDesc->Name)
        {
            auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
                reinterpret_cast<uint8_t*>(targetModule) +
                (importDesc->OriginalFirstThunk ? importDesc->OriginalFirstThunk : importDesc->FirstThunk));
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
                reinterpret_cast<uint8_t*>(targetModule) + importDesc->FirstThunk);

            while (origThunk->u1.AddressOfData)
            {
                if (!IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal))
                {
                    auto* importByName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                        reinterpret_cast<uint8_t*>(targetModule) + origThunk->u1.AddressOfData);
                    if (std::strcmp(reinterpret_cast<const char*>(importByName->Name), funcName) == 0)
                    {
                        auto** iatEntry = reinterpret_cast<void**>(&thunk->u1.Function);
                        for (int attempt = 0; attempt < 8; ++attempt)
                        {
                            void* const current = *const_cast<void* volatile*>(iatEntry);
                            if (current == newFunc)
                                return true;
                            const bool publish = oldFunc && *oldFunc == nullptr;
                            if (publish)
                                *oldFunc = current;
                            const IatPatch::SwapResult swap =
                                IatPatch::SwapSlot(iatEntry, current, newFunc);
                            if (swap == IatPatch::SwapResult::Swapped)
                                return true;
                            // Keep it if another thread installed this same hook.
                            if (publish && *const_cast<void* volatile*>(iatEntry) != newFunc)
                                *oldFunc = nullptr;
                            if (swap != IatPatch::SwapResult::Changed)
                                return false;
                        }
                        return false;
                    }
                }

                ++origThunk;
                ++thunk;
            }

            ++importDesc;
        }

        return false;
    }

    bool InstallProvider(const Provider* provider)
    {
        if (!provider || provider->structSize < sizeof(uint32_t))
            return false;
        g_Provider.store(provider, std::memory_order_release);
        return true;
    }

    const Provider* GetProvider()
    {
        return g_Provider.load(std::memory_order_acquire);
    }

    int PatchCreateFileHooksForModule(HMODULE module)
    {
        if (!module)
            return 0;

        int patched = 0;
        patched += PatchIATByFuncName(
            module, "CreateFileW", reinterpret_cast<void*>(CreateFileWWrapper),
            reinterpret_cast<void**>(&g_RealCreateFileW)) ? 1 : 0;
        patched += PatchIATByFuncName(
            module, "CreateFileA", reinterpret_cast<void*>(CreateFileAWrapper),
            reinterpret_cast<void**>(&g_RealCreateFileA)) ? 1 : 0;
        return patched;
    }

    namespace
    {
        struct LogOperandSite
        {
            const char* row;         // early_addresses.ini row: the `68 <string VA> ...` guard
            const char* replacement;
            EarlyAddresses::Entry entry;
        };

        // Push sites of the stock log names in battlezone98redux.exe (GOG
        // and the decrypted Steam image share them): BZOgreLogfile.log,
        // BZLogger.txt, crc32host.log (x2), crc32mission.log. Each write is
        // guarded by the row's whole guard, which starts with the full
        // `68 <expected string VA>` instruction.
        LogOperandSite g_LogOperandSites[] = {
            {"EarlyLogSiteBzOgreLog", g_BzOgreLogPath, {}},
            {"EarlyLogSiteBzLogger", g_BzLoggerPath, {}},
            {"EarlyLogSiteCrc32Host1", g_Crc32HostLogPath, {}},
            {"EarlyLogSiteCrc32Host2", g_Crc32HostLogPath, {}},
            {"EarlyLogSiteCrc32Mission", g_Crc32MissionLogPath, {}},
        };
        constexpr int kLogOperandSiteCount =
            static_cast<int>(sizeof(g_LogOperandSites) / sizeof(g_LogOperandSites[0]));
        bool g_LogOperandApplied[kLogOperandSiteCount] = {};

        // All or nothing: a missing row stands the whole redirect down.
        bool LookupLogOperandSites()
        {
            for (LogOperandSite& site : g_LogOperandSites)
            {
                if (!EarlyAddresses::Lookup(site.row, site.entry) ||
                    site.entry.pattern.size() < 5 || site.entry.pattern[0] != 0x68)
                    return false;
            }
            return true;
        }

        // Imported by the exe from MSVCR120 and called exactly once, by the
        // CRT startup (GOG 0x0083EE7C, `call [0x008696EC]`), right after
        // __security_init_cookie and before _initterm_e/_initterm/WinMain.
        constexpr char kPostDecryptSeamImport[] = "__crtGetShowWindowMode";
        using PFN_CrtGetShowWindowMode = WORD(__cdecl*)();
        PFN_CrtGetShowWindowMode g_RealCrtGetShowWindowMode = nullptr;
        std::atomic<bool> g_PostDecryptSeamArmed{false};
        uintptr_t g_TextBegin = 0;
        uintptr_t g_TextEnd = 0;
        RedirectReporter g_RedirectReporter = nullptr;

        void Report(const char* format, ...)
        {
            if (!g_RedirectReporter)
                return;
            char line[256] = {};
            va_list args;
            va_start(args, format);
            _vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
            va_end(args);
            g_RedirectReporter(line);
        }

        int ApplyPendingLogOperands()
        {
            int applied = 0;
            for (int i = 0; i < kLogOperandSiteCount; ++i)
            {
                if (!g_LogOperandApplied[i])
                {
                    const LogOperandSite& site = g_LogOperandSites[i];
                    g_LogOperandApplied[i] =
                        EarlyAddresses::MatchesAt(site.entry) &&
                        PatchPushStringOperand(site.entry.address, site.replacement);
                }
                applied += g_LogOperandApplied[i] ? 1 : 0;
            }
            return applied;
        }

        bool HasSteamStubSection(HMODULE module)
        {
            const auto* base = reinterpret_cast<const uint8_t*>(module);
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return false;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return false;
            // Scan every section so the .text bounds never depend on where
            // .bind sits in the table.
            bool hasBind = false;
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            {
                if (std::memcmp(section->Name, ".bind\0\0\0", IMAGE_SIZEOF_SHORT_NAME) == 0)
                    hasBind = true;
                if (std::memcmp(section->Name, ".text\0\0\0", IMAGE_SIZEOF_SHORT_NAME) == 0)
                {
                    g_TextBegin = reinterpret_cast<uintptr_t>(base) + section->VirtualAddress;
                    g_TextEnd = g_TextBegin + section->Misc.VirtualSize;
                }
            }
            return hasBind;
        }

        // Runs on the game's main thread. SteamStub jumps to the original
        // entry only after decrypting .text, so a call whose return address
        // lies in .text proves the plaintext is in place; a call from
        // anywhere else (the stub) is forwarded and the seam stays armed.
        WORD __cdecl CrtGetShowWindowModeSeam()
        {
            const PFN_CrtGetShowWindowMode real = g_RealCrtGetShowWindowMode;
            const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
            if (caller >= g_TextBegin && caller < g_TextEnd &&
                g_PostDecryptSeamArmed.exchange(false, std::memory_order_acq_rel))
            {
                const int applied = ApplyPendingLogOperands();
                const bool restored = PatchIATByFuncName(
                    GetModuleHandleW(nullptr), kPostDecryptSeamImport,
                    reinterpret_cast<void*>(real), nullptr);
                if (applied == kLogOperandSiteCount)
                    Report("[LOGREDIRECT] applied post-decrypt: %d/%d log-path operands "
                           "(caller=0x%08X, seam %s)",
                           applied, kLogOperandSiteCount, static_cast<unsigned>(caller),
                           restored ? "removed" : "left in place");
                else if (applied > 0)
                    Report("[LOGREDIRECT] partially applied post-decrypt: %d/%d log-path operands "
                           "(caller=0x%08X, seam %s); unmatched logs stay in the game root",
                           applied, kLogOperandSiteCount, static_cast<unsigned>(caller),
                           restored ? "removed" : "left in place");
                else
                    Report("[LOGREDIRECT] skipped post-decrypt: 0/%d log-path operands "
                           "matched the expected bytes (unknown build); logs stay in the "
                           "game root",
                           kLogOperandSiteCount);
            }
            return real ? real() : static_cast<WORD>(SW_SHOWDEFAULT);
        }
    }

    void ApplyEarlyGameLogHooks(RedirectReporter reporter)
    {
        HMODULE mainModule = GetModuleHandleW(nullptr);
        if (!mainModule)
            return;
        g_RedirectReporter = reporter;

        PatchCreateFileHooksForModule(mainModule);

        // The game truncates BZLogger.txt on launch; keep the last run's copy
        // beside openshim.prev.log so a crash run survives one restart and
        // reaches the troubleshooting bundle. Only the game rotates, as there.
        char exePath[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        const char* exeName = std::strrchr(exePath, '\\');
        exeName = exeName ? exeName + 1 : exePath;
        if (_stricmp(exeName, "battlezone98redux.exe") == 0)
            MoveFileExA(GetGameLogPath("BZLogger.txt").c_str(), GetGameLogPath("BZLogger.prev.txt").c_str(),
                        MOVEFILE_REPLACE_EXISTING);

        // These logger paths are passed as immediate string pointers inside
        // the executable and opened through MSVCR120/MSVCP120's own kernel32
        // imports, so the executable's CreateFile wrappers above never see
        // them. Redirect the operands before the game's entry code runs.
        // GOG's .text is plaintext here. Steam's decrypted .text has the same
        // bytes at the same addresses, but at process attach it is still
        // SteamStub ciphertext, so every guarded write misses and is retried
        // from the post-decrypt CRT-startup seam below.
        // The operand sites are early_addresses.ini rows for this exe's link stamp.
        if (!LookupLogOperandSites())
        {
            Report("[BUILD] Log path redirect (exe operands) stands down: early_addresses.ini has "
                   "no complete set of log-site rows for the exe linked 0x%08X",
                   static_cast<unsigned>(ReferenceBuild::RunningExeStamp()));
            return;
        }
        const int applied = ApplyPendingLogOperands();
        if (applied == kLogOperandSiteCount)
        {
            Report("[LOGREDIRECT] applied early: %d/%d log-path operands at attach",
                   applied, kLogOperandSiteCount);
            return;
        }

        if (!HasSteamStubSection(mainModule))
        {
            Report("[LOGREDIRECT] skipped: only %d/%d log-path operands matched at attach "
                   "and the executable is not SteamStub-packed (unknown build)",
                   applied, kLogOperandSiteCount);
            return;
        }
        if (g_TextBegin == 0 || g_TextEnd <= g_TextBegin)
        {
            Report("[LOGREDIRECT] skipped: SteamStub executable without a .text section");
            return;
        }

        g_PostDecryptSeamArmed.store(true, std::memory_order_release);
        if (!PatchIATByFuncName(mainModule, kPostDecryptSeamImport,
                                reinterpret_cast<void*>(CrtGetShowWindowModeSeam),
                                reinterpret_cast<void**>(&g_RealCrtGetShowWindowMode)) ||
            g_RealCrtGetShowWindowMode == nullptr)
        {
            g_PostDecryptSeamArmed.store(false, std::memory_order_release);
            Report("[LOGREDIRECT] skipped: %d/%d log-path operands at attach (SteamStub .text "
                   "still encrypted) and the %s import slot was not found",
                   applied, kLogOperandSiteCount, kPostDecryptSeamImport);
            return;
        }
        Report("[LOGREDIRECT] deferred: %d/%d log-path operands at attach (SteamStub .text "
               "still encrypted); retrying from the %s post-decrypt seam",
               applied, kLogOperandSiteCount, kPostDecryptSeamImport);
    }
}
