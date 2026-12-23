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
            // Unknown results (unreadable/oversized INI, no resolver yet)
            // are negatively cached for a few seconds so hot callers (OV
            // tick, turbo refresh, per-unit decisions) do not re-read the
            // file system at frame rate; they retry after the TTL.
            ULONGLONG g_UnknownRetryTick = 0;
            constexpr ULONGLONG kUnknownRetryMs = 5000;

            // The BZP answer, cached per map name. A map without a script
            // fails the read like an unready file system does, so a failed
            // read is retried only a few times.
            std::string g_BzpName;
            bool g_Bzp = false;
            int g_BzpReadsLeft = 0;
            ULONGLONG g_BzpRetryTick = 0;
            constexpr int kBzpReadAttempts = 3;
            constexpr int kMaxScriptBytes = 1024 * 1024;

            ReadFileFn EngineReadFile()
            {
                static const ReadFileFn read = reinterpret_cast<ReadFileFn>(
                    static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("PathBlock::ReadFile")));
                return read;
            }

            // The queued map name as the engine holds it, else the last known.
            void CopyQueuedMap(char (&map)[Hooks::kQueuedLoadNameBufferLen + 1])
            {
                const uintptr_t queued = Hooks::QueuedLoadNameBufferAddr();
                if (!queued || !SafeCopyName(queued, map) || !map[0])
                    strncpy_s(map, Hooks::g_LastKnownQueuedMissionName, _TRUNCATE);
            }

            std::string MapStem(const char* map)
            {
                std::string stem(map);
                const size_t dot = stem.rfind('.');
                if (dot != std::string::npos)
                    stem.resize(dot);
                return stem;
            }

            Read Classify(const std::string& stem)
            {
                const ReadFileFn read = EngineReadFile();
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
            CopyQueuedMap(map);
            if (mapOut && mapOutSize > 0)
            {
                std::memset(mapOut, 0, mapOutSize);
                std::memcpy(mapOut, map, (std::min)(mapOutSize - 1, std::strlen(map)));
            }
            const std::string stem = MapStem(map);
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

        bool IsCurrentMapBzp()
        {
            AcquireSRWLockExclusive(&g_Lock);
            struct Unlock { ~Unlock() { ReleaseSRWLockExclusive(&g_Lock); } } unlock;
            char map[Hooks::kQueuedLoadNameBufferLen + 1] = {};
            CopyQueuedMap(map);
            const std::string stem = MapStem(map);
            if (stem.empty())
                return false;
            if (g_BzpName != stem)
            {
                g_BzpName = stem;
                g_Bzp = false;
                g_BzpReadsLeft = kBzpReadAttempts;
                g_BzpRetryTick = 0;
            }
            const ULONGLONG now = GetTickCount64();
            if (g_BzpReadsLeft <= 0 || (g_BzpRetryTick != 0 && now - g_BzpRetryTick < kUnknownRetryMs))
                return g_Bzp;
            g_BzpRetryTick = now;
            --g_BzpReadsLeft;
            const ReadFileFn read = EngineReadFile();
            if (!read)
                return g_Bzp;
            std::vector<char> buffer(kMaxScriptBytes);
            int size = 0;
            const std::string script = stem + ".lua";
            if (!SafeEngineRead(read, script.c_str(), size, buffer.data(), kMaxScriptBytes) || size <= 0 ||
                size > kMaxScriptBytes)
                return g_Bzp;
            g_BzpReadsLeft = 0;
            g_Bzp = CoopMapPolicy::IsBzpMapScript(std::string_view(buffer.data(), static_cast<size_t>(size)));
            return g_Bzp;
        }
    }
}
