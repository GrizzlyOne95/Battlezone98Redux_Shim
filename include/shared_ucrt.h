#pragma once

// OpenShim links its CRT statically (#1279), so it no longer brings
// ucrtbase.dll into the process. EXU (from 1.3.6) and the bzfile binaries CR
// ships are static too and do not use it either; what still does is an older
// /MD EXU or another mod's DLL, usually loaded later than OpenShim's hooks go
// in. Loading it here lets the file hooks and crash handlers cover those DLLs.
//
// A static companion DLL bypasses the ucrtbase hooks: its CRT calls
// CreateFile/CloseHandle/MoveFileEx through its own imports, so the [TRN]
// save normalization (file_io_hooks.cpp) never sees its writes. EXU writes no
// .trn (checked at EXU 59ac1e1: gib payload and chunk caches, its logs, and a
// saved game's description rewrite); bzfile's sources were not checked.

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
