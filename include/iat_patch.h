// SPDX-License-Identifier: MIT
//
// Copyright (C) 2026 BZR Open Shim contributors
//
// Import-address-table patching that survives racing the Windows loader.
//
// Why this is shared
// ------------------
// Two OpenShim subsystems patch the *same* third-party module's IAT
// (RenderSystem_Direct3D11.dll) from their *own* background threads, both by
// polling GetModuleHandle and patching the moment it answers:
//
//   * src/patches/dx11_colorspace_diagnostic.cpp   -- discovery thread
//   * src/patches/ogre_animation_profiler/...      -- profiler worker thread
//
// GetModuleHandle reports a module as soon as the loader has put it in the
// module list, which is well before the loader has snapped its imports and
// re-applied final section protections. Patching in that window produced two
// unhandled write access violations across 22 launches on 2026-08-22:
//
//   [CRASH] 2026-08-22 12:25:36 code=0xC0000005 write=0x6B5F6FF4 tid=41188
//
// tid 41188 was the colorspace discovery thread; the fault address is that
// module's base (0x6B520000) plus 0xD6FF4, an IAT slot in the last four bytes
// of its page. VirtualProtect(PAGE_READWRITE) had returned success and the
// loader re-protected the page before the store landed. The run had logged
// "found RenderSystem_Direct3D11.dll" and never logged "installed=".
//
// PatchIATByFuncName in src/engine/bootstrap_file_io.cpp keeps its own import
// walk (it patches the main executable, which nothing is still loading), but
// writes its slots through SwapSlot() like everything else.
//
// What this provides
// ------------------
//   WaitForModuleLoadToFinish() closes the race: taking a real reference by
//   full path serialises on the loader lock, so it returns only once any
//   in-flight load of that exact file has completed.
//
//   SwapSlot() closes the other half of the race, between our own threads
//   (#1758). Once the load has finished, every discovery thread wakes at about
//   the same time and unlocks, writes and re-protects slots on the same page
//   (D3D11CreateDevice, SetWindowPos and D3DCompile share one). One thread's
//   re-protect used to land between another's unlock and its store, which
//   faulted; two threads hooking one slot could also both save the same
//   predecessor, and the first hook was silently lost. The swap is one
//   compare-exchange under one lock, retried if the page is re-protected by
//   code outside this DLL.
//
//   PatchImport() is the last line of defence: every RVA is bounds-checked
//   against SizeOfImage, both walks are bounded, and the whole thing runs under
//   structured exception handling so a fault becomes a retryable Result rather
//   than a dead process.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
namespace IatPatch
{
    enum class Result
    {
        Patched,     // the entry now points at the replacement
        NotFound,    // the module does not import that function -- not an error
        Faulted,     // something raced or looked wrong; retrying may succeed
    };

    enum class SwapResult
    {
        Swapped,        // the slot held `expected` and now holds `replacement`
        Changed,        // the slot held something else; nothing was written
        ProtectFailed,  // the page could not be made writable
        WriteFaulted,   // the page was re-protected before every attempt
    };

    namespace Detail
    {
        // One per DLL that includes this header (winmm.dll and openshim.dll
        // each have their own); SwapSlot's retry covers the overlap.
        //
        // Deliberately not HookEngine::CodePatchLock. That one is held across
        // whole installers, which load modules, while some import patches run
        // from DllMain under the loader lock: sharing it would order the two
        // locks both ways. This is a leaf lock: SwapSlotOnce calls only
        // VirtualProtect and FlushInstructionCache under it. A store that
        // faults also runs the process's vectored exception handlers under it,
        // before our __except, so ours must return at once when
        // InSlotSwap() is set.
        inline SRWLOCK& SlotLock()
        {
            static SRWLOCK lock = SRWLOCK_INIT;
            return lock;
        }

        // Thread id of the store in progress, 0 for none. Written only under
        // the lock. Not thread_local: a vectored handler reads it, and a
        // thread can fault before or after its TLS exists.
        inline volatile DWORD& SlotSwapThread()
        {
            static volatile DWORD thread = 0;
            return thread;
        }

        inline SwapResult SwapSlotOnce(void** slot, void* expected, void* replacement)
        {
            DWORD oldProtect = 0;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProtect))
                return SwapResult::ProtectFailed;

            void* seen = nullptr;
            SlotSwapThread() = GetCurrentThreadId();
            __try
            {
                seen = InterlockedCompareExchangePointer(
                    reinterpret_cast<PVOID volatile*>(slot), replacement, expected);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                // Normally an access violation: someone else has already put
                // the page's protection back. Anything else is caught too,
                // because unwinding past here would leave the lock held.
                SlotSwapThread() = 0;
                return SwapResult::WriteFaulted;
            }
            SlotSwapThread() = 0;

            DWORD ignored = 0;
            VirtualProtect(slot, sizeof(void*), oldProtect, &ignored);
            FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
            return seen == expected ? SwapResult::Swapped : SwapResult::Changed;
        }
    }  // namespace Detail

    // True while this thread is inside a slot store and holds the slot lock.
    // A vectored handler that sees it must not take another lock (the loader
    // lock included) or do file work: the fault is expected and is handled.
    // Per DLL, like the lock.
    inline bool InSlotSwap()
    {
        return Detail::SlotSwapThread() == GetCurrentThreadId();
    }

    // Point one import slot at `replacement` if it still holds `expected`.
    // Every import-slot write goes through here. Publish the predecessor
    // before calling: the hook can run as soon as the slot changes.
    inline SwapResult SwapSlot(void** slot, void* expected, void* replacement)
    {
        SwapResult result = SwapResult::WriteFaulted;
        for (int attempt = 0; attempt < 8 && result == SwapResult::WriteFaulted; ++attempt)
        {
            if (attempt > 0)
                Sleep(0);
            AcquireSRWLockExclusive(&Detail::SlotLock());
            result = Detail::SwapSlotOnce(slot, expected, replacement);
            ReleaseSRWLockExclusive(&Detail::SlotLock());
        }
        return result;
    }

    namespace Detail
    {
        // A named import can be readable before the loader replaces its RVA
        // with a callable address. Do not publish that value as a predecessor.
        inline bool IsExecutableTarget(const void* target)
        {
            MEMORY_BASIC_INFORMATION memory{};
            if (!target || !VirtualQuery(target, &memory, sizeof(memory)) ||
                memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD))
                return false;
            const DWORD access = memory.Protect & 0xff;
            return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ ||
                   access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
        }

        // A bounds-checked view of a mapped image. Every pointer handed out is
        // known to lie inside the module, so a half-initialised import
        // directory cannot walk the caller off into unmapped memory.
        struct MappedImageView
        {
            unsigned char* base = nullptr;
            std::size_t size = 0;

            bool Contains(const void* pointer, std::size_t bytes) const
            {
                if (!base || !pointer || bytes == 0)
                    return false;
                const auto* candidate = static_cast<const unsigned char*>(pointer);
                if (candidate < base)
                    return false;
                const std::size_t offset =
                    static_cast<std::size_t>(candidate - base);
                return offset <= size && bytes <= size - offset;
            }

            template <typename T>
            T* At(DWORD rva, std::size_t bytes = sizeof(T)) const
            {
                if (!base || rva >= size || bytes > size - rva)
                    return nullptr;
                return reinterpret_cast<T*>(base + rva);
            }

            // Import names are NUL-terminated and their length is declared
            // nowhere, so the terminator has to be found without leaving the
            // image.
            const char* StringAt(DWORD rva) const
            {
                if (!base || rva >= size)
                    return nullptr;
                const char* text = reinterpret_cast<const char*>(base + rva);
                const std::size_t remaining = size - rva;
                for (std::size_t index = 0; index < remaining; ++index)
                {
                    if (!text[index])
                        return text;
                }
                return nullptr;
            }
        };

        // The module handle is only an address. A caller that took it from a
        // snapshot (Toolhelp, the loader list, a DLL notification) can race an
        // unload, and then even the first header read lands on MEM_FREE
        // memory: PSAPI.DLL unloading mid-sweep faulted on `cmp word ptr
        // [esi],dx` with dx = 'MZ' in about one launch in four. The header
        // reads therefore sit under SEH here, so a vanished module is a
        // Result::Faulted like any other race. Callers that can, should also
        // hold a loader reference (AcquireModuleReference) so the module
        // cannot disappear between this check and the later walk.
        inline bool TryGetMappedImageView(HMODULE module, MappedImageView& view)
        {
            if (!module)
                return false;
            auto* base = reinterpret_cast<unsigned char*>(module);

            __try
            {
                // SizeOfImage is itself read out of the headers, so read the
                // headers through a minimal view first and widen once trusted.
                MappedImageView headerView{ base, 0x1000 };
                const auto* dos = headerView.At<IMAGE_DOS_HEADER>(0);
                if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE)
                    return false;
                if (dos->e_lfanew < 0)
                    return false;
                const auto* nt = headerView.At<IMAGE_NT_HEADERS>(
                    static_cast<DWORD>(dos->e_lfanew));
                if (!nt || nt->Signature != IMAGE_NT_SIGNATURE)
                    return false;
                if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC)
                    return false;
                const DWORD imageSize = nt->OptionalHeader.SizeOfImage;
                if (imageSize < 0x1000)
                    return false;

                view.base = base;
                view.size = imageSize;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The whole walk lives here so the __try/__except sits in a scope with
        // no objects requiring unwinding.
        inline Result PatchImportGuarded(
            const MappedImageView& view,
            const char* importedDll,
            const char* functionName,
            FARPROC targetProc,
            void* replacement,
            void** original,
            void*** outSlot)
        {
            __try
            {
                const auto* dos = view.At<IMAGE_DOS_HEADER>(0);
                const auto* nt = dos
                    ? view.At<IMAGE_NT_HEADERS>(
                          static_cast<DWORD>(dos->e_lfanew))
                    : nullptr;
                if (!nt)
                    return Result::Faulted;

                const IMAGE_DATA_DIRECTORY& imports =
                    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
                if (!imports.VirtualAddress || !imports.Size)
                    return Result::NotFound;

                // Bound the descriptor walk by the directory size rather than
                // trusting a NUL terminator that may not be written yet.
                const std::size_t descriptorCount =
                    imports.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
                auto* descriptors = view.At<IMAGE_IMPORT_DESCRIPTOR>(
                    imports.VirtualAddress, imports.Size);
                if (!descriptors || descriptorCount == 0)
                    return Result::NotFound;

                for (std::size_t index = 0; index < descriptorCount; ++index)
                {
                    const IMAGE_IMPORT_DESCRIPTOR& descriptor = descriptors[index];
                    if (!descriptor.Name)
                        break;

                    // A null importedDll searches every descriptor.
                    const char* dllName = view.StringAt(descriptor.Name);
                    if (!dllName || (importedDll && _stricmp(dllName, importedDll) != 0))
                        continue;

                    auto* firstThunk =
                        view.At<IMAGE_THUNK_DATA>(descriptor.FirstThunk);
                    auto* nameThunk = descriptor.OriginalFirstThunk
                        ? view.At<IMAGE_THUNK_DATA>(descriptor.OriginalFirstThunk)
                        : nullptr;
                    if (!firstThunk)
                        continue;

                    for (;;)
                    {
                        if (!view.Contains(firstThunk, sizeof(IMAGE_THUNK_DATA)))
                            break;
                        if (nameThunk &&
                            !view.Contains(nameThunk, sizeof(IMAGE_THUNK_DATA)))
                        {
                            break;
                        }
                        if (!firstThunk->u1.Function)
                            break;

                        bool matches = false;
                        if (nameThunk)
                        {
                            if (!IMAGE_SNAP_BY_ORDINAL(nameThunk->u1.Ordinal))
                            {
                                const DWORD nameRva = static_cast<DWORD>(
                                    nameThunk->u1.AddressOfData);
                                const char* importName = view.StringAt(
                                    nameRva +
                                    offsetof(IMAGE_IMPORT_BY_NAME, Name));
                                matches = importName &&
                                    std::strcmp(importName, functionName) == 0;
                            }
                            ++nameThunk;
                        }
                        else if (targetProc)
                        {
                            matches =
                                reinterpret_cast<void*>(firstThunk->u1.Function) ==
                                reinterpret_cast<void*>(targetProc);
                        }

                        if (!matches)
                        {
                            ++firstThunk;
                            continue;
                        }

                        auto** entry =
                            reinterpret_cast<void**>(&firstThunk->u1.Function);
                        // Another thread may hook the same slot between the
                        // read and the swap; chain to its hook instead.
                        for (int attempt = 0; attempt < 8; ++attempt)
                        {
                            void* const current =
                                *const_cast<void* volatile*>(entry);
                            if (current == replacement)
                            {
                                if (original && !IsExecutableTarget(*original))
                                    return Result::Faulted;
                                if (outSlot)
                                    *outSlot = entry;
                                return Result::Patched;
                            }

                            if (!IsExecutableTarget(current) ||
                                (original && *original && !IsExecutableTarget(*original)))
                                return Result::Faulted;

                            const bool publish = original && !*original;
                            if (publish)
                                *original = current;
                            const SwapResult swap =
                                SwapSlot(entry, current, replacement);
                            if (swap == SwapResult::Swapped)
                            {
                                if (outSlot)
                                    *outSlot = entry;
                                return Result::Patched;
                            }
                            // Not installed, so the next attempt (or the
                            // caller's retry) must save the predecessor afresh.
                            // Unless another thread installed this same hook
                            // through the same variable: then it is in use.
                            if (publish && *const_cast<void* volatile*>(entry) != replacement)
                                *original = nullptr;
                            if (swap != SwapResult::Changed)
                                return Result::Faulted;
                        }
                        return Result::Faulted;
                    }
                }

                return Result::NotFound;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return Result::Faulted;
            }
        }
    }  // namespace Detail

    // Redirect one imported function in `module` to `replacement`, recording the
    // previous value in `*original` if it is still null. Never throws, never
    // faults the process. `outSlot`, when given, receives the patched IAT entry
    // (only on Patched), for callers that restore it later.
    inline Result PatchImport(
        HMODULE module,
        const char* importedDll,
        const char* functionName,
        void* replacement,
        void** original,
        void*** outSlot = nullptr)
    {
        if (!module || !importedDll || !functionName || !replacement)
            return Result::NotFound;

        Detail::MappedImageView view;
        if (!Detail::TryGetMappedImageView(module, view))
            return Result::Faulted;

        FARPROC targetProc = nullptr;
        if (HMODULE importedModule = GetModuleHandleA(importedDll))
            targetProc = GetProcAddress(importedModule, functionName);

        return Detail::PatchImportGuarded(
            view, importedDll, functionName, targetProc, replacement, original, outSlot);
    }

    // As PatchImport, for a function whose importing DLL name is not fixed
    // (kernel32 versus an api-ms-win-* set, a CRT version): the first
    // descriptor that imports `functionName` by name is patched. Descriptors
    // without an import-name table are skipped, since there is no single
    // export address to match them by.
    inline Result PatchImportFromAnyDll(
        HMODULE module,
        const char* functionName,
        void* replacement,
        void** original,
        void*** outSlot = nullptr)
    {
        if (!module || !functionName || !replacement)
            return Result::NotFound;

        Detail::MappedImageView view;
        if (!Detail::TryGetMappedImageView(module, view))
            return Result::Faulted;

        return Detail::PatchImportGuarded(
            view, nullptr, functionName, nullptr, replacement, original, outSlot);
    }

    // Take a loader reference on a module known only by its base address, for
    // the duration of a patch. A snapshot of the module list does not keep any
    // module alive, so a module such as PSAPI.DLL can unload between the
    // snapshot and the first read of its headers.
    //
    // GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT is deliberately NOT passed:
    // that flag returns the handle without pinning anything. The lookup is
    // taken under the loader lock, so it either finds a module that is still
    // mapped (and increments its count) or fails because the module is gone.
    //
    // Returns the held module, or nullptr when the module is no longer loaded;
    // the caller then skips it. Pair every non-null result with
    // ReleaseModuleReference. Do not call this from inside a loader callback
    // (DLL notification, DllMain): there the loader lock is already held and
    // the module cannot unload, so no reference is needed.
    inline HMODULE AcquireModuleReference(HMODULE module)
    {
        if (!module)
            return nullptr;
        HMODULE held = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(module), &held) ||
            !held)
            return nullptr;
        if (held != module)
        {
            // The address now belongs to a different module than the snapshot
            // named (unloaded, another one mapped over it). It is genuinely
            // loaded, but it is not the module the caller asked about.
            FreeLibrary(held);
            return nullptr;
        }
        return held;
    }

    inline void ReleaseModuleReference(HMODULE held)
    {
        if (held)
            FreeLibrary(held);
    }

    // Block until the loader has finished with `module`.
    //
    // GetModuleHandle reports a module as soon as the loader lists it, which is
    // before its imports are snapped and its final section protections applied.
    // Taking a real reference by full path serialises on the loader lock, so
    // this returns only once any in-flight load of that exact file completed.
    //
    // The reference is deliberately never released: the caller's function
    // pointers live in that module's IAT for the rest of the process, and
    // pinning it removes any chance of an unload racing the patched entries.
    //
    // Returns false when the wait could not be taken; callers should then still
    // attempt the patch, which is guarded, rather than give up.
    inline bool WaitForModuleLoadToFinish(HMODULE module, DWORD* lastError)
    {
        if (lastError)
            *lastError = 0;
        if (!module)
            return false;

        wchar_t modulePath[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(
            module, modulePath, static_cast<DWORD>(MAX_PATH));
        if (length == 0 || length >= MAX_PATH)
        {
            if (lastError)
                *lastError = GetLastError();
            return false;
        }

        const HMODULE pinned = LoadLibraryExW(modulePath, nullptr, 0);
        if (!pinned)
        {
            if (lastError)
                *lastError = GetLastError();
            return false;
        }
        if (pinned != module)
        {
            // A different image answered to that path. Keep the reference
            // rather than unloading something we did not load, and decline to
            // claim the wait succeeded.
            return false;
        }
        return true;
    }
}  // namespace IatPatch
}  // namespace BZROpenShim
