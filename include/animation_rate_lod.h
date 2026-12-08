#pragma once

// Distance-based skeletal animation update-rate LOD: the pure policy.
//
// Kept free of Windows and Ogre so tests/animation_rate_lod_tests.cpp can
// exercise it on the host. ogre_entity_frustum_cull.cpp queries this inside
// ProcessVisibleObjectHook for visible, non-shadow, hardware-skinned Entities
// and skips the bone pose part of Entity::updateAnimation() on throttled frames
// so the entity reuses its cached bone matrices; bone world matrices are still
// rebuilt from the current node transform every frame. CPU-skinned entities
// are never throttled (their blended temp buffers are recycled per frame).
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
            float lastDepth = 0.0f;
        };

        std::array<Slot, Capacity> m_slots{};

    public:
        void Reset()
        {
            m_slots.fill(Slot{});
        }

        // Shadow-caster passes have no meaningful camera depth and run before
        // the main pass: reuse the depth the main pass last recorded. Unknown
        // entities always update.
        bool ShouldSkipUpdateAtLastDepth(uintptr_t entityKey, uint32_t frameIndex)
        {
            if (entityKey == 0)
                return false;
            const Slot& slot = m_slots[HashEntityKey(entityKey) & (Capacity - 1)];
            if (slot.key != entityKey)
                return false;
            return ShouldSkipUpdate(entityKey, frameIndex, slot.lastDepth);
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
                slot.lastDepth = nearestDepth;
                return false;
            }
            slot.lastDepth = nearestDepth;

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

    constexpr uint32_t kCulledBoneSyncStride = 16u;
    constexpr uint32_t kVisibleGraceFrames = 1u;

    // Tracks which Ogre::SkeletonInstance* pointers were visible in a recent
    // render pass so game-side manual bone pose pushes (Obj76::SyncNode,
    // 0x00681A00) can be throttled to 1/16th rate for off-screen / past-fog
    // units without touching simulation transforms or leaving one-shot poses
    // permanently stale.
    template <size_t Capacity = 1024>
    class CulledBoneSyncTracker
    {
        static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
        static_assert((kCulledBoneSyncStride & (kCulledBoneSyncStride - 1u)) == 0u,
            "kCulledBoneSyncStride must be a power of two");

        struct Slot
        {
            uintptr_t key = 0;
            uint32_t lastVisibleFrame = 0;
            bool everVisible = false;
        };

        std::array<Slot, Capacity> m_slots{};

    public:
        void Reset()
        {
            m_slots.fill(Slot{});
        }

        void NoteEntitySkeleton(uintptr_t skeletonKey, uint32_t frameIndex, bool visible)
        {
            if (skeletonKey == 0)
                return;

            Slot& slot = m_slots[HashEntityKey(skeletonKey) & (Capacity - 1)];
            if (slot.key != skeletonKey)
            {
                slot.key = skeletonKey;
                slot.everVisible = visible;
                slot.lastVisibleFrame = visible ? frameIndex : 0u;
            }
            else if (visible)
            {
                slot.everVisible = true;
                slot.lastVisibleFrame = frameIndex;
            }
        }

        // Returns true when Obj76::SyncNode should push the bone pose to Ogre;
        // false when the call may be skipped for a culled entity.
        bool ShouldSyncBone(uintptr_t skeletonKey, uint32_t frameIndex) const
        {
            if (skeletonKey == 0)
                return true;

            const uint32_t hash = HashEntityKey(skeletonKey);
            const Slot& slot = m_slots[hash & (Capacity - 1)];
            if (slot.key != skeletonKey)
                return true;

            if (slot.everVisible && (frameIndex - slot.lastVisibleFrame) <= kVisibleGraceFrames)
                return true;

            return ((frameIndex + hash) & (kCulledBoneSyncStride - 1u)) == 0u;
        }
    };
}
