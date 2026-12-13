// coop_map.cpp -- is the loaded map a co-op map? (include/coop_map.h)
//
// The queued map's INI is read through the engine file system
// (PathBlock::ReadFile, as kill_ticker and sp_player_paint do), so
// Workshop folders and archives resolve as they do for the game. The
// classification is cached per queued map name; the name buffer is read
// under SEH (it is engine-owned and rewritten by the loader).

#include "coop_map.h"

#include "bzr_hooks_internal.h"
#include "coop_map_policy.h"
#include "hook_engine.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace CoopMap
    {
        namespace
        {
            using ReadFileFn = int(__cdecl*)(const char* name, int* size, void* buffer, int capacity);

            bool SafeEngineRead(ReadFileFn read, const char* name, int& size, void* buffer, int capacity)
            {
                __try { return read(name, &size, buffer, capacity) != 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool SafeCopyName(uintptr_t address, char (&out)[Hooks::kQueuedLoadNameBufferLen + 1])
            {
                __try { std::memcpy(out, reinterpret_cast<const void*>(address), Hooks::kQueuedLoadNameBufferLen); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
                out[Hooks::kQueuedLoadNameBufferLen] = '\0';
                return true;
            }

            // ReadCurrentMap runs on the sim, render and net threads.
            SRWLOCK g_Lock = SRWLOCK_INIT;
            std::string g_CachedName;
            Read g_CachedRead = Read::Unknown;
            bool g_CacheValid = false;

            Read Classify(const std::string& stem)
            {
                static const ReadFileFn read = reinterpret_cast<ReadFileFn>(
                    static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("PathBlock::ReadFile")));
                if (!read || stem.empty())
                    return Read::Unknown;
                std::vector<char> buffer(64 * 1024);
                int size = 0;
                const std::string ini = stem + ".ini";
                if (!SafeEngineRead(read, ini.c_str(), size, buffer.data(), static_cast<int>(buffer.size())) ||
                    size <= 0 || static_cast<size_t>(size) > buffer.size())
                    return Read::Unknown;
                return CoopMapPolicy::IsCoopMapIni(std::string_view(buffer.data(), static_cast<size_t>(size)))
                    ? Read::Coop : Read::NotCoop;
            }
        }

        Read ReadCurrentMap(char* mapOut, size_t mapOutSize)
        {
            AcquireSRWLockExclusive(&g_Lock);
            struct Unlock { ~Unlock() { ReleaseSRWLockExclusive(&g_Lock); } } unlock;
            char map[Hooks::kQueuedLoadNameBufferLen + 1] = {};
            const uintptr_t queued = Hooks::QueuedLoadNameBufferAddr();
            if (!queued || !SafeCopyName(queued, map) || !map[0])
                strncpy_s(map, Hooks::g_LastKnownQueuedMissionName, _TRUNCATE);
            if (mapOut && mapOutSize > 0)
            {
                std::memset(mapOut, 0, mapOutSize);
                std::memcpy(mapOut, map, (std::min)(mapOutSize - 1, std::strlen(map)));
            }
            std::string stem(map);
            const size_t dot = stem.rfind('.');
            if (dot != std::string::npos)
                stem.resize(dot);
            if (stem.empty())
                return Read::Unknown;
            if (g_CacheValid && g_CachedName == stem)
                return g_CachedRead;
            const Read result = Classify(stem);
            // Only cache a settled answer: Unknown (unreadable right now)
            // must not poison a later retry once the file resolves.
            if (result != Read::Unknown)
            {
                g_CachedName = stem;
                g_CachedRead = result;
                g_CacheValid = true;
            }
            return result;
        }

        // Per-unit and per-frame callers (turbo's DecideUnitTurbo, the
        // handshake tick) reach this, and an Unknown map (INI not readable)
        // is never cached, so an unthrottled call would re-read the file
        // each time. One real check per 500 ms; callers in between get the
        // last answer. A map change is picked up within that window.
        bool IsCurrentMapCoop()
        {
            constexpr uint64_t kRecheckMs = 500;
            static std::atomic<uint64_t> lastCheckMs{ 0 };
            static std::atomic<bool> lastCoop{ false };
            const uint64_t now = GetTickCount64();
            const uint64_t last = lastCheckMs.load(std::memory_order_relaxed);
            if (last != 0 && now - last < kRecheckMs)
                return lastCoop.load(std::memory_order_relaxed);
            lastCheckMs.store(now, std::memory_order_relaxed);
            const bool coop = ReadCurrentMap(nullptr, 0) == Read::Coop;
            lastCoop.store(coop, std::memory_order_relaxed);
            return coop;
        }
    }
}
