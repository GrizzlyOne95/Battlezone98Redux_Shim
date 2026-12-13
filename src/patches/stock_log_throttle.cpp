#include "BZROpenShim.h"
#include "autosave.h"
#include "bootstrap_file_io.h"
#include "bzr_hooks_internal.h"
#include "file_io_hooks.h"
#include "hook_engine.h"
#include "openshim_env_config.h"
#include "patcher.h"
#include "shim_log.h"
#include "stock_log_repeat_policy.h"
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cwctype>

// The stock BZLogger.txt stream is unitbuf and every line also calls
// ostream::flush, so each line is one synchronous WriteFile on the game
// thread. LinkCopy (GAS, the sound layer) takes one of 100 playing-sound
// copies; in a big fight the pool runs dry and every sound that cannot start
// logs "LinkCopy out of copies": 36k lines in a 60 s 80-craft firing run,
// and 46-69 ms frames blocked in WriteFile. The sound is dropped either way;
// gas_copy_pool.cpp enlarges the pool, and this rate-limits the two LinkCopy
// log calls for whatever still runs it dry: the first line is logged as
// before, later ones as one count every 10 s.
//
// SaveGame also prints the mission's whole Lua Save() state, one token per
// BzrNetLogger call (LuaSaveTableWriter and LuaSaveWriter): about 2,500 lines
// and 170 ms of a 250 ms Mars 2 autosave, each going through
// OutputDebugStringA, the console and BZLogger. During an OpenShim autosave or
// QuickSave those calls are skipped; menu and mission saves still log.
//
// Every other repeated BZLogger.txt line is limited at the msvcr120!WriteFile
// sink for the BZLogger.txt handle. Both StockLogWriteLine (0x0081E1E0) and
// the 107 direct FUN_0081e660() std::ostream callers (including all three Ogre
// Rendering Exception Seen* catch handlers) write through that one unbuffered
// std::fstream. The first copy is written, identical repeats within 5 s are
// counted, and the next copy after that writes a "<line> xN in the last Ss"
// summary first. Any written line also writes the summaries of other lines
// whose window has expired, so a burst that never returns is still counted.
// Rules live in include/stock_log_repeat_policy.h.
//
// [Fixes] StockLogThrottle = 0 or OPENSHIM_STOCK_LOG_UNTHROTTLED=1 leaves the
// stock behaviour alone.
namespace BZROpenShim::Hooks
{
    namespace
    {
        using FnLogger = void(__cdecl*)(const char* fmt, ...);

        constexpr ULONGLONG kRateLimitReportMs = 10000;

        uint32_t g_LoggerAddr = 0;
        uint32_t g_OutOfCopiesCallAddr = 0;
        uint32_t g_NullGoCallAddr = 0;
        uint32_t g_LuaSaveTableWriterAddr = 0;
        uint32_t g_LuaSaveWriterAddr = 0;

        // BzrNetLogger calls inside the two Lua save writers, as offsets from
        // each function's start (see their patches.json rows).
        constexpr uint16_t kLuaSaveTableWriterLogCalls[] = {
            0x080, 0x0D3, 0x113, 0x15C, 0x1A4, 0x249, 0x27E,
            0x2A1, 0x2E8, 0x30B, 0x3ED, 0x4E8, 0x51F,
        };
        constexpr uint16_t kLuaSaveWriterLogCalls[] = { 0x119, 0x15C };

        volatile LONG g_QuietedLuaSaveLines = 0;

        using PFN_WriteFile = BOOL(WINAPI*)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
        PFN_WriteFile g_RealWriteFile = nullptr;
        std::atomic<HANDLE> g_BzLoggerHandle{ nullptr };
        std::atomic<HANDLE> g_LastNonLoggerHandle{ nullptr };
        SRWLOCK g_RepeatLock = SRWLOCK_INIT;
        StockLogRepeatPolicy::RepeatTable g_RepeatTable;
        StockLogRepeatPolicy::StreamLineLimiter g_StreamLimiter;

        bool g_Installed = false;

        struct RateLimitedLine
        {
            const char* label;
            volatile LONG pending;
            volatile LONG64 lastReportMs;
        };
        RateLimitedLine g_OutOfCopiesLine = { "LinkCopy out of copies", 0, 0 };
        RateLimitedLine g_NullGoLine = { "LinkCopy with NULL go", 0, 0 };

        void ReportRateLimited(RateLimitedLine& line, const char* fmt)
        {
            InterlockedIncrement(&line.pending);
            const ULONGLONG now = GetTickCount64();
            const LONG64 last = line.lastReportMs;
            if (last != 0 && now - static_cast<ULONGLONG>(last) < kRateLimitReportMs)
                return;
            if (InterlockedCompareExchange64(&line.lastReportMs, static_cast<LONG64>(now), last) != last)
                return;
            const LONG count = InterlockedExchange(&line.pending, 0);
            const FnLogger logger = reinterpret_cast<FnLogger>(g_LoggerAddr);
            if (last == 0)
                logger(fmt);
            else
                logger("%s x%ld in the last %llus (OpenShim rate-limits this line)\n",
                       line.label, count, (now - static_cast<ULONGLONG>(last)) / 1000);
        }

        void __cdecl LinkCopyOutOfCopiesLogHook(const char* fmt)
        {
            ReportRateLimited(g_OutOfCopiesLine, fmt);
        }

        void __cdecl LinkCopyNullGoLogHook(const char* fmt)
        {
            ReportRateLimited(g_NullGoLine, fmt);
        }

        bool __cdecl QuietLuaSaveLine()
        {
            if (!IsOpenShimSaveInProgress())
                return false;
            InterlockedIncrement(&g_QuietedLuaSaveLines);
            return true;
        }

        // The logger is cdecl varargs (caller cleans), so the thunk either
        // returns at once or jumps to it with the caller's frame untouched.
        __declspec(naked) void LuaSaveLogThunk()
        {
            __asm
            {
                call QuietLuaSaveLine
                test al, al
                jnz quiet
                jmp dword ptr [g_LoggerAddr]
            quiet:
                ret
            }
        }

        // g_RepeatTable adapter for StreamLineLimiter. Caller holds g_RepeatLock.
        struct RepeatTableAdapter
        {
            StockLogRepeatPolicy::Decision Decide(const char* line, StockLogRepeatPolicy::SummaryLine* out,
                                                  size_t max, size_t& count)
            {
                const ULONGLONG now = GetTickCount64();
                const StockLogRepeatPolicy::Decision decision = g_RepeatTable.Observe(line, now);
                count = decision.write ? g_RepeatTable.CollectExpired(now, out, max) : 0;
                return decision;
            }

            void Uncount(const char* line)
            {
                g_RepeatTable.Uncount(line);
            }
        };

        bool IsBzLoggerPathSuffix(const wchar_t* path, DWORD len)
        {
            constexpr wchar_t kSuffix[] = L"bzlogger.txt";
            constexpr DWORD kSuffixLen = static_cast<DWORD>(_countof(kSuffix) - 1);
            if (!path || len < kSuffixLen)
                return false;
            if (len > kSuffixLen)
            {
                const wchar_t sep = path[len - kSuffixLen - 1];
                if (sep != L'\\' && sep != L'/')
                    return false;
            }
            for (DWORD i = 0; i < kSuffixLen; ++i)
            {
                if (std::towlower(path[len - kSuffixLen + i]) != kSuffix[i])
                    return false;
            }
            return true;
        }

        bool ProbeIsBzLoggerHandle(HANDLE hFile)
        {
            if (!hFile || hFile == INVALID_HANDLE_VALUE)
                return false;
            if (GetFileType(hFile) != FILE_TYPE_DISK)
                return false;
            wchar_t pathBuf[512];
            const DWORD n = GetFinalPathNameByHandleW(hFile, pathBuf, _countof(pathBuf), FILE_NAME_NORMALIZED);
            if (n == 0 || n >= _countof(pathBuf))
                return false;
            return IsBzLoggerPathSuffix(pathBuf, n);
        }

        bool WriteAllRaw(HANDLE hFile, const char* data, size_t len, DWORD& failError)
        {
            size_t done = 0;
            while (done < len)
            {
                DWORD chunk = static_cast<DWORD>(len - done);
                DWORD wrote = 0;
                if (!g_RealWriteFile(hFile, data + done, chunk, &wrote, nullptr) || wrote == 0)
                {
                    failError = GetLastError();
                    return false;
                }
                done += wrote;
            }
            return true;
        }

        BOOL WINAPI Hooked_WriteFile(
            HANDLE hFile,
            LPCVOID lpBuffer,
            DWORD nNumberOfBytesToWrite,
            LPDWORD lpNumberOfBytesWritten,
            LPOVERLAPPED lpOverlapped)
        {
            const PFN_WriteFile real = g_RealWriteFile;
            if (!real)
                return FALSE;

            HANDLE target = g_BzLoggerHandle.load(std::memory_order_acquire);
            if (target == nullptr)
            {
                if (lpOverlapped == nullptr && lpBuffer != nullptr && nNumberOfBytesToWrite > 0 &&
                    hFile != g_LastNonLoggerHandle.load(std::memory_order_relaxed))
                {
                    if (ProbeIsBzLoggerHandle(hFile))
                    {
                        HANDLE expected = nullptr;
                        if (g_BzLoggerHandle.compare_exchange_strong(expected, hFile, std::memory_order_acq_rel))
                            Log(L"[STOCKLOG] Repeat limiter attached to BZLogger.txt handle=0x%p\n", hFile);
                        target = g_BzLoggerHandle.load(std::memory_order_acquire);
                    }
                    else
                    {
                        g_LastNonLoggerHandle.store(hFile, std::memory_order_relaxed);
                    }
                }
            }

            if (target == nullptr || hFile != target || lpOverlapped != nullptr ||
                lpBuffer == nullptr || nNumberOfBytesToWrite == 0)
            {
                return real(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
            }

            bool writeOk = true;
            DWORD failError = ERROR_SUCCESS;
            AcquireSRWLockExclusive(&g_RepeatLock);
            RepeatTableAdapter table;
            g_StreamLimiter.Feed(
                static_cast<const char*>(lpBuffer),
                static_cast<size_t>(nNumberOfBytesToWrite),
                table,
                [hFile, &writeOk, &failError](const char* out, size_t outLen) {
                    if (writeOk && !WriteAllRaw(hFile, out, outLen, failError))
                        writeOk = false;
                });
            ReleaseSRWLockExclusive(&g_RepeatLock);

            if (!writeOk)
            {
                if (lpNumberOfBytesWritten)
                    *lpNumberOfBytesWritten = 0;
                SetLastError(failError);
                return FALSE;
            }
            if (lpNumberOfBytesWritten)
                *lpNumberOfBytesWritten = nNumberOfBytesToWrite;
            return TRUE;
        }

        void OnHandleClosing(void* rawHandle)
        {
            const HANDLE handle = static_cast<HANDLE>(rawHandle);
            if (!handle || handle == INVALID_HANDLE_VALUE)
                return;
            if (g_LastNonLoggerHandle.load(std::memory_order_relaxed) == handle)
                g_LastNonLoggerHandle.store(nullptr, std::memory_order_relaxed);
            if (g_BzLoggerHandle.load(std::memory_order_acquire) != handle)
                return;

            AcquireSRWLockExclusive(&g_RepeatLock);
            if (g_BzLoggerHandle.load(std::memory_order_relaxed) == handle)
            {
                if (g_RealWriteFile)
                {
                    RepeatTableAdapter table;
                    DWORD ignoredError = ERROR_SUCCESS;
                    g_StreamLimiter.Flush(table, [handle, &ignoredError](const char* out, size_t outLen) {
                        WriteAllRaw(handle, out, outLen, ignoredError);
                    });
                }
                g_BzLoggerHandle.store(nullptr, std::memory_order_release);
            }
            ReleaseSRWLockExclusive(&g_RepeatLock);
        }

        bool InstallRepeatLimiter()
        {
            HMODULE gameCrt = GetModuleHandleW(L"msvcr120.dll");
            if (!gameCrt)
            {
                Log(L"[STOCKLOG] Repeat limiter not installed: msvcr120.dll not loaded\n");
                return false;
            }
            if (!BootstrapFileIo::PatchIATByFuncName(
                    gameCrt, "WriteFile",
                    reinterpret_cast<void*>(&Hooked_WriteFile),
                    reinterpret_cast<void**>(&g_RealWriteFile)))
            {
                Log(L"[STOCKLOG] Repeat limiter not installed: msvcr120.dll WriteFile IAT entry not found\n");
                return false;
            }
            SetCloseHandleObserver(&OnHandleClosing);
            Log(L"[STOCKLOG] Repeat limiter installed on msvcr120.dll!WriteFile sink (window %llu ms, %u keys)\n",
                static_cast<unsigned long long>(StockLogRepeatPolicy::kWindowMs),
                static_cast<unsigned>(StockLogRepeatPolicy::kMaxKeys));
            return true;
        }

        struct LogCallSites
        {
            uint32_t function;
            const uint16_t* offsets;
            size_t count;
        };

        // All or nothing: a site that does not call the logger restores the
        // ones already redirected.
        bool RedirectLuaSaveLogCalls()
        {
            const LogCallSites groups[] = {
                { g_LuaSaveTableWriterAddr, kLuaSaveTableWriterLogCalls, _countof(kLuaSaveTableWriterLogCalls) },
                { g_LuaSaveWriterAddr, kLuaSaveWriterLogCalls, _countof(kLuaSaveWriterLogCalls) },
            };
            uintptr_t done[_countof(kLuaSaveTableWriterLogCalls) + _countof(kLuaSaveWriterLogCalls)] = {};
            size_t doneCount = 0;
            const uintptr_t thunk = reinterpret_cast<uintptr_t>(&LuaSaveLogThunk);
            for (const LogCallSites& group : groups)
            {
                for (size_t i = 0; i < group.count; ++i)
                {
                    const uintptr_t site = group.function + group.offsets[i];
                    if (!RedirectCallTarget(site, g_LoggerAddr, thunk))
                    {
                        while (doneCount > 0)
                            RedirectCallTarget(done[--doneCount], thunk, g_LoggerAddr);
                        return false;
                    }
                    done[doneCount++] = site;
                }
            }
            return true;
        }
    }

    void InstallStockLogThrottleIfPossible()
    {
        if (g_Installed)
            return;
        if (EnvFlagEnabled("OPENSHIM_STOCK_LOG_UNTHROTTLED"))
        {
            g_Installed = true;
            Log(L"[STOCKLOG] Stock log throttle disabled ([Fixes] StockLogThrottle = 0 or OPENSHIM_STOCK_LOG_UNTHROTTLED)\n");
            return;
        }
        // Independent of the rows below: either half installs without the other.
        static const bool s_repeats = InstallRepeatLimiter();
        static const bool s_bound = [] {
            const HookEngine::EngineRow rows[] = {
                { "BzrNetLogger", &g_LoggerAddr },
                { "LinkCopyOutOfCopiesLogCall", &g_OutOfCopiesCallAddr },
                { "LinkCopyNullGoLogCall", &g_NullGoCallAddr },
                { "LuaSaveTableWriter", &g_LuaSaveTableWriterAddr },
                { "LuaSaveWriter", &g_LuaSaveWriterAddr },
            };
            return HookEngine::BindEngineRows("Stock log throttle", rows);
        }();
        g_Installed = true;
        if (!s_bound)
            return;

        const bool outOfCopies = RedirectCallTarget(
            g_OutOfCopiesCallAddr, g_LoggerAddr,
            reinterpret_cast<uintptr_t>(&LinkCopyOutOfCopiesLogHook));
        const bool nullGo = RedirectCallTarget(
            g_NullGoCallAddr, g_LoggerAddr,
            reinterpret_cast<uintptr_t>(&LinkCopyNullGoLogHook));
        const bool luaSave = RedirectLuaSaveLogCalls();
        Log(L"[STOCKLOG] Stock log throttle: linkcopy=%hs/%hs luasave=%hs repeats=%hs\n",
            outOfCopies ? "ok" : "mismatch", nullGo ? "ok" : "mismatch",
            luaSave ? "ok" : "mismatch", s_repeats ? "ok" : "mismatch");
    }

    long TakeQuietedLuaSaveLogLines()
    {
        return InterlockedExchange(&g_QuietedLuaSaveLines, 0);
    }
}
