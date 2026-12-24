// Direct3D 11 buffer restore: give a recreated device its vertex and index
// buffers back in place, so Ogre does not have to reload every mesh.
//
// Why: after a device loss, RenderSystem_Direct3D11's handleDeviceLost
// recreates the device and then calls MeshManager::reloadAll, because its
// hardware buffers are not device resources and die with the old device. A
// reloaded mesh makes every Entity using it re-initialise on its next frame,
// which deletes the Entity's SkeletonInstance and with it every Bone. The
// game caches raw Bone pointers in its render objects (FUN_0067e260 and
// FUN_0067e430 store them at +0xC8 and +0xCC after setManuallyControlled), so
// the first craft update after a restore (FUN_004eb7e0 -> FUN_00681a00)
// called through a freed bone: on 2026-10-08 a clean in-mission restore on an
// RTX 5080 crashed at 0x00681AAA reading 0x20. The same reload also replaces
// the sub-entities, materials and animation states the game set up, and
// loses manual meshes that have no loader.
//
// What: the renderer's D3D11HardwareBuffer keeps a CPU copy of its contents.
// Locks hand out the copy and unlocks send the written range to the GPU
// buffer (d3d11_buffer_mirror_policy.h); GPU-side copies between buffers are
// mirrored too. The copy lives in a backing file; a buffer locked more than a
// few times (software-skinning sources and targets, every frame) moves its
// copy into memory, capped at 64 MB in all, so hot locks make no file calls.
// When handleDeviceLost reaches the mesh reload, each buffer
// that still belongs to the old device gets a new ID3D11Buffer on the new one,
// created from its copy, and the reload is skipped. Dynamic buffers are
// mostly rewritten every frame and come back empty, except small ones (up to
// 1 KB), whose write locks go through a RAM copy that becomes the new buffer's
// contents: Ogre's compositor quad (CompositorManager's Rectangle2D) is
// dynamic and writes its normals and UVs only once, so without the copy every
// compositor pass sampled UV (0,0) after a restore and the world was gone
// (Glow's combine drew one flat colour under the HUD). Constant and
// stream-output buffers are left alone. If a live buffer predates the hooks, or any buffer
// came back empty or could not be recreated, the copies did not restore
// everything and the stock reload runs as before.
//
// How: the renderer is built with incremental linking, so every call to the
// constructor, destructor, lockImpl, unlockImpl, copyDataImpl and
// handleDeviceLost goes through a five-byte jump thunk; those jumps are
// retargeted. The reload is MeshManager's vtable slot 12 (handleDeviceLost
// calls it as [vtable+0x30]). Only the renderer build the layout was read from
// (RenderSystem_Direct3D11.dll, TimeDateStamp 0x586F03D3, the same on GOG and
// Steam) is patched.
//
// Config: on with [Graphics] D3D11DeviceLossRecovery;
// OPENSHIM_DISABLE_D3D11_BUFFER_RESTORE=1 turns it off, and recovery with it:
// device recovery is not installed without the handleDeviceLost guard here.
#include "bool_token.h"
#include "com_vtable_patch.h"
#include "d3d11_buffer_mirror_policy.h"
#include "d3d11_buffer_restore.h"
#include "d3d11_device_loss_recovery.h"
#include "d3d11_recovery_policy.h"
#include "hook_engine.h"
#include "shim_log.h"
#include "planet_environment.h"

#include <Windows.h>
#include <d3d11.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        using namespace D3D11BufferMirror;

        constexpr char kComponent[] = "dx11-recovery";

        constexpr DWORD kRendererTimeDateStamp = 0x586F03D3;
        constexpr DWORD kRendererSizeOfImage = 0xF3000;

        // D3D11HardwareBuffer in that build, read from its constructor.
        constexpr size_t kOffSizeInBytes = 0x04;  // HardwareBuffer::mSizeInBytes
        constexpr size_t kOffD3DBuffer = 0x28;    // ID3D11Buffer* mlpD3DBuffer
        constexpr size_t kOffBufferType = 0x38;   // 0 vertex, 1 index, 2 constant
        constexpr size_t kOffDevice = 0x3C;       // D3D11Device*: +0 ID3D11Device*, +4 immediate context
        constexpr size_t kOffDesc = 0x40;         // D3D11_BUFFER_DESC mDesc
        constexpr uint32_t kConstantBuffer = 2;
        constexpr size_t kMeshManagerReloadAllSlot = 12;

        constexpr uint64_t kMirrorLogStep = 128ull << 20;

        // __thiscall functions, called and implemented as __fastcall with an
        // unused edx; the callee pops the stack arguments in both. Bools are
        // passed as whole stack slots and forwarded untouched.
        using FnCtor = void*(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t, void*, uint32_t, uint32_t, uint32_t);
        using FnDtor = void(__fastcall*)(void*, void*);
        using FnLockImpl = void*(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t);
        using FnUnlockImpl = void(__fastcall*)(void*, void*);
        using FnCopyDataImpl = void(__fastcall*)(void*, void*, void*, uint32_t, uint32_t, uint32_t, uint32_t);
        using FnHandleDeviceLost = void(__fastcall*)(void*, void*);
        using FnReloadAll = void(__fastcall*)(void*, void*, uint32_t);
        using FnGetSingletonPtr = void*(__cdecl*)();
        using FnGetAutoWindow = void*(__fastcall*)(void*, void*);
        using FnWindowAttribute = void(__thiscall*)(void*, const std::string&, void*);

        FnCtor g_RealCtor = nullptr;
        FnDtor g_RealDtor = nullptr;
        FnLockImpl g_RealLockImpl = nullptr;
        FnUnlockImpl g_RealUnlockImpl = nullptr;
        FnCopyDataImpl g_RealCopyDataImpl = nullptr;
        FnHandleDeviceLost g_RealHandleDeviceLost = nullptr;
        void* g_RealReloadAll = nullptr;

        const void* g_BufferVtable = nullptr;
        FnGetSingletonPtr g_MeshManagerPtr = nullptr;
        void* g_ExpectedReloadAll = nullptr;
        FnGetSingletonPtr g_RootPtr = nullptr;
        FnGetAutoWindow g_AutoWindow = nullptr;
        FnWindowAttribute g_WindowAttribute = nullptr;

        struct Mirror
        {
            uint64_t fileOffset; // SlotAllocator::kInvalidOffset for dynamic or late buffers
            size_t size;
            uint8_t* lockBuf;    // transient scratch allocated only during an active lock
            uint32_t lockOffset;
            uint32_t lockLength;
            uint32_t lockOptions;
            bool valid;          // backing store matches the buffer's contents (or dynamic)
            bool dynamic;        // D3D11_USAGE_DYNAMIC: recreated empty unless dynCopy is valid
            bool hasWritten;     // at least one write landed in the backing file
            bool locked;         // lockBuf is currently handed out to the caller
            bool late;           // predates the hooks; counted in g_LateBuffers
            // Small dynamic buffers only: a RAM copy of the last write, so a
            // buffer written once (the compositor's full-screen quad keeps its
            // normals and UVs from construction) comes back with its contents.
            uint8_t* dynCopy;    // kDynamicCopyMaxBytes or smaller; null otherwise
            void* dynMapped;     // the driver's mapped pointer while dynCopy is handed out
            bool dynCopyValid;   // dynCopy holds every byte the buffer was last given
            // Hot buffers (locked every frame, e.g. software-skinning sources and
            // targets) keep their copy in memory instead of the backing file.
            // Once set, `ram` is the copy: reads, writes, GPU-copy mirroring and
            // the restore all use it, and the file range is no longer touched.
            uint8_t* ram = nullptr;
            uint32_t lockCount = 0;    // locks in the current run of near-consecutive locks
            uint64_t lastLockMs = 0;
            bool noRam = false;        // promotion failed once; never retried
        };

        // Dynamic buffers up to this size keep a RAM copy. Write locks go
        // through it (one small memcpy into the mapped memory at unlock, no
        // reads from write-combined memory).
        constexpr size_t kDynamicCopyMaxBytes = 1024;

        // Never destroyed: the renderer frees buffers during process exit,
        // after static destructors would have run.
        SRWLOCK g_MapLock = SRWLOCK_INIT;
        SRWLOCK g_FileLock = SRWLOCK_INIT;
        std::unordered_map<const void*, Mirror*>* g_Mirrors = new std::unordered_map<const void*, Mirror*>();
        std::atomic<uint32_t> g_MirrorEpoch{1};
        SlotAllocator* g_Allocator = new SlotAllocator();
        HANDLE g_BackingFile = INVALID_HANDLE_VALUE;

        std::atomic<bool> g_Active{false};
        std::atomic<bool> g_InDeviceLost{false};
        std::atomic<bool> g_RestoredThisLoss{false};
        std::atomic<bool> g_MeshHookTried{false};
        std::atomic<bool> g_MeshHookInstalled{false};

        std::atomic<uint64_t> g_MirrorBytes{0};
        std::atomic<uint64_t> g_MirrorBytesLogged{0};
        std::atomic<uint32_t> g_LateBuffers{0};     // live buffers that predate the hooks
        std::atomic<uint32_t> g_LateBuffersSeen{0}; // every such buffer, for the log
        std::atomic<uint32_t> g_Invalidated{0};
        std::atomic<uint32_t> g_AllocFailures{0};
        std::atomic<uint32_t> g_UploadFailures{0};

        bool OpenBackingFile()
        {
            if (g_BackingFile != INVALID_HANDLE_VALUE)
                return true;
            wchar_t tempDir[MAX_PATH] = {};
            const DWORD dirLen = GetTempPathW(static_cast<DWORD>(std::size(tempDir)), tempDir);
            if (dirLen == 0 || dirLen >= std::size(tempDir) - 48)
                return false;
            wchar_t filePath[MAX_PATH] = {};
            swprintf_s(filePath, L"%sbzr_openshim_d3d11_%lu_%lu.tmp",
                       tempDir, static_cast<unsigned long>(GetCurrentProcessId()),
                       static_cast<unsigned long>(GetTickCount()));
            HANDLE h = CreateFileW(filePath, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return false;
            g_BackingFile = h;
            return true;
        }

        bool ReadAt(uint64_t fileOffset, void* dst, size_t count)
        {
            if (count == 0)
                return true;
            if (g_BackingFile == INVALID_HANDLE_VALUE)
                return false;
            AcquireSRWLockExclusive(&g_FileLock);
            auto* out = static_cast<uint8_t*>(dst);
            size_t done = 0;
            bool ok = true;
            while (done < count)
            {
                const uint64_t pos = fileOffset + done;
                OVERLAPPED ov = {};
                ov.Offset = static_cast<DWORD>(pos & 0xFFFFFFFFull);
                ov.OffsetHigh = static_cast<DWORD>(pos >> 32);
                const DWORD chunk = static_cast<DWORD>((count - done) > 0x40000000u ? 0x40000000u : (count - done));
                DWORD got = 0;
                if (!ReadFile(g_BackingFile, out + done, chunk, &got, &ov) || got == 0)
                {
                    ok = false;
                    break;
                }
                done += got;
            }
            ReleaseSRWLockExclusive(&g_FileLock);
            return ok;
        }

        bool WriteAt(uint64_t fileOffset, const void* src, size_t count)
        {
            if (count == 0)
                return true;
            if (g_BackingFile == INVALID_HANDLE_VALUE)
                return false;
            AcquireSRWLockExclusive(&g_FileLock);
            const auto* in = static_cast<const uint8_t*>(src);
            size_t done = 0;
            bool ok = true;
            while (done < count)
            {
                const uint64_t pos = fileOffset + done;
                OVERLAPPED ov = {};
                ov.Offset = static_cast<DWORD>(pos & 0xFFFFFFFFull);
                ov.OffsetHigh = static_cast<DWORD>(pos >> 32);
                const DWORD chunk = static_cast<DWORD>((count - done) > 0x40000000u ? 0x40000000u : (count - done));
                DWORD put = 0;
                if (!WriteFile(g_BackingFile, in + done, chunk, &put, &ov) || put == 0)
                {
                    ok = false;
                    break;
                }
                done += put;
            }
            ReleaseSRWLockExclusive(&g_FileLock);
            return ok;
        }

        bool CopyBackingRange(uint64_t srcOffset, uint64_t dstOffset, size_t count)
        {
            if (count == 0 || srcOffset == dstOffset)
                return true;
            uint8_t chunk[65536];
            size_t done = 0;
            while (done < count)
            {
                const size_t n = (count - done) > sizeof(chunk) ? sizeof(chunk) : (count - done);
                if (!ReadAt(srcOffset + done, chunk, n) || !WriteAt(dstOffset + done, chunk, n))
                    return false;
                done += n;
            }
            return true;
        }

        // In-memory copies for hot buffers. The file round trip (one ReadFile or
        // WriteFile per lock) cost ~0.3 ms/frame with 120 software-skinned tanks.
        // Hot means locked again within kHotGapMs, kPromoteAfterLocks times in a
        // row (every frame); buffers locked a few times at load stay file-backed.
        constexpr uint32_t kPromoteAfterLocks = 8;
        constexpr uint64_t kHotGapMs = 1000;
        constexpr size_t kMaxRamBufferBytes = 16u << 20;
        constexpr size_t kMaxRamTotalBytes = 64u << 20;
        std::atomic<size_t> g_RamBytes{0};

        // Callers hold a valid, non-dynamic mirror with a file range.
        void MaybePromoteToRam(Mirror& mirror)
        {
            if (mirror.ram || mirror.noRam || mirror.size == 0 || mirror.size > kMaxRamBufferBytes)
                return;
            const uint64_t now = GetTickCount64();
            mirror.lockCount = (mirror.lastLockMs != 0 && now - mirror.lastLockMs <= kHotGapMs) ? mirror.lockCount + 1 : 1;
            mirror.lastLockMs = now;
            if (mirror.lockCount < kPromoteAfterLocks)
                return;
            if (g_RamBytes.fetch_add(mirror.size) + mirror.size > kMaxRamTotalBytes)
            {
                g_RamBytes.fetch_sub(mirror.size);
                return;
            }
            auto* ram = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, mirror.size));
            if (ram && mirror.hasWritten && !ReadAt(mirror.fileOffset, ram, mirror.size))
            {
                // e.g. a partly written slot at the end of the file: keep the
                // file path for this buffer rather than retrying every lock.
                HeapFree(GetProcessHeap(), 0, ram);
                ram = nullptr;
                mirror.noRam = true;
            }
            if (!ram)
            {
                g_RamBytes.fetch_sub(mirror.size);
                return;
            }
            if (!mirror.hasWritten)
                std::memset(ram, 0, mirror.size);
            mirror.ram = ram;
            static std::atomic<uint32_t> s_promoted{0};
            const uint32_t n = s_promoted.fetch_add(1) + 1;
            if (n == 1 || n % 64 == 0)
                LogShimA(LogLevel::Info, kComponent, "[DX11 Buffers] %u hot buffer(s) keep their copy in memory (%zu KB)",
                         n, g_RamBytes.load() >> 10);
        }

        void FreeRam(Mirror& mirror)
        {
            if (!mirror.ram)
                return;
            HeapFree(GetProcessHeap(), 0, mirror.ram);
            mirror.ram = nullptr;
            g_RamBytes.fetch_sub(mirror.size);
        }

        // Range checks are the caller's (RangeFits against mirror.size).
        bool MirrorRead(const Mirror& mirror, size_t offset, void* dst, size_t count)
        {
            if (mirror.ram)
            {
                std::memcpy(dst, mirror.ram + offset, count);
                return true;
            }
            return ReadAt(mirror.fileOffset + offset, dst, count);
        }

        bool MirrorWrite(Mirror& mirror, size_t offset, const void* src, size_t count)
        {
            if (mirror.ram)
            {
                std::memcpy(mirror.ram + offset, src, count);
                return true;
            }
            return WriteAt(mirror.fileOffset + offset, src, count);
        }

        bool CopyMirrorRange(const Mirror& from, size_t fromOffset, Mirror& to, size_t toOffset, size_t count)
        {
            if (!from.ram && !to.ram)
                return CopyBackingRange(from.fileOffset + fromOffset, to.fileOffset + toOffset, count);
            if (from.ram && to.ram)
            {
                std::memmove(to.ram + toOffset, from.ram + fromOffset, count);
                return true;
            }
            if (from.ram)
                return MirrorWrite(to, toOffset, from.ram + fromOffset, count);
            return MirrorRead(from, fromOffset, to.ram + toOffset, count);
        }

        template <class T>
        T& Field(const void* object, size_t offset)
        {
            return *reinterpret_cast<T*>(const_cast<uint8_t*>(static_cast<const uint8_t*>(object)) + offset);
        }

        ID3D11Device* DeviceOf(const void* buffer)
        {
            auto* wrapper = Field<uint8_t*>(buffer, kOffDevice);
            return wrapper ? *reinterpret_cast<ID3D11Device**>(wrapper) : nullptr;
        }

        ID3D11DeviceContext* ContextOf(const void* buffer)
        {
            auto* wrapper = Field<uint8_t*>(buffer, kOffDevice);
            return wrapper ? *reinterpret_cast<ID3D11DeviceContext**>(wrapper + 4) : nullptr;
        }

        bool IsMirrorable(const void* buffer)
        {
            return Field<uint32_t>(buffer, kOffBufferType) != kConstantBuffer &&
                   (Field<D3D11_BUFFER_DESC>(buffer, kOffDesc).BindFlags & D3D11_BIND_STREAM_OUTPUT) == 0;
        }

        Mirror* Find(const void* buffer)
        {
            if (!buffer)
                return nullptr;
            struct CacheSlot
            {
                uint32_t epoch;
                const void* key;
                Mirror* value;
            };
            constexpr size_t kCacheSlots = 8;
            static thread_local CacheSlot t_cache[kCacheSlots] = {};
            const uint32_t epoch = g_MirrorEpoch.load(std::memory_order_acquire);
            const size_t idx = (reinterpret_cast<uintptr_t>(buffer) >> 4) & (kCacheSlots - 1);
            CacheSlot& slot = t_cache[idx];
            if (slot.epoch == epoch && slot.key == buffer)
                return slot.value;

            AcquireSRWLockShared(&g_MapLock);
            const auto it = g_Mirrors->find(buffer);
            Mirror* mirror = it == g_Mirrors->end() ? nullptr : it->second;
            ReleaseSRWLockShared(&g_MapLock);

            // Cache only positive hits so a newly inserted buffer doesn't hit a stale miss.
            if (mirror && g_MirrorEpoch.load(std::memory_order_acquire) == epoch)
            {
                slot.epoch = epoch;
                slot.key = buffer;
                slot.value = mirror;
            }
            return mirror;
        }

        void ReleaseMirrorSlot(Mirror* mirror)
        {
            if (!mirror)
                return;
            if (mirror->late)
                g_LateBuffers.fetch_sub(1);
            if (mirror->lockBuf)
                HeapFree(GetProcessHeap(), 0, mirror->lockBuf);
            FreeRam(*mirror);
            if (mirror->dynCopy)
                HeapFree(GetProcessHeap(), 0, mirror->dynCopy);
            if (mirror->fileOffset != SlotAllocator::kInvalidOffset)
            {
                g_MirrorBytes.fetch_sub(mirror->size);
                AcquireSRWLockExclusive(&g_MapLock);
                g_Allocator->Free(mirror->fileOffset, mirror->size);
                ReleaseSRWLockExclusive(&g_MapLock);
            }
            delete mirror;
        }

        void Insert(const void* buffer, Mirror* mirror)
        {
            AcquireSRWLockExclusive(&g_MapLock);
            Mirror*& slot = (*g_Mirrors)[buffer];
            Mirror* stale = slot;
            slot = mirror;
            g_MirrorEpoch.fetch_add(1, std::memory_order_release);
            ReleaseSRWLockExclusive(&g_MapLock);
            if (stale)
                ReleaseMirrorSlot(stale);
        }

        void NoteMirrorGrowth()
        {
            const uint64_t bytes = g_MirrorBytes.load();
            uint64_t logged = g_MirrorBytesLogged.load();
            while (bytes >= logged + kMirrorLogStep)
            {
                const uint64_t next = bytes - bytes % kMirrorLogStep;
                if (g_MirrorBytesLogged.compare_exchange_weak(logged, next))
                {
                    LogShimA(LogLevel::Info, kComponent, "[DX11 Buffers] file-backed mirror now tracks %llu MB",
                             static_cast<unsigned long long>(next >> 20));
                    break;
                }
            }
        }

        void Track(const void* buffer)
        {
            if (!g_Active.load(std::memory_order_acquire) || !IsMirrorable(buffer))
                return;
            const size_t size = Field<uint32_t>(buffer, kOffSizeInBytes);
            const D3D11_BUFFER_DESC& desc = Field<D3D11_BUFFER_DESC>(buffer, kOffDesc);
            if (size == 0 || desc.ByteWidth != size)
                return;
            const bool isDynamic = (desc.Usage == D3D11_USAGE_DYNAMIC);
            uint64_t fileOffset = SlotAllocator::kInvalidOffset;
            if (!isDynamic)
            {
                AcquireSRWLockExclusive(&g_MapLock);
                fileOffset = g_Allocator->Alloc(size);
                ReleaseSRWLockExclusive(&g_MapLock);
            }
            auto* mirror = new Mirror{fileOffset, size, nullptr, 0, 0, 0, true, isDynamic, false, false, false,
                                      nullptr, nullptr, false};
            if (isDynamic && size <= kDynamicCopyMaxBytes)
                mirror->dynCopy = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size));
            Insert(buffer, mirror);
            if (!isDynamic)
            {
                g_MirrorBytes.fetch_add(size);
                NoteMirrorGrowth();
            }
        }

        // A buffer created before the hooks, met at its first lock or copy.
        // It is recreated empty after a loss, and its presence means the
        // copies are incomplete, so the stock mesh reload stays on until it is
        // destroyed.
        Mirror* TrackLate(const void* buffer)
        {
            if (!g_Active.load(std::memory_order_acquire) || !g_BufferVtable ||
                *reinterpret_cast<const void* const*>(buffer) != g_BufferVtable || !IsMirrorable(buffer))
                return nullptr;
            auto* mirror = new Mirror{SlotAllocator::kInvalidOffset, Field<uint32_t>(buffer, kOffSizeInBytes),
                                      nullptr, 0, 0, 0, false, false, false, false, true};
            Insert(buffer, mirror);
            g_LateBuffers.fetch_add(1);
            if (g_LateBuffersSeen.fetch_add(1) == 0)
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX11 Buffers] buffer 0x%p predates the hooks; a device loss will use Ogre's mesh reload", buffer);
            return mirror;
        }

        void Untrack(const void* buffer)
        {
            AcquireSRWLockExclusive(&g_MapLock);
            Mirror* mirror = nullptr;
            const auto it = g_Mirrors->find(buffer);
            if (it != g_Mirrors->end())
            {
                mirror = it->second;
                g_Mirrors->erase(it);
                g_MirrorEpoch.fetch_add(1, std::memory_order_release);
                if (mirror && mirror->fileOffset != SlotAllocator::kInvalidOffset)
                {
                    g_Allocator->Free(mirror->fileOffset, mirror->size);
                    mirror->fileOffset = SlotAllocator::kInvalidOffset;
                    g_MirrorBytes.fetch_sub(mirror->size);
                }
            }
            ReleaseSRWLockExclusive(&g_MapLock);
            if (!mirror)
                return;
            if (mirror->late)
                g_LateBuffers.fetch_sub(1);
            if (mirror->lockBuf)
                HeapFree(GetProcessHeap(), 0, mirror->lockBuf);
            FreeRam(*mirror);
            if (mirror->dynCopy)
                HeapFree(GetProcessHeap(), 0, mirror->dynCopy);
            delete mirror;
        }

        void Invalidate(Mirror& mirror, const void* buffer, const char* why)
        {
            if (!mirror.valid)
                return;
            mirror.valid = false;
            FreeRam(mirror);
            if (g_Invalidated.fetch_add(1) < 5)
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX11 Buffers] CPU copy of buffer 0x%p dropped (%s); it will come back empty after a device loss",
                         buffer, why);
        }

        void NoteUploadFailure(const void* buffer, HRESULT hr)
        {
            const uint32_t n = g_UploadFailures.fetch_add(1);
            if (n < 5 || n % 1000 == 0)
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX11 Buffers] upload to buffer 0x%p failed hr=0x%08lX (%u so far); the CPU copy keeps the data",
                         buffer, static_cast<unsigned long>(hr), n + 1);
        }

        void UploadRange(const void* buffer, const uint8_t* source, size_t bufferSize,
                         uint32_t offset, uint32_t length, uint32_t options)
        {
            const D3D11_BUFFER_DESC& desc = Field<D3D11_BUFFER_DESC>(buffer, kOffDesc);
            const UploadPlan plan = PlanUpload(desc.Usage, options, offset, length, bufferSize);
            if (plan.kind == UploadKind::None)
                return;
            ID3D11Buffer* target = Field<ID3D11Buffer*>(buffer, kOffD3DBuffer);
            ID3D11DeviceContext* context = ContextOf(buffer);
            if (!target || !context)
            {
                NoteUploadFailure(buffer, E_POINTER);
                return;
            }
            if (plan.kind == UploadKind::UpdateSubresource)
            {
                const D3D11_BOX box = {static_cast<UINT>(plan.offset), 0, 0,
                                       static_cast<UINT>(plan.offset + plan.count), 1, 1};
                context->UpdateSubresource(target, 0, &box, source, 0, 0);
                return;
            }
            const D3D11_MAP type = plan.kind == UploadKind::MapDiscard       ? D3D11_MAP_WRITE_DISCARD
                                   : plan.kind == UploadKind::MapNoOverwrite ? D3D11_MAP_WRITE_NO_OVERWRITE
                                                                             : D3D11_MAP_WRITE;
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            const HRESULT hr = context->Map(target, 0, type, 0, &mapped);
            if (FAILED(hr) || !mapped.pData)
            {
                NoteUploadFailure(buffer, hr);
                return;
            }
            std::memcpy(static_cast<uint8_t*>(mapped.pData) + plan.offset, source, plan.count);
            context->Unmap(target, 0);
        }

        void* __fastcall HookCtor(void* self, void*, uint32_t type, uint32_t size, uint32_t usage, void* device,
                                  uint32_t systemMemory, uint32_t shadow, uint32_t streamOut)
        {
            void* result = g_RealCtor(self, nullptr, type, size, usage, device, systemMemory, shadow, streamOut);
            Track(self);
            return result;
        }

        void __fastcall HookDtor(void* self, void*)
        {
            if (g_Active.load(std::memory_order_acquire))
                Untrack(self);
            g_RealDtor(self, nullptr);
        }

        void* __fastcall HookLockImpl(void* self, void*, uint32_t offset, uint32_t length, uint32_t options)
        {
            if (!g_Active.load(std::memory_order_acquire))
                return g_RealLockImpl(self, nullptr, offset, length, options);
            Mirror* mirror = Find(self);
            if (!mirror)
                mirror = TrackLate(self);
            if (mirror && mirror->dynamic && mirror->dynCopy && !mirror->locked)
            {
                const bool writeOnly = options == LockDiscard || options == LockNoOverwrite || options == LockWriteOnly;
                if (!writeOnly || length == 0 || !RangeFits(offset, length, mirror->size) ||
                    Field<uint32_t>(self, kOffSizeInBytes) != mirror->size)
                {
                    // A read or odd lock: the copy can no longer vouch for the contents.
                    mirror->dynCopyValid = false;
                    return g_RealLockImpl(self, nullptr, offset, length, options);
                }
                void* const mapped = g_RealLockImpl(self, nullptr, offset, length, options);
                if (!mapped)
                    return mapped;
                mirror->locked = true;
                mirror->dynMapped = mapped;
                mirror->lockOffset = offset;
                mirror->lockLength = length;
                mirror->lockOptions = options;
                return mirror->dynCopy + offset;
            }
            if (mirror && !mirror->dynamic && mirror->valid && !mirror->locked &&
                mirror->fileOffset != SlotAllocator::kInvalidOffset && length > 0)
            {
                if (RangeFits(offset, length, mirror->size) && Field<uint32_t>(self, kOffSizeInBytes) == mirror->size)
                {
                    MaybePromoteToRam(*mirror);
                    auto* lockBuf = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, length));
                    if (!lockBuf)
                    {
                        if (g_AllocFailures.fetch_add(1) == 0)
                            LogShimA(LogLevel::Warn, kComponent,
                                     "[DX11 Buffers] no memory for a %u-byte lock scratch; buffer will fall back", length);
                        Invalidate(*mirror, self, "lock scratch allocation failed");
                        return g_RealLockImpl(self, nullptr, offset, length, options);
                    }
                    if (options != LockDiscard && options != LockWriteOnly)
                    {
                        if (mirror->hasWritten)
                        {
                            if (!MirrorRead(*mirror, offset, lockBuf, length))
                            {
                                HeapFree(GetProcessHeap(), 0, lockBuf);
                                Invalidate(*mirror, self, "backing file read failed");
                                return g_RealLockImpl(self, nullptr, offset, length, options);
                            }
                        }
                        else
                        {
                            std::memset(lockBuf, 0, length);
                        }
                    }
                    mirror->locked = true;
                    mirror->lockBuf = lockBuf;
                    mirror->lockOffset = offset;
                    mirror->lockLength = length;
                    mirror->lockOptions = options;
                    return lockBuf;
                }
                Invalidate(*mirror, self, "a lock outside the copy");
            }
            return g_RealLockImpl(self, nullptr, offset, length, options);
        }

        void __fastcall HookUnlockImpl(void* self, void*)
        {
            if (!g_Active.load(std::memory_order_acquire))
            {
                g_RealUnlockImpl(self, nullptr);
                return;
            }
            Mirror* mirror = Find(self);
            if (!mirror || !mirror->locked)
            {
                g_RealUnlockImpl(self, nullptr);
                return;
            }
            if (mirror->dynMapped)
            {
                std::memcpy(mirror->dynMapped, mirror->dynCopy + mirror->lockOffset, mirror->lockLength);
                mirror->dynMapped = nullptr;
                mirror->locked = false;
                g_RealUnlockImpl(self, nullptr);
                // After the real unlock: a WriteOnly lock's staging copy goes
                // through copyDataImpl, which clears the flag. A whole-buffer
                // write makes the copy complete; a partial one keeps whatever
                // completeness it had.
                if (mirror->lockOffset == 0 && mirror->lockLength == mirror->size)
                    mirror->dynCopyValid = true;
                return;
            }
            uint8_t* const lockBuf = mirror->lockBuf;
            const uint32_t lockOffset = mirror->lockOffset;
            const uint32_t lockLength = mirror->lockLength;
            const uint32_t lockOptions = mirror->lockOptions;
            mirror->locked = false;
            mirror->lockBuf = nullptr;
            if (lockOptions != LockReadOnly)
            {
                if (!MirrorWrite(*mirror, lockOffset, lockBuf, lockLength))
                    Invalidate(*mirror, self, "backing file write failed");
                else
                    mirror->hasWritten = true;
                UploadRange(self, lockBuf, mirror->size, lockOffset, lockLength, lockOptions);
            }
            HeapFree(GetProcessHeap(), 0, lockBuf);
        }

        void __fastcall HookCopyDataImpl(void* self, void*, void* source, uint32_t sourceOffset, uint32_t offset,
                                         uint32_t length, uint32_t discard)
        {
            if (g_Active.load(std::memory_order_acquire))
            {
                Mirror* target = Find(self);
                if (!target)
                    target = TrackLate(self);
                if (target && target->dynamic)
                    target->dynCopyValid = false;
                if (target && !target->dynamic && target->valid &&
                    target->fileOffset != SlotAllocator::kInvalidOffset)
                {
                    Mirror* from = source ? Find(source) : nullptr;
                    if (from && !from->dynamic && from->valid && from->hasWritten &&
                        from->fileOffset != SlotAllocator::kInvalidOffset &&
                        RangeFits(sourceOffset, length, from->size) &&
                        RangeFits(offset, length, target->size))
                    {
                        if (CopyMirrorRange(*from, sourceOffset, *target, offset, length))
                            target->hasWritten = true;
                        else
                            Invalidate(*target, self, "backing file copy failed");
                    }
                    else
                        Invalidate(*target, self, "a GPU copy from a buffer without a CPU copy");
                }
            }
            g_RealCopyDataImpl(self, nullptr, source, sourceOffset, offset, length, discard);
        }

        struct RestoreSummary
        {
            unsigned restored = 0;
            unsigned withoutData = 0;
            unsigned current = 0;
            unsigned failed = 0;
            unsigned dynamicFromCopy = 0;
            uint64_t bytes = 0;
            HRESULT firstFailure = S_OK;
        };

        // Every mirrored buffer still on another device gets a new
        // ID3D11Buffer on its wrapper's current device, made from its copy.
        RestoreSummary RestoreBuffers()
        {
            RestoreSummary summary;
            std::vector<uint8_t> scratch;
            AcquireSRWLockShared(&g_MapLock);
            for (const auto& entry : *g_Mirrors)
            {
                const void* buffer = entry.first;
                const Mirror& mirror = *entry.second;
                ID3D11Device* device = DeviceOf(buffer);
                if (!device)
                {
                    ++summary.failed;
                    continue;
                }
                ID3D11Buffer*& slot = Field<ID3D11Buffer*>(buffer, kOffD3DBuffer);
                if (slot)
                {
                    ID3D11Device* owner = nullptr;
                    slot->GetDevice(&owner);
                    const bool onCurrent = owner == device;
                    if (owner)
                        owner->Release();
                    if (onCurrent)
                    {
                        ++summary.current;
                        continue;
                    }
                }
                const D3D11_BUFFER_DESC desc = Field<D3D11_BUFFER_DESC>(buffer, kOffDesc);
                bool hasInitial = false;
                bool missingData = false;
                if (mirror.dynamic)
                {
                    // Most dynamic buffers are rewritten every frame; a small one
                    // with a complete RAM copy (written once, like the compositor
                    // quad's UVs) is recreated with it.
                    if (mirror.dynCopy && mirror.dynCopyValid)
                    {
                        scratch.assign(mirror.dynCopy, mirror.dynCopy + mirror.size);
                        hasInitial = true;
                        ++summary.dynamicFromCopy;
                    }
                }
                else if (mirror.valid && mirror.fileOffset != SlotAllocator::kInvalidOffset &&
                         desc.ByteWidth == mirror.size)
                {
                    if (mirror.hasWritten)
                    {
                        scratch.resize(mirror.size);
                        if (MirrorRead(mirror, 0, scratch.data(), mirror.size))
                            hasInitial = true;
                        else
                            missingData = true;
                    }
                }
                else
                {
                    missingData = true;
                }
                D3D11_SUBRESOURCE_DATA initial = {hasInitial ? scratch.data() : nullptr, 0, 0};
                ID3D11Buffer* fresh = nullptr;
                const HRESULT hr = device->CreateBuffer(&desc, hasInitial ? &initial : nullptr, &fresh);
                if (FAILED(hr) || !fresh)
                {
                    if (summary.failed++ == 0)
                        summary.firstFailure = hr;
                    continue;
                }
                if (slot)
                    slot->Release();
                slot = fresh;
                ++summary.restored;
                if (hasInitial)
                    summary.bytes += mirror.size;
                else if (missingData)
                    ++summary.withoutData;
            }
            ReleaseSRWLockShared(&g_MapLock);
            return summary;
        }

        void __fastcall HookMeshReloadAll(void* manager, void*, uint32_t flags)
        {
            if (g_Active.load(std::memory_order_acquire) && g_InDeviceLost.load(std::memory_order_acquire) &&
                !g_RestoredThisLoss.exchange(true))
            {
                const RestoreSummary s = RestoreBuffers();
                const uint32_t late = g_LateBuffers.load();
                LogShimA(LogLevel::Info, kComponent,
                         "[DX11 Buffers] device restore: %u buffers recreated in place (%llu MB from CPU copies, %u empty, %u small dynamic from RAM copies), %u already current, %u failed",
                         s.restored, static_cast<unsigned long long>(s.bytes >> 20), s.withoutData, s.dynamicFromCopy,
                         s.current, s.failed);
                if (s.failed)
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DX11 Buffers] first CreateBuffer failure hr=0x%08lX; the next device loss retries them",
                             static_cast<unsigned long>(s.firstFailure));
                if (late == 0 && s.withoutData == 0 && s.failed == 0)
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "[DX11 Buffers] skipped Ogre's mesh reload: entities keep their skeletons, bones and materials");
                    return;
                }
                // An empty or old-device buffer is not restored; only the stock
                // reload rebuilds mesh contents, at the cost of the bones above.
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX11 Buffers] restore incomplete (%u buffers predate the hooks, %u empty, %u failed); running Ogre's mesh reload as stock",
                         late, s.withoutData, s.failed);
            }
            reinterpret_cast<FnReloadAll>(g_RealReloadAll)(manager, nullptr, flags);
        }

        // MeshManager exists once Ogre's Root does; the hook goes on the first
        // time it can, and handleDeviceLost asks again before the reload.
        void EnsureMeshManagerHook()
        {
            if (g_MeshHookInstalled.load(std::memory_order_acquire) || !g_MeshManagerPtr)
                return;
            void* manager = g_MeshManagerPtr();
            if (!manager)
                return;
            void** vtable = *reinterpret_cast<void***>(manager);
            if (!vtable)
                return;
            if (vtable[kMeshManagerReloadAllSlot] != g_ExpectedReloadAll &&
                vtable[kMeshManagerReloadAllSlot] != reinterpret_cast<void*>(&HookMeshReloadAll))
            {
                if (!g_MeshHookTried.exchange(true))
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DX11 Buffers] MeshManager vtable slot %zu is not ResourceManager::reloadAll; mesh reload left as stock",
                             kMeshManagerReloadAllSlot);
                return;
            }
            const auto result =
                ComVtablePatch::PatchEntry(manager, kMeshManagerReloadAllSlot, reinterpret_cast<void*>(&HookMeshReloadAll),
                                           g_RealReloadAll, ComVtablePatch::OnForeignWrapper::Refuse);
            if (ComVtablePatch::Succeeded(result))
            {
                g_MeshHookInstalled.store(true, std::memory_order_release);
                LogShimA(LogLevel::Info, kComponent, "[DX11 Buffers] mesh reload after a device loss now restores buffers in place");
            }
            else if (!g_MeshHookTried.exchange(true))
            {
                LogShimA(LogLevel::Warn, kComponent, "[DX11 Buffers] could not hook MeshManager::reloadAll (result %d)",
                         static_cast<int>(result));
            }
        }

        // Asks the auto-created window for its back buffer and render target
        // view (OgreD3D11RenderWindow.cpp:306-316, reached through the Hwnd
        // override at 1068-1081); see DeviceLostThrowFailsClosed.
        bool ThrowFailsClosed() noexcept
        {
            bool queried = false;
            void* backBuffer = nullptr;
            void* renderTargetView = nullptr;
            try
            {
                void* const root = g_RootPtr();
                void* const window = root ? g_AutoWindow(root, nullptr) : nullptr;
                if (window)
                {
                    g_WindowAttribute(window, std::string("ID3D11Texture2D"), &backBuffer);
                    g_WindowAttribute(window, std::string("ID3D11RenderTargetView"), &renderTargetView);
                    queried = true;
                }
            }
            catch (...)
            {
                queried = false;
            }
            return D3D11RecoveryPolicy::DeviceLostThrowFailsClosed(queried, backBuffer != nullptr,
                                                                 renderTargetView != nullptr);
        }

        void __fastcall HookHandleDeviceLost(void* renderSystem, void*)
        {
            EnsureMeshManagerHook();
            struct Scope
            {
                Scope()
                {
                    g_RestoredThisLoss.store(false);
                    g_InDeviceLost.store(true, std::memory_order_release);
                }
                ~Scope() { g_InDeviceLost.store(false, std::memory_order_release); }
            } scope;
            // Ogre's handleDeviceLost (OgreD3D11RenderSystem.cpp:1583-1622)
            // is not exception-safe: a throw skips the rest of the restore.
            // On 2026-11-15 the window's _createSwapChain threw
            // (DXGI_ERROR_INVALID_CALL), the game's frame handler swallowed
            // it, and the next frame read the null swap chain in
            // D3D11RenderWindowHwnd::_beginUpdate. So a throw that leaves the
            // window without its back buffer (and so possibly without a swap
            // chain) ends the game with the reason; any other throw is
            // rethrown as stock (D3D11RecoveryPolicy::DeviceLostThrowFailsClosed).
            try
            {
                g_RealHandleDeviceLost(renderSystem, nullptr);
                // Ogre reloaded the neutral reflection cubemaps from their
                // files; ask for this world's maps again (#1851).
                ApplyPlanetEnvironmentForCurrentMission();
            }
            catch (const std::exception& e)
            {
                // Ogre::Exception derives from std::exception; its what() is
                // the full description, "OGRE EXCEPTION(<hr>:...): ...".
                if (!ThrowFailsClosed())
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DX11 Buffers] device restore threw with the window's back buffer and render target intact; rethrowing as stock: %s",
                             e.what());
                    throw;
                }
                char reason[512];
                snprintf(reason, sizeof(reason), "Ogre's device restore threw with the window's back buffer or render target (and so maybe its swap chain) gone: %s",
                         e.what());
                D3D11RecoveryFailClosed(reason);
            }
            catch (...)
            {
                if (!ThrowFailsClosed())
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DX11 Buffers] device restore threw a non-standard exception with the window's back buffer and render target intact; rethrowing as stock");
                    throw;
                }
                D3D11RecoveryFailClosed("Ogre's device restore threw a non-standard exception with the window's back buffer or render target (and so maybe its swap chain) gone");
            }
        }

        struct ThunkSite
        {
            const char* exportName;
            void* hook;
            void** original;
            uint32_t thunk;
            uint8_t bytes[5];
        };

        bool ReadThunk(HMODULE module, ThunkSite& site)
        {
            const auto address = reinterpret_cast<uint32_t>(GetProcAddress(module, site.exportName));
            if (!address || !HookEngine::ReadMemory(address, site.bytes, sizeof(site.bytes)) || site.bytes[0] != 0xE9)
                return false;
            int32_t rel = 0;
            std::memcpy(&rel, site.bytes + 1, sizeof(rel));
            site.thunk = address;
            *site.original = reinterpret_cast<void*>(address + 5 + rel);
            return true;
        }

        // Replaces the five bytes at `address` (expected to be `from`) with
        // `to` in one locked compare-exchange of the eight bytes there; the
        // three after the jump are written back unchanged. The eight bytes
        // must not cross a cache line, or the exchange would be a split lock.
        bool SwapThunk(uint32_t address, const uint8_t* from, const uint8_t* to)
        {
            if ((address & 63u) > 56u)
                return false;
            auto* target = reinterpret_cast<volatile LONG64*>(address);
            DWORD oldProtect = 0;
            if (!VirtualProtect(reinterpret_cast<void*>(address), 8, PAGE_EXECUTE_READWRITE, &oldProtect))
                return false;
            LONG64 current = 0;
            std::memcpy(&current, reinterpret_cast<const void*>(address), sizeof(current));
            bool swapped = false;
            if (std::memcmp(&current, from, 5) == 0)
            {
                LONG64 replacement = current;
                std::memcpy(&replacement, to, 5);
                swapped = InterlockedCompareExchange64(target, replacement, current) == current;
            }
            DWORD ignored = 0;
            VirtualProtect(reinterpret_cast<void*>(address), 8, oldProtect, &ignored);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), 8);
            return swapped;
        }

        bool IsKnownRenderer(HMODULE renderer)
        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(renderer);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return false;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(reinterpret_cast<const uint8_t*>(renderer) + dos->e_lfanew);
            return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp == kRendererTimeDateStamp &&
                   nt->OptionalHeader.SizeOfImage == kRendererSizeOfImage;
        }
    }

    void ShutdownD3D11BufferRestore() noexcept
    {
        g_Active.store(false, std::memory_order_release);
    }

    bool InstallD3D11BufferRestore(HMODULE renderer)
    {
        char value[16] = {};
        const DWORD n = GetEnvironmentVariableA("OPENSHIM_DISABLE_D3D11_BUFFER_RESTORE", value,
                                                static_cast<DWORD>(sizeof(value)));
        if (n > 0 && n < sizeof(value) && BoolToken::IsTruthy(value, n))
        {
            LogShimA(LogLevel::Info, kComponent, "[DX11 Buffers] disabled by OPENSHIM_DISABLE_D3D11_BUFFER_RESTORE");
            return false;
        }
        if (!renderer || !IsKnownRenderer(renderer))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[DX11 Buffers] RenderSystem_Direct3D11.dll is not the build this was written for; buffers left as stock");
            return false;
        }
        if (!OpenBackingFile())
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[DX11 Buffers] could not create temp backing file; buffers left as stock");
            return false;
        }
        // Pin openshim.dll so patched renderer thunks cannot jump into an
        // unloaded module during late process teardown.
        HMODULE pinned = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&InstallD3D11BufferRestore), &pinned);
        HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
        g_BufferVtable = reinterpret_cast<const void*>(GetProcAddress(renderer, "??_7D3D11HardwareBuffer@Ogre@@6B@"));
        g_MeshManagerPtr = ogre ? reinterpret_cast<FnGetSingletonPtr>(GetProcAddress(ogre, "?getSingletonPtr@MeshManager@Ogre@@SAPAV12@XZ"))
                                : nullptr;
        g_ExpectedReloadAll = ogre ? reinterpret_cast<void*>(GetProcAddress(
                                         ogre, "?reloadAll@ResourceManager@Ogre@@UAEXW4LoadingFlags@Resource@2@@Z"))
                                   : nullptr;
        g_RootPtr = ogre ? reinterpret_cast<FnGetSingletonPtr>(GetProcAddress(ogre, "?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"))
                         : nullptr;
        g_AutoWindow = ogre ? reinterpret_cast<FnGetAutoWindow>(GetProcAddress(
                                  ogre, "?getAutoCreatedWindow@Root@Ogre@@QAEPAVRenderWindow@2@XZ"))
                            : nullptr;
        g_WindowAttribute = reinterpret_cast<FnWindowAttribute>(GetProcAddress(
            renderer,
            "?getCustomAttribute@D3D11RenderWindowHwnd@Ogre@@UAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PAX@Z"));

        // The destructor goes first, so no buffer the constructor hook records
        // can be freed unseen.
        ThunkSite sites[] = {
            {"??1D3D11HardwareBuffer@Ogre@@UAE@XZ", reinterpret_cast<void*>(&HookDtor),
             reinterpret_cast<void**>(&g_RealDtor), 0, {}},
            {"??0D3D11HardwareBuffer@Ogre@@QAE@W4BufferType@01@IW4Usage@HardwareBuffer@1@AAVD3D11Device@1@_N33@Z",
             reinterpret_cast<void*>(&HookCtor), reinterpret_cast<void**>(&g_RealCtor), 0, {}},
            {"?lockImpl@D3D11HardwareBuffer@Ogre@@MAEPAXIIW4LockOptions@HardwareBuffer@2@@Z",
             reinterpret_cast<void*>(&HookLockImpl), reinterpret_cast<void**>(&g_RealLockImpl), 0, {}},
            {"?unlockImpl@D3D11HardwareBuffer@Ogre@@MAEXXZ", reinterpret_cast<void*>(&HookUnlockImpl),
             reinterpret_cast<void**>(&g_RealUnlockImpl), 0, {}},
            {"?copyDataImpl@D3D11HardwareBuffer@Ogre@@QAEXAAVHardwareBuffer@2@III_N@Z",
             reinterpret_cast<void*>(&HookCopyDataImpl), reinterpret_cast<void**>(&g_RealCopyDataImpl), 0, {}},
            {"?handleDeviceLost@D3D11RenderSystem@Ogre@@QAEXXZ", reinterpret_cast<void*>(&HookHandleDeviceLost),
             reinterpret_cast<void**>(&g_RealHandleDeviceLost), 0, {}},
        };
        if (!g_BufferVtable || !g_MeshManagerPtr || !g_ExpectedReloadAll || !g_RootPtr || !g_AutoWindow ||
            !g_WindowAttribute)
        {
            LogShimA(LogLevel::Warn, kComponent, "[DX11 Buffers] renderer or OgreMain exports missing; buffers left as stock");
            return false;
        }
        for (ThunkSite& site : sites)
        {
            if (!ReadThunk(renderer, site))
            {
                LogShimA(LogLevel::Warn, kComponent, "[DX11 Buffers] %s is not a jump thunk; buffers left as stock",
                         site.exportName);
                return false;
            }
        }

        // No thread runs these thunks yet (no device, so no buffer), and each
        // jump is swapped in one locked 8-byte exchange, so the other threads
        // are not suspended: HookEngine's suspend deadlocked in NtSuspendThread
        // while the game thread was still loading plugins.
        HookEngine::CodePatchLock lock;
        g_Active.store(true, std::memory_order_release);
        size_t written = 0;
        for (; written < sizeof(sites) / sizeof(sites[0]); ++written)
        {
            const ThunkSite& site = sites[written];
            const auto jump = HookEngine::MakeJmp5Payload(site.thunk, reinterpret_cast<uint32_t>(site.hook));
            if (!SwapThunk(site.thunk, site.bytes, jump.data()))
                break;
        }
        if (written != sizeof(sites) / sizeof(sites[0]))
        {
            g_Active.store(false, std::memory_order_release);
            for (size_t i = 0; i < written; ++i)
            {
                const auto jump = HookEngine::MakeJmp5Payload(sites[i].thunk, reinterpret_cast<uint32_t>(sites[i].hook));
                SwapThunk(sites[i].thunk, jump.data(), sites[i].bytes);
            }
            LogShimA(LogLevel::Warn, kComponent, "[DX11 Buffers] could not patch %s; buffers left as stock",
                     sites[written].exportName);
            return false;
        }

        EnsureMeshManagerHook();
        LogShimA(LogLevel::Info, kComponent,
                 "[DX11 Buffers] installed: static vertex and index buffers use a file-backed mirror for in-place restore after a device loss");
        return true;
    }
}
