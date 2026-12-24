// d3d_compile_cache.cpp
// BZR Open Shim - content-addressed DXBC cache and live window for D3DCompile
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Why: on mission load Ogre's Direct3D11 render system compiles ~200 HLSL
// programs synchronously on the main thread through D3DCompile (~0.4 s each).
// That is an 80 s freeze during which the thread never reads its message
// queue, so Windows ghosts the window as "Not responding". Ogre's microcode
// cache is dropped whenever the shader-source fingerprint changes (every
// OpenShim or mod update), so the full recompile repeated after each update.
//
// What: RenderSystem_Direct3D11.dll's import of D3DCompile is redirected.
// The source is run through D3DPreprocess (same defines and include handler
// the caller passed), and the output plus entry point, target and flags key a
// DXBC file under <game root>/openshim/cache/shaders/dxbc. A hit returns the stored
// blob. A miss runs the real D3DCompile on a worker thread while the calling
// thread pumps its message queue (PM_NOREMOVE, as terrain_native_hd does),
// then stores the result. If the worker hits any exception, the compile is
// redone inline so C++ exceptions reach Ogre as on the stock path.
//
// The worker compiles the PREPROCESSED text (no defines, no include handler).
// Ogre's include handler opens resources under the ResourceGroupManager lock,
// which the calling thread already holds when it compiles during resource
// group initialisation (OpenShim's EnsureEnhancedResourceGroup); calling it
// from the worker deadlocked the game at startup on any cache miss. Compiling
// the preprocessed text also makes the stored blob match its cache key.
//
// Fail closed: any unresolved export or failed preprocess leaves the stock
// compile path. OPENSHIM_DISABLE_DXBC_CACHE (or the existing
// OPENSHIM_DISABLE_SHADER_CACHE / BZR_DISABLE_SHADER_CACHE) leaves the
// renderer stock. A failed cache write latches the cache off.
//
// Seed: a miss in openshim/cache/shaders/dxbc then looks in the read-only pack
// <game root>/openshim/renderer/enhanced/openshim_dxbc_seed.pack, shipped in
// the renderer asset set (built by tools/build_dxbc_seed.py from a warm
// cache). A fresh install or a cleared cache then serves those programs
// instead of compiling them (the cold MP game room spent ~19 s compiling 188).
// A seed hit is copied into openshim/cache/shaders/dxbc. Stale seed entries simply miss.
#include "hook_engine.h"
#include "d3d_compile_cache.h"
#include "diagnostic_switch.h"
#include "dxbc_cache_policy.h"
#include "dxbc_prewarm_policy.h"
#include "iat_patch.h"
#include "ogre_shader_cache.h"
#include "openshim_layout.h"
#include "shim_log.h"

#include <Windows.h>
#include <d3dcommon.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "shadercache";
        constexpr DWORD kPumpIntervalMs = 50;
        constexpr ULONGLONG kSlowCompileMs = 500;
        constexpr uint32_t kSummaryEvery = 50;
        constexpr int kMaxInstallFaults = 5;

        using FnD3DCompile = HRESULT(WINAPI*)(
            LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        using FnD3DPreprocess = HRESULT(WINAPI*)(
            LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
            ID3DBlob**, ID3DBlob**);
        using FnD3DCreateBlob = HRESULT(WINAPI*)(SIZE_T, ID3DBlob**);

        // Set once under the install mutex, before the IAT patch exists.
        FnD3DCompile g_RealD3DCompile = nullptr;
        FnD3DPreprocess g_Preprocess = nullptr;
        FnD3DCreateBlob g_CreateBlob = nullptr;
        std::wstring g_CacheDir;
        std::wstring g_SeedPath;

        // Loaded once, on the first cache miss; read-only afterwards.
        std::vector<uint8_t> g_Seed;
        std::vector<DxbcCachePolicy::SeedRecord> g_SeedIndex;
        std::once_flag g_SeedOnce;
        std::atomic<bool> g_SeedReady{ false }; // LoadSeed finished (index final)
        std::atomic<uint32_t> g_SeedHits{ 0 };

        std::atomic<uint32_t> g_Hits{ 0 };
        std::atomic<uint32_t> g_MemHits{ 0 };
        std::atomic<uint32_t> g_Misses{ 0 };
        std::atomic<uint32_t> g_Passthrough{ 0 };
        std::atomic<uint32_t> g_Writes{ 0 };
        std::atomic<bool> g_CacheOff{ false };   // a cache write failed: pass straight through
        std::atomic<bool> g_WorkerFaultLogged{ false };
        std::atomic<bool> g_InstallDone{ false };

        // Bounded in-memory DXBC cache so mission reloads and Leave Game avoid
        // repeated disk opens and D3DPreprocess work within the same session.
        constexpr size_t kMaxMemCacheBytes = 64ull * 1024 * 1024;
        std::mutex g_MemCacheMutex;
        std::unordered_map<uint64_t, std::vector<uint8_t>> g_MemCache;
        size_t g_MemCacheBytes = 0;

        bool ReadMemCache(uint64_t key, std::vector<uint8_t>& blob)
        {
            std::lock_guard<std::mutex> lock(g_MemCacheMutex);
            auto it = g_MemCache.find(key);
            if (it == g_MemCache.end())
                return false;
            blob = it->second;
            return true;
        }

        void StoreMemCache(uint64_t key, const void* data, size_t size)
        {
            if (!data || size == 0 || size > DxbcCachePolicy::kMaxBlobBytes)
                return;
            std::lock_guard<std::mutex> lock(g_MemCacheMutex);
            if (g_MemCache.find(key) != g_MemCache.end())
                return;
            if (g_MemCacheBytes + size > kMaxMemCacheBytes)
                return;
            const auto* bytes = static_cast<const uint8_t*>(data);
            g_MemCache.emplace(key, std::vector<uint8_t>(bytes, bytes + size));
            g_MemCacheBytes += size;
        }

        // Fast key for self-contained shaders (pInclude == nullptr) so repeat
        // hits can skip D3DPreprocess completely.
        uint64_t ComputeRawKey(const void* src, size_t srcSize, const D3D_SHADER_MACRO* defines,
                               const char* entry, const char* target, UINT flags1, UINT flags2)
        {
            std::string folded;
            if (defines)
            {
                for (const D3D_SHADER_MACRO* m = defines; m->Name; ++m)
                {
                    folded.append(m->Name);
                    folded.push_back('=');
                    if (m->Definition)
                        folded.append(m->Definition);
                    folded.push_back(';');
                }
            }
            folded.push_back('\n');
            folded.append(static_cast<const char*>(src), srcSize);
            return DxbcCachePolicy::ComputeKey(folded.data(), folded.size(), entry, target, flags1, flags2);
        }

        bool EnvFlagSet(const char* name)
        {
            char value[16] = {};
            const DWORD len = GetEnvironmentVariableA(name, value, sizeof(value));
            if (len == 0 || len >= sizeof(value))
                return len >= sizeof(value);
            return !(value[0] == '0' && value[1] == '\0');
        }

        std::filesystem::path GetGameRootDirectory()
        {
            wchar_t buffer[MAX_PATH] = {};
            const DWORD len = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
            if (len == 0 || len >= MAX_PATH)
                return {};
            return std::filesystem::path(buffer).parent_path();
        }

        void PumpMessages()
        {
            MSG pending;
            PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE);
        }

        std::wstring EntryPath(uint64_t key)
        {
            char hex[17];
            DxbcCachePolicy::HexName(key, hex);
            std::wstring path = g_CacheDir;
            path += L'\\';
            for (const char* c = hex; *c; ++c)
                path += static_cast<wchar_t>(*c);
            path += L".dxbc";
            return path;
        }

        bool ReadEntry(uint64_t key, size_t preprocessedSize, std::vector<uint8_t>& blob)
        {
            const std::wstring path = EntryPath(key);
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;
            LARGE_INTEGER size{};
            std::vector<uint8_t> data;
            bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
                      size.QuadPart <= static_cast<LONGLONG>(DxbcCachePolicy::kMaxBlobBytes) + 64;
            if (ok)
            {
                data.resize(static_cast<size_t>(size.QuadPart));
                DWORD got = 0;
                ok = ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &got, nullptr) &&
                     got == data.size();
            }
            CloseHandle(file);
            size_t offset = 0, blobSize = 0;
            if (!ok || !DxbcCachePolicy::ValidateEntry(data.data(), data.size(), key,
                                                       preprocessedSize, &offset, &blobSize))
                return false;
            blob.assign(data.begin() + offset, data.begin() + offset + blobSize);
            return true;
        }

        void LoadSeed()
        {
            HANDLE file = CreateFileW(g_SeedPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                LogShimA(LogLevel::Info, kComponent, "[DXBC] no seed pack");
                return;
            }
            LARGE_INTEGER size{};
            bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
                      size.QuadPart <= 64ll * 1024 * 1024;
            if (ok)
            {
                try
                {
                    // 32-bit process: an allocation failure must not reach Ogre.
                    g_Seed.resize(static_cast<size_t>(size.QuadPart));
                    DWORD got = 0;
                    ok = ReadFile(file, g_Seed.data(), static_cast<DWORD>(g_Seed.size()), &got, nullptr) &&
                         got == g_Seed.size();
                }
                catch (...)
                {
                    ok = false;
                }
            }
            CloseHandle(file);
            if (!ok || !DxbcCachePolicy::IndexSeedPack(g_Seed.data(), g_Seed.size(), g_SeedIndex))
            {
                g_Seed.clear();
                g_Seed.shrink_to_fit();
                g_SeedIndex.clear();
                LogShimA(LogLevel::Warn, kComponent, "[DXBC] seed pack unreadable or malformed; ignored");
                return;
            }
            LogShimA(LogLevel::Info, kComponent, "[DXBC] seed pack: %zu entries, %zu bytes",
                     g_SeedIndex.size(), g_Seed.size());
        }

        bool ReadSeed(uint64_t key, size_t preprocessedSize, std::vector<uint8_t>& blob)
        {
            std::call_once(g_SeedOnce, [] {
                LoadSeed();
                g_SeedReady.store(true, std::memory_order_release);
            });
            const DxbcCachePolicy::SeedRecord* r = DxbcCachePolicy::FindSeed(g_SeedIndex, key);
            size_t offset = 0, blobSize = 0;
            if (!r || !DxbcCachePolicy::ValidateEntry(g_Seed.data() + r->offset, r->size, key,
                                                      preprocessedSize, &offset, &blobSize))
                return false;
            const uint8_t* entry = g_Seed.data() + r->offset;
            blob.assign(entry + offset, entry + offset + blobSize);
            return true;
        }

        // False when the cache directory looks unusable (cannot create or
        // write the temp file, flush fails, rename fails).
        bool WriteEntry(uint64_t key, size_t preprocessedSize, const void* blob, size_t blobSize)
        {
            if (blobSize == 0 || blobSize > DxbcCachePolicy::kMaxBlobBytes)
                return true;
            const std::wstring path = EntryPath(key);
            // Per thread: the prewarm worker writes alongside the game thread.
            const std::wstring temp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                                      std::to_wstring(GetCurrentThreadId()) + L".tmp";
            HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;
            const DxbcCachePolicy::EntryHeader header =
                DxbcCachePolicy::MakeHeader(key, preprocessedSize, blob, blobSize);
            DWORD wrote = 0;
            const bool ok = WriteFile(file, &header, sizeof(header), &wrote, nullptr) &&
                            wrote == sizeof(header) &&
                            WriteFile(file, blob, static_cast<DWORD>(blobSize), &wrote, nullptr) &&
                            wrote == blobSize &&
                            FlushFileBuffers(file);
            CloseHandle(file);
            if (!ok)
            {
                DeleteFileW(temp.c_str());
                return false;
            }
            if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                // The prewarm worker and the game can store the same key at
                // once; the loser's rename may fail on the winner's file. The
                // content is identical, so an entry already there is success.
                const DWORD err = GetLastError();
                DeleteFileW(temp.c_str());
                if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
                {
                    SetLastError(err);
                    return false;
                }
                return true;
            }
            ++g_Writes;
            return true;
        }

        struct CompileJob
        {
            LPCVOID src; SIZE_T srcSize; LPCSTR name;
            const D3D_SHADER_MACRO* defines; ID3DInclude* include;
            LPCSTR entry; LPCSTR target; UINT flags1; UINT flags2;
            ID3DBlob* code = nullptr;
            ID3DBlob* errors = nullptr;
            HRESULT hr = E_FAIL;
            bool ok = false;
        };

        // Any exception on the worker (SEH or C++) ends the attempt; the caller
        // then recompiles inline so a C++ exception from Ogre's include handler
        // propagates to Ogre exactly as on the stock path.
        void RunCompileGuarded(CompileJob* job)
        {
            __try
            {
                job->hr = g_RealD3DCompile(job->src, job->srcSize, job->name, job->defines,
                                           job->include, job->entry, job->target, job->flags1,
                                           job->flags2, &job->code, &job->errors);
                job->ok = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                job->ok = false;
                job->code = nullptr;
                job->errors = nullptr;
            }
        }

        DWORD WINAPI CompileThread(LPVOID param)
        {
            const HookEngine::CodeHoldExclusion holdExclusion; // D3DCompile only
            RunCompileGuarded(static_cast<CompileJob*>(param));
            return 0;
        }

        // Real compile on a worker while this thread keeps the window alive.
        // Returns false when the worker could not run to completion (thread
        // creation failed or it faulted); the caller must compile inline.
        bool CompileWhilePumping(CompileJob& job)
        {
            HANDLE worker = CreateThread(nullptr, 0, CompileThread, &job, 0, nullptr);
            if (!worker)
                return false;
            while (WaitForSingleObject(worker, kPumpIntervalMs) == WAIT_TIMEOUT)
                PumpMessages();
            CloseHandle(worker);
            if (!job.ok && !g_WorkerFaultLogged.exchange(true))
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "[DXBC] compile worker faulted; compiling inline (logged once)");
            }
            return job.ok;
        }

        void LogSummaryIfDue()
        {
            const uint32_t total = g_Hits + g_Misses + g_Passthrough;
            if (total % kSummaryEvery != 0)
                return;
            LogShimA(LogLevel::Info, kComponent,
                "[DXBC] compiles=%u hits=%u (mem %u, seed %u) misses=%u stored=%u passthrough=%u",
                total, g_Hits.load(), g_MemHits.load(), g_SeedHits.load(), g_Misses.load(),
                g_Writes.load(), g_Passthrough.load());
        }

        // Preprocess under SEH: a faulting include handler must not take the
        // process down where the stock path would have survived. Kept apart
        // from the hook so no object needing unwinding shares its frame.
        HRESULT PreprocessGuarded(LPCVOID src, SIZE_T size, LPCSTR name,
                                  const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                                  ID3DBlob** pre, ID3DBlob** errors)
        {
            __try
            {
                return g_Preprocess(src, size, name, defines, include, pre, errors);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                *pre = nullptr;
                *errors = nullptr;
                return E_FAIL;
            }
        }

        // ---------------------------------------------------------------
        // Background prewarm (dxbc_prewarm_policy.h). The hook records each
        // compile request; in the shell one low-priority worker re-reads the
        // sources from disk and compiles keys the cache lacks. The worker
        // calls only D3DPreprocess/D3DCompile (device-free, thread-safe) and
        // file APIs: never the device, Ogre or game state.
        // ---------------------------------------------------------------
        constexpr char kPrewarmComponent[] = "shadercache";
        constexpr DWORD kPrewarmShutdownJoinMs = 250;
        constexpr DWORD kPrewarmQuietPollMs = 500;

        bool g_PrewarmEnabled = false;          // set once at install, before the hook exists
        std::wstring g_ManifestPath;
        std::mutex g_ManifestMutex;
        std::unordered_map<uint64_t, DxbcPrewarm::Record> g_Records;
        bool g_ManifestDirty = false;

        // Programs built from text in memory reach D3DCompile with no source
        // name (OpenShim's generated Enhanced and terrain programs; Ogre passes
        // its empty file name). They are the slow compiles: a changed include
        // made the Enhanced terrain fragment programs compile for 1-7 s each at
        // mission load. Their text is kept beside the manifest, named by its
        // hash, and recorded under that name; the worker preprocesses the kept
        // text against today's include files, so an edited include still gives
        // the new key. The text itself is the generator's output, so a change
        // to the generator (a new OpenShim build) is not foreseen.
        constexpr char kMemorySourcePrefix[] = "@memory:";
        std::unordered_map<uint64_t, std::string> g_PendingSources; // raw hash -> text, under g_ManifestMutex

        bool IsMemorySource(const std::string& source)
        {
            return source.rfind(kMemorySourcePrefix, 0) == 0;
        }

        std::wstring MemorySourcePath(uint64_t rawHash)
        {
            char name[17];
            DxbcCachePolicy::HexName(rawHash, name);
            return (std::filesystem::path(g_ManifestPath).parent_path() / L"prewarm_sources" /
                    (std::wstring(name, name + 16) + L".hlsl")).wstring();
        }
        std::atomic<uint64_t> g_LastGameCompileMs{ 0 };
        std::atomic<bool> g_ShellSeen{ false };
        std::atomic<bool> g_MissionActive{ false };
        std::atomic<bool> g_PrewarmStopping{ false };
        std::atomic<bool> g_PrewarmFirstPassLogged{ false };
        std::mutex g_PrewarmThreadMutex;
        HANDLE g_PrewarmThread = nullptr;
        HANDLE g_PrewarmWake = nullptr;   // auto-reset: run a pass
        HANDLE g_PrewarmStop = nullptr;   // manual-reset: shutting down

        std::string Utf8(const std::wstring& w)
        {
            if (w.empty())
                return {};
            const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                              nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
            if (n > 0)
                WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n,
                                    nullptr, nullptr);
            return out;
        }

        std::wstring Wide(const std::string& s)
        {
            if (s.empty())
                return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring out(static_cast<size_t>(n > 0 ? n : 0), L'\0');
            if (n > 0)
                MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
            return out;
        }

        bool ReadWholeFile(const std::wstring& path, std::string& out, size_t maxBytes)
        {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;
            LARGE_INTEGER size{};
            bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 &&
                      size.QuadPart <= static_cast<LONGLONG>(maxBytes);
            if (ok)
            {
                try
                {
                    out.resize(static_cast<size_t>(size.QuadPart));
                    DWORD got = 0;
                    ok = out.empty() ||
                         (ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) &&
                          got == out.size());
                }
                catch (...)
                {
                    ok = false;
                }
            }
            CloseHandle(file);
            return ok;
        }

        bool WriteFileAtomic(const std::wstring& path, const std::string& data)
        {
            const std::wstring temp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                                      std::to_wstring(GetCurrentThreadId()) + L".tmp";
            HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;
            DWORD wrote = 0;
            const bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) &&
                            wrote == data.size();
            CloseHandle(file);
            if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                DeleteFileW(temp.c_str());
                return false;
            }
            return true;
        }

        void LoadManifest()
        {
            std::string text;
            std::vector<DxbcPrewarm::Record> records;
            if (!ReadWholeFile(g_ManifestPath, text, 16u * 1024u * 1024u) ||
                !DxbcPrewarm::Parse(text, records))
                return;
            std::lock_guard<std::mutex> lock(g_ManifestMutex);
            for (DxbcPrewarm::Record& r : records)
            {
                const uint64_t id = DxbcPrewarm::RequestId(r);
                g_Records[id] = std::move(r);
            }
        }

        // Serialises writers: the worker after a pass and the game thread at
        // mission start/end both save, through one temp file.
        std::mutex g_ManifestSaveMutex;

        // `fromGameThread`: never wait for the worker's save (it writes at
        // background I/O priority, during the load); the dirty flag stays set
        // and the next save writes it.
        void SaveManifestIfDirty(bool fromGameThread = false)
        {
            std::unique_lock<std::mutex> saveLock(g_ManifestSaveMutex, std::defer_lock);
            if (fromGameThread)
            {
                if (!saveLock.try_lock())
                    return;
            }
            else
            {
                saveLock.lock();
            }
            std::vector<DxbcPrewarm::Record> records;
            std::unordered_map<uint64_t, std::string> sources;
            {
                // Copy only: the game thread must not find this held for long.
                std::lock_guard<std::mutex> lock(g_ManifestMutex);
                if (!g_ManifestDirty || g_ManifestPath.empty())
                    return;
                records.reserve(g_Records.size());
                for (const auto& kv : g_Records)
                    records.push_back(kv.second);
                sources.swap(g_PendingSources);
                g_ManifestDirty = false;
            }
            if (!sources.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(MemorySourcePath(0)).parent_path(), ec);
                std::unordered_map<uint64_t, std::string> failed;
                for (auto& kv : sources)
                {
                    const std::wstring path = MemorySourcePath(kv.first);
                    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
                        !WriteFileAtomic(path, kv.second))
                        failed.emplace(kv.first, std::move(kv.second));
                }
                if (!failed.empty())
                {
                    std::lock_guard<std::mutex> lock(g_ManifestMutex);
                    for (auto& kv : failed)
                        g_PendingSources.emplace(kv.first, std::move(kv.second));
                    g_ManifestDirty = true;
                }
            }
            if (!WriteFileAtomic(g_ManifestPath, DxbcPrewarm::Serialize(records)))
            {
                std::lock_guard<std::mutex> lock(g_ManifestMutex);
                g_ManifestDirty = true;
            }
        }

        // Game thread, from the hook: cheap when the request is already known
        // (one source hash and a map lookup).
        void RecordCompileRequest(LPCSTR sourceName, const D3D_SHADER_MACRO* defines, LPCSTR entry,
                                  LPCSTR target, UINT flags1, UINT flags2, uint64_t key,
                                  LPCVOID src, SIZE_T srcSize)
        {
            if (!g_PrewarmEnabled || !src || srcSize == 0)
                return;
            try
            {
                const bool nameless = !sourceName || !*sourceName;
                const uint64_t rawHash = DxbcPrewarm::RawHash(src, srcSize);
                DxbcPrewarm::Record probe;
                if (nameless)
                {
                    char name[17];
                    DxbcCachePolicy::HexName(rawHash, name);
                    probe.source = std::string(kMemorySourcePrefix) + std::string(name, 16);
                }
                else
                {
                    probe.source = sourceName;
                }
                if (defines)
                {
                    for (const D3D_SHADER_MACRO* m = defines; m->Name; ++m)
                        probe.defines.push_back({ m->Name, m->Definition ? m->Definition : "" });
                }
                probe.entry = entry ? entry : "";
                probe.target = target ? target : "";
                probe.flags1 = flags1;
                probe.flags2 = flags2;
                const uint64_t id = DxbcPrewarm::RequestId(probe);
                bool refuted = false;
                {
                    // Never wait on the background worker (priority inversion
                    // during a load); a dropped observation only costs a
                    // prewarm, and the next compile of the program records it.
                    std::unique_lock<std::mutex> lock(g_ManifestMutex, std::try_to_lock);
                    if (!lock.owns_lock())
                        return;
                    auto it = g_Records.find(id);
                    if (it == g_Records.end())
                    {
                        if (nameless)
                        {
                            const std::wstring keptPath = MemorySourcePath(rawHash);
                            probe.path = Utf8(keptPath);
                            if (GetFileAttributesW(keptPath.c_str()) == INVALID_FILE_ATTRIBUTES)
                                g_PendingSources.emplace(rawHash, std::string(static_cast<const char*>(src), srcSize));
                        }
                        it = g_Records.emplace(id, std::move(probe)).first;
                        g_ManifestDirty = true;
                    }
                    if (DxbcPrewarm::ObserveCompile(it->second, key, rawHash,
                                                    static_cast<uint32_t>(srcSize), nullptr, &refuted))
                        g_ManifestDirty = true;
                }
                if (refuted)
                {
                    LogShimA(LogLevel::Warn, kPrewarmComponent,
                        "[DXBC-PREWARM] game key differs from prewarmed key for source=%s entry=%s; "
                        "this program is no longer prewarmed", sourceName ? sourceName : "", entry ? entry : "");
                }
            }
            catch (...)
            {
                // Out of memory in a 32-bit process: recording is optional.
            }
        }

        // Basename (lower case) -> candidate files under the folders the game
        // loads shaders from. Built at most once per pass, only when a record
        // has no usable path.
        using FileIndex = std::unordered_map<std::wstring, std::vector<std::wstring>>;

        std::wstring LowerBaseName(const std::wstring& name)
        {
            const size_t slash = name.find_last_of(L"/\\");
            std::wstring base = slash == std::wstring::npos ? name : name.substr(slash + 1);
            for (wchar_t& c : base)
                c = static_cast<wchar_t>(towlower(c));
            return base;
        }

        bool IsShaderSourceExtension(const std::wstring& ext)
        {
            std::wstring e = ext;
            for (wchar_t& c : e)
                c = static_cast<wchar_t>(towlower(c));
            return e == L".hlsl" || e == L".hlsli" || e == L".fx" || e == L".fxh" ||
                   e == L".h" || e == L".inc" || e == L".cg";
        }

        void BuildFileIndex(FileIndex& index)
        {
            const std::filesystem::path root = GetGameRootDirectory();
            if (root.empty())
                return;
            std::vector<std::filesystem::path> roots = {
                root / L"openshim" / L"renderer",
                root / L"BZ_ASSETS_CORE" / L"pc" / L"programs",
                root / L"mods",
                root / L"addon",
                // Steam: steamapps\common\<game> -> steamapps\workshop\content\301650
                root.parent_path().parent_path() / L"workshop" / L"content" / L"301650",
            };
            for (const std::filesystem::path& dir : roots)
            {
                std::error_code ec;
                if (!std::filesystem::is_directory(dir, ec))
                    continue;
                std::filesystem::recursive_directory_iterator it(
                    dir, std::filesystem::directory_options::skip_permission_denied, ec);
                for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
                {
                    // Incomplete index: unresolved records retry next pass.
                    if (g_PrewarmStopping.load(std::memory_order_relaxed) ||
                        g_MissionActive.load(std::memory_order_relaxed))
                        return;
                    std::error_code fe;
                    if (!it->is_regular_file(fe) || !IsShaderSourceExtension(it->path().extension().wstring()))
                        continue;
                    index[LowerBaseName(it->path().filename().wstring())].push_back(it->path().wstring());
                }
            }
        }

        uint64_t FileStamp(const std::vector<std::wstring>& paths, bool* firstExists)
        {
            DxbcCachePolicy::Hasher h;
            for (size_t i = 0; i < paths.size(); ++i)
            {
                WIN32_FILE_ATTRIBUTE_DATA data{};
                const bool exists = GetFileAttributesExW(paths[i].c_str(), GetFileExInfoStandard, &data) != 0;
                if (i == 0 && firstExists)
                    *firstExists = exists;
                h.Field(paths[i].data(), paths[i].size() * sizeof(wchar_t));
                if (exists)
                {
                    h.U32(data.nFileSizeLow);
                    h.U32(data.nFileSizeHigh);
                    h.U32(data.ftLastWriteTime.dwLowDateTime);
                    h.U32(data.ftLastWriteTime.dwHighDateTime);
                }
                else
                {
                    h.U32(0xFFFFFFFFu);
                }
            }
            return h.Value();
        }

        std::vector<std::wstring> StampPaths(const DxbcPrewarm::Record& r)
        {
            std::vector<std::wstring> paths;
            paths.push_back(Wide(r.path));
            for (const std::string& inc : r.includes)
                paths.push_back(Wide(inc));
            return paths;
        }

        // Resolves #include like Ogre's handler does for loose files: the
        // including program's folder first, then any indexed file of that name.
        class DiskInclude final : public ID3DInclude
        {
        public:
            DiskInclude(std::filesystem::path dir, FileIndex& index, bool& indexBuilt)
                : m_dir(std::move(dir)), m_index(index), m_indexBuilt(indexBuilt) {}

            std::vector<std::wstring> opened;

            HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR fileName, LPCVOID,
                                           LPCVOID* data, UINT* bytes) override
            {
                try
                {
                    if (!fileName || !data || !bytes)
                        return E_INVALIDARG;
                    const std::wstring name = Wide(fileName);
                    std::wstring path = (m_dir / name).wstring();
                    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
                    {
                        if (!m_indexBuilt)
                        {
                            BuildFileIndex(m_index);
                            m_indexBuilt = true;
                        }
                        const auto it = m_index.find(LowerBaseName(name));
                        if (it == m_index.end() || it->second.empty())
                            return E_FAIL;
                        path = it->second.front();
                    }
                    std::string text;
                    if (!ReadWholeFile(path, text, 4u * 1024u * 1024u))
                        return E_FAIL;
                    char* buffer = new char[text.size() + 1];
                    std::memcpy(buffer, text.data(), text.size());
                    buffer[text.size()] = '\0';
                    opened.push_back(path);
                    *data = buffer;
                    *bytes = static_cast<UINT>(text.size());
                    return S_OK;
                }
                catch (...)
                {
                    return E_FAIL;
                }
            }

            HRESULT STDMETHODCALLTYPE Close(LPCVOID data) override
            {
                delete[] static_cast<const char*>(data);
                return S_OK;
            }

        private:
            std::filesystem::path m_dir;
            FileIndex& m_index;
            bool& m_indexBuilt;
        };

        bool KeyCached(uint64_t key)
        {
            if (GetFileAttributesW(EntryPath(key).c_str()) != INVALID_FILE_ATTRIBUTES)
                return true;
            // Never load the seed here: the game thread would wait in
            // call_once on this thread's background-priority read.
            return g_SeedReady.load(std::memory_order_acquire) &&
                   DxbcCachePolicy::FindSeed(g_SeedIndex, key) != nullptr;
        }

        enum class WaitResult { Run, Mission, Stop };

        // Between records: run, wait out a burst of game compiles, or give up
        // the pass (mission loading/running, shutdown).
        WaitResult WaitForGate()
        {
            for (;;)
            {
                const DxbcPrewarm::Gate gate = DxbcPrewarm::Evaluate(
                    g_PrewarmStopping.load(), g_ShellSeen.load(), g_MissionActive.load(),
                    GetTickCount64(), g_LastGameCompileMs.load());
                if (gate == DxbcPrewarm::Gate::Run)
                    return WaitResult::Run;
                if (gate == DxbcPrewarm::Gate::Stop)
                    return WaitResult::Stop;
                if (g_MissionActive.load() || !g_ShellSeen.load())
                    return WaitResult::Mission;
                if (WaitForSingleObject(g_PrewarmStop, kPrewarmQuietPollMs) == WAIT_OBJECT_0)
                    return WaitResult::Stop;
            }
        }

        void RunPrewarmPass()
        {
            const ULONGLONG t0 = GetTickCount64();
            std::vector<std::pair<uint64_t, DxbcPrewarm::Record>> work;
            {
                std::lock_guard<std::mutex> lock(g_ManifestMutex);
                work.reserve(g_Records.size());
                for (const auto& kv : g_Records)
                    work.emplace_back(kv.first, kv.second);
            }

            FileIndex index;
            bool indexBuilt = false;
            uint32_t checked = 0, compiled = 0, skipped = 0, failed = 0;
            // matched: disk reproduces the game's key. diverged: same main text,
            // other key (an include changed, or the recipe differs from Ogre's).
            uint32_t matched = 0, diverged = 0, unresolved = 0;
            WaitResult stopReason = WaitResult::Run;
            size_t i = 0;
            for (; i < work.size(); ++i)
            {
                stopReason = WaitForGate();
                if (stopReason != WaitResult::Run)
                    break;
                ++checked;
                const uint64_t id = work[i].first;
                DxbcPrewarm::Record rec = work[i].second;
                const uint64_t seenKey = rec.lastKey;
                const uint64_t seenRaw = rec.rawHash;

                bool pathExists = false;
                const uint64_t stamp = rec.path.empty() ? 0 : FileStamp(StampPaths(rec), &pathExists);
                const DxbcPrewarm::Precheck plan = DxbcPrewarm::Plan(rec, pathExists, stamp);
                if (plan == DxbcPrewarm::Precheck::Skip)
                {
                    ++skipped;
                    continue;
                }

                std::string text;
                uint64_t diskRaw = 0;
                if (plan == DxbcPrewarm::Precheck::Resolve)
                {
                    if (!indexBuilt)
                    {
                        BuildFileIndex(index);
                        indexBuilt = true;
                    }
                    const auto it = index.find(LowerBaseName(Wide(rec.source)));
                    std::wstring found;
                    if (it != index.end())
                    {
                        for (const std::wstring& candidate : it->second)
                        {
                            std::string candidateText;
                            if (ReadWholeFile(candidate, candidateText, 4u * 1024u * 1024u) &&
                                DxbcPrewarm::RawHash(candidateText.data(), candidateText.size()) == rec.rawHash)
                            {
                                found = candidate;
                                text.swap(candidateText);
                                break;
                            }
                        }
                        // Edited since the game last compiled it: a single
                        // candidate is still the file (a wrong guess only costs
                        // one compile the game then refutes).
                        if (found.empty() && it->second.size() == 1 &&
                            ReadWholeFile(it->second.front(), text, 4u * 1024u * 1024u))
                            found = it->second.front();
                    }
                    if (found.empty())
                    {
                        ++unresolved;
                        ++skipped;
                        continue;
                    }
                    rec.path = Utf8(found);
                }
                else if (!ReadWholeFile(Wide(rec.path), text, 4u * 1024u * 1024u))
                {
                    ++skipped;
                    continue;
                }
                diskRaw = DxbcPrewarm::RawHash(text.data(), text.size());

                std::vector<D3D_SHADER_MACRO> macros;
                for (const DxbcPrewarm::Define& d : rec.defines)
                    macros.push_back({ d.name.c_str(), d.value.c_str() });
                macros.push_back({ nullptr, nullptr });

                const std::filesystem::path mainPath(Wide(rec.path));
                DiskInclude includes(mainPath.parent_path(), index, indexBuilt);
                ID3DBlob* pre = nullptr;
                ID3DBlob* preErrors = nullptr;
                // The game named these "" (Ogre's empty file name); the file part of
                // the name is in the #line output, so it is in the key too.
                const char* const passName = IsMemorySource(rec.source) ? "" : rec.source.c_str();
                const HRESULT preHr = PreprocessGuarded(text.data(), text.size(), passName,
                                                        macros.data(), &includes, &pre, &preErrors);
                if (preErrors)
                    preErrors->Release();

                if (SUCCEEDED(preHr) && pre)
                {
                    const size_t preSize = pre->GetBufferSize();
                    const std::string keyText = DxbcCachePolicy::PortableText(pre->GetBufferPointer(), preSize);
                    const uint64_t key = DxbcCachePolicy::ComputeKey(
                        keyText.data(), keyText.size(), rec.entry.c_str(), rec.target.c_str(),
                        rec.flags1, rec.flags2);
                    const DxbcPrewarm::Outcome outcome =
                        DxbcPrewarm::Decide(rec, diskRaw, key, KeyCached(key));
                    if (outcome == DxbcPrewarm::Outcome::Matches)
                        ++matched;
                    else if (diskRaw == rec.rawHash && !IsMemorySource(rec.source)) // kept texts never change; an include did
                        ++diverged;
                    if (outcome == DxbcPrewarm::Outcome::Compile)
                    {
                        stopReason = WaitForGate();
                        if (stopReason != WaitResult::Run)
                        {
                            pre->Release();
                            break;
                        }
                        // Same call shape as the hook's own worker compile.
                        CompileJob job{ pre->GetBufferPointer(), preSize, passName, nullptr,
                                        nullptr, rec.entry.c_str(), rec.target.c_str(), rec.flags1,
                                        rec.flags2 };
                        RunCompileGuarded(&job);
                        if (job.ok && SUCCEEDED(job.hr) && job.code &&
                            WriteEntry(key, keyText.size(), job.code->GetBufferPointer(), job.code->GetBufferSize()))
                        {
                            ++compiled;
                            rec.prewarmKey = key;
                            rec.prewarmRaw = diskRaw;
                        }
                        else
                        {
                            ++failed;
                        }
                        if (job.code)
                            job.code->Release();
                        if (job.errors)
                            job.errors->Release();
                    }
                    pre->Release();
                }
                else
                {
                    if (pre)
                        pre->Release();
                    ++failed; // broken source: not retried until a file changes
                }

                {
                    rec.includes.clear();
                    for (const std::wstring& inc : includes.opened)
                        rec.includes.push_back(Utf8(inc));
                    rec.stamp = FileStamp(StampPaths(rec), nullptr);
                    std::lock_guard<std::mutex> lock(g_ManifestMutex);
                    auto it = g_Records.find(id);
                    // The game re-observed it meanwhile: its view wins.
                    if (it != g_Records.end() && it->second.lastKey == seenKey && it->second.rawHash == seenRaw)
                    {
                        it->second.path = rec.path;
                        it->second.includes = rec.includes;
                        it->second.stamp = rec.stamp;
                        it->second.prewarmKey = rec.prewarmKey;
                        it->second.prewarmRaw = rec.prewarmRaw;
                        it->second.state = rec.state;
                        g_ManifestDirty = true;
                    }
                }
            }

            SaveManifestIfDirty();
            const unsigned long long ms = GetTickCount64() - t0;
            if (stopReason == WaitResult::Run)
            {
                if (compiled > 0 || failed > 0 || !g_PrewarmFirstPassLogged.exchange(true))
                {
                    LogShimA(LogLevel::Info, kPrewarmComponent,
                        "[DXBC-PREWARM] checked=%u compiled=%u skipped=%u failed=%u matched=%u diverged=%u unresolved=%u ms=%llu",
                        checked, compiled, skipped, failed, matched, diverged, unresolved, ms);
                }
            }
            else
            {
                LogShimA(LogLevel::Info, kPrewarmComponent,
                    "[DXBC-PREWARM] cancelled (%s) checked=%u compiled=%u remaining=%zu ms=%llu",
                    stopReason == WaitResult::Stop ? "shutdown" : "mission",
                    checked, compiled, work.size() - i, ms);
            }
        }

        void RunPrewarmPassGuarded()
        {
            try
            {
                RunPrewarmPass();
            }
            catch (...)
            {
                LogShimA(LogLevel::Warn, kPrewarmComponent, "[DXBC-PREWARM] pass aborted (exception)");
            }
        }

        DWORD PrewarmThreadBody();

        DWORD WINAPI PrewarmThread(LPVOID)
        {
            // Outside the SEH body: __try cannot share a frame with a destructor.
            const HookEngine::CodeHoldExclusion holdExclusion; // cache files + D3DCompile only
            return PrewarmThreadBody();
        }

        DWORD PrewarmThreadBody()
        {
            // Lowest CPU priority plus background I/O and memory priority.
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
            const HANDLE waits[2] = { g_PrewarmStop, g_PrewarmWake };
            for (;;)
            {
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w != WAIT_OBJECT_0 + 1 || g_PrewarmStopping.load())
                    break;
                __try
                {
                    RunPrewarmPassGuarded();
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kPrewarmComponent, "[DXBC-PREWARM] worker faulted; prewarm off");
                    break;
                }
            }
            return 0;
        }

        HRESULT WINAPI HookedD3DCompile(
            LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
            const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
            LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
            ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs)
        {
            // Keeps the prewarm worker off the CPU while Ogre loads programs.
            g_LastGameCompileMs.store(GetTickCount64(), std::memory_order_relaxed);
            const auto passthrough = [&]() {
                ++g_Passthrough;
                return g_RealD3DCompile(pSrcData, SrcDataSize, pSourceName, pDefines, pInclude,
                                        pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
            };
            if (!ppCode || !pSrcData || !g_Preprocess || !g_CreateBlob ||
                g_CacheOff.load(std::memory_order_relaxed))
                return passthrough();

            ID3DBlob* pre = nullptr;
            ID3DBlob* preErrors = nullptr;
            const HRESULT preHr = PreprocessGuarded(pSrcData, SrcDataSize, pSourceName,
                                                    pDefines, pInclude, &pre, &preErrors);
            if (preErrors)
                preErrors->Release();
            if (FAILED(preHr) || !pre)
            {
                if (pre)
                    pre->Release();
                return passthrough();
            }

            const size_t preSize = pre->GetBufferSize();
            const std::string keyText = DxbcCachePolicy::PortableText(pre->GetBufferPointer(), preSize);
            const size_t keySize = keyText.size();
            const uint64_t key = DxbcCachePolicy::ComputeKey(
                keyText.data(), keySize, pEntrypoint, pTarget, Flags1, Flags2);
            RecordCompileRequest(pSourceName, pDefines, pEntrypoint, pTarget, Flags1, Flags2, key,
                                 pSrcData, SrcDataSize);

            std::vector<uint8_t> blob;
            if (ReadMemCache(key, blob))
            {
                ++g_MemHits;
            }
            else if (ReadEntry(key, keySize, blob))
            {
                StoreMemCache(key, blob.data(), blob.size());
            }
            else if (ReadSeed(key, keySize, blob))
            {
                ++g_SeedHits;
                // Keep seed hits in RAM; no need to duplicate them as loose disk files.
                StoreMemCache(key, blob.data(), blob.size());
            }
            if (!blob.empty())
            {
                ID3DBlob* out = nullptr;
                if (SUCCEEDED(g_CreateBlob(blob.size(), &out)) && out)
                {
                    std::memcpy(out->GetBufferPointer(), blob.data(), blob.size());
                    *ppCode = out;
                    if (ppErrorMsgs)
                        *ppErrorMsgs = nullptr;
                    pre->Release();
                    ++g_Hits;
                    LogSummaryIfDue();
                    return S_OK;
                }
            }

            ++g_Misses;
            // Preprocessed text: the worker must never call the caller's include
            // handler (see the header comment), and defines are already expanded.
            CompileJob job{ pre->GetBufferPointer(), preSize, pSourceName, nullptr, nullptr,
                            pEntrypoint, pTarget, Flags1, Flags2 };
            // OPENSHIM_DXBC_DUMP_SLOW=1: keep the source of slow compiles for offline timing.
            static const bool dumpSlow = EnvFlagSet("OPENSHIM_DXBC_DUMP_SLOW");
            std::string dumpText;
            if (dumpSlow)
                dumpText.assign(static_cast<const char*>(pre->GetBufferPointer()), preSize);
            const ULONGLONG t0 = GetTickCount64();
            const bool workerOk = CompileWhilePumping(job);
            pre->Release();
            if (!workerOk)
            {
                // Unguarded, like the stock path: exceptions reach Ogre.
                return g_RealD3DCompile(pSrcData, SrcDataSize, pSourceName, pDefines, pInclude,
                                        pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
            }
            const HRESULT hr = job.hr;
            const ULONGLONG ms = GetTickCount64() - t0;

            *ppCode = job.code;
            if (ppErrorMsgs)
                *ppErrorMsgs = job.errors;
            else if (job.errors)
                job.errors->Release();

            if (SUCCEEDED(hr) && job.code)
            {
                StoreMemCache(key, job.code->GetBufferPointer(), job.code->GetBufferSize());
                if (!WriteEntry(key, keySize, job.code->GetBufferPointer(), job.code->GetBufferSize()) &&
                    !g_CacheOff.exchange(true))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                        "[DXBC] cache write failed (err=%lu); cache latched off",
                        static_cast<unsigned long>(GetLastError()));
                }
            }

            // One line per real compile: invalidation is per shader (the key is
            // that program's own preprocessed text), so after a source edit the
            // count of these lines is the number of programs whose expanded
            // source actually changed. Misses are rare, so this stays quiet.
            LogShimA(LogLevel::Info, kComponent,
                "[DXBC] miss compiled source=%s entry=%s target=%s key=%016llx elapsed=%llums hr=0x%08lx",
                pSourceName ? pSourceName : "", pEntrypoint ? pEntrypoint : "", pTarget ? pTarget : "",
                static_cast<unsigned long long>(key), static_cast<unsigned long long>(ms),
                static_cast<unsigned long>(hr));

            if (ms > kSlowCompileMs)
            {
                LogShimA(LogLevel::Info, kComponent,
                    "[UIPERF][SHADER] dxbc_compile elapsed=%.2fms entry=%s target=%s hr=0x%08lx",
                    static_cast<double>(ms), pEntrypoint ? pEntrypoint : "", pTarget ? pTarget : "",
                    static_cast<unsigned long>(hr));
                if (dumpSlow)
                {
                    char hex[17];
                    DxbcCachePolicy::HexName(key, hex);
                    std::error_code ec;
                    const std::filesystem::path dir = std::filesystem::path(g_CacheDir).parent_path() / L"slow";
                    std::filesystem::create_directories(dir, ec);
                    char name[128];
                    sprintf_s(name, "%06llu_%s_%s_f%08x.hlsl", ms, pEntrypoint ? pEntrypoint : "", hex, Flags1);
                    FILE* f = nullptr;
                    if (_wfopen_s(&f, (dir / name).c_str(), L"wb") == 0 && f)
                    {
                        fwrite(dumpText.data(), 1, dumpText.size(), f);
                        fclose(f);
                    }
                }
            }
            LogSummaryIfDue();

            // Keep Ogre's microcode cache saving progress during a long cold
            // load. Ogre calls D3DCompile from program load, never from inside
            // OgreShaderCacheTick's own critical section (that only loads and
            // saves the cache), so the mutex is free here.
            OgreShaderCacheTick();
            return hr;
        }
    }

    void InstallD3DCompileCacheIfPossible()
    {
        // Called from the patch thread (under CodePatchLock) and from the game
        // thread on every .program open: lock-free once finished, serialised
        // before that.
        if (g_InstallDone.load(std::memory_order_acquire))
            return;
        static std::mutex installMutex;
        static bool prepared = false;
        static void* original = nullptr;
        static int faults = 0;
        std::lock_guard<std::mutex> lock(installMutex);
        if (g_InstallDone.load(std::memory_order_relaxed))
            return;

        const auto finish = [] { g_InstallDone.store(true, std::memory_order_release); };

        HMODULE renderer = GetModuleHandleA("RenderSystem_Direct3D11.dll");
        if (!renderer)
            return;

        if (!prepared)
        {
            if (EnvFlagSet("OPENSHIM_DISABLE_DXBC_CACHE") ||
                EnvFlagSet("OPENSHIM_DISABLE_SHADER_CACHE") ||
                EnvFlagSet("BZR_DISABLE_SHADER_CACHE"))
            {
                finish();
                LogShimA(LogLevel::Info, kComponent, "[DXBC] disabled by environment kill switch");
                return;
            }

            HMODULE compiler = GetModuleHandleA("D3DCOMPILER_47.dll");
            if (!compiler)
                return; // the renderer imports it, so it appears with the renderer

            const FnD3DPreprocess preprocess = reinterpret_cast<FnD3DPreprocess>(
                GetProcAddress(compiler, "D3DPreprocess"));
            const FnD3DCreateBlob createBlob = reinterpret_cast<FnD3DCreateBlob>(
                GetProcAddress(compiler, "D3DCreateBlob"));
            original = reinterpret_cast<void*>(GetProcAddress(compiler, "D3DCompile"));
            if (!preprocess || !createBlob || !original)
            {
                finish();
                LogShimA(LogLevel::Warn, kComponent,
                    "[DXBC] D3DPreprocess/D3DCreateBlob/D3DCompile unavailable; left stock");
                return;
            }

            const std::filesystem::path root = GetGameRootDirectory();
            if (root.empty())
            {
                finish();
                LogShimA(LogLevel::Warn, kComponent, "[DXBC] game root unknown; D3DCompile left stock");
                return;
            }
            const std::filesystem::path dir = Layout::ShaderCacheDirectory() / L"dxbc";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (!std::filesystem::is_directory(dir, ec))
            {
                finish();
                LogShimA(LogLevel::Warn, kComponent,
                    "[DXBC] cannot create %s; D3DCompile left stock", Layout::AnsiPath(dir).c_str());
                return;
            }

            // Everything the hook reads is set once, before the patch exists.
            g_CacheDir = dir.wstring();
            g_SeedPath = (root / L"openshim" / L"renderer" / L"enhanced" /
                          DxbcCachePolicy::kSeedFileName).wstring();
            g_Preprocess = preprocess;
            g_CreateBlob = createBlob;
            g_RealD3DCompile = reinterpret_cast<FnD3DCompile>(original);

            // Prewarm: [Graphics] ShaderPrewarm (default on), env kill switch.
            if (EnvFlagSet("OPENSHIM_DISABLE_SHADER_PREWARM"))
            {
                LogShimA(LogLevel::Info, kComponent, "[DXBC-PREWARM] disabled by environment kill switch");
            }
            else if (DiagnosticSwitch::IniBool("Graphics", "ShaderPrewarm", true,
                                           DiagnosticSwitch::OpenShimIniPath().c_str()))
            {
                g_ManifestPath = (dir.parent_path() / DxbcPrewarm::kManifestFileName).wstring();
                LoadManifest();
                g_PrewarmEnabled = true;
            }
            prepared = true;
        }

        void* patchOriginal = original;
        const IatPatch::Result result = IatPatch::PatchImport(
            renderer, "D3DCOMPILER_47.dll", "D3DCompile",
            reinterpret_cast<void*>(&HookedD3DCompile), &patchOriginal);
        if (result == IatPatch::Result::Faulted && ++faults < kMaxInstallFaults)
            return; // loader may still be snapping imports; retry on next trigger

        finish();
        if (result != IatPatch::Result::Patched)
        {
            LogShimA(LogLevel::Warn, kComponent,
                "[DXBC] could not patch D3DCompile import (result=%d); left stock",
                static_cast<int>(result));
            return;
        }
        LogShimA(LogLevel::Info, kComponent,
            "[DXBC] installed: D3DCompile cached under %s",
            Layout::AnsiPath(std::filesystem::path(g_CacheDir)).c_str());
    }

    HRESULT CompileHlslCached(
        LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
        const D3D_SHADER_MACRO* pDefines, LPCSTR pEntrypoint, LPCSTR pTarget,
        UINT Flags1, UINT Flags2, ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs)
    {
        if (!ppCode || !pSrcData || SrcDataSize == 0)
            return E_INVALIDARG;

        static std::mutex compilerInitMutex;
        static HMODULE compilerMod = nullptr;
        static FnD3DCompile compileFn = nullptr;
        static FnD3DCreateBlob createBlobFn = nullptr;
        static std::wstring localCacheDir;
        static bool cacheDisabled = false;
        static bool initDone = false;

        if (!initDone)
        {
            std::lock_guard<std::mutex> lock(compilerInitMutex);
            if (!initDone)
            {
                compilerMod = GetModuleHandleW(L"d3dcompiler_47.dll");
                if (!compilerMod)
                    compilerMod = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (compilerMod)
                {
                    compileFn = reinterpret_cast<FnD3DCompile>(GetProcAddress(compilerMod, "D3DCompile"));
                    createBlobFn = reinterpret_cast<FnD3DCreateBlob>(GetProcAddress(compilerMod, "D3DCreateBlob"));
                }
                cacheDisabled = EnvFlagSet("OPENSHIM_DISABLE_DXBC_CACHE") ||
                                EnvFlagSet("OPENSHIM_DISABLE_SHADER_CACHE") ||
                                EnvFlagSet("BZR_DISABLE_SHADER_CACHE");
                if (!cacheDisabled)
                {
                    const std::filesystem::path dir = Layout::ShaderCacheDirectory() / L"dxbc";
                    std::error_code ec;
                    std::filesystem::create_directories(dir, ec);
                    if (std::filesystem::is_directory(dir, ec))
                        localCacheDir = dir.wstring();
                }
                initDone = true;
            }
        }

        if (!compileFn)
            return E_FAIL;

        const bool useCache = !cacheDisabled && !g_CacheOff.load(std::memory_order_relaxed) &&
                              createBlobFn != nullptr && (!g_CacheDir.empty() || !localCacheDir.empty());
        if (!useCache)
        {
            return compileFn(pSrcData, SrcDataSize, pSourceName, pDefines, nullptr,
                             pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
        }

        if (g_CacheDir.empty())
            g_CacheDir = localCacheDir;

        const uint64_t key = ComputeRawKey(pSrcData, SrcDataSize, pDefines, pEntrypoint, pTarget, Flags1, Flags2);
        std::vector<uint8_t> blob;
        if (ReadMemCache(key, blob))
        {
            ++g_MemHits;
        }
        else if (ReadEntry(key, SrcDataSize, blob))
        {
            StoreMemCache(key, blob.data(), blob.size());
        }
        else if (g_InstallDone.load(std::memory_order_acquire) && ReadSeed(key, SrcDataSize, blob))
        {
            ++g_SeedHits;
            StoreMemCache(key, blob.data(), blob.size());
        }
        if (!blob.empty())
        {
            ID3DBlob* out = nullptr;
            if (SUCCEEDED(createBlobFn(blob.size(), &out)) && out)
            {
                std::memcpy(out->GetBufferPointer(), blob.data(), blob.size());
                *ppCode = out;
                if (ppErrorMsgs)
                    *ppErrorMsgs = nullptr;
                ++g_Hits;
                return S_OK;
            }
        }

        ++g_Misses;
        const HRESULT hr = compileFn(pSrcData, SrcDataSize, pSourceName, pDefines, nullptr,
                                     pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
        if (SUCCEEDED(hr) && *ppCode)
        {
            StoreMemCache(key, (*ppCode)->GetBufferPointer(), (*ppCode)->GetBufferSize());
            WriteEntry(key, SrcDataSize, (*ppCode)->GetBufferPointer(), (*ppCode)->GetBufferSize());
        }
        return hr;
    }

    void NotifyShaderPrewarmShell(bool missionStateKnown)
    {
        // Without the mission run-state seam a mission start would go unseen,
        // so the worker never runs.
        if (!g_PrewarmEnabled || !missionStateKnown || !g_InstallDone.load(std::memory_order_acquire) ||
            g_PrewarmStopping.load())
            return;
        g_ShellSeen.store(true);
        std::lock_guard<std::mutex> lock(g_PrewarmThreadMutex);
        if (!g_PrewarmThread)
        {
            if (!g_RealD3DCompile || !g_Preprocess)
                return;
            g_PrewarmWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            g_PrewarmStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (g_PrewarmWake && g_PrewarmStop)
                g_PrewarmThread = CreateThread(nullptr, 0, PrewarmThread, nullptr, 0, nullptr);
            if (!g_PrewarmThread)
            {
                if (g_PrewarmWake) CloseHandle(g_PrewarmWake);
                if (g_PrewarmStop) CloseHandle(g_PrewarmStop);
                g_PrewarmWake = g_PrewarmStop = nullptr;
                g_PrewarmEnabled = false;
                LogShimA(LogLevel::Warn, kPrewarmComponent, "[DXBC-PREWARM] worker thread not started; prewarm off");
                return;
            }
        }
        SetEvent(g_PrewarmWake);
    }

    void NotifyShaderPrewarmMissionRunState(bool missionStarted)
    {
        g_MissionActive.store(missionStarted);
        // BZPlugin_Shutdown is not reached on a normal game exit, so the
        // shutdown save alone lost every request a session recorded unless the
        // player went back to the menu (the worker saves after its pass). Save
        // here too: at mission start the load's compiles are recorded, at the
        // end any compiled mid-mission. A few hundred KB, written once each.
        if (g_PrewarmEnabled)
            SaveManifestIfDirty(true);
    }

    void ShutdownShaderPrewarm()
    {
        g_PrewarmStopping.store(true);
        HANDLE thread = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_PrewarmThreadMutex);
            thread = g_PrewarmThread;
            g_PrewarmThread = nullptr;
        }
        if (thread)
        {
            SetEvent(g_PrewarmStop);
            // A compile in flight cannot be interrupted; it is abandoned to
            // process exit rather than holding the game open.
            if (WaitForSingleObject(thread, kPrewarmShutdownJoinMs) == WAIT_TIMEOUT)
            {
                LogShimA(LogLevel::Info, kPrewarmComponent,
                    "[DXBC-PREWARM] shutdown: compile in flight abandoned");
            }
            CloseHandle(thread);
        }
        if (g_PrewarmEnabled)
            SaveManifestIfDirty();
    }
}
