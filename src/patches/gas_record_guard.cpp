#include "gas_record_guard.h"
#include "gas_copy_pool.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include <Windows.h>
#include <atomic>
#include <intrin.h>
#include <cstdint>

// Wraps the GAS sound record creator 0x0043AF00, the only place a sound record
// gets its name and callbacks (called from PlayGlobalSound 0x0043AA30 and
// ShellStartGASEvent 0x0043AAC0). Three fixes, all ship on:
//  - the stock name copy is an unbounded strcpy into the 16-byte field at
//    +0x04; a 32+ character name (Lua StartSound passes any string) lands on
//    the bof/mod callbacks. Names are bounded to 15 characters first. Longer
//    names never loaded reliably anyway: the file layer and the wav cache
//    key on 15-16 characters.
//  - callbacks copied from a bad GAS_CTRL template are cleared, so the
//    per-frame update (0x0043ADEE bof, 0x0043A50C mod) cannot call garbage.
//    Stock never sets bof or mod, so any value there goes; eof (stock sets
//    0x00438530, 0x0043D3E0, 0x0078ED40) is kept only when it points at
//    executable image memory that opens with the 55 8B EC frame prologue
//    every one of those starts with.
//  - the template is copied under SEH first; an unreadable one is replaced
//    by the defaults (NULL) instead of faulting inside the creator after the
//    record is already on the active list.
// OPENSHIM_STOCK_GAS_CREATE=1 leaves the creator alone.
namespace BZROpenShim::Hooks
{
    namespace
    {
        // GAS_OBJECT* __cdecl create(name, owner, ctrl, scratch). Both callers
        // push four arguments (the fourth is 0) and the creator writes the
        // record pointer into the fourth slot, so it must be forwarded.
        using FnCreate = void* (__cdecl*)(const char*, void*, const void*, int);

        // push ebp; mov ebp,esp; sub esp,0x1C: three whole instructions.
        constexpr size_t kDetourLen = 6;
        constexpr int kLogLimit = 16;

        InlineDetour32 g_Detour;
        // Published by InstallInlineDetour32 before the jump goes live.
        void* volatile g_Original = nullptr;
        std::atomic<int> g_TruncatedLogged{ 0 };
        std::atomic<int> g_ClearedLogged{ 0 };

        bool IsExecutableImage(uintptr_t address)
        {
            MEMORY_BASIC_INFORMATION info = {};
            if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info))
                return false;
            if (info.State != MEM_COMMIT || info.Type != MEM_IMAGE || (info.Protect & PAGE_GUARD))
                return false;
            return (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                    PAGE_EXECUTE_WRITECOPY)) != 0;
        }

        // An eof callback must be executable image code that starts like the
        // stock ones: push ebp; mov ebp,esp.
        bool IsPlausibleEof(uintptr_t address)
        {
            if (!IsExecutableImage(address))
                return false;
            __try
            {
                const uint8_t* code = reinterpret_cast<const uint8_t*>(address);
                return code[0] == 0x55 && code[1] == 0x8B && code[2] == 0xEC;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void LogCleared(const uint8_t* record, unsigned mask, const uintptr_t (&cleared)[3], void* creatorCaller)
        {
            const int count = g_ClearedLogged.fetch_add(1) + 1;
            if (count > kLogLimit)
                return;
            // Who started the sound: the creator's exact caller, then a
            // best-effort frame walk (frame pointers may be omitted).
            void* frames[3] = {};
            const USHORT captured = RtlCaptureStackBackTrace(1, 3, frames, nullptr);
            char name[GasRecordGuard::kNameFieldSize] = {};
            std::memcpy(name, record + 4, sizeof(name) - 1);
            Log(L"[SOUND] record guard: cleared bad callback(s) mask=0x%X bof=0x%08X mod=0x%08X eof=0x%08X "
                L"sound=\"%S\" caller=0x%08X walk=0x%08X,0x%08X,0x%08X%s\n",
                mask, static_cast<unsigned>(cleared[0]), static_cast<unsigned>(cleared[1]),
                static_cast<unsigned>(cleared[2]), name,
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(creatorCaller)),
                captured > 0 ? static_cast<unsigned>(reinterpret_cast<uintptr_t>(frames[0])) : 0u,
                captured > 1 ? static_cast<unsigned>(reinterpret_cast<uintptr_t>(frames[1])) : 0u,
                captured > 2 ? static_cast<unsigned>(reinterpret_cast<uintptr_t>(frames[2])) : 0u,
                count == kLogLimit ? L" (further occurrences not logged)" : L"");
        }

        void* __cdecl CreateRecordHook(const char* name, void* owner, const void* ctrl, int scratch)
        {
            char bounded[GasRecordGuard::kNameFieldSize] = {};
            bool truncated = false;
            const char* useName = name;
            __try
            {
                useName = GasRecordGuard::BoundName(name, bounded, truncated);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                // Unreadable name: stock would fault in its strcpy anyway.
                useName = name;
            }
            if (truncated)
            {
                const int count = g_TruncatedLogged.fetch_add(1) + 1;
                if (count <= kLogLimit)
                    Log(L"[SOUND] record guard: sound name longer than 15 chars cut to \"%S\"%s\n", bounded,
                        count == kLogLimit ? L" (further occurrences not logged)" : L"");
            }

            // The creator copies the template after it has allocated the record
            // and pushed it on the active list; an unreadable template faults
            // there and leaves a half-built record behind. Copy it here first
            // and fall back to the defaults (NULL) when it cannot be read.
            uint8_t ctrlCopy[GasRecordGuard::kCtrlSize] = {};
            const void* useCtrl = ctrl;
            bool ctrlUnreadable = false;
            if (ctrl)
            {
                __try
                {
                    std::memcpy(ctrlCopy, ctrl, sizeof(ctrlCopy));
                    useCtrl = ctrlCopy;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    useCtrl = nullptr;
                    ctrlUnreadable = true;
                }
            }
            if (ctrlUnreadable)
            {
                const int count = g_ClearedLogged.fetch_add(1) + 1;
                if (count <= kLogLimit)
                    Log(L"[SOUND] record guard: unreadable sound template 0x%08X replaced by defaults "
                        L"caller=0x%08X%s\n",
                        static_cast<unsigned>(reinterpret_cast<uintptr_t>(ctrl)),
                        static_cast<unsigned>(reinterpret_cast<uintptr_t>(_ReturnAddress())),
                        count == kLogLimit ? L" (further occurrences not logged)" : L"");
            }

            void* record = reinterpret_cast<FnCreate>(g_Original)(useName, owner, useCtrl, scratch);
            if (record)
            {
                uintptr_t cleared[3] = {};
                const unsigned mask = GasRecordGuard::ClearBadCallbacks(
                    static_cast<uint8_t*>(record), IsPlausibleEof, cleared);
                if (mask)
                    LogCleared(static_cast<const uint8_t*>(record), mask, cleared, _ReturnAddress());
            }
            return record;
        }
    }

    void InstallGasRecordGuardIfPossible()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        if (EnvFlagEnabled("OPENSHIM_STOCK_GAS_CREATE"))
        {
            Log(L"[SOUND] record guard: off (OPENSHIM_STOCK_GAS_CREATE)\n");
            return;
        }

        uint32_t create = 0;
        const HookEngine::EngineRow rows[] = {
            { "GasCreateRecord", &create },
        };
        if (!HookEngine::BindEngineRows("Sound record guard", rows))
            return;

        // The row's guard has already verified these bytes.
        const uint8_t* live = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(create));
        if (!InstallInlineDetour32(g_Detour, create, reinterpret_cast<void*>(&CreateRecordHook),
                                   kDetourLen, live, kDetourLen, &g_Original))
        {
            Log(L"[SOUND] record guard: could not detour the record creator at 0x%08X\n", create);
            return;
        }
        Log(L"[SOUND] record guard: on (creator 0x%08X; names bounded to 15 chars, bad callbacks cleared)\n",
            create);
    }
}
