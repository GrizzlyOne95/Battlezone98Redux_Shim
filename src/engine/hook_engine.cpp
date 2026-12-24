#include "hook_engine.h"
#include "build_overlay.h"
#include "resolve_table.h"
#include "openshim_layout.h"
#include "shim_log.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include "reference_build.h"
#include <psapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <vector>

// Counts thread starts in this process. A TLS callback runs in every new
// thread before its start routine, for the module it is linked into (the DLL
// or a test exe), so the code-write thread snapshot cache can tell that a
// thread exists which its snapshot lacks (#1608).
static std::atomic<unsigned long> g_ThreadStartGeneration{ 0 };

static void NTAPI HookEngineThreadStartNotify(PVOID, DWORD reason, PVOID)
{
    if (reason == DLL_THREAD_ATTACH)
        g_ThreadStartGeneration.fetch_add(1, std::memory_order_acq_rel);
}

#if defined(_M_IX86)
#pragma comment(linker, "/INCLUDE:__tls_used")
#pragma comment(linker, "/INCLUDE:_g_HookEngineThreadStartTlsCallback")
#else
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:g_HookEngineThreadStartTlsCallback")
#endif
#pragma const_seg(push)
#pragma const_seg(".CRT$XLF")
extern "C" const PIMAGE_TLS_CALLBACK g_HookEngineThreadStartTlsCallback = HookEngineThreadStartNotify;
#pragma const_seg(pop)

namespace HookEngine
{
    namespace
    {
        std::recursive_mutex g_CodePatchMutex;

        // How many times a code write waits for a thread to leave the site
        // before giving up; each wait is a millisecond.
        constexpr int kBusySiteAttempts = 20;

        // Boot-stall diagnostics: how long one hold of the other threads
        // takes. Nothing here allocates or logs while threads are held.
        double QpcMs(LONGLONG ticks)
        {
            static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
            return static_cast<double>(ticks) * 1000.0 / static_cast<double>(freq.QuadPart);
        }
        LONGLONG QpcNow()
        {
            LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart;
        }

        bool IsExecutableProtection(DWORD protect)
        {
            return (protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
        }

        // Threads registered by CodeHoldExclusion: OpenShim workers that only
        // do I/O or compile work and never run game or Ogre code.
        std::atomic<DWORD> g_ExcludedThreads[64] = {};

        bool IsExcludedThread(DWORD threadId)
        {
            for (const auto& slot : g_ExcludedThreads)
                if (slot.load(std::memory_order_acquire) == threadId)
                    return true;
            return false;
        }

        // Lower-cased path of the module holding the thread's start address,
        // or false when it cannot be told.
        bool ThreadStartModule(DWORD threadId, wchar_t (&path)[MAX_PATH], uintptr_t& start)
        {
            using FnNtQit = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
            static const FnNtQit ntQit = reinterpret_cast<FnNtQit>(
                GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
            path[0] = L'\0';
            start = 0;
            if (!ntQit)
                return false;
            HANDLE info = OpenThread(THREAD_QUERY_INFORMATION, FALSE, threadId);
            if (!info)
                return false;
            const LONG status = ntQit(info, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), nullptr);
            CloseHandle(info);
            if (status < 0 || start == 0)
                return false;
            // The mapped-file name, not GetModuleFileNameW: callers hold the
            // code-patch lock, and the loader lock that GetModuleFileNameW
            // takes may be held by a thread waiting for that same lock. The
            // NT path (\Device\HarddiskVolumeN\...) still names the folder.
            const DWORD length = K32GetMappedFileNameW(GetCurrentProcess(), reinterpret_cast<LPVOID>(start), path, MAX_PATH);
            if (length == 0 || length >= MAX_PATH)
            {
                path[0] = L'\0';
                return false;
            }
            CharLowerBuffW(path, length);
            return true;
        }

        // Graphics-driver worker threads (NVIDIA, AMD and Intel user-mode
        // drivers live under DriverStore) and D3D runtime threads never run
        // game code, so they can never be inside a site being written and
        // need not be held. They must not be: while the driver is creating
        // the device, GetThreadContext on one of its threads can block for
        // seconds, and every thread already suspended - the game's main
        // thread included - stays frozen meanwhile. Measured 2026-12-12 on a
        // Steam boot: 14 writes held the whole process for 155 s, each time
        // waiting on a thread in nvwgf2um.dll.
        bool DriverThread(DWORD threadId)
        {
            wchar_t path[MAX_PATH];
            uintptr_t start = 0;
            if (!ThreadStartModule(threadId, path, start))
                return false;
            if (wcsstr(path, L"\\driverstore\\") != nullptr)
                return true;
            const wchar_t* base = wcsrchr(path, L'\\');
            base = base ? base + 1 : path;
            return wcscmp(base, L"d3d11.dll") == 0 || wcscmp(base, L"dxgi.dll") == 0 ||
                   wcscmp(base, L"d3d9.dll") == 0;
        }

        // Which thread a code hold is suspending right now; see HeldThread().
        std::atomic<DWORD> g_HoldingThread{ 0 };
        // Holds so far and the time spent suspending for them; see CodeHoldTotals().
        std::atomic<unsigned> g_HoldCount{ 0 };
        std::atomic<LONGLONG> g_HoldTicks{ 0 };

        // The other threads of this process. They are enumerated and opened
        // before anything is suspended: the snapshot allocates, and nothing
        // may allocate, log or take a lock while another thread is held,
        // since that thread may own the heap or the logger.
        class OtherThreads
        {
        public:
            OtherThreads()
            {
                HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snapshot == INVALID_HANDLE_VALUE)
                    return;
                const DWORD processId = GetCurrentProcessId();
                const DWORD self = GetCurrentThreadId();
                unsigned driverThreads = 0;
                THREADENTRY32 entry = {};
                entry.dwSize = sizeof(entry);
                if (Thread32First(snapshot, &entry))
                {
                    do
                    {
                        if (entry.th32OwnerProcessID != processId || entry.th32ThreadID == self)
                            continue;
                        if (IsExcludedThread(entry.th32ThreadID))
                            continue;
                        if (DriverThread(entry.th32ThreadID))
                        {
                            ++driverThreads;
                            continue;
                        }
                        HANDLE handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID);
                        if (handle)
                            m_threads.push_back({ handle, entry.th32ThreadID, false, 0 });
                    } while (Thread32Next(snapshot, &entry));
                }
                CloseHandle(snapshot);
                // Once per process: proof the driver filter matched something.
                static std::atomic<bool> s_loggedDrivers{ false };
                if (driverThreads > 0 && !s_loggedDrivers.exchange(true))
                    BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "PATCH",
                        "[HOLD] code writes leave %u graphics-driver thread(s) running; holding %u",
                        driverThreads, static_cast<unsigned>(m_threads.size()));
            }

            ~OtherThreads()
            {
                Resume();
                for (const Entry& thread : m_threads)
                    CloseHandle(thread.handle);
            }

            OtherThreads(const OtherThreads&) = delete;
            OtherThreads& operator=(const OtherThreads&) = delete;

            // Suspends every thread and records where each one will resume.
            // GetThreadContext does not return until the suspension has taken
            // effect, so the pointer it reports is the instruction the thread
            // is about to execute.
            // Two passes: every thread is asked to stop before the first one
            // is waited for, so the waits overlap instead of adding up. A boot
            // makes a few hundred writes with 30-odd threads to stop, so this
            // counts wherever stopping one is slow, as under Proton (#1575).
            void Suspend()
            {
                const LONGLONG suspendStart = QpcNow();
                m_slowId = 0;
                m_slowTicks = 0;
                for (Entry& thread : m_threads)
                {
                    g_HoldingThread.store(thread.id, std::memory_order_relaxed);
                    RequestSuspend(thread);
                }
                for (Entry& thread : m_threads)
                {
                    const LONGLONG threadStart = QpcNow();
                    g_HoldingThread.store(thread.id, std::memory_order_relaxed);
                    AwaitSuspend(thread);
                    const LONGLONG took = QpcNow() - threadStart;
                    if (took > m_slowTicks)
                    {
                        m_slowTicks = took;
                        m_slowId = thread.id;
                    }
                }
                m_heldAt = QpcNow();
                m_suspendTicks = m_heldAt - suspendStart;
                g_HoldCount.fetch_add(1, std::memory_order_relaxed);
                g_HoldTicks.fetch_add(m_suspendTicks, std::memory_order_relaxed);
            }

            // After Suspend(): the id of a thread about to execute inside
            // [begin, end), or 0 when the site is clear.
            DWORD ThreadInside(uintptr_t begin, uintptr_t end) const
            {
                for (const Entry& thread : m_threads)
                {
                    if (thread.suspended && thread.ip >= begin && thread.ip < end)
                        return thread.id;
                }
                return 0;
            }

            // Suspend() plus the check for one site. A thread inside the site
            // means the write cannot land safely: everything is resumed again
            // and its id is reported.
            bool SuspendOutside(uintptr_t begin, uintptr_t end, DWORD& busyThread)
            {
                Suspend();
                const DWORD busy = ThreadInside(begin, end);
                if (busy == 0)
                    return true;
                busyThread = busy;
                Resume();
                return false;
            }

            void Resume()
            {
                if (m_heldAt != 0)
                {
                    m_heldTicks = QpcNow() - m_heldAt;
                    m_heldAt = 0;
                }
                for (Entry& thread : m_threads)
                {
                    if (!thread.suspended)
                        continue;
                    ResumeThread(thread.handle);
                    thread.suspended = false;
                }
                g_HoldingThread.store(0, std::memory_order_relaxed);
            }

            // Call after Resume(): logs a hold that took long enough to be
            // felt at boot, naming the thread that was slowest to suspend.
            void ReportSlowHold(const char* where, uint32_t address) const
            {
                const double suspendMs = QpcMs(m_suspendTicks);
                const double heldMs = QpcMs(m_heldTicks);
                if (suspendMs < 100.0 && heldMs < 100.0)
                    return;
                wchar_t module[MAX_PATH];
                uintptr_t start = 0;
                if (!ThreadStartModule(m_slowId, module, start))
                    wcscpy_s(module, L"?");
                const wchar_t* base = wcsrchr(module, L'\\');
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "PATCH",
                    "[SLOWHOLD] %s site=0x%08X threads=%u suspendMs=%.1f heldMs=%.1f slowestThread=%lu slowestMs=%.1f start=0x%08X module=%ls",
                    where, address, static_cast<unsigned>(m_threads.size()), suspendMs, heldMs,
                    static_cast<unsigned long>(m_slowId), QpcMs(m_slowTicks), static_cast<unsigned>(start),
                    base ? base + 1 : module);
            }

        private:
            struct Entry
            {
                HANDLE handle;
                DWORD id;
                bool suspended;
                uintptr_t ip;
            };
            std::vector<Entry> m_threads;

            static void RequestSuspend(Entry& thread)
            {
                thread.ip = 0;
                // Even a future snapshot-cache mistake must not freeze
                // the thread responsible for resuming everyone else.
                if (thread.id == GetCurrentThreadId()) { thread.suspended = false; return; }
                thread.suspended = SuspendThread(thread.handle) != static_cast<DWORD>(-1);
            }

            // GetThreadContext does not return until the suspension has
            // taken effect; that wait is what a busy driver thread stretched.
            static void AwaitSuspend(Entry& thread)
            {
                if (!thread.suspended)
                    return;
                CONTEXT context = {};
                context.ContextFlags = CONTEXT_CONTROL;
                if (!GetThreadContext(thread.handle, &context))
                    return;
#if defined(_M_IX86)
                thread.ip = context.Eip;
#else
                thread.ip = static_cast<uintptr_t>(context.Rip);
#endif
            }

            LONGLONG m_heldAt = 0;
            LONGLONG m_heldTicks = 0;
            LONGLONG m_suspendTicks = 0;
            LONGLONG m_slowTicks = 0;
            DWORD m_slowId = 0;
        };
    }

    namespace
    {
        // The thread snapshot is system-wide and costs tens of milliseconds
        // (measured at ~40 ms a write on the dev box, four seconds over a
        // launch), so one is shared by every write that follows within
        // kSnapshotMaxAgeMs on the same calling thread, across lock scopes: startup writes
        // arrive one call apart and would otherwise each take their own. It
        // is renewed once it is older than that, so a thread started in the
        // meantime is still seen, and dropped at the last unlock once stale.
        // Only the lock holder touches these, so the mutex is their guard.
        constexpr ULONGLONG kSnapshotMaxAgeMs = 250;
        int g_LockDepth = 0;
        OtherThreads* g_Threads = nullptr;
        ULONGLONG g_ThreadsStamp = 0;
        DWORD g_ThreadsOwner = 0;
        // Thread starts seen by the TLS callback below when the cached
        // snapshot was taken. A thread started since then is missing from it
        // and would run on, unsuspended, through a code write (#1608).
        unsigned long g_ThreadsGeneration = 0;

        void DropThreadSnapshot()
        {
            delete g_Threads;
            g_Threads = nullptr;
            g_ThreadsOwner = 0;
        }

        // Requires the lock to be held by the calling thread.
        OtherThreads& CurrentThreads()
        {
            const ULONGLONG now = GetTickCount64();
            // A snapshot excludes its creating thread. Reusing it from a
            // different patcher can suspend the new caller itself while it
            // holds the patch mutex, preventing every remaining writer from
            // progressing. Never share snapshots across calling threads.
            const DWORD owner = GetCurrentThreadId();
            // Read before a new snapshot is taken, so a thread that starts
            // while it is being taken forces the next write to take another.
            const unsigned long generation = g_ThreadStartGeneration.load(std::memory_order_acquire);
            if (g_Threads && (g_ThreadsOwner != owner || now - g_ThreadsStamp > kSnapshotMaxAgeMs ||
                              g_ThreadsGeneration != generation))
                DropThreadSnapshot();
            if (!g_Threads)
            {
                g_Threads = new OtherThreads();
                g_ThreadsStamp = now;
                g_ThreadsOwner = owner;
                g_ThreadsGeneration = generation;
            }
            return *g_Threads;
        }
    }

    CodePatchLock::CodePatchLock()
    {
        g_CodePatchMutex.lock();
        ++g_LockDepth;
    }

    CodePatchLock::~CodePatchLock()
    {
        if (--g_LockDepth == 0 && g_Threads && GetTickCount64() - g_ThreadsStamp > kSnapshotMaxAgeMs)
            DropThreadSnapshot();
        g_CodePatchMutex.unlock();
    }

    namespace
    {
        std::atomic<DWORD> g_FrameThread{0};
        thread_local int t_FrameSitesDepth = 0;

        // True when the caller is inside a FrameThreadSitesScope that
        // engaged, so its code writes need not hold the other threads.
        bool WritingFrameThreadSites()
        {
            return t_FrameSitesDepth > 0;
        }
    }

    CodeHoldExclusion::CodeHoldExclusion() : m_slot(-1)
    {
        const DWORD self = GetCurrentThreadId();
        for (int i = 0; i < static_cast<int>(std::size(g_ExcludedThreads)); ++i)
        {
            DWORD expected = 0;
            if (g_ExcludedThreads[i].compare_exchange_strong(expected, self, std::memory_order_acq_rel))
            {
                m_slot = i;
                return;
            }
        }
        // Full: the thread is simply held like any other.
    }

    CodeHoldExclusion::~CodeHoldExclusion()
    {
        if (m_slot >= 0)
            g_ExcludedThreads[m_slot].store(0, std::memory_order_release);
    }

    void NoteFrameThread()
    {
        g_FrameThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    }

    bool FrameThreadSeen()
    {
        return g_FrameThread.load(std::memory_order_relaxed) != 0;
    }

    bool IsGraphicsDriverThread(unsigned long threadId)
    {
        return DriverThread(threadId);
    }

    unsigned long HeldThread()
    {
        return g_HoldingThread.load(std::memory_order_relaxed);
    }

    unsigned CodeHoldTotals(double& suspendMs)
    {
        suspendMs = QpcMs(g_HoldTicks.load(std::memory_order_relaxed));
        return g_HoldCount.load(std::memory_order_relaxed);
    }

    FrameThreadSitesScope::FrameThreadSitesScope()
    {
        const DWORD frame = g_FrameThread.load(std::memory_order_relaxed);
        m_engaged = frame != 0 && frame == GetCurrentThreadId();
        if (m_engaged)
            ++t_FrameSitesDepth;
    }

    FrameThreadSitesScope::~FrameThreadSitesScope()
    {
        if (m_engaged)
            --t_FrameSitesDepth;
    }

    std::vector<uint16_t> ParseIdaPattern(const std::string& hex)
    {
        // One parser for both the "patches" and "resolves" arrays; it lives in
        // resolve_table.cpp so the host tests can reach it without <Windows.h>.
        return BZROpenShim::ParseIdaPatternText(hex);
    }

    bool ReadMemory(uint32_t address, void* buffer, size_t len)
    {
        SIZE_T read = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), buffer, len, &read) && read == len;
    }

    bool WriteMemory(uint32_t address, const void* data, size_t len)
    {
        // Nothing to write is not a write that succeeded: ApplyPatch relies
        // on this to report a patch whose payload was never filled as a
        // [SKIP], which is what the zero-length VirtualProtect used to do.
        if (len == 0)
            return false;

        CodePatchLock lock;
        HANDLE hProc = GetCurrentProcess();
        DWORD oldProtect = 0;
        void* ptr = reinterpret_cast<void*>(address);

        if (!VirtualProtect(ptr, len, PAGE_EXECUTE_READWRITE, &oldProtect))
            return false;

        bool ok = false;
        DWORD busyThread = 0;
        if (!IsExecutableProtection(oldProtect) || WritingFrameThreadSites())
        {
            // Data, not code: nothing executes it, so a plain copy is enough.
            // Likewise code only the calling frame thread executes; see
            // FrameThreadSitesScope.
            const bool code = IsExecutableProtection(oldProtect);
            SIZE_T written = 0;
            ok = WriteProcessMemory(hProc, ptr, data, len, &written) && written == len;
            if (code)
                FlushInstructionCache(hProc, ptr, len);
        }
        else
        {
            // Code the game may be running this instant. WriteProcessMemory
            // is a plain copy, not an atomic store, and most sites replace
            // several instructions with one jump: a thread whose instruction
            // pointer is inside the site when the bytes land executes half of
            // the old code and half of the new. So every other thread is held
            // while the bytes go in, after a check that none of them is inside
            // the site; one that is gets a moment to move on and the write is
            // tried again.
            OtherThreads& threads = CurrentThreads();
            for (int attempt = 0; attempt < kBusySiteAttempts; ++attempt)
            {
                if (attempt > 0)
                    Sleep(1);
                if (!threads.SuspendOutside(address, address + len, busyThread))
                    continue;
                SIZE_T written = 0;
                ok = WriteProcessMemory(hProc, ptr, data, len, &written) && written == len;
                FlushInstructionCache(hProc, ptr, len);
                threads.Resume();
                threads.ReportSlowHold("write", address);
                busyThread = 0;
                break;
            }
        }

        DWORD restoreProtect = 0;
        VirtualProtect(ptr, len, oldProtect, &restoreProtect);

        if (busyThread != 0)
        {
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "PATCH",
                "site 0x%08X (%u bytes) not written: thread %lu kept executing inside it",
                address, static_cast<unsigned>(len), static_cast<unsigned long>(busyThread));
        }
        return ok;
    }

    namespace
    {
        // The guard half of ApplyPatch: false when the site is 0, the payload
        // was never filled, the guard is shorter than the payload, or the
        // bytes at the site are not the ones the guard expects.
        bool PatchGuardPasses(const PatchDef& patch)
        {
            if (patch.address == 0 || patch.payload.empty()) return false;

            if (!patch.expected_original.empty())
            {
                // A guard shorter than the payload verifies nothing about the
                // bytes past it; refuse rather than overwrite them blind.
                if (patch.expected_original.size() < patch.payload.size())
                {
                    BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "PATCH",
                        "%s: guard covers %u of %u payload bytes at 0x%08X; not applied",
                        patch.name.c_str(),
                        static_cast<unsigned>(patch.expected_original.size()),
                        static_cast<unsigned>(patch.payload.size()),
                        patch.address);
                    return false;
                }
                std::vector<uint8_t> current(patch.expected_original.size());
                if (!ReadMemory(patch.address, current.data(), current.size())) return false;
                if (memcmp(current.data(), patch.expected_original.data(), current.size()) != 0) return false;
            }
            return true;
        }
    }

    bool ApplyPatch(const PatchDef& patch)
    {
        // Held across the guard check and the write so nobody rewrites the
        // site in between.
        CodePatchLock lock;
        if (!PatchGuardPasses(patch)) return false;
        return WriteMemory(patch.address, patch.payload.data(), patch.payload.size());
    }

    std::vector<bool> ApplyPatches(const std::vector<PatchDef>& patches)
    {
        std::vector<bool> applied(patches.size(), false);
        CodePatchLock lock;

        // Guards and protections first, while every thread still runs:
        // ReadMemory, VirtualProtect and the logger are all off limits once
        // the threads are held, since a held thread may own the heap or the
        // log lock.
        struct Site
        {
            size_t index;
            void* ptr;
            size_t len;
            DWORD oldProtect;
            bool executable;
            bool pending;
            DWORD busyThread;
        };
        std::vector<Site> sites;
        sites.reserve(patches.size());
        for (size_t i = 0; i < patches.size(); ++i)
        {
            const PatchDef& patch = patches[i];
            if (!PatchGuardPasses(patch)) continue;
            Site site{ i, reinterpret_cast<void*>(patch.address), patch.payload.size(), 0, false, true, 0 };
            if (!VirtualProtect(site.ptr, site.len, PAGE_EXECUTE_READWRITE, &site.oldProtect)) continue;
            site.executable = IsExecutableProtection(site.oldProtect);
            sites.push_back(site);
        }

        HANDLE hProc = GetCurrentProcess();
        size_t codePending = 0;
        for (Site& site : sites)
        {
            if (site.executable)
            {
                ++codePending;
                continue;
            }
            // Data: nothing executes it, a plain copy is enough.
            SIZE_T written = 0;
            applied[site.index] = WriteProcessMemory(hProc, site.ptr, patches[site.index].payload.data(), site.len, &written) && written == site.len;
            site.pending = false;
        }

        if (codePending > 0)
        {
            // One suspension for every code site. A site some thread is about
            // to execute stays pending for this round; the threads get a
            // moment to move on and the round repeats for what is left.
            OtherThreads& threads = CurrentThreads();
            for (int attempt = 0; attempt < kBusySiteAttempts && codePending > 0; ++attempt)
            {
                if (attempt > 0)
                    Sleep(1);
                threads.Suspend();
                for (Site& site : sites)
                {
                    if (!site.pending) continue;
                    const uintptr_t begin = reinterpret_cast<uintptr_t>(site.ptr);
                    const DWORD busy = threads.ThreadInside(begin, begin + site.len);
                    if (busy != 0)
                    {
                        site.busyThread = busy;
                        continue;
                    }
                    SIZE_T written = 0;
                    applied[site.index] = WriteProcessMemory(hProc, site.ptr, patches[site.index].payload.data(), site.len, &written) && written == site.len;
                    FlushInstructionCache(hProc, site.ptr, site.len);
                    site.pending = false;
                    site.busyThread = 0;
                    --codePending;
                }
                threads.Resume();
                threads.ReportSlowHold("batch", sites.empty() ? 0u : static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sites.front().ptr)));
            }
        }

        for (const Site& site : sites)
        {
            DWORD restoreProtect = 0;
            VirtualProtect(site.ptr, site.len, site.oldProtect, &restoreProtect);
        }
        for (const Site& site : sites)
        {
            if (!site.pending) continue;
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "PATCH",
                "%s: site 0x%08X (%u bytes) not written: thread %lu kept executing inside it",
                patches[site.index].name.c_str(), patches[site.index].address,
                static_cast<unsigned>(site.len), static_cast<unsigned long>(site.busyThread));
        }
        return applied;
    }

    void* ResolveRelCallTarget(uint32_t instrAddr)
    {
        uint8_t op;
        if (!ReadMemory(instrAddr, &op, 1) || op != 0xE8) return nullptr;

        int32_t rel = 0;
        if (!ReadMemory(instrAddr + 1, &rel, 4)) return nullptr;

        return reinterpret_cast<void*>(instrAddr + 5 + rel);
    }

    std::vector<uint8_t> MakeJmp5Payload(uint32_t src, uint32_t dst, size_t total_len)
    {
        int32_t rel = static_cast<int32_t>(dst) - static_cast<int32_t>(src + 5);
        std::vector<uint8_t> buf(total_len, 0x90);
        buf[0] = 0xE9;
        memcpy(&buf[1], &rel, 4);
        return buf;
    }


    void* ResolveRelCallTargetWithRetry(uint32_t instrAddr, int maxAttempts, uint32_t delayMs)
    {
        for (int attempt = 0; attempt < maxAttempts; ++attempt)
        {
            if (void* target = ResolveRelCallTarget(instrAddr))
            {
                return target;
            }
            if (attempt + 1 < maxAttempts)
                Sleep(delayMs);
        }
        return nullptr;
    }


    namespace
    {
        // Committed, executable regions of a mapped module, clipped to the
        // image. Shared by the patch scan and the resolve scan so both agree
        // on what "the code" is.
        bool CollectExecutableRegions(const std::string& moduleName,
                                      std::vector<std::pair<uint8_t*, size_t>>& outRegions,
                                      uint8_t*& outBase,
                                      uint8_t*& outEnd)
        {
            outRegions.clear();
            outBase = nullptr;
            outEnd = nullptr;

            HMODULE hMod = GetModuleHandleA(moduleName.empty() ? nullptr : moduleName.c_str());
            if (!hMod) return false;

            MODULEINFO mi;
            if (!GetModuleInformation(GetCurrentProcess(), hMod, &mi, sizeof(mi))) return false;

            uint8_t* base = reinterpret_cast<uint8_t*>(mi.lpBaseOfDll);
            uint8_t* end = base + mi.SizeOfImage;

            MEMORY_BASIC_INFORMATION mbi = {};
            uint8_t* addr = base;
            while (addr < end && VirtualQuery(addr, &mbi, sizeof(mbi)) == sizeof(mbi))
            {
                uint8_t* rBase = reinterpret_cast<uint8_t*>(mbi.BaseAddress);
                uint8_t* rEnd = rBase + mbi.RegionSize;
                if (rEnd <= base || rBase >= end)
                {
                    addr = rEnd;
                    continue;
                }
                uint8_t* clipStart = (rBase < base) ? base : rBase;
                uint8_t* clipEnd = (rEnd > end) ? end : rEnd;
                size_t clipSize = static_cast<size_t>(clipEnd - clipStart);

                if (clipSize > 0 && mbi.State == MEM_COMMIT &&
                    (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
                {
                    outRegions.push_back({ clipStart, clipSize });
                }
                addr = rEnd;
            }

            outBase = base;
            outEnd = end;
            return true;
        }
    }

    // The pattern scan reads the module's own executable pages in place, under
    // SEH, instead of copying every region into a buffer first. The copies were
    // the dominant cost of the scan: each region once per target per pass in
    // ScanForPatterns, and once per name in ResolveNamedAddress. A leaf with
    // raw pointers only, because __try cannot share a function with objects
    // that need unwinding (C2712). Returns true with outOffset set to the first
    // match at or after startOffset; false at the end of the region or when a
    // read faulted (outFaulted), after which the region is treated as
    // unreadable from that point, as a short ReadProcessMemory was before.
    static bool FindPatternInPlace(const uint8_t* region,
                                   size_t regionSize,
                                   const uint16_t* pattern,
                                   size_t patternSize,
                                   size_t startOffset,
                                   size_t& outOffset,
                                   bool& outFaulted) noexcept
    {
        outFaulted = false;
        if (!region || patternSize == 0 || regionSize < patternSize)
            return false;
        __try
        {
            const size_t last = regionSize - patternSize;
            for (size_t i = startOffset; i <= last; ++i)
            {
                size_t j = 0;
                while (j < patternSize &&
                       (pattern[j] >= 0x100 ||
                        region[i + j] == static_cast<uint8_t>(pattern[j])))
                {
                    ++j;
                }
                if (j == patternSize)
                {
                    outOffset = i;
                    return true;
                }
            }
            return false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            outFaulted = true;
            return false;
        }
    }

    void ScanForPatterns(const std::string& moduleName, std::vector<PatchDef>& patches, const std::vector<ScanTarget>& targets, bool missesAreProvisional)
    {
        std::vector<std::pair<uint8_t*, size_t>> regions;
        uint8_t* base = nullptr;
        uint8_t* end = nullptr;
        if (!CollectExecutableRegions(moduleName, regions, base, end)) return;

        HANDLE hProc = GetCurrentProcess();

        for (const auto& target : targets)
        {
            // Runtime filtering happens on PatchDef before this function is
            // called. Do not scan a target that no longer has an eligible
            // patch definition; this keeps storefront/feature-disabled hooks
            // from paying even the signature-scan cost on an inapplicable
            // runtime.
            const bool targetEligible = std::any_of(
                patches.begin(), patches.end(),
                [&target](const PatchDef& patch) { return patch.name == target.name; });
            if (!targetEligible)
                continue;

            auto idaPattern = ParseIdaPattern(target.ida_pattern);
            if (idaPattern.empty()) continue;

            size_t matchCount = 0;
            uint32_t matchedAddress = 0;
            std::vector<uint8_t> matchedExpected;
            for (const auto& region : regions)
            {
                size_t next = 0;
                size_t i = 0;
                bool faulted = false;
                while (FindPatternInPlace(region.first, region.second,
                                          idaPattern.data(), idaPattern.size(),
                                          next, i, faulted))
                {
                    ++matchCount;
                    if (matchCount == 1)
                    {
                        matchedAddress = static_cast<uint32_t>(
                            reinterpret_cast<uintptr_t>(region.first + i + target.offset));
                        // The bytes the patch verifies before it writes: still
                        // copied out (a few bytes), bounded by the region.
                        matchedExpected.clear();
                        const size_t site = i + target.offset;
                        const size_t available = site < region.second ? region.second - site : 0;
                        const size_t wanted = std::min<size_t>(target.expected_size, available);
                        if (wanted > 0)
                        {
                            matchedExpected.resize(wanted);
                            SIZE_T read = 0;
                            if (!ReadProcessMemory(hProc, region.first + site, matchedExpected.data(), wanted, &read))
                                read = 0;
                            matchedExpected.resize(read);
                        }
                    }
                    if (!target.require_unique)
                        break;
                    next = i + 1;
                }
                if (matchCount > 0 && !target.require_unique)
                    break;
            }

            if (matchCount == 1 || (matchCount > 0 && !target.require_unique))
            {
                for (auto& patch : patches)
                {
                    if (patch.name != target.name)
                        continue;
                    patch.address = matchedAddress;
                    patch.verified = true;
                    patch.expected_original = matchedExpected;
                    break;
                }
            }
            if (target.require_unique)
            {
                // A provisional miss is expected bookkeeping, not a fault: the
                // caller retries once the image settles. Only a miss with no
                // retry left behind it is worth a warning.
                const bool provisionalMiss = matchCount != 1 && missesAreProvisional;
                BZROpenShim::LogShimA(
                    (matchCount == 1 || provisionalMiss)
                        ? BZROpenShim::LogLevel::Info
                        : BZROpenShim::LogLevel::Warn,
                    "patch-scan",
                    "[PATCH-SCAN] name=\"%s\" matches=%zu address=0x%08X state=%s",
                    target.name.c_str(), matchCount, matchedAddress,
                    matchCount == 1
                        ? "unique"
                        : (provisionalMiss ? "pending-image-settle" : "failed-closed"));
            }
        }
    }

    std::string FindPatchesJsonPath()
    {
        // <game root>\openshim\patches.json, beside the exe whatever the
        // working directory; an old scripts\patches.json moves there on first
        // use (the old path comes back only if that move failed).
        const std::string path = BZROpenShim::Layout::AnsiPath(BZROpenShim::Layout::PatchesJsonPath());
        {
            std::ifstream f(path);
            if (f.is_open()) return path;
        }
        // A game path the ANSI code page cannot spell: the working directory
        // is normally the game root, so try the relative form.
        for (const char* relative : { "openshim/patches.json", "scripts/patches.json" })
        {
            std::ifstream f(relative);
            if (f.is_open()) return relative;
        }
        return {};
    }

    namespace
    {
        std::once_flag g_EffectiveOnce;
        std::string g_EffectiveText;
        BuildInfo g_BuildInfo;

        BuildMatch ToBuildMatch(BZROpenShim::BuildOverlay::Match match)
        {
            switch (match)
            {
            case BZROpenShim::BuildOverlay::Match::Base: return BuildMatch::Base;
            case BZROpenShim::BuildOverlay::Match::Overlay: return BuildMatch::Overlay;
            case BZROpenShim::BuildOverlay::Match::Unknown: return BuildMatch::Unknown;
            default: return BuildMatch::Unversioned;
            }
        }

        void LoadEffectivePatches()
        {
            g_BuildInfo.exeStamp = BZROpenShim::ReferenceBuild::RunningExeStamp();
            const std::string path = FindPatchesJsonPath();
            if (path.empty()) return;
            std::string text;
            try
            {
                std::ifstream f(path, std::ios::binary);
                text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            }
            catch (...)
            {
                return;
            }

            nlohmann::json doc;
            try
            {
                doc = nlohmann::json::parse(text);
            }
            catch (...)
            {
                // Left to the table parsers, which name the parse error.
                g_EffectiveText = std::move(text);
                return;
            }

            const auto sel = BZROpenShim::BuildOverlay::Apply(doc, g_BuildInfo.exeStamp);
            g_BuildInfo.match = ToBuildMatch(sel.match);
            g_BuildInfo.label = sel.label;
            for (const auto& k : sel.known)
                g_BuildInfo.known += (g_BuildInfo.known.empty() ? "" : ", ") + k;
            g_BuildInfo.replaced = sel.replaced;
            g_BuildInfo.dropped = sel.dropped;
            g_EffectiveText = sel.match == BZROpenShim::BuildOverlay::Match::Unversioned
                ? std::move(text) : doc.dump();

            BZROpenShim::LogShimA(
                sel.match == BZROpenShim::BuildOverlay::Match::Unknown || !sel.error.empty()
                    ? BZROpenShim::LogLevel::Warn : BZROpenShim::LogLevel::Info,
                "build",
                "[BUILD] exe link stamp 0x%08X: %s%s%s; patches.json builds: %s; overlay replaced=%zu dropped=%zu%s%s",
                g_BuildInfo.exeStamp, BZROpenShim::BuildOverlay::MatchName(sel.match),
                sel.label.empty() ? "" : " ", sel.label.c_str(),
                g_BuildInfo.known.empty() ? "(none named)" : g_BuildInfo.known.c_str(),
                sel.replaced, sel.dropped,
                sel.error.empty() ? "" : "; ", sel.error.c_str());
        }
    }

    const BuildInfo& GetBuildInfo()
    {
        std::call_once(g_EffectiveOnce, LoadEffectivePatches);
        return g_BuildInfo;
    }

    const std::string& EffectivePatchesText()
    {
        std::call_once(g_EffectiveOnce, LoadEffectivePatches);
        return g_EffectiveText;
    }

    bool IsReferenceBuild()
    {
        // reference_build.h owns the rule; this is its silent form.
        return BZROpenShim::ReferenceBuild::LiteralAddressesApply();
    }

    bool IsKnownBuild()
    {
        const BuildMatch match = GetBuildInfo().match;
        return match == BuildMatch::Base || match == BuildMatch::Overlay || IsReferenceBuild();
    }

    namespace
    {
        std::mutex g_ResolveMutex;
        bool g_ResolveTableLoaded = false;
        std::vector<BZROpenShim::ResolveTarget> g_ResolveTable;
        std::vector<BZROpenShim::EngineAddressEntry> g_EngineAddressTable;
        std::vector<BZROpenShim::ModuleAddressEntry> g_ModuleAddressTable;
        // Only successes are cached. A failure is usually "the module is not
        // mapped yet", and callers are expected to ask again.
        std::map<std::string, uint32_t> g_ResolveCache;

        void LoadResolveTableLocked()
        {
            if (g_ResolveTableLoaded) return;
            g_ResolveTableLoaded = true;

            const std::string path = FindPatchesJsonPath();
            if (path.empty())
            {
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                    "[RESOLVE] openshim\\patches.json not found; every resolve falls back");
                return;
            }

            // The entries for the running build, not the raw file.
            const std::string& text = EffectivePatchesText();

            std::string engineError;
            g_EngineAddressTable = BZROpenShim::ParseEngineAddressTable(text, &engineError);
            if (!engineError.empty())
            {
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                    "[ADDR] engine address table has rejected rows: %s", engineError.c_str());
            }

            std::string moduleError;
            g_ModuleAddressTable = BZROpenShim::ParseModuleAddressTable(text, &moduleError);
            if (!moduleError.empty())
            {
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                    "[ADDR] module address table has rejected rows: %s", moduleError.c_str());
            }

            std::string error;
            g_ResolveTable = BZROpenShim::ParseResolveTable(text, &error);
            if (!error.empty())
            {
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                    "[RESOLVE] table has rejected entries: %s", error.c_str());
            }
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "resolve",
                "[RESOLVE] loaded %zu entr%s from %s",
                g_ResolveTable.size(), g_ResolveTable.size() == 1 ? "y" : "ies", path.c_str());
        }

        // Applies offset and mode to a match, rejecting anything that would
        // land outside the module or that is not the instruction the entry
        // claims. An anchor that misses by a couple of bytes is the classic
        // way one of these silently resolves to a plausible neighbour.
        bool AnchorToAddress(const BZROpenShim::ResolveTarget& target,
                             uint8_t* match,
                             uint8_t* base,
                             uint8_t* end,
                             uint32_t& outAddress)
        {
            outAddress = 0;

            uint8_t* anchor = match + target.offset;
            if (anchor < base || anchor >= end)
                return false;

            if (target.mode == BZROpenShim::ResolveMode::Address)
            {
                outAddress = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(anchor));
                return true;
            }

            if (target.mode == BZROpenShim::ResolveMode::Abs32Operand)
            {
                if (anchor + 4 > end)
                    return false;
                return BZROpenShim::DecodeAbs32Operand(
                    anchor,
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(base)),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(end)),
                    outAddress);
            }

            // Rel32Target: the anchor must actually be the CALL.
            if (anchor + 5 > end || anchor[0] != 0xE8)
                return false;

            int32_t rel = 0;
            std::memcpy(&rel, anchor + 1, sizeof(rel));
            uint8_t* callTarget = anchor + 5 + rel;
            if (callTarget < base || callTarget >= end)
                return false;

            outAddress = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(callTarget));
            return true;
        }
    }

    uint32_t ResolveNamedAddress(const char* name)
    {
        if (!name || !name[0]) return 0;

        std::lock_guard<std::mutex> lock(g_ResolveMutex);
        LoadResolveTableLocked();

        const std::string key(name);
        auto cached = g_ResolveCache.find(key);
        if (cached != g_ResolveCache.end())
            return cached->second;

        const BZROpenShim::ResolveTarget* target = nullptr;
        for (const auto& candidate : g_ResolveTable)
        {
            if (candidate.name == key)
            {
                target = &candidate;
                break;
            }
        }
        if (!target)
        {
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                "[RESOLVE] name=\"%s\" has no entry in openshim\\patches.json", name);
            return 0;
        }

        std::vector<std::pair<uint8_t*, size_t>> regions;
        uint8_t* base = nullptr;
        uint8_t* end = nullptr;
        const bool moduleReady = CollectExecutableRegions("", regions, base, end);

        const auto pattern = ParseIdaPattern(target->ida_pattern);
        size_t matchCount = 0;
        uint32_t scanned = 0;

        if (moduleReady && !pattern.empty())
        {
            for (const auto& region : regions)
            {
                size_t next = 0;
                size_t i = 0;
                bool faulted = false;
                while (FindPatternInPlace(region.first, region.second,
                                          pattern.data(), pattern.size(),
                                          next, i, faulted))
                {
                    // Always count every hit, even when the first one will be
                    // taken: an ambiguous signature that happens to work is
                    // still worth seeing in the log before it stops working.
                    ++matchCount;
                    if (matchCount == 1)
                    {
                        uint32_t candidate = 0;
                        if (AnchorToAddress(*target, region.first + i, base, end, candidate))
                            scanned = candidate;
                        else
                            matchCount = 0; // anchor rejected; keep looking
                    }
                    next = i + 1;
                }
            }
        }

        if (target->require_unique && matchCount != 1)
            scanned = 0;

        const bool scanUsable = scanned != 0;
        const bool preferFallback =
            target->preference == BZROpenShim::ResolvePreference::Fallback;
        uint32_t chosen = 0;
        const char* source = "none";
        if (preferFallback && target->fallback_addr != 0)
        {
            chosen = target->fallback_addr;
            source = "fallback";
        }
        else if (scanUsable)
        {
            chosen = scanned;
            source = "scan";
        }
        else if (target->fallback_addr != 0)
        {
            chosen = target->fallback_addr;
            source = "fallback";
        }

        const bool agrees = scanUsable && target->fallback_addr != 0 &&
                            scanned == target->fallback_addr;
        const bool disagrees = scanUsable && target->fallback_addr != 0 &&
                               scanned != target->fallback_addr;

        BZROpenShim::LogShimA(
            (chosen == 0 || disagrees) ? BZROpenShim::LogLevel::Warn : BZROpenShim::LogLevel::Info,
            "resolve",
            "[RESOLVE] name=\"%s\" matches=%zu scan=0x%08X fallback=0x%08X used=0x%08X "
            "source=%s agree=%s identity=\"%s\"",
            name, matchCount, scanned, target->fallback_addr, chosen, source,
            agrees ? "yes" : (disagrees ? "NO" : "n/a"),
            target->identity.c_str());

        if (chosen != 0)
            g_ResolveCache[key] = chosen;
        return chosen;
    }

    EngineAddressStatus ResolveEngineAddress(const char* name, uint32_t& outAddress)
    {
        outAddress = 0;
        if (!name || !name[0]) return EngineAddressStatus::Missing;

        const BZROpenShim::EngineAddressEntry* entry = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_ResolveMutex);
            LoadResolveTableLocked();
            for (const auto& candidate : g_EngineAddressTable)
            {
                if (candidate.name == name)
                {
                    entry = &candidate;
                    break;
                }
            }
        }
        // The table is loaded once and never modified, so the entry outlives
        // the lock.
        if (!entry) return EngineAddressStatus::Missing;

        if (entry->isData)
        {
            outAddress = entry->address;
            return EngineAddressStatus::BoundData;
        }

        // A code row that matched once stays bound for the process. The image
        // only changes after that through OpenShim's own patches, and a
        // feature that binds a row and then detours it would otherwise make
        // the row read as Mismatch to every feature that binds it later.
        static std::mutex verifiedMutex;
        static std::set<const BZROpenShim::EngineAddressEntry*> verified;
        {
            std::lock_guard<std::mutex> lock(verifiedMutex);
            if (verified.count(entry))
            {
                outAddress = entry->address;
                return EngineAddressStatus::Bound;
            }
        }

        std::vector<uint8_t> actual(entry->expected.size());
        SIZE_T read = 0;
        if (!ReadProcessMemory(GetCurrentProcess(),
                               reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(entry->address)),
                               actual.data(), actual.size(), &read) ||
            read != actual.size())
        {
            return EngineAddressStatus::Unreadable;
        }
        if (!BZROpenShim::EngineAddressBytesMatch(entry->expected, actual.data(), actual.size()))
            return EngineAddressStatus::Mismatch;

        {
            std::lock_guard<std::mutex> lock(verifiedMutex);
            verified.insert(entry);
        }
        outAddress = entry->address;
        return EngineAddressStatus::Bound;
    }

    namespace
    {
        // SteamStub adds a ".bind" section; GOG has none.
        bool ExeHasBindSection()
        {
            const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            if (!base) return false;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
                base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            const auto* sect = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
                if (memcmp(sect[i].Name, ".bind", 5) == 0) return true;
            return false;
        }
    }

    bool BindEngineRows(const char* feature, const EngineRow* rows, size_t count)
    {
        std::vector<EngineAddressStatus> status(count, EngineAddressStatus::Missing);
        const auto bind = [&](size_t i) {
            uint32_t address = 0;
            status[i] = ResolveEngineAddress(rows[i].name, address);
            *rows[i].out = address;
        };
        for (size_t i = 0; i < count; ++i)
            bind(i);

        static const bool steam = ExeHasBindSection();
        for (int attempt = 0; steam && attempt < 100; ++attempt)
        {
            bool pending = false;
            for (size_t i = 0; i < count; ++i)
                pending = pending || status[i] == EngineAddressStatus::Mismatch;
            if (!pending) break;
            Sleep(10);
            for (size_t i = 0; i < count; ++i)
                if (status[i] == EngineAddressStatus::Mismatch) bind(i);
        }

        std::string failed;
        for (size_t i = 0; i < count; ++i)
        {
            if (status[i] == EngineAddressStatus::Bound || status[i] == EngineAddressStatus::BoundData)
                continue;
            const char* why =
                status[i] == EngineAddressStatus::Missing ? "no row for this build" :
                status[i] == EngineAddressStatus::Mismatch ? "guard bytes differ" : "unreadable";
            failed += std::string(failed.empty() ? "" : ", ") + rows[i].name + " (" + why + ")";
        }
        if (failed.empty()) return true;
        for (size_t i = 0; i < count; ++i)
            *rows[i].out = 0;
        BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
            "[ADDR] %s stands down: %s", feature, failed.c_str());
        return false;
    }

    uint32_t EngineAddress(const char* name)
    {
        static std::mutex mutex;
        static std::map<std::string, uint32_t> bound;
        static std::map<std::string, bool> reported;
        if (!name) return 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto it = bound.find(name);
            if (it != bound.end()) return it->second;
        }
        uint32_t address = 0;
        const EngineAddressStatus status = ResolveEngineAddress(name, address);
        std::lock_guard<std::mutex> lock(mutex);
        if (status == EngineAddressStatus::Bound || status == EngineAddressStatus::BoundData)
        {
            bound[name] = address;
            return address;
        }
        if (!reported[name])
        {
            reported[name] = true;
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                "[ADDR] %s %s; features reading it stand down",
                name,
                status == EngineAddressStatus::Missing ? "has no row for this build" :
                status == EngineAddressStatus::Mismatch ? "guard bytes differ" : "is unreadable");
        }
        return 0;
    }

    bool BindModuleRows(const char* feature, const void* module, const EngineRow* rows, size_t count)
    {
        for (size_t i = 0; i < count; ++i)
            *rows[i].out = 0;
        if (!module) return false;

        const auto* base = static_cast<const uint8_t*>(module);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
            base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const uint32_t stamp = nt->FileHeader.TimeDateStamp;
        const uint32_t size = nt->OptionalHeader.SizeOfImage;

        char path[MAX_PATH] = {};
        GetModuleFileNameA(static_cast<HMODULE>(const_cast<void*>(module)), path, MAX_PATH);
        const char* fileName = strrchr(path, '\\');
        fileName = fileName ? fileName + 1 : path;

        std::vector<const BZROpenShim::ModuleAddressEntry*> entries(count, nullptr);
        {
            std::lock_guard<std::mutex> lock(g_ResolveMutex);
            LoadResolveTableLocked();
            for (size_t i = 0; i < count; ++i)
                for (const auto& candidate : g_ModuleAddressTable)
                    if (candidate.name == rows[i].name)
                        entries[i] = &candidate;
        }

        std::string failed;
        for (size_t i = 0; i < count; ++i)
        {
            const BZROpenShim::ModuleAddressEntry* entry = entries[i];
            const char* why = nullptr;
            if (!entry)
                why = "no row";
            else if (_stricmp(entry->module.c_str(), fileName) != 0)
                why = "row names another module";
            else if (entry->timeDateStamp != stamp || entry->sizeOfImage != size)
                why = "module build differs";
            else if (entry->rva + entry->expected.size() > size)
                why = "outside the image";
            else if (!BZROpenShim::EngineAddressBytesMatch(entry->expected, base + entry->rva,
                                                           entry->expected.size()))
                why = "guard bytes differ";
            if (why)
                failed += std::string(failed.empty() ? "" : ", ") + rows[i].name + " (" + why + ")";
        }
        if (!failed.empty())
        {
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "resolve",
                "[ADDR] %s stands down: %s (module %s stamp 0x%08X size 0x%X)",
                feature, failed.c_str(), fileName, stamp, size);
            return false;
        }

        for (size_t i = 0; i < count; ++i)
        {
            *rows[i].out = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(base)) + entries[i]->rva;
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "resolve",
                "[ADDR] %s bound %s at %s+0x%X (%s)", feature, rows[i].name, fileName,
                entries[i]->rva, entries[i]->identity.c_str());
        }
        return true;
    }

}
