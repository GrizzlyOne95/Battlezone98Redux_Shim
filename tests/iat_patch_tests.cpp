#include "iat_patch.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace
{
    void Check(bool ok, const char* message)
    {
        if (!ok) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
    }
    int Original() { return 1; }
    int Replacement() { return 2; }

    template <int N> int Hook() { return 100 + N; }
    void* const kHooks[] = {
        reinterpret_cast<void*>(&Hook<0>), reinterpret_cast<void*>(&Hook<1>),
        reinterpret_cast<void*>(&Hook<2>), reinterpret_cast<void*>(&Hook<3>)};
    const char* const kNames[] = {"Import0", "Import1", "Import2", "Import3"};
    constexpr int kThreads = 4;

    // Four imports on one read-only page, as in RenderSystem_Direct3D11.dll.
    struct SharedPageImage
    {
        unsigned char* image = static_cast<unsigned char*>(VirtualAlloc(
            nullptr, 0x2000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        IMAGE_THUNK_DATA* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(image + 0x1000);

        SharedPageImage()
        {
            Check(image != nullptr, "allocate shared page fixture");
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image);
            dos->e_magic = IMAGE_DOS_SIGNATURE;
            dos->e_lfanew = 0x80;
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(image + 0x80);
            nt->Signature = IMAGE_NT_SIGNATURE;
            nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR_MAGIC;
            nt->OptionalHeader.SizeOfImage = 0x2000;
            nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] =
                {0x300, 2 * sizeof(IMAGE_IMPORT_DESCRIPTOR)};
            auto* imports = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(image + 0x300);
            imports[0].Name = 0x500;
            imports[0].OriginalFirstThunk = 0x600;
            imports[0].FirstThunk = 0x1000;
            strcpy_s(reinterpret_cast<char*>(image + 0x500), 32, "fixture.dll");
            auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(image + 0x600);
            for (int i = 0; i < kThreads; ++i)
            {
                const DWORD rva = 0x700 + 0x40 * i;
                strcpy_s(reinterpret_cast<char*>(
                    reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(image + rva)->Name), 32, kNames[i]);
                names[i].u1.AddressOfData = rva;
            }
            Reset();
        }
        ~SharedPageImage() { VirtualFree(image, 0, MEM_RELEASE); }

        void Reset()
        {
            DWORD ignored = 0;
            VirtualProtect(slots, 0x1000, PAGE_READWRITE, &ignored);
            for (int i = 0; i < kThreads; ++i)
                slots[i].u1.Function = reinterpret_cast<ULONG_PTR>(&Original);
            VirtualProtect(slots, 0x1000, PAGE_READONLY, &ignored);
        }
        HMODULE Module() const { return reinterpret_cast<HMODULE>(image); }
    };

    template <typename Body>
    void RunTogether(Body body)
    {
        std::atomic<int> ready{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < kThreads; ++i)
            threads.emplace_back([&, i] {
                ++ready;
                while (ready.load() < kThreads) {}
                body(i);
            });
        for (auto& thread : threads)
            thread.join();
    }

    // #1758: one thread re-protecting the page between another's unlock and
    // its store used to fault that store.
    void TestThreadsShareOnePage()
    {
        SharedPageImage fixture;
        std::atomic<int> failed{0};
        RunTogether([&](int i) {
            for (int round = 0; round < 5000; ++round)
            {
                void* previous = nullptr;
                void* const target = (round & 1) ? reinterpret_cast<void*>(&Original) : kHooks[i];
                if (BZROpenShim::IatPatch::PatchImport(fixture.Module(), "fixture.dll", kNames[i],
                        target, &previous) != BZROpenShim::IatPatch::Result::Patched)
                    ++failed;
            }
        });
        std::printf("shared page: %d of %d patches failed\n", failed.load(), kThreads * 5000);
        MEMORY_BASIC_INFORMATION memory{};
        VirtualQuery(fixture.slots, &memory, sizeof(memory));
        Check(failed.load() == 0, "patches of one page from several threads must not fault");
        Check(memory.Protect == PAGE_READONLY, "the page must end with its original protection");
    }

    // Hooks installed on one slot at the same moment must all stay chained.
    void TestThreadsChainOneSlot()
    {
        SharedPageImage fixture;
        int lost = 0;
        for (int round = 0; round < 1000; ++round)
        {
            fixture.Reset();
            void* previous[kThreads] = {};
            RunTogether([&](int i) {
                BZROpenShim::IatPatch::PatchImport(
                    fixture.Module(), "fixture.dll", kNames[0], kHooks[i], &previous[i]);
            });
            int chained = 0;
            void* at = reinterpret_cast<void*>(fixture.slots[0].u1.Function);
            while (at != reinterpret_cast<void*>(&Original) && chained <= kThreads)
            {
                int owner = 0;
                while (owner < kThreads && kHooks[owner] != at) ++owner;
                if (owner == kThreads) break;
                at = previous[owner];
                ++chained;
            }
            if (chained != kThreads || at != reinterpret_cast<void*>(&Original)) ++lost;
        }
        std::printf("shared slot: hooks lost in %d of 1000 rounds\n", lost);
        Check(lost == 0, "every hook on a shared slot must stay in the chain");
    }
}

int main()
{
    using namespace BZROpenShim::IatPatch;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(
        nullptr, 0x2000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Check(image != nullptr, "allocate fixture");
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image);
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(image + 0x80);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR_MAGIC;
    nt->OptionalHeader.SizeOfImage = 0x2000;
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] =
        {0x300, 2 * sizeof(IMAGE_IMPORT_DESCRIPTOR)};
    auto* imports = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(image + 0x300);
    imports[0].Name = 0x500;
    imports[0].OriginalFirstThunk = 0x600;
    imports[0].FirstThunk = 0x650;
    strcpy_s(reinterpret_cast<char*>(image + 0x500), 32, "d3d11.dll");
    auto* name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(image + 0x700);
    strcpy_s(reinterpret_cast<char*>(name->Name), 64, "D3D11CreateDevice");
    auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(image + 0x600);
    auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(image + 0x650);
    names[0].u1.AddressOfData = 0x700;
    void* original = nullptr;
    void** slot = nullptr;
    const auto patch = [&] {
        return PatchImport(reinterpret_cast<HMODULE>(image), "d3d11.dll",
            "D3D11CreateDevice", reinterpret_cast<void*>(&Replacement), &original, &slot);
    };

    // The named thunk exists, but the loader has not snapped its IAT yet.
    slots[0].u1.AddressOfData = 0x700;
    Check(patch() == Result::Faulted, "reject unresolved RVA");
    Check(!original && !slot && slots[0].u1.AddressOfData == 0x700,
        "failed attempt must not publish a predecessor or modify the slot");
    // A full pointer to readable image data is not a function either.
    slots[0].u1.Function = reinterpret_cast<ULONG_PTR>(image + 0x700);
    Check(patch() == Result::Faulted && !original, "reject data predecessor");

    // Simulate completion; retry must preserve a callable forwarding target.
    slots[0].u1.Function = reinterpret_cast<ULONG_PTR>(&Original);
    Check(patch() == Result::Patched, "retry resolved import");
    Check(original == reinterpret_cast<void*>(&Original) &&
        slot == reinterpret_cast<void**>(&slots[0].u1.Function), "save original and slot");
    Check(patch() == Result::Patched && original == reinterpret_cast<void*>(&Original),
        "idempotent retry must not capture our own hook");
    original = nullptr;
    Check(patch() == Result::Faulted, "installed hook without predecessor is not success");

    Check(PatchImport(reinterpret_cast<HMODULE>(image), "d3d11.dll", "Absent",
        reinterpret_cast<void*>(&Replacement), &original) == Result::NotFound,
        "optional missing import remains NotFound");
    VirtualFree(image, 0, MEM_RELEASE);
    TestThreadsChainOneSlot();
    TestThreadsShareOnePage();
    std::puts("IAT readiness / forwarding tests passed");
}
