// crash_dump_reserve.h -- address space kept back for MiniDumpWriteDump.
//
// MiniDumpWriteDump runs inside the crashing process and needs one free block
// of about 11 MB, more with many threads. A 32-bit process that crashed because
// its address space ran out has no such block, so the crash left no dump
// (#1801; error 0x8007001F, or 0x80070008 when less than about 1 MB is free).
// Reserved, not committed: it costs address space only.
//
// Measured 2026-12-23 on Windows 11 with every other block filled: 10 MB fails
// and 11 MB works with 40 threads, 16 MB works with 100.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

#include <Windows.h>
#include <cstddef>

namespace BZROpenShim
{
    namespace CrashDumpReserve
    {
        constexpr size_t kBytes = 16u * 1024u * 1024u;

        // Null when no such block is free.
        inline void* Take()
        {
            return VirtualAlloc(nullptr, kBytes, MEM_RESERVE, PAGE_NOACCESS);
        }

        inline void Release(void*& block)
        {
            if (block)
                VirtualFree(block, 0, MEM_RELEASE);
            block = nullptr;
        }
    }
}
