#include "BZROpenShim.h"
#include "autosave.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "openshim_env_config.h"
#include "patcher.h"
#include "shim_log.h"
#include <Windows.h>
#include <cstdint>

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
// OPENSHIM_STOCK_LOG_UNTHROTTLED=1 leaves the stock behaviour alone.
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
            Log(L"[STOCKLOG] Stock log throttle disabled by OPENSHIM_STOCK_LOG_UNTHROTTLED\n");
            return;
        }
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
        Log(L"[STOCKLOG] Stock log throttle: linkcopy=%hs/%hs luasave=%hs\n",
            outOfCopies ? "ok" : "mismatch", nullGo ? "ok" : "mismatch",
            luaSave ? "ok" : "mismatch");
    }

    long TakeQuietedLuaSaveLogLines()
    {
        return InterlockedExchange(&g_QuietedLuaSaveLines, 0);
    }
}
