#pragma once

// How a write into a CPU-mirrored D3D11 buffer reaches the GPU copy.
//
// d3d11_buffer_restore.cpp keeps a CPU copy of every vertex and index buffer
// the D3D11 renderer owns. A lock hands the caller the mirror; the unlock
// sends the written range to the GPU buffer the same way Ogre's own unlock
// would have: UpdateSubresource for a default-usage buffer, a WRITE_DISCARD or
// WRITE_NO_OVERWRITE map for a dynamic one, and a plain WRITE map for a
// staging one. Kept free of Windows headers so the tests can drive it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BZROpenShim
{
namespace D3D11BufferMirror
{
    // Ogre::HardwareBuffer::LockOptions.
    enum LockOption : uint32_t
    {
        LockNormal = 0,
        LockDiscard = 1,
        LockReadOnly = 2,
        LockNoOverwrite = 3,
        LockWriteOnly = 4,
    };

    // D3D11_USAGE.
    enum Usage : uint32_t
    {
        UsageDefault = 0,
        UsageImmutable = 1,
        UsageDynamic = 2,
        UsageStaging = 3,
    };

    enum class UploadKind
    {
        None,               // nothing to send (a read, an empty range, an immutable buffer)
        UpdateSubresource,  // default usage: copy the range with a box
        MapDiscard,         // dynamic: WRITE_DISCARD, then copy the range
        MapNoOverwrite,     // dynamic: WRITE_NO_OVERWRITE, then copy the range
        MapWrite,           // staging: WRITE, then copy the range
    };

    struct UploadPlan
    {
        UploadKind kind;
        size_t offset;  // bytes from the start of the buffer
        size_t count;   // bytes to copy from the mirror at that offset
    };

    // Whether [offset, offset + length) lies inside a mirror of `size` bytes,
    // without overflowing.
    inline bool RangeFits(size_t offset, size_t length, size_t size)
    {
        return offset <= size && length <= size - offset;
    }

    inline UploadPlan PlanUpload(uint32_t usage, uint32_t lockOption, size_t offset, size_t length, size_t size)
    {
        if (lockOption == LockReadOnly || length == 0 || !RangeFits(offset, length, size))
            return {UploadKind::None, 0, 0};
        switch (usage)
        {
        case UsageDefault:
            return {UploadKind::UpdateSubresource, offset, length};
        case UsageDynamic:
            if (lockOption == LockNoOverwrite)
                return {UploadKind::MapNoOverwrite, offset, length};
            if (lockOption == LockDiscard)
                return {UploadKind::MapDiscard, offset, length};
            // A dynamic buffer can only be mapped with DISCARD or
            // NO_OVERWRITE. A normal or write-only lock promised the rest of
            // the buffer is kept, so the discard map gets all of it back.
            return {UploadKind::MapDiscard, 0, size};
        case UsageStaging:
            return {UploadKind::MapWrite, offset, length};
        default:
            return {UploadKind::None, 0, 0};
        }
    }

    // Simple 16-byte aligned first-fit allocator with neighbor coalescing for
    // the temp-file-backed mirror store, so multi-mission sessions reuse file
    // ranges without growing unboundedly.
    class SlotAllocator
    {
    public:
        static constexpr uint64_t kAlign = 16;
        static constexpr uint64_t kInvalidOffset = ~0ull;

        struct FreeRange
        {
            uint64_t offset;
            uint64_t size;
        };

        static uint64_t AlignUp(uint64_t size) noexcept
        {
            if (size == 0) return kAlign;
            const uint64_t rem = size % kAlign;
            return rem == 0 ? size : size + (kAlign - rem);
        }

        uint64_t Alloc(uint64_t rawSize)
        {
            const uint64_t size = AlignUp(rawSize);
            for (size_t i = 0; i < free_.size(); ++i)
            {
                if (free_[i].size >= size)
                {
                    const uint64_t offset = free_[i].offset;
                    if (free_[i].size == size)
                        free_.erase(free_.begin() + static_cast<ptrdiff_t>(i));
                    else
                    {
                        free_[i].offset += size;
                        free_[i].size -= size;
                    }
                    liveBytes_ += size;
                    return offset;
                }
            }
            const uint64_t offset = highWater_;
            highWater_ += size;
            liveBytes_ += size;
            return offset;
        }

        void Free(uint64_t offset, uint64_t rawSize)
        {
            if (offset == kInvalidOffset) return;
            const uint64_t size = AlignUp(rawSize);
            if (liveBytes_ >= size) liveBytes_ -= size;
            auto it = std::lower_bound(free_.begin(), free_.end(), offset,
                [](const FreeRange& r, uint64_t off) { return r.offset < off; });
            it = free_.insert(it, FreeRange{offset, size});
            // Coalesce with next range.
            if (it + 1 != free_.end() && it->offset + it->size == (it + 1)->offset)
            {
                it->size += (it + 1)->size;
                free_.erase(it + 1);
            }
            // Coalesce with previous range.
            if (it != free_.begin())
            {
                auto prev = it - 1;
                if (prev->offset + prev->size == it->offset)
                {
                    prev->size += it->size;
                    free_.erase(it);
                    it = prev;
                }
            }
            // Trim trailing free space back from the high-water mark.
            if (!free_.empty() && free_.back().offset + free_.back().size == highWater_)
            {
                highWater_ = free_.back().offset;
                free_.pop_back();
            }
        }

        uint64_t LiveBytes() const noexcept { return liveBytes_; }
        uint64_t HighWater() const noexcept { return highWater_; }
        size_t FreeRangeCount() const noexcept { return free_.size(); }

    private:
        std::vector<FreeRange> free_;
        uint64_t highWater_ = 0;
        uint64_t liveBytes_ = 0;
    };
}
}
