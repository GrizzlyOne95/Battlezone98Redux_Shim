// long_map_name_fix.cpp -- widen QueuedLoadNameBuffer (16 -> 64) and
// MpMapCrcNameBuffer (20 -> 64) by relocating every safe .text reference and
// raising the nine strncpy / terminator / /GS range-check bounds (#1671).
//
// Intentional exclusions:
//   FUN_004fe280 (save-slot preview, 3 refs: 0x004FE393, 0x004FE5D7,
//   0x004FE728) copies QueuedLoadNameBuffer with unbounded strcpy into a
//   16-byte stack local_18[16], reads 16 bytes from .sav into it, then
//   restores it. Those 3 sites stay on the stock 16-byte buffer (which we
//   zero after relocating the other 61 sites) so opening Load Game during a
//   >15-char mission never smashes its /GS stack cookie.
//
// Bounds kept at 0x10:
//   0x00434318 (FUN_004341c0 state 8 -> FUN_004fdfe0), 0x004FC982, 0x004FD443:
//   on-disk .sav binary field size (16 bytes); their buffer pointers still
//   relocate to the widened buffer.

#include "long_map_name_fix.h"

#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace LongMapNameFix
    {
        namespace
        {
            constexpr const char* kComponent = "LONGMAPNAME";
            constexpr size_t kQueuedPathProbeCapacity = 260;

            alignas(16) char g_QueuedLoadNameBuffer[kWidenedBufferCapacity] = {};
            alignas(16) char g_MpMapCrcNameBuffer[kWidenedBufferCapacity] = {};

            std::atomic<bool> g_Attempted{ false };
            std::atomic<bool> g_Active{ false };

            // ZIX long-filename support (>=16-char loose files in active ZIX
            // directory search paths).
            constexpr size_t kZixSearchPathStride = 0x1004; // char path[4096] + void* zfsHandle
            constexpr size_t kZixSearchPathMaxChars = 4095;
            constexpr size_t kZixMaxSearchPaths = 4096;

            using ZixFileExistsFn = void* (__cdecl*)(const char* name);
            using ZixFindSearchPathFn = const char* (__cdecl*)(const char* name);
            using ZixGetFileSizeFn = long(__cdecl*)(const char* name);
            using ZixReadFileFn = void* (__cdecl*)(const char* name, size_t* outSize, void* buffer, int capacity);
            using EngineMallocFn = void* (__cdecl*)(size_t size);
            using EngineFreeFn = void(__cdecl*)(void* ptr);

            InlineDetour32 g_ZixFileExistsDetour = {};
            InlineDetour32 g_ZixFindSearchPathDetour = {};
            InlineDetour32 g_ZixGetFileSizeDetour = {};
            InlineDetour32 g_ZixReadFileDetour = {};

            ZixFileExistsFn g_OrigZixFileExists = nullptr;
            ZixFindSearchPathFn g_OrigZixFindSearchPath = nullptr;
            ZixGetFileSizeFn g_OrigZixGetFileSize = nullptr;
            ZixReadFileFn g_OrigZixReadFile = nullptr;

            uint32_t g_ZixSearchPathVectorAddr = 0;
            uint32_t g_EngineMallocIatAddr = 0;
            uint32_t g_EngineFreeIatAddr = 0;

            alignas(16) uint8_t g_LongZixSentinel[32] = { 'L', 'O', 'N', 'G', 0 };
            std::atomic<bool> g_LoggedFirstZixServe{ false };

            struct LongItemRecord
            {
                std::vector<uint8_t> bytes; // includes trailing '\0'
                size_t logicalSize = 0;
                int refcount = 0;
            };

            std::mutex g_LongItemsMutex;
            std::unordered_map<std::string, LongItemRecord> g_LongItems;

            struct RefSiteDesc
            {
                const char* rowName;
                uint8_t operandOffset;
            };

            struct BoundSiteDesc
            {
                const char* rowName;
                uint8_t immOffset;
                uint8_t stockValue;
                uint8_t patchedValue;
            };

            constexpr RefSiteDesc kQueuedRefSites[kQueuedRefCount] = {
                { "LongMapQueuedRef_01", 3 }, { "LongMapQueuedRef_02", 1 }, { "LongMapQueuedRef_03", 3 },
                { "LongMapQueuedRef_04", 1 }, { "LongMapQueuedRef_05", 3 }, { "LongMapQueuedRef_06", 2 },
                { "LongMapQueuedRef_07", 1 }, { "LongMapQueuedRef_08", 1 }, { "LongMapQueuedRef_09", 1 },
                { "LongMapQueuedRef_10", 1 }, { "LongMapQueuedRef_11", 1 }, { "LongMapQueuedRef_12", 1 },
                { "LongMapQueuedRef_13", 1 }, { "LongMapQueuedRef_14", 1 }, { "LongMapQueuedRef_15", 1 },
                { "LongMapQueuedRef_16", 1 }, { "LongMapQueuedRef_17", 6 }, { "LongMapQueuedRef_18", 1 },
                { "LongMapQueuedRef_19", 1 }, { "LongMapQueuedRef_20", 3 }, { "LongMapQueuedRef_21", 1 },
                { "LongMapQueuedRef_22", 1 }, { "LongMapQueuedRef_23", 1 }, { "LongMapQueuedRef_24", 3 },
                { "LongMapQueuedRef_25", 1 }, { "LongMapQueuedRef_26", 1 }, { "LongMapQueuedRef_27", 1 },
                { "LongMapQueuedRef_28", 1 }, { "LongMapQueuedRef_29", 3 }, { "LongMapQueuedRef_30", 1 },
                { "LongMapQueuedRef_31", 1 }, { "LongMapQueuedRef_32", 1 }, { "LongMapQueuedRef_33", 1 },
                { "LongMapQueuedRef_34", 1 }, { "LongMapQueuedRef_35", 1 }, { "LongMapQueuedRef_36", 1 },
                { "LongMapQueuedRef_37", 1 }, { "LongMapQueuedRef_38", 1 }, { "LongMapQueuedRef_39", 1 },
                { "LongMapQueuedRef_40", 2 }, { "LongMapQueuedRef_41", 1 }, { "LongMapQueuedRef_42", 1 },
                { "LongMapQueuedRef_43", 1 }, { "LongMapQueuedRef_44", 1 }, { "LongMapQueuedRef_45", 1 },
                { "LongMapQueuedRef_46", 1 }, { "LongMapQueuedRef_47", 2 }, { "LongMapQueuedRef_48", 1 },
                { "LongMapQueuedRef_49", 1 }, { "LongMapQueuedRef_50", 1 }, { "LongMapQueuedRef_51", 3 },
                { "LongMapQueuedRef_52", 1 }, { "LongMapQueuedRef_53", 1 }, { "LongMapQueuedRef_54", 3 },
                { "LongMapQueuedRef_55", 3 }, { "LongMapQueuedRef_56", 3 }, { "LongMapQueuedRef_57", 1 },
                { "LongMapQueuedRef_58", 1 }, { "LongMapQueuedRef_59", 3 }, { "LongMapQueuedRef_60", 1 },
                { "LongMapQueuedRef_61", 2 },
            };

            constexpr RefSiteDesc kCrcRefSites[kCrcRefCount] = {
                { "LongMapCrcRef_01", 1 },
                { "LongMapCrcRef_02", 3 },
                { "LongMapCrcRef_03", 3 },
                { "LongMapCrcRef_04", 1 },
                { "LongMapCrcRef_05", 2 },
            };

            constexpr BoundSiteDesc kBoundSites[kBoundPatchCount] = {
                { "LongMapBound_MpQueuedPush",  1, 0x10, 0x40 },
                { "LongMapBound_MpQueuedImul",  2, 0x0F, 0x3F },
                { "LongMapBound_MpQueuedCmp",   3, 0x10, 0x40 },
                { "LongMapBound_MpCrcPush",     1, 0x14, 0x40 },
                { "LongMapBound_MpCrcImul",     2, 0x13, 0x3F },
                { "LongMapBound_MpCrcCmp",      3, 0x14, 0x40 },
                { "LongMapBound_CliQueuedPush", 1, 0x10, 0x40 },
                { "LongMapBound_CliQueuedImul", 2, 0x0F, 0x3F },
                { "LongMapBound_CliQueuedCmp",  3, 0x10, 0x40 },
            };

            bool IsEnabled()
            {
                bool iniValue = true;
                TryGetUserConfigBool("Fixes", "LongMapNameFix", iniValue);
                bool envEnabled = true;
                const EnvSwitches::EnvSwitch rows[] = {
                    { &envEnabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_LONG_MAP_NAME_FIX", "BZR_DISABLE_LONG_MAP_NAME_FIX" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return iniValue && envEnabled;
            }

            std::vector<uint8_t> PackU32(uint32_t value)
            {
                std::vector<uint8_t> out(4);
                std::memcpy(out.data(), &value, sizeof(value));
                return out;
            }

            bool SafeReadBytes(uint32_t address, void* dst, size_t len) noexcept
            {
                __try
                {
                    std::memcpy(dst, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), len);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool SafeZeroBytes(uint32_t address, size_t len) noexcept
            {
                __try
                {
                    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(address)), 0, len);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool SafeReadCString(uintptr_t address, char* dst, size_t dstCap) noexcept
            {
                if (!address || !dst || dstCap == 0)
                    return false;
                __try
                {
                    const auto* src = reinterpret_cast<const char*>(address);
                    size_t i = 0;
                    for (; i + 1 < dstCap && src[i] != '\0'; ++i)
                        dst[i] = src[i];
                    dst[i] = '\0';
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    dst[0] = '\0';
                    return false;
                }
            }

            char ToLowerAsciiChar(char c) noexcept
            {
                return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
            }

            std::string LowerAscii(const char* s)
            {
                std::string out;
                if (!s)
                    return out;
                for (const char* p = s; *p != 0; ++p)
                    out.push_back(ToLowerAsciiChar(*p));
                return out;
            }

            bool AsciiCaseEqual(const char* a, const char* b) noexcept
            {
                if (!a || !b)
                    return false;
                while (*a && *b)
                {
                    if (ToLowerAsciiChar(*a) != ToLowerAsciiChar(*b))
                        return false;
                    ++a;
                    ++b;
                }
                return *a == '\0' && *b == '\0';
            }

            bool IsRunningUnderWine() noexcept
            {
                static const bool s_Wine = []() noexcept -> bool {
                    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
                    return ntdll && GetProcAddress(ntdll, "wine_get_version") != nullptr;
                }();
                return s_Wine;
            }

            thread_local bool t_LuaAliasActive = false;
            thread_local char t_LuaAliasFrom[kWidenedBufferCapacity] = {};
            thread_local char t_LuaAliasTo[kWidenedBufferCapacity] = {};
            std::atomic<bool> g_LoggedFirstLuaAlias{ false };

            bool FindFileInDirectory(const std::string& dir, const char* name, std::string& outFullPath)
            {
                if (dir.empty() || !name || !*name)
                    return false;
                std::string candidate = dir;
                if (candidate.back() != '\\' && candidate.back() != '/')
                    candidate.push_back('\\');
                candidate += name;

                const DWORD attr = GetFileAttributesA(candidate.c_str());
                if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0)
                {
                    outFullPath = std::move(candidate);
                    return true;
                }

                // Native Windows NTFS is already case-insensitive; only scan
                // the directory for case-insensitive matches under Wine/Proton.
                if (!IsRunningUnderWine())
                    return false;

                std::string pattern = dir;
                if (pattern.back() != '\\' && pattern.back() != '/')
                    pattern.push_back('\\');
                pattern.push_back('*');

                WIN32_FIND_DATAA fd = {};
                HANDLE hFind = FindFirstFileA(pattern.c_str(), &fd);
                if (hFind == INVALID_HANDLE_VALUE)
                    return false;
                bool matched = false;
                do
                {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                        continue;
                    if (AsciiCaseEqual(fd.cFileName, name))
                    {
                        std::string found = dir;
                        if (found.back() != '\\' && found.back() != '/')
                            found.push_back('\\');
                        found += fd.cFileName;
                        outFullPath = std::move(found);
                        matched = true;
                        break;
                    }
                } while (FindNextFileA(hFind, &fd));
                FindClose(hFind);
                return matched;
            }

            bool FindFileInZixPaths(const char* name, std::string& outFullPath, uintptr_t* outSearchPathEntry = nullptr)
            {
                if (outSearchPathEntry)
                    *outSearchPathEntry = 0;
                if (!g_ZixSearchPathVectorAddr || !IsLongFileName(name))
                    return false;

                struct ZixVecHeader
                {
                    uint32_t begin;
                    uint32_t end;
                    uint32_t cap;
                };
                ZixVecHeader vec = {};
                if (!SafeReadBytes(g_ZixSearchPathVectorAddr, &vec, sizeof(vec)))
                    return false;
                if (vec.begin == 0 || vec.end <= vec.begin || vec.cap < vec.end)
                    return false;
                const uint32_t span = vec.end - vec.begin;
                if ((span % kZixSearchPathStride) != 0)
                    return false;
                const size_t count = (std::min)(static_cast<size_t>(span / kZixSearchPathStride), kZixMaxSearchPaths);

                char dirBuf[kZixSearchPathMaxChars + 1] = {};
                for (size_t i = 0; i < count; ++i)
                {
                    const uintptr_t entryAddr = static_cast<uintptr_t>(vec.begin) + i * kZixSearchPathStride;
                    if (!SafeReadCString(entryAddr, dirBuf, sizeof(dirBuf)) || dirBuf[0] == '\0')
                        continue;
                    const DWORD dirAttr = GetFileAttributesA(dirBuf);
                    if (dirAttr == INVALID_FILE_ATTRIBUTES || (dirAttr & FILE_ATTRIBUTE_DIRECTORY) == 0)
                        continue;
                    if (FindFileInDirectory(dirBuf, name, outFullPath))
                    {
                        if (outSearchPathEntry)
                            *outSearchPathEntry = entryAddr;
                        if (!g_LoggedFirstZixServe.exchange(true))
                        {
                            LogShimA(LogLevel::Info, kComponent,
                                     "ZIX long-filename lookup resolved '%s' -> '%s'",
                                     name, outFullPath.c_str());
                        }
                        return true;
                    }
                }
                return false;
            }

            bool GetFileSizeFromPath(const std::string& fullPath, size_t& outSize)
            {
                WIN32_FILE_ATTRIBUTE_DATA fad = {};
                if (!GetFileAttributesExA(fullPath.c_str(), GetFileExInfoStandard, &fad))
                    return false;
                if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                    return false;
                const uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
                                    static_cast<uint64_t>(fad.nFileSizeLow);
                if (sz > static_cast<uint64_t>(INT_MAX))
                    return false;
                outSize = static_cast<size_t>(sz);
                return true;
            }

            bool ReadExactFromHandle(HANDLE hFile, void* dst, size_t size)
            {
                auto* out = static_cast<uint8_t*>(dst);
                size_t remaining = size;
                while (remaining > 0)
                {
                    const DWORD chunk = static_cast<DWORD>((std::min)(remaining, static_cast<size_t>(0x40000000u)));
                    DWORD got = 0;
                    if (!::ReadFile(hFile, out, chunk, &got, nullptr) || got == 0)
                        return false;
                    out += got;
                    remaining -= got;
                }
                return true;
            }

            bool ReadFileToVector(const std::string& fullPath, std::vector<uint8_t>& outBytes, size_t& outLogicalSize)
            {
                HANDLE hFile = CreateFileA(fullPath.c_str(), GENERIC_READ,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hFile == INVALID_HANDLE_VALUE)
                    return false;
                LARGE_INTEGER li = {};
                if (!GetFileSizeEx(hFile, &li) || li.QuadPart < 0 || li.QuadPart > INT_MAX)
                {
                    CloseHandle(hFile);
                    return false;
                }
                const size_t sz = static_cast<size_t>(li.QuadPart);
                outBytes.resize(sz + 1);
                const bool ok = (sz == 0) ? true : ReadExactFromHandle(hFile, outBytes.data(), sz);
                CloseHandle(hFile);
                if (!ok)
                {
                    outBytes.clear();
                    return false;
                }
                outBytes[sz] = 0;
                outLogicalSize = sz;
                return true;
            }

            void* __cdecl ZixFileExistsHook(const char* name)
            {
                name = ResolveLuaScriptAlias(name);
                if (!IsActive() || !IsLongFileName(name))
                    return g_OrigZixFileExists ? g_OrigZixFileExists(name) : nullptr;
                try
                {
                    std::string fullPath;
                    return FindFileInZixPaths(name, fullPath) ? static_cast<void*>(g_LongZixSentinel) : nullptr;
                }
                catch (...)
                {
                    return nullptr;
                }
            }

            const char* __cdecl ZixFindSearchPathHook(const char* name)
            {
                if (!IsActive() || !IsLongFileName(name))
                    return g_OrigZixFindSearchPath ? g_OrigZixFindSearchPath(name) : nullptr;
                try
                {
                    std::string fullPath;
                    uintptr_t entry = 0;
                    if (FindFileInZixPaths(name, fullPath, &entry) && entry != 0)
                        return reinterpret_cast<const char*>(entry);
                    return nullptr;
                }
                catch (...)
                {
                    return nullptr;
                }
            }

            long __cdecl ZixGetFileSizeHook(const char* name)
            {
                if (!IsActive() || !IsLongFileName(name))
                    return g_OrigZixGetFileSize ? g_OrigZixGetFileSize(name) : 0;
                try
                {
                    std::string fullPath;
                    size_t sz = 0;
                    if (FindFileInZixPaths(name, fullPath) && GetFileSizeFromPath(fullPath, sz))
                        return static_cast<long>(sz);
                    return 0;
                }
                catch (...)
                {
                    return 0;
                }
            }

            void* __cdecl ZixReadFileHook(const char* name, size_t* outSize, void* buffer, int capacity)
            {
                if (!IsActive() || !IsLongFileName(name))
                    return g_OrigZixReadFile ? g_OrigZixReadFile(name, outSize, buffer, capacity) : nullptr;

                try
                {
                    std::string fullPath;
                    if (!FindFileInZixPaths(name, fullPath))
                        return nullptr;

                    HANDLE hFile = CreateFileA(fullPath.c_str(), GENERIC_READ,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (hFile == INVALID_HANDLE_VALUE)
                        return nullptr;

                    LARGE_INTEGER li = {};
                    if (!GetFileSizeEx(hFile, &li) || li.QuadPart < 0 || li.QuadPart > INT_MAX)
                    {
                        CloseHandle(hFile);
                        return nullptr;
                    }
                    const size_t sz = static_cast<size_t>(li.QuadPart);

                    if (buffer == nullptr)
                    {
                        EngineMallocFn engineMalloc = nullptr;
                        if (!SafeReadBytes(g_EngineMallocIatAddr, &engineMalloc, sizeof(engineMalloc)) || !engineMalloc)
                        {
                            CloseHandle(hFile);
                            return nullptr;
                        }
                        void* dst = engineMalloc(sz > 0 ? sz : 1);
                        if (!dst)
                        {
                            CloseHandle(hFile);
                            return nullptr;
                        }
                        if (sz == 0)
                            *static_cast<uint8_t*>(dst) = 0;
                        const bool ok = (sz == 0) ? true : ReadExactFromHandle(hFile, dst, sz);
                        CloseHandle(hFile);
                        if (!ok)
                        {
                            EngineFreeFn engineFree = nullptr;
                            if (SafeReadBytes(g_EngineFreeIatAddr, &engineFree, sizeof(engineFree)) && engineFree)
                                engineFree(dst);
                            return nullptr;
                        }
                        if (outSize)
                            *outSize = sz;
                        return dst;
                    }

                    if (capacity < static_cast<int>(sz))
                    {
                        CloseHandle(hFile);
                        return nullptr;
                    }
                    const bool ok = (sz == 0) ? true : ReadExactFromHandle(hFile, buffer, sz);
                    CloseHandle(hFile);
                    if (!ok)
                        return nullptr;
                    if (outSize)
                        *outSize = sz;
                    return buffer;
                }
                catch (...)
                {
                    return nullptr;
                }
            }

            void CaptureStockBuffers(uint32_t oldQueuedAddr, uint32_t oldCrcAddr, uint32_t oldPathAddr) noexcept
            {
                char stockQueued[kStockQueuedLoadNameCapacity] = {};
                char stockPath[kQueuedPathProbeCapacity] = {};
                char stockCrc[kStockMpMapCrcNameCapacity] = {};
                SafeReadBytes(oldQueuedAddr, stockQueued, sizeof(stockQueued));
                if (oldPathAddr != 0)
                    SafeReadBytes(oldPathAddr, stockPath, sizeof(stockPath));
                SafeReadBytes(oldCrcAddr, stockCrc, sizeof(stockCrc));

                SeedWidenedQueuedName(g_QueuedLoadNameBuffer, stockQueued, sizeof(stockQueued),
                                      stockPath, sizeof(stockPath));
                SeedWidenedCrcName(g_MpMapCrcNameBuffer, stockCrc, sizeof(stockCrc));
            }
        }

        void InstallLongMapNameFixIfPossible()
        {
            if (g_Attempted.exchange(true))
                return;

            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent,
                         "disabled; leaving stock 16/20-byte map name buffers (MP list fallback will hide >15-char maps)");
                return;
            }

            uint32_t oldQueuedAddr = 0;
            uint32_t oldCrcAddr = 0;
            uint32_t oldPathAddr = 0;
            uint32_t zixFileExistsAddr = 0;
            uint32_t zixFindSearchPathAddr = 0;
            uint32_t zixGetFileSizeAddr = 0;
            uint32_t zixReadFileAddr = 0;
            uint32_t zixSearchPathSiteAddr = 0;
            uint32_t zixMallocIatSiteAddr = 0;
            uint32_t zixFreeIatSiteAddr = 0;
            std::array<uint32_t, kQueuedRefCount> queuedInstAddrs = {};
            std::array<uint32_t, kCrcRefCount> crcInstAddrs = {};
            std::array<uint32_t, kBoundPatchCount> boundInstAddrs = {};

            std::vector<HookEngine::EngineRow> rows;
            rows.reserve(10 + kQueuedRefCount + kCrcRefCount + kBoundPatchCount);
            rows.push_back({ "QueuedLoadNameBuffer", &oldQueuedAddr });
            rows.push_back({ "MpMapCrcNameBuffer", &oldCrcAddr });
            rows.push_back({ "QueuedLoadPathBuffer", &oldPathAddr });
            rows.push_back({ "LongMapZix_FileExists", &zixFileExistsAddr });
            rows.push_back({ "LongMapZix_FindSearchPath", &zixFindSearchPathAddr });
            rows.push_back({ "LongMapZix_GetFileSize", &zixGetFileSizeAddr });
            rows.push_back({ "LongMapZix_ReadFile", &zixReadFileAddr });
            rows.push_back({ "LongMapZix_SearchPathVectorSite", &zixSearchPathSiteAddr });
            rows.push_back({ "LongMapZix_EngineMallocIatSite", &zixMallocIatSiteAddr });
            rows.push_back({ "LongMapZix_EngineFreeIatSite", &zixFreeIatSiteAddr });
            for (size_t i = 0; i < kQueuedRefCount; ++i)
                rows.push_back({ kQueuedRefSites[i].rowName, &queuedInstAddrs[i] });
            for (size_t i = 0; i < kCrcRefCount; ++i)
                rows.push_back({ kCrcRefSites[i].rowName, &crcInstAddrs[i] });
            for (size_t i = 0; i < kBoundPatchCount; ++i)
                rows.push_back({ kBoundSites[i].rowName, &boundInstAddrs[i] });

            if (!HookEngine::BindEngineRows("Long map name fix", rows.data(), rows.size()))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "stands down: one or more engine rows failed verification; leaving stock buffers");
                return;
            }

            uint32_t zixVecAddr = 0;
            uint32_t mallocIatAddr = 0;
            uint32_t freeIatAddr = 0;
            if (!SafeReadBytes(zixSearchPathSiteAddr + 1, &zixVecAddr, sizeof(zixVecAddr)) || zixVecAddr == 0 ||
                !SafeReadBytes(zixMallocIatSiteAddr + 2, &mallocIatAddr, sizeof(mallocIatAddr)) || mallocIatAddr == 0 ||
                !SafeReadBytes(zixFreeIatSiteAddr + 2, &freeIatAddr, sizeof(freeIatAddr)) || freeIatAddr == 0)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "stands down: could not read ZIX search-path vector or engine allocator IAT slots");
                return;
            }
            g_ZixSearchPathVectorAddr = zixVecAddr;
            g_EngineMallocIatAddr = mallocIatAddr;
            g_EngineFreeIatAddr = freeIatAddr;

            const uint32_t newQueuedAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_QueuedLoadNameBuffer));
            const uint32_t newCrcAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_MpMapCrcNameBuffer));
            const std::vector<uint8_t> oldQueuedBytes = PackU32(oldQueuedAddr);
            const std::vector<uint8_t> newQueuedBytes = PackU32(newQueuedAddr);
            const std::vector<uint8_t> oldCrcBytes = PackU32(oldCrcAddr);
            const std::vector<uint8_t> newCrcBytes = PackU32(newCrcAddr);

            // Build two ordered batches:
            //   1. Pointer relocations (61 QueuedLoadNameBuffer + 5 MpMapCrcNameBuffer)
            //   2. Bound immediate raises (9 imm8 sites)
            // Applying all pointer relocations before any bound raise guarantees
            // that no thread can ever write 64 bytes into a stock 16/20-byte buffer.
            std::vector<HookEngine::PatchDef> refWrites;
            refWrites.reserve(kQueuedRefCount + kCrcRefCount);
            std::vector<HookEngine::PatchDef> boundWrites;
            boundWrites.reserve(kBoundPatchCount);

            for (size_t i = 0; i < kQueuedRefCount; ++i)
            {
                const uint32_t operandAddr = queuedInstAddrs[i] + kQueuedRefSites[i].operandOffset;
                uint32_t observed = 0;
                if (!SafeReadBytes(operandAddr, &observed, sizeof(observed)) || observed != oldQueuedAddr)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "stands down: %s operand at 0x%08X was 0x%08X (expected 0x%08X)",
                             kQueuedRefSites[i].rowName, operandAddr, observed, oldQueuedAddr);
                    return;
                }
                refWrites.push_back({
                    operandAddr, HookEngine::PatchType::DWORD, newQueuedBytes,
                    kQueuedRefSites[i].rowName, true, oldQueuedBytes
                });
            }

            for (size_t i = 0; i < kCrcRefCount; ++i)
            {
                const uint32_t operandAddr = crcInstAddrs[i] + kCrcRefSites[i].operandOffset;
                uint32_t observed = 0;
                if (!SafeReadBytes(operandAddr, &observed, sizeof(observed)) || observed != oldCrcAddr)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "stands down: %s operand at 0x%08X was 0x%08X (expected 0x%08X)",
                             kCrcRefSites[i].rowName, operandAddr, observed, oldCrcAddr);
                    return;
                }
                refWrites.push_back({
                    operandAddr, HookEngine::PatchType::DWORD, newCrcBytes,
                    kCrcRefSites[i].rowName, true, oldCrcBytes
                });
            }

            for (size_t i = 0; i < kBoundPatchCount; ++i)
            {
                const uint32_t immAddr = boundInstAddrs[i] + kBoundSites[i].immOffset;
                uint8_t observed = 0;
                if (!SafeReadBytes(immAddr, &observed, sizeof(observed)) || observed != kBoundSites[i].stockValue)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "stands down: %s immediate at 0x%08X was 0x%02X (expected 0x%02X)",
                             kBoundSites[i].rowName, immAddr,
                             static_cast<unsigned>(observed), static_cast<unsigned>(kBoundSites[i].stockValue));
                    return;
                }
                boundWrites.push_back({
                    immAddr, HookEngine::PatchType::BYTE1, { kBoundSites[i].patchedValue },
                    kBoundSites[i].rowName, true, { kBoundSites[i].stockValue }
                });
            }

            auto countApplied = [](const std::vector<bool>& results) -> size_t {
                size_t n = 0;
                for (bool ok : results)
                {
                    if (ok)
                        ++n;
                }
                return n;
            };

            auto rollbackBatch = [&](const std::vector<HookEngine::PatchDef>& batch,
                                     const std::vector<bool>& results,
                                     size_t& attempted,
                                     size_t& restored) {
                std::vector<HookEngine::PatchDef> rollback;
                for (size_t i = 0; i < batch.size() && i < results.size(); ++i)
                {
                    if (!results[i])
                        continue;
                    rollback.push_back({
                        batch[i].address, batch[i].type, batch[i].expected_original,
                        batch[i].name + " (rollback)", true, batch[i].payload
                    });
                }
                attempted = rollback.size();
                if (rollback.empty())
                {
                    restored = 0;
                    return;
                }
                const std::vector<bool> rbResults = HookEngine::ApplyPatches(rollback);
                restored = countApplied(rbResults);
            };

            // Seed widened buffers from stock before switching pointers so any
            // CLI launch that already wrote QueuedLoadNameBuffer is preserved.
            CaptureStockBuffers(oldQueuedAddr, oldCrcAddr, oldPathAddr);

            // Phase 1: relocate all pointer references first.
            const std::vector<bool> refsApplied = HookEngine::ApplyPatches(refWrites);
            const size_t refsOk = countApplied(refsApplied);
            if (refsOk != refWrites.size())
            {
                size_t rbAttempted = 0;
                size_t rbRestored = 0;
                rollbackBatch(refWrites, refsApplied, rbAttempted, rbRestored);
                LogShimA(rbRestored == rbAttempted ? LogLevel::Warn : LogLevel::Error, kComponent,
                         "stands down: only %u of %u ref sites applied; rolled back %u/%u refs",
                         static_cast<unsigned>(refsOk), static_cast<unsigned>(refWrites.size()),
                         static_cast<unsigned>(rbRestored), static_cast<unsigned>(rbAttempted));
                return;
            }

            // Phase 2: raise bound immediates only after all refs point to widened buffers.
            const std::vector<bool> boundsApplied = HookEngine::ApplyPatches(boundWrites);
            const size_t boundsOk = countApplied(boundsApplied);
            if (boundsOk != boundWrites.size())
            {
                // Always restore bounds back to stock limits BEFORE restoring refs
                // back to stock 16/20-byte buffers.
                size_t rbBoundsAttempted = 0;
                size_t rbBoundsRestored = 0;
                rollbackBatch(boundWrites, boundsApplied, rbBoundsAttempted, rbBoundsRestored);

                size_t rbRefsAttempted = 0;
                size_t rbRefsRestored = 0;
                if (rbBoundsRestored == rbBoundsAttempted)
                    rollbackBatch(refWrites, refsApplied, rbRefsAttempted, rbRefsRestored);

                const bool fullyRestored =
                    (rbBoundsRestored == rbBoundsAttempted) && (rbRefsRestored == rbRefsAttempted);
                LogShimA(fullyRestored ? LogLevel::Warn : LogLevel::Error, kComponent,
                         "stands down: only %u of %u bound sites applied; rolled back bounds %u/%u, refs %u/%u",
                         static_cast<unsigned>(boundsOk), static_cast<unsigned>(boundWrites.size()),
                         static_cast<unsigned>(rbBoundsRestored), static_cast<unsigned>(rbBoundsAttempted),
                         static_cast<unsigned>(rbRefsRestored), static_cast<unsigned>(rbRefsAttempted));
                return;
            }

            // Close the microsecond race where CLI init populated the stock
            // buffer between pre-capture and ApplyPatches suspending threads.
            if (g_QueuedLoadNameBuffer[0] == '\0')
            {
                char lateQueued[kStockQueuedLoadNameCapacity] = {};
                if (SafeReadBytes(oldQueuedAddr, lateQueued, sizeof(lateQueued)) && lateQueued[0] != '\0')
                {
                    char latePath[kQueuedPathProbeCapacity] = {};
                    if (oldPathAddr != 0)
                        SafeReadBytes(oldPathAddr, latePath, sizeof(latePath));
                    SeedWidenedQueuedName(g_QueuedLoadNameBuffer, lateQueued, sizeof(lateQueued),
                                          latePath, sizeof(latePath));
                }
            }
            if (g_MpMapCrcNameBuffer[0] == '\0')
            {
                char lateCrc[kStockMpMapCrcNameCapacity] = {};
                if (SafeReadBytes(oldCrcAddr, lateCrc, sizeof(lateCrc)) && lateCrc[0] != '\0')
                    SeedWidenedCrcName(g_MpMapCrcNameBuffer, lateCrc, sizeof(lateCrc));
            }

            // Install the 4 ZIX inline detours for >=16-char loose files before
            // zeroing the stock buffer, so any failure rolls back cleanly without
            // losing a CLI-seeded map name.
            // Each hook gates on IsActive(), so they pass straight through to
            // their trampolines until g_Active is published below.
            static constexpr uint8_t kFileExistsPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28 };
            static constexpr uint8_t kFindSearchPathPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x38 };
            uint8_t getFileSizePrologue[9] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC };
            const uint32_t getFileSizeFrameBytes = 0x270u;
            std::memcpy(getFileSizePrologue + 5, &getFileSizeFrameBytes, sizeof(getFileSizeFrameBytes));
            static constexpr uint8_t kReadFilePrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };

            const bool d0 = InstallInlineDetour32(g_ZixFileExistsDetour, zixFileExistsAddr,
                                                  reinterpret_cast<void*>(&ZixFileExistsHook),
                                                  sizeof(kFileExistsPrologue), kFileExistsPrologue,
                                                  sizeof(kFileExistsPrologue),
                                                  PublishTrampolineSlot(g_OrigZixFileExists));
            const bool d1 = d0 && InstallInlineDetour32(g_ZixFindSearchPathDetour, zixFindSearchPathAddr,
                                                        reinterpret_cast<void*>(&ZixFindSearchPathHook),
                                                        sizeof(kFindSearchPathPrologue), kFindSearchPathPrologue,
                                                        sizeof(kFindSearchPathPrologue),
                                                        PublishTrampolineSlot(g_OrigZixFindSearchPath));
            const bool d2 = d1 && InstallInlineDetour32(g_ZixGetFileSizeDetour, zixGetFileSizeAddr,
                                                        reinterpret_cast<void*>(&ZixGetFileSizeHook),
                                                        sizeof(getFileSizePrologue), getFileSizePrologue,
                                                        sizeof(getFileSizePrologue),
                                                        PublishTrampolineSlot(g_OrigZixGetFileSize));
            const bool d3 = d2 && InstallInlineDetour32(g_ZixReadFileDetour, zixReadFileAddr,
                                                        reinterpret_cast<void*>(&ZixReadFileHook),
                                                        sizeof(kReadFilePrologue), kReadFilePrologue,
                                                        sizeof(kReadFilePrologue),
                                                        PublishTrampolineSlot(g_OrigZixReadFile));
            if (!d3)
            {
                auto rollbackDetour = [](InlineDetour32& d, const char* label) {
                    if (!d.target || d.patchLen == 0)
                        return;
                    std::vector<uint8_t> orig(d.original.begin(), d.original.begin() + d.patchLen);
                    std::vector<HookEngine::PatchDef> rb;
                    rb.push_back({ static_cast<uint32_t>(d.target), HookEngine::PatchType::BYTES,
                                   std::move(orig), std::string(label) + " (rollback)", false, {} });
                    HookEngine::ApplyPatches(rb);
                };
                if (d2) rollbackDetour(g_ZixGetFileSizeDetour, "LongMapZix_GetFileSize");
                if (d1) rollbackDetour(g_ZixFindSearchPathDetour, "LongMapZix_FindSearchPath");
                if (d0) rollbackDetour(g_ZixFileExistsDetour, "LongMapZix_FileExists");

                size_t rbBoundsAttempted = 0, rbBoundsRestored = 0;
                rollbackBatch(boundWrites, boundsApplied, rbBoundsAttempted, rbBoundsRestored);
                size_t rbRefsAttempted = 0, rbRefsRestored = 0;
                if (rbBoundsRestored == rbBoundsAttempted)
                    rollbackBatch(refWrites, refsApplied, rbRefsAttempted, rbRefsRestored);
                const bool cleanRollback =
                    (rbBoundsRestored == rbBoundsAttempted) && (rbRefsRestored == rbRefsAttempted);
                LogShimA(cleanRollback ? LogLevel::Warn : LogLevel::Error, kComponent,
                         "ZIX long-filename detours failed to install; rollback bounds=%zu/%zu refs=%zu/%zu",
                         rbBoundsRestored, rbBoundsAttempted, rbRefsRestored, rbRefsAttempted);
                return;
            }

            // Zero the stock 16-byte QueuedLoadNameBuffer so FUN_004fe280
            // (save-slot preview, intentionally left on the stock buffer) never
            // sees an over-length string in its unbounded strcpy to local_18[16].
            if (!SafeZeroBytes(oldQueuedAddr, kStockQueuedLoadNameCapacity))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "could not zero stock QueuedLoadNameBuffer at 0x%08X", oldQueuedAddr);
            }

            g_Active.store(true, std::memory_order_release);
            LogShimA(LogLevel::Info, kComponent,
                     "installed: relocated %u/64 QueuedLoadNameBuffer refs (0x%08X -> 0x%08X, cap 64), "
                     "%u/5 MpMapCrcNameBuffer refs (0x%08X -> 0x%08X, cap 64), %u bound bytes raised, "
                     "4 ZIX detours armed (searchPaths=0x%08X)",
                     static_cast<unsigned>(kQueuedRefCount), oldQueuedAddr, newQueuedAddr,
                     static_cast<unsigned>(kCrcRefCount), oldCrcAddr, newCrcAddr,
                     static_cast<unsigned>(kBoundPatchCount), g_ZixSearchPathVectorAddr);
        }

        bool IsActive() noexcept
        {
            return g_Active.load(std::memory_order_acquire);
        }

        uintptr_t QueuedLoadNameBufferAddr() noexcept
        {
            return IsActive() ? reinterpret_cast<uintptr_t>(g_QueuedLoadNameBuffer) : 0;
        }

        uintptr_t MpMapCrcNameBufferAddr() noexcept
        {
            return IsActive() ? reinterpret_cast<uintptr_t>(g_MpMapCrcNameBuffer) : 0;
        }

        size_t QueuedLoadNameBufferCapacity() noexcept
        {
            return IsActive() ? kWidenedBufferCapacity : kStockQueuedLoadNameCapacity;
        }

        bool AcquireItem(const char* name, void*& data)
        {
            if (!IsActive() || !IsLongFileName(name))
                return false;

            try
            {
                const std::string key = LowerAscii(name);
                {
                    std::lock_guard<std::mutex> lock(g_LongItemsMutex);
                    auto it = g_LongItems.find(key);
                    if (it != g_LongItems.end() && it->second.refcount > 0)
                    {
                        ++it->second.refcount;
                        data = it->second.bytes.data();
                        return true;
                    }
                }

                std::string fullPath;
                std::vector<uint8_t> bytes;
                size_t logicalSize = 0;
                if (!FindFileInZixPaths(name, fullPath) || !ReadFileToVector(fullPath, bytes, logicalSize))
                {
                    data = nullptr;
                    return true;
                }

                std::lock_guard<std::mutex> lock(g_LongItemsMutex);
                auto& rec = g_LongItems[key];
                if (rec.refcount <= 0)
                {
                    rec.bytes = std::move(bytes);
                    rec.logicalSize = logicalSize;
                    rec.refcount = 1;
                }
                else
                {
                    ++rec.refcount;
                }
                data = rec.bytes.data();
                return true;
            }
            catch (...)
            {
                data = nullptr;
                return true;
            }
        }

        bool ItemSize(const char* name, size_t& size)
        {
            if (!IsActive() || !IsLongFileName(name))
                return false;

            try
            {
                const std::string key = LowerAscii(name);
                {
                    std::lock_guard<std::mutex> lock(g_LongItemsMutex);
                    auto it = g_LongItems.find(key);
                    if (it != g_LongItems.end() && it->second.refcount > 0)
                    {
                        size = it->second.logicalSize;
                        return true;
                    }
                }

                std::string fullPath;
                size_t fileSize = 0;
                size = (FindFileInZixPaths(name, fullPath) && GetFileSizeFromPath(fullPath, fileSize)) ? fileSize : 0;
                return true;
            }
            catch (...)
            {
                size = 0;
                return true;
            }
        }

        bool ReleaseItem(const char* name)
        {
            if (!IsActive() || !IsLongFileName(name))
                return false;

            try
            {
                const std::string key = LowerAscii(name);
                std::lock_guard<std::mutex> lock(g_LongItemsMutex);
                auto it = g_LongItems.find(key);
                if (it != g_LongItems.end())
                {
                    if (--it->second.refcount <= 0)
                        g_LongItems.erase(it);
                }
                return true;
            }
            catch (...)
            {
                return true;
            }
        }

        ScopedLuaScriptAlias::ScopedLuaScriptAlias() noexcept
        {
            if (!IsActive())
                return;
            try
            {
                char queued[kWidenedBufferCapacity] = {};
                BoundedCopyString(queued, g_QueuedLoadNameBuffer, sizeof(g_QueuedLoadNameBuffer));
                if (queued[0] == '\0')
                    return;

                size_t stemLen = 0;
                while (queued[stemLen] != '\0' && queued[stemLen] != '.')
                    ++stemLen;
                if (stemLen <= 8 || stemLen + 4 >= kWidenedBufferCapacity)
                    return;

                char fullLua[kWidenedBufferCapacity] = {};
                std::memcpy(fullLua, queued, stemLen);
                std::memcpy(fullLua + stemLen, ".lua", 5);

                bool fullExists = false;
                if (IsLongFileName(fullLua))
                {
                    std::string tmp;
                    fullExists = FindFileInZixPaths(fullLua, tmp);
                }
                else if (g_OrigZixFileExists)
                {
                    fullExists = (g_OrigZixFileExists(fullLua) != nullptr);
                }
                if (!fullExists)
                    return;

                char truncLua[kWidenedBufferCapacity] = {};
                std::memcpy(truncLua, queued, 8);
                std::memcpy(truncLua + 8, ".lua", 5);

                m_PrevActive = t_LuaAliasActive;
                std::memcpy(m_PrevFrom, t_LuaAliasFrom, sizeof(m_PrevFrom));
                std::memcpy(m_PrevTo, t_LuaAliasTo, sizeof(m_PrevTo));

                std::memcpy(t_LuaAliasFrom, truncLua, sizeof(t_LuaAliasFrom));
                std::memcpy(t_LuaAliasTo, fullLua, sizeof(t_LuaAliasTo));
                t_LuaAliasActive = true;
                m_Active = true;

                if (!g_LoggedFirstLuaAlias.exchange(true))
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "LuaMissionScriptSetup long-stem alias '%s' -> '%s'",
                             truncLua, fullLua);
                }
            }
            catch (...)
            {
            }
        }

        ScopedLuaScriptAlias::~ScopedLuaScriptAlias() noexcept
        {
            if (!m_Active)
                return;
            t_LuaAliasActive = m_PrevActive;
            std::memcpy(t_LuaAliasFrom, m_PrevFrom, sizeof(t_LuaAliasFrom));
            std::memcpy(t_LuaAliasTo, m_PrevTo, sizeof(t_LuaAliasTo));
        }

        const char* ResolveLuaScriptAlias(const char* name) noexcept
        {
            if (t_LuaAliasActive && name && AsciiCaseEqual(name, t_LuaAliasFrom))
                return t_LuaAliasTo;
            return name;
        }
    }
}
