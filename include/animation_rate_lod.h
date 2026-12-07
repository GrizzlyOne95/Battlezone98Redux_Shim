#pragma once

// Distance-based skeletal animation update-rate LOD: the pure policy.
//
// Kept free of Windows and Ogre so tests/animation_rate_lod_tests.cpp can
// exercise it on the host. ogre_entity_frustum_cull.cpp queries this inside
// ProcessVisibleObjectHook for visible, non-shadow Entities and skips
// Entity::_updateAnimation() on throttled frames so the entity reuses its
// cached bone matrices (both GPU-skinned and CPU-skinned).
//
// Safety invariant: the FIRST frame an entity is seen (or after a slot
// eviction / mission reset) ALWAYS updates so bone matrices and temp blended
// buffers are guaranteed initialized before any skip can occur.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace openshim::animlod
{
    constexpr float kMidDistanceMetres = 80.0f;
    constexpr float kFarDistanceMetres = 150.0f;

    inline uint32_t UpdateStrideForDepth(float nearestDepth)
    {
        if (!std::isfinite(nearestDepth) || nearestDepth < kMidDistanceMetres)
            return 1u;
        if (nearestDepth < kFarDistanceMetres)
            return 2u;
        return 4u;
    }

    inline uint32_t HashEntityKey(uintptr_t key)
    {
        uint32_t h = static_cast<uint32_t>(key >> 4) ^ static_cast<uint32_t>(key >> 13);
        h *= 2654435761u;
        return h;
    }

    template <size_t Capacity = 1024>
    class Tracker
    {
        static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");

        struct Slot
        {
            uintptr_t key = 0;
            uint32_t lastUpdateFrame = 0;
        };

        std::array<Slot, Capacity> m_slots{};

    public:
        void Reset()
        {
            m_slots.fill(Slot{});
        }

        // Returns true when Entity::_updateAnimation() may be safely skipped
        // on this frame; false when it must run.
        bool ShouldSkipUpdate(uintptr_t entityKey, uint32_t frameIndex, float nearestDepth)
        {
            if (entityKey == 0)
                return false;

            const uint32_t stride = UpdateStrideForDepth(nearestDepth);
            const uint32_t hash = HashEntityKey(entityKey);
            Slot& slot = m_slots[hash & (Capacity - 1)];

            // First time seen (or hash collision evicted the old entry):
            // always run animation so bone matrices are initialized.
            if (slot.key != entityKey)
            {
                slot.key = entityKey;
                slot.lastUpdateFrame = frameIndex;
                return false;
            }

            if (stride <= 1u)
            {
                slot.lastUpdateFrame = frameIndex;
                return false;
            }

            const uint32_t elapsed = frameIndex - slot.lastUpdateFrame;
            if (elapsed == 0u)
            {
                // Already updated on this frame (e.g. glow/secondary pass):
                // Ogre's own mFrameBonesLastUpdated handles same-frame dedupe,
                // so no need to override.
                return false;
            }

            const uint32_t phase = hash & (stride - 1u);
            if (elapsed >= stride || ((frameIndex + phase) & (stride - 1u)) == 0u)
            {
                slot.lastUpdateFrame = frameIndex;
                return false;
            }

            return true;
        }
    };
}
