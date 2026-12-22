#pragma once

// Which of a few known DLLs implements a C++ object, judged by the module its
// vtable lies in. Reads one pointer and calls nothing on the object, so it is
// safe on an object another thread may be destroying: at worst the read faults
// and is caught, or the pointer leads to no known module.

#include <windows.h>

#include <cstddef>

namespace BZROpenShim::VtableOwner
{
    enum : int
    {
        Faulted = -1,   // the object could not be read
        NoModule = -2,  // the vtable pointer is not inside a loaded module
        Other = -3,     // inside a module that is not in the list
    };

    // Returns the index into moduleNames, or one of the codes above.
    __declspec(noinline) inline int Find(
        const void* object, const char* const* moduleNames, size_t count)
    {
        const void* vtable = nullptr;
        __try
        {
            vtable = *static_cast<const void* const volatile*>(object);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return Faulted;
        }

        HMODULE owner = nullptr;
        if (vtable == nullptr ||
            !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                static_cast<const char*>(vtable), &owner))
        {
            return NoModule;
        }
        for (size_t i = 0; i < count; ++i)
        {
            if (GetModuleHandleA(moduleNames[i]) == owner)
                return static_cast<int>(i);
        }
        return Other;
    }
}  // namespace BZROpenShim::VtableOwner
