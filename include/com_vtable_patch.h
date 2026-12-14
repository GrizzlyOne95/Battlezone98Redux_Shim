#pragma once

// Replace one entry of a COM object's vtable, the way OpenShim's D3D/DXGI
// observers attach to devices, contexts, factories and swap chains.
//
// The FXAA, scene-depth, colorspace and Ogre-profiler observers each had their
// own copy (audit P2-3). They disagree on one rule, which is kept as a
// parameter: when the entry holds a different wrapper than the one saved as
// `original`, the colorspace and profiler observers refuse (ForeignWrapper),
// while FXAA and scene depth overwrite it. Overwriting cuts the other wrapper
// out of the chain; refusing leaves the refusing observer detached. A boot with
// all four on showed scene depth refusing OMSetRenderTargets every frame once
// colorspace held it, so picking one rule for all needs real chaining first.
//
// The write is made writable with VirtualProtect, done under SEH, restored and
// flushed. The initial vtable/slot reads are SEH-guarded too: a caller may hand
// in an object that is already gone (device loss freed it between capture and
// the call), and that must come back as NoObject, not an access violation
// (#1407). Callers hold their own lock around the call and keep their own
// bookkeeping (the profiler records the slot so it can restore it).
//
// Windows-only.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstddef>

namespace BZROpenShim
{
namespace ComVtablePatch
{
    enum class Result
    {
        Patched,        // the entry now holds the hook
        AlreadyHooked,  // the entry already held the hook; nothing written
        ForeignWrapper, // someone else replaced the entry after `original` was saved
        NotWritable,    // VirtualProtect refused, or the write faulted
        NoObject,       // null object, vtable or hook
    };

    enum class OnForeignWrapper
    {
        Refuse,    // leave the entry alone and return ForeignWrapper
        Overwrite, // write the hook anyway; `original` is kept
    };

    inline bool Succeeded(Result result)
    {
        return result == Result::Patched || result == Result::AlreadyHooked;
    }

    namespace Detail
    {
        inline bool WriteGuarded(void** slot, void* value)
        {
            __try
            {
                // Interlocked store: the slot publication itself is atomic,
                // not a torn plain write a racing caller could observe (#1400).
                InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), value);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        inline void** ReadVtableGuarded(void* object)
        {
            __try
            {
                return *reinterpret_cast<void***>(object);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        inline bool ReadSlotGuarded(void** slot, void*& value)
        {
            __try
            {
                value = *slot;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }
    }

    // `*originalSlot` is the entry the hook forwards to, in the caller's own
    // variable. The first successful patch saves what was there and publishes
    // it into the caller's slot (interlocked) BEFORE the vtable entry is
    // written, so a thread entering the hook the instant the slot goes live
    // can never observe a null original (#1400; the template overload used to
    // copy it back only after VirtualProtect/FlushInstructionCache). Later
    // calls (a second device, a recreated context sharing the vtable) keep
    // the saved entry and only re-point the slot. `originalSlot` may be null
    // for callers that do not forward.
    inline Result PatchEntry(void* object, size_t index, void* hook, void** originalSlot,
                             OnForeignWrapper onForeign, void*** outSlot = nullptr)
    {
        if (!object || !hook)
            return Result::NoObject;

        void* original = originalSlot ? *originalSlot : nullptr;

        void** vtable = Detail::ReadVtableGuarded(object);
        if (!vtable)
            return Result::NoObject;

        void** slot = &vtable[index];
        if (outSlot)
            *outSlot = slot;
        void* current = nullptr;
        if (!Detail::ReadSlotGuarded(slot, current))
            return Result::NoObject;
        if (current == hook)
            return Result::AlreadyHooked;
        if (original && current != original && onForeign == OnForeignWrapper::Refuse)
            return Result::ForeignWrapper;

        DWORD oldProtect = 0;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProtect))
            return Result::NotWritable;

        if (!original && originalSlot)
        {
            // Publish before the write below: the interlocked store is a
            // full barrier, so no thread can see the hook in the slot before
            // it can see the original it forwards to (#1400).
            InterlockedExchangePointer(reinterpret_cast<void* volatile*>(originalSlot), current);
        }
        const bool wrote = Detail::WriteGuarded(slot, hook);

        DWORD ignored = 0;
        VirtualProtect(slot, sizeof(void*), oldProtect, &ignored);
        if (!wrote)
            return Result::NotWritable;
        FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
        return Result::Patched;
    }

    template <typename T>
    Result PatchEntry(void* object, size_t index, T hook, T& original,
                      OnForeignWrapper onForeign, void*** outSlot = nullptr)
    {
        static_assert(sizeof(T) == sizeof(void*),
                      "ComVtablePatch original must be a pointer-sized function pointer");
        // Hand the caller's own slot to the core by address: it publishes
        // `current` into `original` before writing the vtable entry, closing
        // the window where a racing caller entered the hook with a null
        // g_RealFn (#1400).
        return PatchEntry(
            object, index, reinterpret_cast<void*>(hook),
            reinterpret_cast<void**>(&original), onForeign, outSlot);
    }
}
}
