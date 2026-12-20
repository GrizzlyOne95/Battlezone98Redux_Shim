// Actual cross-thread executable writes. A cached snapshot made by A includes
// B; reusing it from B used to suspend B itself while holding the patch mutex.
#include "hook_engine.h"
#include "shim_log.h"
#include "test_check.h"
#include "bzr_options_ui.h"
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim {
    void LogShimA(LogLevel, const char*, const char*, ...) {}
    void Log(const wchar_t*, ...) {}
    namespace LongMapNameFix {
        uintptr_t QueuedLoadNameBufferAddr() noexcept { return 0; }
        size_t QueuedLoadNameBufferCapacity() noexcept { return 16; }
    }
    namespace Hooks {
        // src/patches/hook_patch_helpers.cpp (declared in bzr_hooks_internal.h).
        bool WritePatchBytes(uintptr_t address, const uint8_t* bytes, size_t len);
        bool WritePointerValue(uintptr_t address, void* value);
        bool RedirectCallTarget(uintptr_t callAddress, uintptr_t originalTarget, uintptr_t desiredTarget);
    }
}
namespace
{
    using FnTarget = DWORD(WINAPI*)(void*);
    void* volatile original = nullptr;
    FnTarget typedOriginal = nullptr;
    BZROpenShim::InlineDetour32 directDetour{};
    std::atomic<bool> badOriginal{false};
    struct Caller { void* target=nullptr; std::atomic<bool> stop{false}; std::atomic<unsigned> calls{0}; };
    DWORD WINAPI CallThread(void* argument)
    {
        auto& caller=*static_cast<Caller*>(argument);
        auto* function=reinterpret_cast<FnTarget>(caller.target);
        while(!caller.stop.load())
        {
            if(function(nullptr)!=42) badOriginal.store(true);
            ++caller.calls;
        }
        return 0;
    }
    DWORD WINAPI PublishedHook(void*)
    {
        auto* function = reinterpret_cast<FnTarget>(InterlockedCompareExchangePointer(&original,nullptr,nullptr));
        if (!function) { badOriginal.store(true); return 0; }
        return function(nullptr);
    }
    DWORD WINAPI TypedPublishedHook(void*)
    {
        auto* function = reinterpret_cast<FnTarget>(
            InterlockedCompareExchangePointer(BZROpenShim::PublishTrampolineSlot(typedOriginal), nullptr, nullptr));
        void* const detourSlot = InterlockedCompareExchangePointer(&directDetour.trampoline, nullptr, nullptr);
        if (!function || detourSlot != reinterpret_cast<void*>(function))
        {
            badOriginal.store(true);
            return 0;
        }
        return function(nullptr);
    }
    struct Writer
    {
        HANDLE start = nullptr, done = nullptr;
        std::uint32_t address = 0;
        std::atomic<bool> stop{false}, success{false};
    };
    DWORD WINAPI WriteThread(void* input)
    {
        auto& writer = *static_cast<Writer*>(input);
        for (;;)
        {
            WaitForSingleObject(writer.start, INFINITE);
            if (writer.stop.load()) return 0;
            const unsigned char nop = 0x90;
            writer.success.store(HookEngine::WriteMemory(writer.address, &nop, 1));
            SetEvent(writer.done);
        }
    }
}
int main()
{
    static_assert(sizeof(void*) == 4, "Win32 patcher address contract");
    using OpenShimTest::Require;
    auto* page = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    Require(page != nullptr, "executable test page");
    Writer writers[2]; HANDLE threads[2]{};
    for (unsigned i = 0; i < 2; ++i)
    {
        writers[i].address = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(page));
        writers[i].start = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        writers[i].done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Require(writers[i].start && writers[i].done, "writer event handles");
        threads[i] = CreateThread(nullptr, 0, WriteThread, &writers[i], 0, nullptr);
        Require(threads[i] != nullptr, "two live writer threads");
    }
    for (unsigned round = 0; round < 16; ++round)
        for (auto& writer : writers)
        {
            SetEvent(writer.start);
            Require(WaitForSingleObject(writer.done, 5000) == WAIT_OBJECT_0,
                "alternating patch owners complete without self-suspension");
            Require(writer.success.load(), "executable write succeeded");
        }
    for (unsigned i = 0; i < 2; ++i)
    {
        writers[i].stop.store(true); SetEvent(writers[i].start);
        Require(WaitForSingleObject(threads[i], 5000) == WAIT_OBJECT_0, "writer shutdown");
        CloseHandle(threads[i]); CloseHandle(writers[i].start); CloseHandle(writers[i].done);
    }
    VirtualFree(page, 0, MEM_RELEASE);
    // Keep a real caller executing the target while the inline helper installs
    // its hook. Any hook invocation must already have its callable original.
    const unsigned char body[] = {0xB8,42,0,0,0,0xC2,4,0}; // mov eax,42; ret 4
    auto* target = VirtualAlloc(nullptr,4096,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    Require(target!=nullptr,"inline publication target");
    std::memcpy(target,body,sizeof(body)); FlushInstructionCache(GetCurrentProcess(),target,sizeof(body));
    Caller caller; caller.target=target;
    HANDLE callingThread=CreateThread(nullptr,0,CallThread,&caller,0,nullptr);
    Require(callingThread!=nullptr,"concurrent native target caller");
    const auto deadline=GetTickCount64()+3000;
    while(!caller.calls.load()&&GetTickCount64()<deadline) Sleep(1);
    Require(caller.calls.load()>0,"caller executing target before install");
    BZROpenShim::InlineDetour32 detour{};
    Require(BZROpenShim::InstallInlineDetour32(detour,reinterpret_cast<uintptr_t>(target),reinterpret_cast<void*>(&PublishedHook),5,body,5,&original),"inline install publishes original");
    auto* function=reinterpret_cast<DWORD(WINAPI*)(void*)>(target);
    Require(function(nullptr)==42&&!badOriginal.load(),"reachable hook invokes already published original");
    Require(InterlockedCompareExchangePointer(&original,nullptr,nullptr)==detour.trampoline,"published original is owned trampoline");
    caller.stop.store(true); Require(WaitForSingleObject(callingThread,3000)==WAIT_OBJECT_0,"inline caller stopped");
    Require(!badOriginal.load(),"every concurrent target invocation retained its original"); CloseHandle(callingThread);

    // Repeat with PublishTrampolineSlot(typedFn) and direct detour.trampoline
    // read (#1396): both must already be published before the jump goes live.
    auto* target2 = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    Require(target2 != nullptr, "typed inline publication target");
    std::memcpy(target2, body, sizeof(body));
    FlushInstructionCache(GetCurrentProcess(), target2, sizeof(body));
    Caller caller2;
    caller2.target = target2;
    HANDLE callingThread2 = CreateThread(nullptr, 0, CallThread, &caller2, 0, nullptr);
    Require(callingThread2 != nullptr, "second concurrent native target caller");
    const auto deadline2 = GetTickCount64() + 3000;
    while (!caller2.calls.load() && GetTickCount64() < deadline2) Sleep(1);
    Require(caller2.calls.load() > 0, "second caller executing target before install");
    Require(BZROpenShim::InstallInlineDetour32(
                directDetour,
                reinterpret_cast<uintptr_t>(target2),
                reinterpret_cast<void*>(&TypedPublishedHook),
                5, body, 5,
                BZROpenShim::PublishTrampolineSlot(typedOriginal)),
            "typed inline install publishes both slot and detour.trampoline");
    auto* function2 = reinterpret_cast<FnTarget>(target2);
    Require(function2(nullptr) == 42 && !badOriginal.load(), "typed hook invokes already published original");
    Require(reinterpret_cast<void*>(typedOriginal) == directDetour.trampoline, "typed original matches detour.trampoline");
    caller2.stop.store(true);
    Require(WaitForSingleObject(callingThread2, 3000) == WAIT_OBJECT_0, "second inline caller stopped");
    Require(!badOriginal.load(), "every concurrent typed target invocation saw non-null original");
    CloseHandle(callingThread2);

    // #1608: the install above left this thread a cached snapshot (reused for
    // 250 ms). A thread started now is missing from it. Park one inside the
    // next site (jmp $): the write must see it there and refuse, not write
    // over it unsuspended. Before the fix the cached snapshot missed it, the
    // write landed, and a concurrent caller could run half-written code.
    // Site = bytes 0..4; the thread starts at byte 2 and spins there (jmp $).
    // If the write lands anyway the nops run on into the second jmp $.
    const unsigned char spin[] = {0x90,0x90,0xEB,0xFE,0x90,0xEB,0xFE};
    auto* target3 = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    Require(target3 != nullptr, "spin site page");
    std::memcpy(target3, spin, sizeof(spin));
    FlushInstructionCache(GetCurrentProcess(), target3, sizeof(spin));
    HANDLE spinner = CreateThread(nullptr, 0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(static_cast<unsigned char*>(target3) + 2), nullptr, 0, nullptr);
    Require(spinner != nullptr, "thread parked inside the site");
    Sleep(20); // let it reach the jmp; stays well inside the 250 ms reuse window
    const unsigned char nops[5] = {0x90,0x90,0x90,0x90,0x90};
    Require(!HookEngine::WriteMemory(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(target3)), nops, sizeof(nops)),
        "a thread started after the cached snapshot is held and seen inside the site (#1608)");

    // #1660: the feature-side helpers take the same hardened path. With the
    // spinner still parked inside the site, WritePatchBytes must refuse too
    // (it used to be a bare VirtualProtect + memcpy that wrote regardless).
    namespace Hooks = BZROpenShim::Hooks;
    const auto site3 = reinterpret_cast<std::uintptr_t>(target3);
    Require(!Hooks::WritePatchBytes(site3, nops, sizeof(nops)),
        "WritePatchBytes refuses a site a thread is executing inside (#1660)");
    Require(std::memcmp(target3, spin, sizeof(spin)) == 0, "the refused site is untouched");
    // Bytes that are already there need no write and no hold.
    Require(Hooks::WritePatchBytes(site3, spin, 5), "WritePatchBytes accepts bytes already in place");

    // A quiet site: bytes land, a call is retargeted only from the expected
    // target, and a pointer cell is written.
    auto* target4 = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READ));
    Require(target4 != nullptr, "quiet site page");
    const auto site4 = reinterpret_cast<std::uintptr_t>(target4);
    const unsigned char callRel0[5] = {0xE8,0x00,0x00,0x00,0x00}; // call site4+5
    Require(Hooks::WritePatchBytes(site4, callRel0, sizeof(callRel0)) &&
                std::memcmp(target4, callRel0, sizeof(callRel0)) == 0,
        "WritePatchBytes writes a read-only executable page");
    Require(!Hooks::RedirectCallTarget(site4, site4 + 0x100, site4 + 0x200),
        "RedirectCallTarget refuses a call that does not go to the expected target");
    Require(Hooks::RedirectCallTarget(site4, site4 + 5, site4 + 0x200),
        "RedirectCallTarget retargets the expected call");
    std::int32_t rel = 0;
    std::memcpy(&rel, target4 + 1, sizeof(rel));
    Require(site4 + 5 + static_cast<std::uintptr_t>(rel) == site4 + 0x200, "the call now goes to the new target");
    Require(Hooks::RedirectCallTarget(site4, site4 + 5, site4 + 0x200),
        "RedirectCallTarget is idempotent once retargeted");
    static void* cell = nullptr;
    Require(Hooks::WritePointerValue(reinterpret_cast<std::uintptr_t>(&cell), target4) && cell == target4,
        "WritePointerValue writes a data cell");
    Require(!Hooks::WritePointerValue(0, target4) && !Hooks::WritePatchBytes(0, nops, sizeof(nops)),
        "a null address is refused");

    // The spinner never returns; process exit ends it.
    return OpenShimTest::ExitCode();
}
