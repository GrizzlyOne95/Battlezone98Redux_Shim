#pragma once

// OpenShim links its CRT statically, so it no longer brings ucrtbase.dll into
// the process. Companion DLLs (EXU, bzfile, other mods) still use that shared
// copy, usually loading it later than OpenShim's hooks go in. Loading it here
// lets the file hooks and crash handlers cover those DLLs.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace BZROpenShim
{
    // nullptr when the system has no Universal CRT; then nothing else in the
    // process can be using it either. Never call under the loader lock. The
    // reference is kept for the life of the process: hooks point into it.
    inline HMODULE AcquireSharedUcrt()
    {
        if (HMODULE loaded = GetModuleHandleW(L"ucrtbase.dll"))
            return loaded;
        return LoadLibraryExW(L"ucrtbase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
}
