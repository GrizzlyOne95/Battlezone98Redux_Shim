// Which exception codes the crash logger's first-chance handler reports.
//
// Fault codes (access violation, illegal instruction, ...) are logged once
// per eip, because game and shim code often survive them: memory probes and
// guarded reads raise them on purpose.
//
// Process-ending codes are a fail-fast, a heap-corruption stop, or the
// dispatcher refusing to go on. No handler can make the process continue
// after one, so the logger writes the full [CRASH] record and minidump at
// first chance (once per process), as it does for a non-code eip. On
// Windows __fastfail ends the process in the kernel and is never seen
// in-process. Under Wine/Proton int 0x29 is dispatched as a noncontinuable
// STATUS_STACK_BUFFER_OVERRUN through the vectored handlers, so the record
// can be written there; before this list existed it was dropped as an
// unknown code.
//
// C++ exceptions (0xE06D7363) are in neither list: the engine throws and
// catches them, and an uncaught one reaches the std::terminate handler.
//
// Pure logic, no Windows calls, so it can be unit tested.

#pragma once

#include <cstdint>

namespace BZROpenShim
{
namespace CrashFatalCodes
{
    constexpr uint32_t kAccessViolation = 0xC0000005u;
    constexpr uint32_t kIllegalInstruction = 0xC000001Du;
    constexpr uint32_t kPrivilegedInstruction = 0xC0000096u;
    constexpr uint32_t kStackOverflow = 0xC00000FDu;
    constexpr uint32_t kIntegerDivideByZero = 0xC0000094u;
    constexpr uint32_t kArrayBoundsExceeded = 0xC000008Cu;
    constexpr uint32_t kDatatypeMisalignment = 0x80000002u;

    constexpr uint32_t kStackBufferOverrun = 0xC0000409u;      // __fastfail, /GS failure
    constexpr uint32_t kHeapCorruption = 0xC0000374u;          // RtlReportCriticalFailure
    constexpr uint32_t kFailFastException = 0xC0000602u;       // RaiseFailFastException
    constexpr uint32_t kAssertionFailure = 0xC0000420u;        // int 0x2c
    constexpr uint32_t kNoncontinuableException = 0xC0000025u; // continue after a noncontinuable
    constexpr uint32_t kInvalidDisposition = 0xC0000026u;      // handler returned garbage

    inline bool IsFaultCode(uint32_t code)
    {
        switch (code)
        {
        case kAccessViolation:
        case kIllegalInstruction:
        case kPrivilegedInstruction:
        case kStackOverflow:
        case kIntegerDivideByZero:
        case kArrayBoundsExceeded:
        case kDatatypeMisalignment:
            return true;
        default:
            return false;
        }
    }

    inline bool IsProcessEndingCode(uint32_t code)
    {
        switch (code)
        {
        case kStackBufferOverrun:
        case kHeapCorruption:
        case kFailFastException:
        case kAssertionFailure:
        case kNoncontinuableException:
        case kInvalidDisposition:
            return true;
        default:
            return false;
        }
    }
}
}
