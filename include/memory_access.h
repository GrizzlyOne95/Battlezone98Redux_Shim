#pragma once

// Page-protection checks made before OpenShim reads, writes or calls through
// a pointer it got from the engine.
//
// Seven files used to carry their own copy (audit P2-3), and the copies had
// drifted: one accepted guard pages as executable, one treated an execute-only
// page as readable, one refused a range that crossed two readable regions.
// The rules below are the strictest of those copies, and the one exception
// (ranges may span regions, as long as every region passes) is documented at
// RangeAllows.
//
// The predicates and the region walk are free of Windows calls: the region
// query is a parameter, so the tests can drive it with a fake address space.
// The VirtualQuery wrappers at the bottom are Windows-only.

#include <cstddef>
#include <cstdint>

#ifdef _WIN32
#include <windows.h>
#endif

namespace BZROpenShim
{
namespace MemoryAccess
{
    // The winnt.h values, spelled out so the pure part builds without
    // windows.h. The static_asserts below pin them to the SDK on Windows.
    namespace Protect
    {
        constexpr uint32_t NoAccess = 0x01;
        constexpr uint32_t ReadOnly = 0x02;
        constexpr uint32_t ReadWrite = 0x04;
        constexpr uint32_t WriteCopy = 0x08;
        constexpr uint32_t Execute = 0x10;
        constexpr uint32_t ExecuteRead = 0x20;
        constexpr uint32_t ExecuteReadWrite = 0x40;
        constexpr uint32_t ExecuteWriteCopy = 0x80;
        constexpr uint32_t Guard = 0x100;
    }

    constexpr uint32_t kMemCommit = 0x1000;

    enum class Access
    {
        Read,
        Write,   // implies Read: every writable protection is also readable
        Execute,
    };

    // Whether a page with this protection allows the access. A guard page or a
    // no-access page allows nothing; the other modifier bits (no-cache,
    // write-combine) are ignored.
    constexpr bool ProtectionAllows(uint32_t protect, Access access)
    {
        if ((protect & (Protect::Guard | Protect::NoAccess)) != 0)
            return false;

        const uint32_t base = protect & 0xFFu;
        switch (access)
        {
        case Access::Read:
            return base == Protect::ReadOnly || base == Protect::ReadWrite ||
                base == Protect::WriteCopy || base == Protect::ExecuteRead ||
                base == Protect::ExecuteReadWrite || base == Protect::ExecuteWriteCopy;
        case Access::Write:
            return base == Protect::ReadWrite || base == Protect::WriteCopy ||
                base == Protect::ExecuteReadWrite || base == Protect::ExecuteWriteCopy;
        case Access::Execute:
            return base == Protect::Execute || base == Protect::ExecuteRead ||
                base == Protect::ExecuteReadWrite || base == Protect::ExecuteWriteCopy;
        }
        return false;
    }

    // One VirtualQuery answer, reduced to the fields the checks use.
    struct Region
    {
        uintptr_t base = 0;
        size_t size = 0;
        uint32_t state = 0;
        uint32_t protect = 0;
        uintptr_t allocationBase = 0; // 0 when unknown (cached image regions)
    };

    // True when every byte of [start, start + length) sits in committed memory
    // that allows the access. The range may cross region boundaries; each
    // region it touches is checked. A null start, an empty range, a range that
    // wraps the address space, or a failed query is refused.
    //
    // `query(address, region)` fills the region containing `address` and
    // returns false when there is none.
    template <typename Query>
    bool RangeAllows(uintptr_t start, size_t length, Access access, Query&& query)
    {
        if (start == 0 || length == 0)
            return false;

        const uintptr_t end = start + length;
        if (end < start)
            return false;

        uintptr_t cursor = start;
        while (cursor < end)
        {
            Region region{};
            if (!query(cursor, region))
                return false;
            if (region.state != kMemCommit || !ProtectionAllows(region.protect, access))
                return false;

            const uintptr_t regionEnd = region.base + region.size;
            if (regionEnd <= cursor)
                return false;
            cursor = regionEnd;
        }
        return true;
    }

    // How many leading bytes of [start, start + length) sit in committed
    // memory that allows the access: `length` when RangeAllows would accept
    // the range, fewer when it runs into memory that does not. A null start,
    // an empty range or a range that wraps the address space gives 0.
    //
    // For a caller about to read a length someone else reported (the game's
    // size for an item, a string with no known end): it can stop at the last
    // readable byte instead of faulting past it (#1603).
    template <typename Query>
    size_t AllowedPrefix(uintptr_t start, size_t length, Access access, Query&& query)
    {
        if (start == 0 || length == 0)
            return 0;

        const uintptr_t end = start + length;
        if (end < start)
            return 0;

        uintptr_t cursor = start;
        while (cursor < end)
        {
            Region region{};
            if (!query(cursor, region))
                break;
            if (region.state != kMemCommit || !ProtectionAllows(region.protect, access))
                break;

            const uintptr_t regionEnd = region.base + region.size;
            if (regionEnd <= cursor)
                break;
            cursor = regionEnd;
        }
        return cursor >= end ? length : static_cast<size_t>(cursor - start);
    }

    // True when [start, start + length) lies inside `region`.
    constexpr bool RegionContains(const Region& region, uintptr_t start, size_t length)
    {
        return start >= region.base && start - region.base <= region.size &&
               length <= region.size - (start - region.base);
    }

    // A few regions a query just found committed and readable, each trusted
    // only for the epoch it was seen in (the caller's clock tick). Hot
    // liveness probes on heap objects use it so repeated probes in one frame
    // skip the kernel query; a region seen in an earlier epoch is queried
    // again, so a later decommit is noticed by the next epoch.
    template <size_t Slots>
    struct RecentReadableRegions
    {
        struct Entry
        {
            Region region;
            uint64_t epoch;
        };
        Entry entries[Slots];
        size_t next;

        bool Covers(uintptr_t start, size_t length, uint64_t epoch) const
        {
            if (start == 0 || length == 0 || start + length < start)
                return false;
            for (const Entry& entry : entries)
            {
                if (entry.region.size != 0 && entry.epoch == epoch &&
                    RegionContains(entry.region, start, length))
                    return true;
            }
            return false;
        }

        void Remember(const Region& region, uint64_t epoch)
        {
            if (region.size == 0 || region.state != kMemCommit ||
                !ProtectionAllows(region.protect, Access::Read))
                return;
            entries[next++ % Slots] = { region, epoch };
        }
    };

#ifdef _WIN32
    static_assert(Protect::NoAccess == PAGE_NOACCESS, "winnt.h value");
    static_assert(Protect::ReadOnly == PAGE_READONLY, "winnt.h value");
    static_assert(Protect::ReadWrite == PAGE_READWRITE, "winnt.h value");
    static_assert(Protect::WriteCopy == PAGE_WRITECOPY, "winnt.h value");
    static_assert(Protect::Execute == PAGE_EXECUTE, "winnt.h value");
    static_assert(Protect::ExecuteRead == PAGE_EXECUTE_READ, "winnt.h value");
    static_assert(Protect::ExecuteReadWrite == PAGE_EXECUTE_READWRITE, "winnt.h value");
    static_assert(Protect::ExecuteWriteCopy == PAGE_EXECUTE_WRITECOPY, "winnt.h value");
    static_assert(Protect::Guard == PAGE_GUARD, "winnt.h value");
    static_assert(kMemCommit == MEM_COMMIT, "winnt.h value");

    // These hold no objects with destructors, so they may be called from a
    // function that uses __try.
    inline bool QueryRegion(uintptr_t address, Region& out) noexcept
    {
        // Cache immutable MEM_IMAGE read-only / execute-read regions (e.g.
        // OgreMain.dll / game .text and .rdata for vtables & RTTI) per thread
        // to avoid repeated VirtualQuery kernel syscalls on hot liveness paths.
        struct CachedImageRegion
        {
            uintptr_t base;
            size_t size;
            uint32_t protect;
        };
        constexpr size_t kImageCacheSlots = 8;
        static thread_local CachedImageRegion t_imageCache[kImageCacheSlots] = {};
        static thread_local size_t t_imageCacheNext = 0;

        for (size_t i = 0; i < kImageCacheSlots; ++i)
        {
            const CachedImageRegion& c = t_imageCache[i];
            if (c.size != 0 && address >= c.base && (address - c.base) < c.size)
            {
                out.base = c.base;
                out.size = c.size;
                out.state = kMemCommit;
                out.protect = c.protect;
                return true;
            }
        }

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        out.base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        out.size = mbi.RegionSize;
        out.state = mbi.State;
        out.protect = mbi.Protect;
        out.allocationBase = reinterpret_cast<uintptr_t>(mbi.AllocationBase);

        if (mbi.State == MEM_COMMIT &&
            mbi.Type == MEM_IMAGE &&
            (mbi.Protect & PAGE_GUARD) == 0 &&
            (mbi.Protect == PAGE_READONLY || mbi.Protect == PAGE_EXECUTE_READ))
        {
            CachedImageRegion& slot = t_imageCache[t_imageCacheNext & (kImageCacheSlots - 1)];
            slot.base = out.base;
            slot.size = out.size;
            slot.protect = out.protect;
            ++t_imageCacheNext;
        }
        return true;
    }

    inline bool RangeAllows(const void* address, size_t length, Access access) noexcept
    {
        return RangeAllows(reinterpret_cast<uintptr_t>(address), length, access,
                           [](uintptr_t a, Region& r) { return QueryRegion(a, r); });
    }

    inline bool IsReadable(const void* address, size_t length) noexcept
    {
        return RangeAllows(address, length, Access::Read);
    }

    // Leading bytes of [address, address + length) that can be read now.
    inline size_t ReadableBytes(const void* address, size_t length) noexcept
    {
        return AllowedPrefix(reinterpret_cast<uintptr_t>(address), length, Access::Read,
                             [](uintptr_t a, Region& r) { return QueryRegion(a, r); });
    }

    // IsReadable for hot probes of heap objects that are then read under SEH:
    // a region found readable stays trusted for the rest of `epoch`. A page
    // decommitted within that epoch makes the caller's read fault (caught)
    // instead of being refused here, so never use this before a write.
    inline bool IsReadableWithinEpoch(const void* address, size_t length,
                                      uint64_t epoch) noexcept
    {
        static thread_local RecentReadableRegions<16> t_recent = {};
        const uintptr_t start = reinterpret_cast<uintptr_t>(address);
        if (t_recent.Covers(start, length, epoch))
            return true;
        Region region{};
        if (start != 0 && length != 0 && QueryRegion(start, region) &&
            region.state == kMemCommit && ProtectionAllows(region.protect, Access::Read) &&
            RegionContains(region, start, length))
        {
            // VirtualQuery reports from the queried page onward, so objects
            // lower in the same heap segment would miss. Remember the run
            // from the allocation base instead when it covers this range.
            Region wide{};
            if (region.allocationBase != 0 && region.allocationBase < region.base &&
                QueryRegion(region.allocationBase, wide) && wide.state == kMemCommit &&
                ProtectionAllows(wide.protect, Access::Read) && RegionContains(wide, start, length))
                t_recent.Remember(wide, epoch);
            else
                t_recent.Remember(region, epoch);
            return true;
        }
        return RangeAllows(address, length, Access::Read);
    }

    inline bool IsWritable(const void* address, size_t length) noexcept
    {
        return RangeAllows(address, length, Access::Write);
    }

    // Whether a call to `address` would land in executable, committed memory.
    inline bool IsExecutable(const void* address) noexcept
    {
        return RangeAllows(address, 1, Access::Execute);
    }
#endif
}
}
