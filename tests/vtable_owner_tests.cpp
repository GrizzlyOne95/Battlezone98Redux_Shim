#include "vtable_owner.h"

#include <cstdio>
#include <cstdlib>

namespace
{
    void Check(bool ok, const char* what)
    {
        if (!ok)
        {
            std::printf("FAIL: %s\n", what);
            std::exit(1);
        }
    }

    int g_calls = 0;
    void __stdcall Called() { ++g_calls; }
}

int main()
{
    using namespace BZROpenShim;
    const char* const names[] = {"not_loaded_module.dll", "kernel32.dll", "ntdll.dll"};
    const auto find = [&](const void* object) { return VtableOwner::Find(object, names, 3); };

    // An object is a pointer to its vtable; any address in the module will do.
    const void* kernel = reinterpret_cast<const void*>(
        GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetTickCount"));
    const void* nt = reinterpret_cast<const void*>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtClose"));
    Check(find(&kernel) == 1, "vtable in kernel32");
    Check(find(&nt) == 2, "vtable in ntdll");

    static void (__stdcall* const ownTable[4])() = {Called, Called, Called, Called};
    const void* own = ownTable;
    Check(find(&own) == VtableOwner::Other, "vtable in an unlisted module");
    Check(g_calls == 0, "never calls into the object");

    // What a destroyed object can look like.
    const void* null = nullptr;
    Check(find(&null) == VtableOwner::NoModule, "null vtable");
    void* heap = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 64);
    Check(find(&heap) == VtableOwner::NoModule, "vtable pointer into the heap");
    HeapFree(GetProcessHeap(), 0, heap);

    void* page = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    Check(page != nullptr, "VirtualAlloc");
    VirtualFree(page, 0, MEM_RELEASE);
    Check(find(page) == VtableOwner::Faulted, "object memory released");
    Check(find(nullptr) == VtableOwner::Faulted, "null object");

    std::puts("vtable owner tests passed");
    return 0;
}
