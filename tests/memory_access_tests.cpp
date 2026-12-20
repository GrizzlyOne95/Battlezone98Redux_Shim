#include "memory_access.h"

#include <cstdio>
#include <vector>
#include "test_check.h"

namespace
{
    using BZROpenShim::MemoryAccess::Access;
    using BZROpenShim::MemoryAccess::AllowedPrefix;
    using BZROpenShim::MemoryAccess::kMemCommit;
    using BZROpenShim::MemoryAccess::ProtectionAllows;
    using BZROpenShim::MemoryAccess::RangeAllows;
    using BZROpenShim::MemoryAccess::Region;
    namespace Protect = BZROpenShim::MemoryAccess::Protect;

    constexpr uint32_t kMemReserve = 0x2000;

    // A fake address space: a sorted list of regions with no gaps.
    struct FakeSpace
    {
        std::vector<Region> regions;
        int queries = 0;

        bool operator()(uintptr_t address, Region& out)
        {
            ++queries;
            for (const Region& r : regions)
            {
                if (address >= r.base && address < r.base + r.size)
                {
                    out = r;
                    return true;
                }
            }
            return false;
        }
    };

    void TestProtectionTable()
    {
        struct Row
        {
            uint32_t protect;
            bool read;
            bool write;
            bool execute;
        };
        const Row rows[] = {
            {Protect::NoAccess, false, false, false},
            {Protect::ReadOnly, true, false, false},
            {Protect::ReadWrite, true, true, false},
            {Protect::WriteCopy, true, true, false},
            {Protect::Execute, false, false, true},
            {Protect::ExecuteRead, true, false, true},
            {Protect::ExecuteReadWrite, true, true, true},
            {Protect::ExecuteWriteCopy, true, true, true},
        };
        for (const Row& row : rows)
        {
            CHECK(ProtectionAllows(row.protect, Access::Read) == row.read);
            CHECK(ProtectionAllows(row.protect, Access::Write) == row.write);
            CHECK(ProtectionAllows(row.protect, Access::Execute) == row.execute);
        }
    }

    void TestGuardPagesAllowNothing()
    {
        const uint32_t guarded = Protect::ExecuteReadWrite | Protect::Guard;
        CHECK(!ProtectionAllows(guarded, Access::Read));
        CHECK(!ProtectionAllows(guarded, Access::Write));
        CHECK(!ProtectionAllows(guarded, Access::Execute));
    }

    void TestOtherModifiersAreIgnored()
    {
        const uint32_t noCache = 0x200;
        const uint32_t writeCombine = 0x400;
        CHECK(ProtectionAllows(Protect::ReadWrite | noCache, Access::Write));
        CHECK(ProtectionAllows(Protect::ExecuteRead | writeCombine, Access::Execute));
    }

    void TestRejectsNullEmptyAndWrappingRanges()
    {
        FakeSpace space;
        space.regions = {{0x1000, 0x1000, kMemCommit, Protect::ReadWrite}};
        CHECK(!RangeAllows(0, 4, Access::Read, space));
        CHECK(!RangeAllows(0x1000, 0, Access::Read, space));
        CHECK(!RangeAllows(UINTPTR_MAX - 1, 4, Access::Read, space));
        CHECK(space.queries == 0);
    }

    void TestRangeInsideOneRegion()
    {
        FakeSpace space;
        space.regions = {{0x1000, 0x1000, kMemCommit, Protect::ReadOnly}};
        CHECK(RangeAllows(0x1010, 0x20, Access::Read, space));
        CHECK(!RangeAllows(0x1010, 0x20, Access::Write, space));
        CHECK(!RangeAllows(0x1010, 0x20, Access::Execute, space));
    }

    void TestRangeRunningPastTheLastRegion()
    {
        FakeSpace space;
        space.regions = {{0x1000, 0x1000, kMemCommit, Protect::ReadWrite}};
        CHECK(RangeAllows(0x1FF0, 0x10, Access::Read, space));
        CHECK(!RangeAllows(0x1FF0, 0x11, Access::Read, space));
    }

    void TestRangeAcrossRegionsChecksEach()
    {
        FakeSpace space;
        space.regions = {
            {0x1000, 0x1000, kMemCommit, Protect::ReadWrite},
            {0x2000, 0x1000, kMemCommit, Protect::ReadOnly},
            {0x3000, 0x1000, kMemReserve, Protect::ReadWrite},
        };
        CHECK(RangeAllows(0x1FF0, 0x20, Access::Read, space));
        CHECK(!RangeAllows(0x1FF0, 0x20, Access::Write, space));
        CHECK(!RangeAllows(0x2FF0, 0x20, Access::Read, space));
    }

    void TestUncommittedAndGuardedRegionsAreRefused()
    {
        FakeSpace space;
        space.regions = {
            {0x1000, 0x1000, kMemReserve, Protect::ReadWrite},
            {0x2000, 0x1000, kMemCommit, Protect::ReadWrite | Protect::Guard},
        };
        CHECK(!RangeAllows(0x1000, 4, Access::Read, space));
        CHECK(!RangeAllows(0x2000, 4, Access::Read, space));
    }

    // #1603: a copy of a length the game reported ran off the end of the
    // readable bytes. The prefix is where such a read has to stop.
    void TestAllowedPrefixStopsAtTheFirstRefusedByte()
    {
        FakeSpace space;
        space.regions = {
            {0x1000, 0x1000, kMemCommit, Protect::ReadWrite},
            {0x2000, 0x1000, kMemCommit, Protect::ReadOnly},
            {0x3000, 0x1000, kMemReserve, Protect::ReadWrite},
            {0x4000, 0x1000, kMemCommit, Protect::ReadWrite | Protect::Guard},
        };
        CHECK(AllowedPrefix(0x1010, 0x20, Access::Read, space) == 0x20);
        CHECK(AllowedPrefix(0x1FF0, 0x20, Access::Read, space) == 0x20);  // spans two readable regions
        CHECK(AllowedPrefix(0x1FF0, 0x20, Access::Write, space) == 0x10); // second region is read-only
        CHECK(AllowedPrefix(0x2FF0, 0x10, Access::Read, space) == 0x10);  // ends exactly at the boundary
        CHECK(AllowedPrefix(0x2FF0, 0x80, Access::Read, space) == 0x10);  // runs into reserved memory
        CHECK(AllowedPrefix(0x2F80, 0x2000, Access::Read, space) == 0x80);
        CHECK(AllowedPrefix(0x3000, 4, Access::Read, space) == 0);        // starts in reserved memory
        CHECK(AllowedPrefix(0x4000, 4, Access::Read, space) == 0);        // starts on a guard page
        CHECK(AllowedPrefix(0x9000, 4, Access::Read, space) == 0);        // no region at all

        // Agrees with RangeAllows on what a whole range is.
        CHECK(RangeAllows(0x1FF0, 0x20, Access::Read, space));
        CHECK(!RangeAllows(0x2FF0, 0x80, Access::Read, space));
    }

    void TestAllowedPrefixRejectsNullEmptyAndWrappingRanges()
    {
        FakeSpace space;
        space.regions = {{0x1000, 0x1000, kMemCommit, Protect::ReadWrite}};
        CHECK(AllowedPrefix(0, 4, Access::Read, space) == 0);
        CHECK(AllowedPrefix(0x1000, 0, Access::Read, space) == 0);
        CHECK(AllowedPrefix(UINTPTR_MAX - 1, 4, Access::Read, space) == 0);
        CHECK(space.queries == 0);
    }

    void TestZeroSizedRegionDoesNotLoop()
    {
        struct Stuck
        {
            bool operator()(uintptr_t address, Region& out) const
            {
                out = {address, 0, kMemCommit, Protect::ReadWrite};
                return true;
            }
        };
        CHECK(!RangeAllows(0x1000, 4, Access::Read, Stuck{}));
    }
    void TestRecentRegionsTrustOnlyTheirEpoch()
    {
        BZROpenShim::MemoryAccess::RecentReadableRegions<2> recent = {};
        const Region heap{ 0x10000, 0x1000, kMemCommit, Protect::ReadWrite };
        CHECK(!recent.Covers(0x10010, 8, 5));
        recent.Remember(heap, 5);
        CHECK(recent.Covers(0x10010, 8, 5));
        CHECK(recent.Covers(0x10FF8, 8, 5));
        CHECK(!recent.Covers(0x10FFC, 8, 5)); // runs past the region
        CHECK(!recent.Covers(0x10010, 8, 6)); // a later epoch queries again
        CHECK(!recent.Covers(0, 8, 5));
        CHECK(!recent.Covers(0x10010, 0, 5));
    }

    void TestRecentRegionsSkipUnreadableAndEvictOldest()
    {
        BZROpenShim::MemoryAccess::RecentReadableRegions<2> recent = {};
        recent.Remember(Region{ 0x20000, 0x1000, kMemReserve, Protect::ReadWrite }, 1);
        recent.Remember(Region{ 0x30000, 0x1000, kMemCommit, Protect::ReadWrite | Protect::Guard }, 1);
        recent.Remember(Region{ 0x40000, 0x1000, kMemCommit, Protect::NoAccess }, 1);
        CHECK(!recent.Covers(0x20000, 4, 1));
        CHECK(!recent.Covers(0x30000, 4, 1));
        CHECK(!recent.Covers(0x40000, 4, 1));
        recent.Remember(Region{ 0x50000, 0x1000, kMemCommit, Protect::ReadOnly }, 1);
        recent.Remember(Region{ 0x60000, 0x1000, kMemCommit, Protect::ReadOnly }, 1);
        recent.Remember(Region{ 0x70000, 0x1000, kMemCommit, Protect::ReadOnly }, 1);
        CHECK(!recent.Covers(0x50000, 4, 1));
        CHECK(recent.Covers(0x60000, 4, 1));
        CHECK(recent.Covers(0x70000, 4, 1));
    }

#ifdef _WIN32
    // A hit high in a committed block also covers objects lower in it (the
    // region is widened to the allocation base), and a decommit is seen in
    // the next epoch.
    void TestEpochReadabilityCoversWholeCommittedBlock()
    {
        const size_t page = 4096;
        auto* block = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4 * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        CHECK(block != nullptr);
        if (!block)
            return;
        using BZROpenShim::MemoryAccess::IsReadableWithinEpoch;
        CHECK(IsReadableWithinEpoch(block + 3 * page + 16, 8, 900001));
        CHECK(IsReadableWithinEpoch(block + 16, 8, 900001));
        CHECK(IsReadableWithinEpoch(block + 2 * page, 8, 900001));
        CHECK(VirtualFree(block, 4 * page, MEM_DECOMMIT) != 0);
        CHECK(!IsReadableWithinEpoch(block + 16, 8, 900002));
        VirtualFree(block, 0, MEM_RELEASE);
    }
#endif
}

int main()
{
    TestProtectionTable();
    TestGuardPagesAllowNothing();
    TestOtherModifiersAreIgnored();
    TestRejectsNullEmptyAndWrappingRanges();
    TestRangeInsideOneRegion();
    TestRangeRunningPastTheLastRegion();
    TestRangeAcrossRegionsChecksEach();
    TestUncommittedAndGuardedRegionsAreRefused();
    TestZeroSizedRegionDoesNotLoop();
    TestAllowedPrefixStopsAtTheFirstRefusedByte();
    TestAllowedPrefixRejectsNullEmptyAndWrappingRanges();
    TestRecentRegionsTrustOnlyTheirEpoch();
    TestRecentRegionsSkipUnreadableAndEvictOldest();
#ifdef _WIN32
    TestEpochReadabilityCoversWholeCommittedBlock();
#endif
    if (OpenShimTest::FailureCount() == 0)
        std::printf("memory_access_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
