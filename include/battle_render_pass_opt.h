#pragma once

// Battle render-pass CPU optimizations: pure host-testable policies.
//
// 1. HalfRateFarShadows: update PSSM cascades 1 & 2 on alternating frames
//    (cascade 0 stays full rate), skipping both getShadowCamera() and
//    RenderTarget::update() together so the cached depth texture and its
//    world-space light frustum stay paired with zero camera-turn swimming.
// 2. SkipDebrisShadows: classify transient debris/chunk/gib/casing meshes so
//    shadow-pass submissions can be skipped during heavy explosions.
// 3. SkipNonEmissiveGlow: classify BZBase glow-scheme passes that only bind
//    black.png (or all-zero RGB) and cache Material* -> hasEmissive so
//    non-glowing entities can skip the glow compositor pass.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace openshim::renderopt
{
    inline char ToLowerAscii(char c)
    {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }

    inline bool StartsWithIgnoreCase(const char* str, size_t len, const char* prefix, size_t prefixLen)
    {
        if (len < prefixLen)
            return false;
        for (size_t i = 0; i < prefixLen; ++i)
        {
            if (ToLowerAscii(str[i]) != ToLowerAscii(prefix[i]))
                return false;
        }
        return true;
    }

    inline bool EndsWithIgnoreCase(const char* str, size_t len, const char* suffix, size_t suffixLen)
    {
        if (len < suffixLen)
            return false;
        return StartsWithIgnoreCase(str + (len - suffixLen), suffixLen, suffix, suffixLen);
    }

    inline bool EqualsIgnoreCase(const char* str, size_t len, const char* target, size_t targetLen)
    {
        return len == targetLen && StartsWithIgnoreCase(str, len, target, targetLen);
    }

    inline bool ContainsIgnoreCase(const char* str, size_t len, const char* needle, size_t needleLen)
    {
        if (needleLen == 0 || len < needleLen)
            return false;
        for (size_t i = 0; i + needleLen <= len; ++i)
        {
            if (StartsWithIgnoreCase(str + i, len - i, needle, needleLen))
                return true;
        }
        return false;
    }

    inline void StripPathAndMeshExt(const char* name, size_t len, const char*& outStem, size_t& outLen)
    {
        outStem = name;
        outLen = len;
        if (!name || len == 0)
            return;
        // Strip directory prefix ('/' or '\')
        size_t start = 0;
        for (size_t i = 0; i < len; ++i)
        {
            if (name[i] == '/' || name[i] == '\\')
                start = i + 1;
        }
        outStem = name + start;
        outLen = len - start;
        // Strip trailing ".mesh"
        if (outLen >= 5 &&
            ToLowerAscii(outStem[outLen - 5]) == '.' &&
            ToLowerAscii(outStem[outLen - 4]) == 'm' &&
            ToLowerAscii(outStem[outLen - 3]) == 'e' &&
            ToLowerAscii(outStem[outLen - 2]) == 's' &&
            ToLowerAscii(outStem[outLen - 1]) == 'h')
        {
            outLen -= 5;
        }
    }

    // --------------------------------------------------------- 1. Shadows ---

    constexpr float kShadowCameraJumpMetres = 25.0f;
    constexpr float kShadowCameraJumpSq = kShadowCameraJumpMetres * kShadowCameraJumpMetres;
    constexpr uint32_t kShadowMidMaxStaleFrames = 2u;
    constexpr uint32_t kShadowFarMaxStaleFrames = 4u;

    template <size_t Capacity = 8>
    class ShadowCascadeCadence
    {
        struct Slot
        {
            bool used = false;
            uintptr_t texCamKey = 0;
            size_t iteration = 0;
            uintptr_t lastMainCam = 0;
            uintptr_t lastLight = 0;
            uint32_t lastUpdateFrame = 0;
            float lastCamPos[3] = { 0.0f, 0.0f, 0.0f };
        };

        std::array<Slot, Capacity> m_slots{};

        static bool CameraJumped(const float a[3], const float b[3])
        {
            if (!std::isfinite(b[0]) || !std::isfinite(b[1]) || !std::isfinite(b[2]))
                return true;
            const float dx = b[0] - a[0];
            const float dy = b[1] - a[1];
            const float dz = b[2] - a[2];
            return (dx * dx + dy * dy + dz * dz) > kShadowCameraJumpSq;
        }

    public:
        void Reset()
        {
            m_slots.fill(Slot{});
        }

        // Returns true when this PSSM cascade may be skipped on this frame
        // (reusing the previous frame's depth texture AND shadow camera matrix);
        // false when it must update.
        bool ShouldSkipCascade(
            uintptr_t texCamKey,
            uintptr_t mainCamKey,
            uintptr_t lightKey,
            size_t iteration,
            uint32_t frameIndex,
            const float camPos[3])
        {
            // Cascade 0 (near) always runs at full rate.
            if (iteration == 0 || texCamKey == 0 || !camPos)
                return false;

            Slot* slot = nullptr;
            for (auto& s : m_slots)
            {
                if (s.used && s.texCamKey == texCamKey && s.iteration == iteration)
                {
                    slot = &s;
                    break;
                }
            }
            if (!slot)
            {
                for (auto& s : m_slots)
                {
                    if (!s.used)
                    {
                        slot = &s;
                        break;
                    }
                }
                if (!slot)
                    slot = &m_slots[iteration % Capacity];

                slot->used = true;
                slot->texCamKey = texCamKey;
                slot->iteration = iteration;
                slot->lastMainCam = mainCamKey;
                slot->lastLight = lightKey;
                slot->lastUpdateFrame = frameIndex;
                slot->lastCamPos[0] = camPos[0];
                slot->lastCamPos[1] = camPos[1];
                slot->lastCamPos[2] = camPos[2];
                // First time seen: must update to initialize the shadow map.
                return false;
            }

            if (slot->lastMainCam != mainCamKey ||
                slot->lastLight != lightKey ||
                CameraJumped(slot->lastCamPos, camPos))
            {
                slot->lastMainCam = mainCamKey;
                slot->lastLight = lightKey;
                slot->lastUpdateFrame = frameIndex;
                slot->lastCamPos[0] = camPos[0];
                slot->lastCamPos[1] = camPos[1];
                slot->lastCamPos[2] = camPos[2];
                return false;
            }

            const uint32_t elapsed = frameIndex - slot->lastUpdateFrame;
            if (elapsed == 0u)
                return false;

            // Stagger cascade 1 at half rate on even frames (0, 2, 4, 6...)
            // and cascade 2+ at quarter rate on odd frames (1, 5, 9, 13...) so
            // no frame ever renders all 3 cascades and the average drops to
            // 1.75 cascades/frame (41.7% fewer shadow cascade renders).
            const bool isMidCascade = (iteration == 1u);
            const uint32_t maxStale = isMidCascade ? kShadowMidMaxStaleFrames : kShadowFarMaxStaleFrames;
            const bool onSchedule = isMidCascade
                ? ((frameIndex & 1u) == 0u)
                : ((frameIndex & 3u) == 1u);
            if (elapsed >= maxStale || onSchedule)
            {
                slot->lastUpdateFrame = frameIndex;
                slot->lastCamPos[0] = camPos[0];
                slot->lastCamPos[1] = camPos[1];
                slot->lastCamPos[2] = camPos[2];
                return false;
            }

            return true;
        }
    };

    // --------------------------------------------------- 2. Debris shadows --

    inline bool IsDebrisMeshName(const char* name, size_t length)
    {
        if (!name || length == 0)
            return false;
        const char* stem = nullptr;
        size_t stemLen = 0;
        StripPathAndMeshExt(name, length, stem, stemLen);
        if (stemLen == 0)
            return false;

        if (StartsWithIgnoreCase(stem, stemLen, "chunk", 5) ||
            StartsWithIgnoreCase(stem, stemLen, "debris", 6) ||
            StartsWithIgnoreCase(stem, stemLen, "stock_chunk", 11) ||
            StartsWithIgnoreCase(stem, stemLen, "openshim_chunk", 14) ||
            StartsWithIgnoreCase(stem, stemLen, "openshim_casing", 15) ||
            StartsWithIgnoreCase(stem, stemLen, "openshim_gib", 12))
        {
            return true;
        }
        if (ContainsIgnoreCase(stem, stemLen, "_chunk", 6) ||
            ContainsIgnoreCase(stem, stemLen, "_debris", 7) ||
            ContainsIgnoreCase(stem, stemLen, "_gib", 4))
        {
            return true;
        }
        return false;
    }

    // --------------------------------------------------- 3. Non-emissive ----

    inline bool IsZeroRgb(const float rgb[3])
    {
        if (!rgb)
            return false;
        constexpr float kEps = 1e-4f;
        return rgb[0] <= kEps && rgb[1] <= kEps && rgb[2] <= kEps;
    }

    inline bool IsBlackDummyTextureName(const char* name, size_t length)
    {
        if (!name || length == 0)
            return true;
        size_t start = 0;
        for (size_t i = 0; i < length; ++i)
        {
            if (name[i] == '/' || name[i] == '\\')
                start = i + 1;
        }
        const char* base = name + start;
        const size_t baseLen = length - start;
        return baseLen == 0 ||
            EqualsIgnoreCase(base, baseLen, "black.png", 9) ||
            EqualsIgnoreCase(base, baseLen, "black.dds", 9) ||
            EqualsIgnoreCase(base, baseLen, "black.tga", 9);
    }

    // True when a pass inside a "glow" scheme technique is proven to emit
    // pure black (either all-zero colour or BZBase's default black.png
    // emissive map with zero self-illumination).
    inline bool PassIsNonEmissiveInGlow(
        const float ambient[3],
        const float diffuse[3],
        const float selfIllum[3],
        uint16_t numTextureUnits,
        const char* tex0Name,
        size_t tex0Len)
    {
        if (IsZeroRgb(ambient) && IsZeroRgb(diffuse) && IsZeroRgb(selfIllum))
            return true;
        if (numTextureUnits >= 1 &&
            IsBlackDummyTextureName(tex0Name, tex0Len) &&
            IsZeroRgb(selfIllum))
        {
            return true;
        }
        return false;
    }

    // Terrain must stay in the glow pass even though it writes black there:
    // its depth is what hides glowing objects behind hills. Skipping it let
    // pylon glows show through a hillside (#1612). Redux terrain draws with
    // the per-world "<world>_DETAIL_ATLAS" materials (MN_DETAIL_ATLAS etc.),
    // and mod terrain materials commonly use "<world>_GROUND" (REND12_GROUND,
    // IWMnn_GROUND), "BZTerrainBase", or "*_terrain*" / "terrain_*" names (#1979).
    inline bool IsGlowOccluderMaterialName(const char* name, size_t length)
    {
        if (!name || length == 0)
            return false;
        static constexpr char kAtlas[] = "_detail_atlas";
        static constexpr char kGroundSuffix[] = "_ground";
        static constexpr char kTerrainSub[] = "_terrain";
        static constexpr char kTerrainPrefix[] = "terrain_";
        static constexpr char kBzTerrainSub[] = "bzterrain";
        return ContainsIgnoreCase(name, length, kAtlas, sizeof(kAtlas) - 1) ||
            EndsWithIgnoreCase(name, length, kGroundSuffix, sizeof(kGroundSuffix) - 1) ||
            ContainsIgnoreCase(name, length, kTerrainSub, sizeof(kTerrainSub) - 1) ||
            StartsWithIgnoreCase(name, length, kTerrainPrefix, sizeof(kTerrainPrefix) - 1) ||
            ContainsIgnoreCase(name, length, kBzTerrainSub, sizeof(kBzTerrainSub) - 1);
    }

    // Non-emissive entities are only skipped in the glow compositor pass when
    // their screen-space angular radius (boundingRadius / distance) is smaller
    // than this threshold (#1979). Near and large objects stay in the glow pass
    // so their depth hides lava and other glowing surfaces behind them, while
    // distant small units still save CPU/draw calls.
    // 0.025 => kept out to 40x bounding radius (~60-80 m for a crate, ~160 m
    // for a tank, ~600 m for a recycler).
    constexpr float kGlowSkipMaxRadiusOverDistance = 0.025f;

    // True when a finite world AABB (boxMin[3], boxMax[3]) is small enough on
    // screen relative to cameraEye[3] to skip writing depth in the glow pass.
    // Fails closed (returns false, keeping the entity) on null inputs,
    // non-finite values, inverted bounds, or when the camera is inside or
    // within the occluder distance of the bounding sphere.
    inline bool CanSkipNonEmissiveGlowByBounds(
        const float boxMin[3],
        const float boxMax[3],
        const float cameraEye[3],
        float maxRadiusOverDistance = kGlowSkipMaxRadiusOverDistance)
    {
        if (!boxMin || !boxMax || !cameraEye ||
            !std::isfinite(maxRadiusOverDistance) || maxRadiusOverDistance <= 0.0f)
        {
            return false;
        }
        for (int i = 0; i < 3; ++i)
        {
            if (!std::isfinite(boxMin[i]) || !std::isfinite(boxMax[i]) || !std::isfinite(cameraEye[i]))
                return false;
            if (boxMax[i] < boxMin[i])
                return false;
        }
        const float cx = 0.5f * (boxMin[0] + boxMax[0]);
        const float cy = 0.5f * (boxMin[1] + boxMax[1]);
        const float cz = 0.5f * (boxMin[2] + boxMax[2]);
        const float hx = 0.5f * (boxMax[0] - boxMin[0]);
        const float hy = 0.5f * (boxMax[1] - boxMin[1]);
        const float hz = 0.5f * (boxMax[2] - boxMin[2]);
        const float radiusSq = hx * hx + hy * hy + hz * hz;
        const float dx = cx - cameraEye[0];
        const float dy = cy - cameraEye[1];
        const float dz = cz - cameraEye[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (!std::isfinite(radiusSq) || !std::isfinite(distSq) || distSq <= radiusSq)
            return false;
        const float ratioSq = maxRadiusOverDistance * maxRadiusOverDistance;
        return radiusSq < distSq * ratioSq;
    }

    template <size_t Capacity = 2048>
    class MaterialGlowCache
    {
        static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");

        struct Slot
        {
            uintptr_t key = 0;
            bool hasEmissive = true;
        };

        std::array<Slot, Capacity> m_slots{};

        static size_t IndexFor(uintptr_t key)
        {
            uint32_t h = static_cast<uint32_t>(key >> 4) ^ static_cast<uint32_t>(key >> 13);
            h *= 2654435761u;
            return static_cast<size_t>(h) & (Capacity - 1);
        }

    public:
        void Reset()
        {
            m_slots.fill(Slot{});
        }

        bool Lookup(uintptr_t materialKey, bool& outHasEmissive) const
        {
            if (materialKey == 0)
                return false;
            const Slot& slot = m_slots[IndexFor(materialKey)];
            if (slot.key != materialKey)
                return false;
            outHasEmissive = slot.hasEmissive;
            return true;
        }

        void Store(uintptr_t materialKey, bool hasEmissive)
        {
            if (materialKey == 0)
                return;
            Slot& slot = m_slots[IndexFor(materialKey)];
            slot.key = materialKey;
            slot.hasEmissive = hasEmissive;
        }
    };
}
