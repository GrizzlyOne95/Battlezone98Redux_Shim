#include "bzr_hooks_internal.h"
#include "coop_gameplay_gate.h"
#include "hook_engine.h"
#include "openshim_env_config.h"
#include "patcher.h"
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

// AttackTask::DoState (0x00478A50) starts every call by asking
// UnitTask::NearestVehicle (0x00463FC0) for the closest vehicle to its craft
// and storing the answer in the task's avoidObj (+0x7C). That scan walks the
// whole object list and is a third of AttackTask's cost (0.27 of 0.75 ms a
// frame at 80 craft), but the answer is read only by DoGoto, DoFollow and
// UpdateSpecial, and most combat states call none of them that frame.
//
// OPENSHIM_AI_LAZY_NEAREST=1 defers the scan: the prolog call stores null and
// remembers its arguments, and the scan runs with those same arguments when
// one of the three readers is about to run. Exactness rests on three facts,
// checked against the GOG image (see
// reverse_engineering/notes/attacktask_exact_optimisation_20261021.md):
//  - every path from DoState's entry to a reader passes the prolog call;
//  - avoidObj is read only by those three UnitTask methods, and every call
//    of them on an AttackTask is one of the five sites patched here, all
//    inside DoState, so an unresolved null is never read;
//  - NearestVehicle is pure (no RNG, no writes), and nothing between the
//    prolog and DoGoto/DoFollow moves an object or edits the object list.
// UpdateSpecial runs after UpdateWeapon has fired, so a call whose task has a
// special weapon (+0xB8, the only case where UpdateSpecial reads avoidObj)
// keeps the stock eager scan.
//
// Laziness is SinglePlayer-tier: it stands down in a network game.
// OPENSHIM_AI_LAZY_NEAREST=verify keeps the stock eager scan and re-runs it
// at every reader, counting answers that differ, to test the third fact live.
namespace BZROpenShim::Hooks
{
    namespace
    {
        using FnNearestVehicle = void*(__cdecl*)(void* craft, const void* position);

        enum class LazyNearestMode
        {
            Off,
            Lazy,
            Verify,
        };

        enum ReaderSite
        {
            kReaderDoGoto,
            kReaderDoFollow,
            kReaderUpdateSpecial,
            kReaderSiteCount,
        };
        // The thunks push these as literals.
        static_assert(kReaderDoGoto == 0 && kReaderDoFollow == 1 && kReaderUpdateSpecial == 2,
                      "reader site numbering is baked into the thunks");

        constexpr size_t kTaskAvoidObjOffset = 0x7C;
        constexpr size_t kTaskSpecialWeaponOffset = 0xB8;
        constexpr ULONGLONG kReportIntervalMs = 5000;

        LazyNearestMode g_Mode = LazyNearestMode::Off;
        std::atomic<bool> g_LazyActive{ false };
        bool g_Installed = false;

        uintptr_t g_NearestVehicleAddr = 0;
        uintptr_t g_DoGotoAddr = 0;
        uintptr_t g_DoFollowAddr = 0;
        uintptr_t g_UpdateSpecialAddr = 0;
        uint32_t g_ObjectListGlobal = 0;
        InlineDetour32 g_NearestVehicleDetour = {};
        void* volatile g_NearestVehicleTrampoline = nullptr;

        // Per-AI-pass prefiltered vehicle snapshot (Candidate B): built once per
        // frame on the first NearestVehicle call and invalidated immediately if
        // GameObject::objectList changes (begin/end pointers differ) or a new
        // frame starts. Keeps exact objectList order and float32 evaluation order.
        struct VehicleSnap
        {
            void* obj;
            uint32_t sig;
            float x;
            float y;
            float z;
        };

        constexpr size_t kGameObjectInterfaceOffset = 0x18;
        constexpr size_t kGameObjectIsCargoOffset = 0x9C;
        constexpr size_t kGameObjectClassSigOffset = 0x14;
        constexpr size_t kGameObjectClassCatOffset = 0x1C;
        constexpr uint32_t kSigTug = 0x54554700u;   // 'TUG\0'
        constexpr uint32_t kSigRecy = 0x52435943u;  // 'RCYC'
        constexpr uint32_t kSigTorp = 0x544F5250u;  // 'TORP'
        constexpr size_t kMaxObjectListEntries = 16384;
        constexpr size_t kMaxCachedVehicles = 4096;

        using FnObjGetClass = const uint8_t*(__thiscall*)(void* iface);
        using FnObjGetPosition = const float*(__thiscall*)(void* iface);

        uint64_t g_FrameEpoch = 1;
        uint64_t g_CacheEpoch = 0;
        const void* g_CacheVec = nullptr;
        void* const* g_CacheFirst = nullptr;
        void* const* g_CacheLast = nullptr;
        bool g_CacheValid = false;
        bool g_CacheHasTug = false;
        VehicleSnap g_VehicleCache[kMaxCachedVehicles] = {};
        size_t g_VehicleCacheCount = 0;

        // DoState is not re-entrant and runs on the game thread only, so one
        // record is enough: the prolog arguments of the call in progress.
        struct PendingScan
        {
            uint8_t* task;
            void* craft;
            const void* position;
            // True when the prolog skipped the scan and left avoidObj for the
            // first reader to fill. False for a Verify-mode record.
            bool deferred;
        };
        PendingScan g_Pending = {};

        struct Counters
        {
            unsigned long eager;
            unsigned long deferred;
            unsigned long resolved[kReaderSiteCount];
            unsigned long verified;
            unsigned long mismatched[kReaderSiteCount];
            unsigned long cacheRebuilds;
            unsigned long cacheHits;
            unsigned long cacheMismatches;
        };
        Counters g_Counters = {};
        ULONGLONG g_WindowStartMs = 0;

        bool TryRebuildVehicleCacheRaw(const uint8_t* vec, void* const* first, void* const* last)
        {
            __try
            {
                const size_t count = static_cast<size_t>(last - first);
                size_t outCount = 0;
                bool hasTug = false;
                for (size_t i = 0; i < count; ++i)
                {
                    uint8_t* const obj = static_cast<uint8_t*>(first[i]);
                    if (!obj)
                        continue;
                    if (obj[kGameObjectIsCargoOffset] != 0)
                        continue;

                    void* const iface = obj + kGameObjectInterfaceOffset;
                    const uintptr_t* const vtbl = *reinterpret_cast<const uintptr_t* const*>(iface);
                    if (!vtbl)
                        continue;
                    const auto getClass = reinterpret_cast<FnObjGetClass>(vtbl[0]);
                    const uint8_t* const cls = getClass(iface);
                    if (!cls)
                        continue;

                    const uint32_t sig = *reinterpret_cast<const uint32_t*>(cls + kGameObjectClassSigOffset);
                    const int32_t cat = *reinterpret_cast<const int32_t*>(cls + kGameObjectClassCatOffset);
                    if (cat == 5 || cat == 7 || cat == 2 || cat == 10)
                        continue;
                    if (cat == 3 && sig != kSigTorp)
                        continue;

                    const auto getPosition = reinterpret_cast<FnObjGetPosition>(vtbl[3]);
                    const float* const pos = getPosition(iface);
                    if (!pos)
                        continue;

                    if (outCount >= kMaxCachedVehicles)
                    {
                        g_VehicleCacheCount = 0;
                        g_CacheValid = false;
                        return false;
                    }
                    g_VehicleCache[outCount++] = VehicleSnap{ obj, sig, pos[0], pos[1], pos[2] };
                    if (sig == kSigTug)
                        hasTug = true;
                }
                g_VehicleCacheCount = outCount;
                g_CacheEpoch = g_FrameEpoch;
                g_CacheVec = vec;
                g_CacheFirst = first;
                g_CacheLast = last;
                g_CacheHasTug = hasTug;
                g_CacheValid = true;
                ++g_Counters.cacheRebuilds;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_VehicleCacheCount = 0;
                g_CacheValid = false;
                return false;
            }
        }

        bool TryEnsureVehicleCache()
        {
            if (!g_ObjectListGlobal)
                return false;
            const uint8_t* vec = nullptr;
            void* const* first = nullptr;
            void* const* last = nullptr;
            __try
            {
                vec = *reinterpret_cast<const uint8_t* const*>(static_cast<uintptr_t>(g_ObjectListGlobal));
                if (!vec)
                    return false;
                first = *reinterpret_cast<void* const* const*>(vec);
                last = *reinterpret_cast<void* const* const*>(vec + 4);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!first || last < first || static_cast<size_t>(last - first) > kMaxObjectListEntries)
                return false;

            if (g_CacheValid &&
                g_CacheEpoch == g_FrameEpoch &&
                g_CacheVec == vec &&
                g_CacheFirst == first &&
                g_CacheLast == last)
            {
                ++g_Counters.cacheHits;
                return true;
            }
            return TryRebuildVehicleCacheRaw(vec, first, last);
        }

        bool TryReadCraftSig(void* craft, uint32_t& outSig)
        {
            if (!craft)
                return false;
            __try
            {
                void* const iface = static_cast<uint8_t*>(craft) + kGameObjectInterfaceOffset;
                const uintptr_t* const vtbl = *reinterpret_cast<const uintptr_t* const*>(iface);
                if (!vtbl)
                    return false;
                const uint8_t* const cls = reinterpret_cast<FnObjGetClass>(vtbl[0])(iface);
                if (!cls)
                    return false;
                outSig = *reinterpret_cast<const uint32_t*>(cls + kGameObjectClassSigOffset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        FnNearestVehicle StockNearestVehicle()
        {
            return reinterpret_cast<FnNearestVehicle>(
                g_NearestVehicleTrampoline ? reinterpret_cast<uintptr_t>(g_NearestVehicleTrampoline)
                                           : g_NearestVehicleAddr);
        }

        void* NearestVehicleFast(void* craft, const void* position)
        {
            const FnNearestVehicle stockNearest = StockNearestVehicle();
            if (!position || !TryEnsureVehicleCache())
                return stockNearest(craft, position);

            bool craftIsRecy = false;
            if (g_CacheHasTug && craft)
            {
                uint32_t craftSig = 0;
                if (!TryReadCraftSig(craft, craftSig))
                    return stockNearest(craft, position);
                craftIsRecy = (craftSig == kSigRecy);
            }

            const float* const pos = static_cast<const float*>(position);
            const float px = pos[0];
            const float py = pos[1];
            const float pz = pos[2];
            float bestDist = 1e30f;
            void* bestObj = nullptr;

            const size_t count = g_VehicleCacheCount;
            const VehicleSnap* const entries = g_VehicleCache;
            for (size_t i = 0; i < count; ++i)
            {
                const VehicleSnap& e = entries[i];
                if (e.obj == craft)
                    continue;
                if (craftIsRecy && e.sig == kSigTug)
                    continue;
                if (g_CacheHasTug && static_cast<const uint8_t*>(e.obj)[kGameObjectIsCargoOffset] != 0)
                    continue;
                const float dx = px - e.x;
                const float dy = py - e.y;
                const float dz = pz - e.z;
                const float d2 = (dx * dx + dy * dy) + dz * dz;
                if (d2 < bestDist)
                {
                    bestDist = d2;
                    bestObj = e.obj;
                }
            }
            return bestObj;
        }

        void* ReadTaskPointer(const uint8_t* task, size_t offset)
        {
            void* value = nullptr;
            std::memcpy(&value, task + offset, sizeof(value));
            return value;
        }

        void MaybeReport()
        {
            if (g_Mode != LazyNearestMode::Verify)
                return;
            const ULONGLONG now = GetTickCount64();
            if (!g_WindowStartMs)
                g_WindowStartMs = now;
            if (now - g_WindowStartMs < kReportIntervalMs)
                return;
            const Counters& c = g_Counters;
            Log(L"[AILAZY] verify window=%llums prologs=%lu checks=%lu mismatches goto=%lu follow=%lu special=%lu cacheMismatches=%lu\n",
                now - g_WindowStartMs, c.eager, c.verified,
                c.mismatched[kReaderDoGoto], c.mismatched[kReaderDoFollow],
                c.mismatched[kReaderUpdateSpecial], c.cacheMismatches);
            g_Counters = {};
            g_WindowStartMs = now;
        }

        // Global UnitTask::NearestVehicle detour: accelerates every UnitTask
        // subclass (Goto, Follow, Defend, Hunt, Patrol, Scavenger, Recycle, and
        // eager AttackTask calls) with the verified per-frame vehicle cache.
        void* __cdecl NearestVehicleDetourHook(void* craft, const void* position)
        {
            // g_LazyActive already folds in Sim(mode==Lazy): SP -> local mode,
            // co-op -> host bit. A guest with local Off must still go lazy.
            if (g_LazyActive.load(std::memory_order_relaxed))
                return NearestVehicleFast(craft, position);
            return StockNearestVehicle()(craft, position);
        }

        // Replaces the prolog's call; its return value is what DoState
        // stores in avoidObj.
        void* __cdecl NearestVehicleProlog(void* craft, const void* position, uint8_t* task)
        {
            MaybeReport();
            const FnNearestVehicle nearest = StockNearestVehicle();
            if (g_LazyActive.load(std::memory_order_relaxed) &&
                !ReadTaskPointer(task, kTaskSpecialWeaponOffset))
            {
                g_Pending = { task, craft, position, true };
                ++g_Counters.deferred;
                return nullptr;
            }
            ++g_Counters.eager;
            g_Pending = g_Mode == LazyNearestMode::Verify
                            ? PendingScan{ task, craft, position, false }
                            : PendingScan{};
            return g_LazyActive.load(std::memory_order_relaxed)
                       ? NearestVehicleFast(craft, position)
                       : nearest(craft, position);
        }

        void __cdecl BeforeAvoidObjReader(uint8_t* task, int site)
        {
            if (!task || task != g_Pending.task)
                return;
            const FnNearestVehicle nearest = StockNearestVehicle();
            // A deferred scan must be resolved here even in Verify mode: a
            // co-op guest in Verify follows the host's mask, the prolog then
            // returned null, and skipping the fill would leave avoidObj empty.
            if (g_Mode == LazyNearestMode::Verify && !g_Pending.deferred)
            {
                ++g_Counters.verified;
                void* const eagerVal = ReadTaskPointer(task, kTaskAvoidObjOffset);
                if (nearest(g_Pending.craft, g_Pending.position) != eagerVal)
                {
                    ++g_Counters.mismatched[site];
                }
                if (NearestVehicleFast(g_Pending.craft, g_Pending.position) != eagerVal)
                {
                    ++g_Counters.cacheMismatches;
                }
                return;
            }
            // UpdateSpecial reads avoidObj only with a special weapon, which
            // the prolog already sent down the eager path.
            if (site == kReaderUpdateSpecial && !ReadTaskPointer(task, kTaskSpecialWeaponOffset))
                return;
            void* value = NearestVehicleFast(g_Pending.craft, g_Pending.position);
            std::memcpy(task + kTaskAvoidObjOffset, &value, sizeof(value));
            ++g_Counters.resolved[site];
            g_Pending = {};
        }

        // The prolog call site pushes (position, craft) and keeps the task at
        // [ebp-4] of DoState's frame (the verified bytes before the call).
        __declspec(naked) void NearestVehiclePrologThunk()
        {
            __asm
            {
                mov eax, [ebp - 4]
                push eax                        // task
                push dword ptr [esp + 0x0C]     // position
                push dword ptr [esp + 0x0C]     // craft
                call NearestVehicleProlog
                add esp, 0x0C
                ret
            }
        }

        // Reader call sites: thiscall, task in ecx, no stack arguments.
        __declspec(naked) void DoGotoThunk()
        {
            __asm
            {
                push ecx
                push 0                   // kReaderDoGoto
                push ecx
                call BeforeAvoidObjReader
                add esp, 8
                pop ecx
                jmp dword ptr [g_DoGotoAddr]
            }
        }

        __declspec(naked) void DoFollowThunk()
        {
            __asm
            {
                push ecx
                push 1                   // kReaderDoFollow
                push ecx
                call BeforeAvoidObjReader
                add esp, 8
                pop ecx
                jmp dword ptr [g_DoFollowAddr]
            }
        }

        __declspec(naked) void UpdateSpecialThunk()
        {
            __asm
            {
                push ecx
                push 2                   // kReaderUpdateSpecial
                push ecx
                call BeforeAvoidObjReader
                add esp, 8
                pop ecx
                jmp dword ptr [g_UpdateSpecialAddr]
            }
        }

        LazyNearestMode ReadMode()
        {
            char value[16] = {};
            const DWORD len = GetEnvironmentVariableA("OPENSHIM_AI_LAZY_NEAREST", value, sizeof(value));
            if (len == 0 || len >= sizeof(value))
                return LazyNearestMode::Lazy;
            if (_stricmp(value, "verify") == 0)
                return LazyNearestMode::Verify;
            if (strcmp(value, "0") == 0 || _stricmp(value, "off") == 0 || _stricmp(value, "false") == 0)
                return LazyNearestMode::Off;
            if (strcmp(value, "1") == 0 || _stricmp(value, "on") == 0 || _stricmp(value, "true") == 0)
                return LazyNearestMode::Lazy;
            return LazyNearestMode::Lazy;
        }
    }

    void AttackTaskLazyNearestRenderFrameTick()
    {
        ++g_FrameEpoch;
        g_CacheValid = false;
    }

    void RefreshAttackTaskLazyNearestState()
    {
        g_CacheValid = false;
        // Co-op guests follow the host's mask: install lazily when it turns
        // the feature on even if the local mode is Off.
        if (!g_Installed && g_Mode == LazyNearestMode::Off &&
            CoopGameplay::Sim(false, CoopGameplay::AttackTaskLazyNearest))
            InstallAttackTaskLazyNearestIfRequested();
        g_LazyActive.store(g_Installed && CoopGameplay::Sim(g_Mode == LazyNearestMode::Lazy,
                                                            CoopGameplay::AttackTaskLazyNearest),
                           std::memory_order_relaxed);
    }

    void InstallAttackTaskLazyNearestIfRequested()
    {
        static bool s_done = false;
        if (s_done)
            return;
        s_done = true;
        g_Mode = ReadMode();
        // Install even when Off: a co-op guest follows the host's mask via
        // Refresh (g_LazyActive gates the hooks).

        uint32_t nearest = 0, doGoto = 0, doFollow = 0, updateSpecial = 0;
        uint32_t prologSite = 0, gotoA = 0, gotoB = 0, gotoC = 0, followSite = 0, specialSite = 0;
        const HookEngine::EngineRow rows[] = {
            { "UnitTaskNearestVehicle", &nearest },
            { "UnitTaskDoGoto", &doGoto },
            { "UnitTaskDoFollow", &doFollow },
            { "UnitTaskUpdateSpecial", &updateSpecial },
            { "AttackTaskNearestVehicleCall", &prologSite },
            { "AttackTaskDoGotoCallA", &gotoA },
            { "AttackTaskDoGotoCallB", &gotoB },
            { "AttackTaskDoGotoCallC", &gotoC },
            { "AttackTaskDoFollowCall", &followSite },
            { "AttackTaskUpdateSpecialCall", &specialSite },
        };
        if (!HookEngine::BindEngineRows("AttackTask lazy NearestVehicle", rows))
            return;
        g_NearestVehicleAddr = nearest;
        g_DoGotoAddr = doGoto;
        g_DoFollowAddr = doFollow;
        g_UpdateSpecialAddr = updateSpecial;
        g_ObjectListGlobal = HookEngine::ResolveNamedAddress("GameObject::objectList");

        // Each row starts at the instruction before its call: the prolog row
        // at "mov ecx,[ebp-4]; mov edx,[ecx+0x10]; push edx", the reader rows
        // at "mov ecx,[ebp-4]".
        struct Site
        {
            uintptr_t call;
            uintptr_t stock;
            uintptr_t thunk;
        };
        const Site sites[] = {
            // Readers first: until the prolog is redirected nothing is pending,
            // so a reader thunk alone changes nothing.
            { gotoA + 3u, doGoto, reinterpret_cast<uintptr_t>(&DoGotoThunk) },
            { gotoB + 3u, doGoto, reinterpret_cast<uintptr_t>(&DoGotoThunk) },
            { gotoC + 3u, doGoto, reinterpret_cast<uintptr_t>(&DoGotoThunk) },
            { followSite + 3u, doFollow, reinterpret_cast<uintptr_t>(&DoFollowThunk) },
            { specialSite + 3u, updateSpecial, reinterpret_cast<uintptr_t>(&UpdateSpecialThunk) },
            { prologSite + 7u, nearest, reinterpret_cast<uintptr_t>(&NearestVehiclePrologThunk) },
        };
        size_t redirected = 0;
        for (; redirected < _countof(sites); ++redirected)
        {
            if (!RedirectCallTarget(sites[redirected].call, sites[redirected].stock, sites[redirected].thunk))
                break;
        }
        if (redirected != _countof(sites))
        {
            for (size_t i = redirected; i-- > 0;)
                RedirectCallTarget(sites[i].call, sites[i].thunk, sites[i].stock);
            Log(L"[AILAZY] call site 0x%08X did not match; restored %u site(s), stock kept\n",
                static_cast<uint32_t>(sites[redirected].call), static_cast<unsigned>(redirected));
            return;
        }
        g_Installed = true;
        // Also detour UnitTask::NearestVehicle (0x00463FC0) so non-AttackTask
        // UnitTasks share the verified per-frame vehicle cache.
        static const uint8_t kNearestPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28 };
        if (g_ObjectListGlobal != 0)
        {
            if (InstallInlineDetour32(
                    g_NearestVehicleDetour,
                    g_NearestVehicleAddr,
                    reinterpret_cast<void*>(&NearestVehicleDetourHook),
                    sizeof(kNearestPrologue),
                    kNearestPrologue,
                    sizeof(kNearestPrologue),
                    &g_NearestVehicleTrampoline))
            {
                Log(L"[AILAZY] global UnitTask::NearestVehicle cache detour active\n");
            }
        }
        RefreshAttackTaskLazyNearestState();
        if (g_Mode == LazyNearestMode::Verify)
            Log(L"[AILAZY] AttackTask NearestVehicle: verify (stock eager scan, re-checked at each reader)\n");
        else
            Log(L"[AILAZY] AttackTask NearestVehicle: lazy (single-player gate %hs)\n",
                g_LazyActive.load(std::memory_order_relaxed) ? "open" : "closed");
    }
}
