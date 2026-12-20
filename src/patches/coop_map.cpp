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
                const size_t capacity = (std::min)(Hooks::QueuedLoadNameBufferCapacity(),
                                                   static_cast<size_t>(Hooks::kQueuedLoadNameBufferLen));
                std::memset(out, 0, sizeof(out));
                __try { std::memcpy(out, reinterpret_cast<const void*>(address), capacity); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
                out[capacity] = '\0';
                return true;
            }

            // ReadCurrentMap runs on the sim, render and net threads.
            SRWLOCK g_Lock = SRWLOCK_INIT;
            std::string g_CachedName;
            Read g_CachedRead = Read::Unknown;
            bool g_CacheValid = false;
            // Unknown results (unreadable/oversized INI, no resolver yet)
            // are negatively cached for a few seconds so hot callers (OV
            // tick, turbo refresh, per-unit decisions) do not re-read the
            // file system at frame rate; they retry after the TTL.
            ULONGLONG g_UnknownRetryTick = 0;
            constexpr ULONGLONG kUnknownRetryMs = 5000;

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
            {
                if (g_CachedRead != Read::Unknown ||
                    GetTickCount64() - g_UnknownRetryTick < kUnknownRetryMs)
                    return g_CachedRead;
            }
            const Read result = Classify(stem);
            g_CachedName = stem;
            g_CachedRead = result;
            g_CacheValid = true;
            if (result == Read::Unknown)
                g_UnknownRetryTick = GetTickCount64();
            return result;
        }

        bool IsCurrentMapCoop()
        {
            return ReadCurrentMap(nullptr, 0) == Read::Coop;
        }
    }
}
