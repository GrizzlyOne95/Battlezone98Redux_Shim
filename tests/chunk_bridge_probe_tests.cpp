#include "chunk_bridge_probe.h"
#include "test_check.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>

using BZROpenShim::ChunkBridgeProbe::IsCandidateSpanReadable;
using BZROpenShim::ChunkBridgeProbe::kDirectBridgeReadSpan;
using BZROpenShim::ChunkBridgeProbe::kDirectBridgeRootOffset;
using BZROpenShim::ChunkBridgeProbe::kLegacyOwnerOffset;
using BZROpenShim::ChunkBridgeProbe::kLegacyOwnerReadSpan;
using BZROpenShim::ChunkBridgeProbe::kOwnerEntityNameSpan;
using BZROpenShim::ChunkBridgeProbe::TryReadBridgeRoots;
using BZROpenShim::ChunkBridgeProbe::TryReadOgreLinks;

namespace
{
    LONG g_accessViolations = 0;

    LONG WINAPI CountAccessViolations(EXCEPTION_POINTERS* pointers)
    {
        if (pointers->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
            pointers->ExceptionRecord->ExceptionCode == EXCEPTION_GUARD_PAGE)
        {
            ++g_accessViolations;
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    void CheckRejected(const void* candidate)
    {
        void* entity = reinterpret_cast<void*>(1);
        void* light = reinterpret_cast<void*>(2);
        CHECK(!TryReadOgreLinks(candidate, entity, light));
        CHECK(entity == nullptr);
        CHECK(light == nullptr);
        CHECK(g_accessViolations == 0);
    }
}

int main()
{
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const size_t pageSize = info.dwPageSize;
    auto* pages = static_cast<uint8_t*>(VirtualAlloc(
        nullptr, pageSize * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    OpenShimTest::Require(pages != nullptr, "allocate bridge fixture");
    PVOID handler = AddVectoredExceptionHandler(1, CountAccessViolations);
    OpenShimTest::Require(handler != nullptr, "install exception observer");

    void* expectedEntity = pages + 0x100;
    void* expectedLight = pages + 0x200;
    std::memcpy(pages + 0x94, &expectedEntity, sizeof(void*));
    std::memcpy(pages + 0xA8, &expectedLight, sizeof(void*));
    void* entity = nullptr;
    void* light = nullptr;
    CHECK(TryReadOgreLinks(pages, entity, light));
    CHECK(entity == expectedEntity);
    CHECK(light == expectedLight);

    CheckRejected(nullptr);
    CheckRejected(reinterpret_cast<void*>(0x18));
    CheckRejected(pages + 1);
    // Recorded values must be declined whenever those low addresses are
    // unmapped; do not assume another process's address-space layout.
    for (uintptr_t candidate : {uintptr_t{0x00080000}, uintptr_t{0x000E0000}})
    {
        if (!BZROpenShim::MemoryAccess::IsReadable(
                reinterpret_cast<void*>(candidate), 0xA8 + sizeof(void*)))
        {
            CheckRejected(reinterpret_cast<void*>(candidate));
        }
    }

    // Owner walk: a whole page passes both spans; shape failures do not.
    CHECK(IsCandidateSpanReadable(pages, kLegacyOwnerReadSpan));
    CHECK(IsCandidateSpanReadable(pages, kOwnerEntityNameSpan));
    CHECK(!IsCandidateSpanReadable(nullptr, kLegacyOwnerReadSpan));
    CHECK(!IsCandidateSpanReadable(pages + 2, kLegacyOwnerReadSpan));
    // ASCII and 1.0f from the 1.0.0.66 log, declined whenever unmapped.
    for (uintptr_t candidate : {uintptr_t{0x61657720}, uintptr_t{0x3F800000}})
    {
        if (!BZROpenShim::MemoryAccess::IsReadable(
                reinterpret_cast<void*>(candidate), kLegacyOwnerReadSpan))
        {
            CHECK(!IsCandidateSpanReadable(
                reinterpret_cast<void*>(candidate), kLegacyOwnerReadSpan));
            CHECK(!IsCandidateSpanReadable(
                reinterpret_cast<void*>(candidate), kOwnerEntityNameSpan));
        }
    }
    CHECK(g_accessViolations == 0);

    DWORD oldProtect = 0;
    OpenShimTest::Require(VirtualProtect(pages + pageSize, pageSize, PAGE_NOACCESS,
        &oldProtect) != 0, "protect second page");
    // Entity is readable but the light crosses into the inaccessible page.
    // Neither output may escape and no first-chance exception should occur.
    CheckRejected(pages + pageSize - 0xA8);
    CheckRejected(pages + pageSize);
    // Owner spans that start readable but end in the protected page.
    CHECK(!IsCandidateSpanReadable(pages + pageSize - 0x80, kLegacyOwnerReadSpan));
    CHECK(!IsCandidateSpanReadable(pages + pageSize - 0x80, kOwnerEntityNameSpan));
    CHECK(IsCandidateSpanReadable(pages + pageSize - kLegacyOwnerReadSpan,
        kLegacyOwnerReadSpan));
    CHECK(g_accessViolations == 0);

    // Bridge-root reads (#1392):
    // 1. Normal object in readable page recovers both directRoot and ownerRoot.
    uint8_t* const normalOwner = pages + 0x200;
    void* expectedDirectRoot = pages + 0x400;
    void* expectedOwnerRoot = pages + 0x500;
    std::memcpy(pages + kDirectBridgeRootOffset, &expectedDirectRoot, sizeof(void*));
    std::memcpy(pages + kLegacyOwnerOffset, &normalOwner, sizeof(void*));
    std::memcpy(normalOwner + kDirectBridgeRootOffset, &expectedOwnerRoot, sizeof(void*));
    void* directRoot = nullptr;
    void* ownerRoot = nullptr;
    TryReadBridgeRoots(pages, directRoot, ownerRoot);
    CHECK(directRoot == expectedDirectRoot);
    CHECK(ownerRoot == expectedOwnerRoot);
    CHECK(g_accessViolations == 0);

    // 2. Short object near page end (0xE8 before unmapped page, matching
    //    base+0xF0 = unmapped+0x08 in #1392): directRoot is skipped without
    //    faulting while ownerRoot is still recovered from readable +0x8C.
    uint8_t* const shortObj = pages + pageSize - 0xE8;
    std::memcpy(shortObj + kLegacyOwnerOffset, &normalOwner, sizeof(void*));
    directRoot = reinterpret_cast<void*>(1);
    ownerRoot = reinterpret_cast<void*>(2);
    TryReadBridgeRoots(shortObj, directRoot, ownerRoot);
    CHECK(directRoot == nullptr);
    CHECK(ownerRoot == expectedOwnerRoot);
    CHECK(g_accessViolations == 0);

    // 3. Owner near page end whose +0xF0 crosses into the unmapped page:
    //    ownerRoot is skipped without faulting.
    std::memcpy(pages + kLegacyOwnerOffset, &shortObj, sizeof(void*));
    directRoot = nullptr;
    ownerRoot = reinterpret_cast<void*>(2);
    TryReadBridgeRoots(pages, directRoot, ownerRoot);
    CHECK(directRoot == expectedDirectRoot);
    CHECK(ownerRoot == nullptr);
    CHECK(g_accessViolations == 0);

    // 4. Null / misaligned / unmapped obj76 raises no AV.
    const uint8_t* const badObjects[] = {nullptr, pages + 2, pages + pageSize};
    for (const uint8_t* bad : badObjects)
    {
        directRoot = reinterpret_cast<void*>(1);
        ownerRoot = reinterpret_cast<void*>(2);
        TryReadBridgeRoots(bad, directRoot, ownerRoot);
        CHECK(directRoot == nullptr);
        CHECK(ownerRoot == nullptr);
    }
    CHECK(g_accessViolations == 0);

    OpenShimTest::Require(VirtualProtect(pages, pageSize, PAGE_READWRITE | PAGE_GUARD,
        &oldProtect) != 0, "guard first page");
    CheckRejected(pages);
    TryReadBridgeRoots(pages, directRoot, ownerRoot);
    CHECK(directRoot == nullptr);
    CHECK(ownerRoot == nullptr);
    CHECK(g_accessViolations == 0);
    MEMORY_BASIC_INFORMATION region{};
    CHECK(VirtualQuery(pages, &region, sizeof(region)) == sizeof(region));
    CHECK((region.Protect & PAGE_GUARD) != 0);

    OpenShimTest::Require(VirtualFree(pages, pageSize * 2, MEM_DECOMMIT) != 0,
        "decommit fixture");
    CheckRejected(pages);
    CHECK(RemoveVectoredExceptionHandler(handler) != 0);
    CHECK(VirtualFree(pages, 0, MEM_RELEASE) != 0);
    if (OpenShimTest::FailureCount() == 0)
        std::printf("chunk_bridge_probe_tests: all passed without first-chance exceptions\n");
    return OpenShimTest::ExitCode();
}
