// terrain_live_paint_cache.h
// BZR Open Shim - disk cache for live terrain paint (the control images
// TerrainLivePaint::Generate builds on a worker thread, ~5 s at 2048).
//
// Without the cache the HD terrain installs with the recipe's placeholder
// weights and the real paint replaces it when the worker finishes, which
// shows as the whole terrain switching a few seconds into the mission. With
// a cache hit the real images are uploaded at install time instead.
//
// The key covers everything Generate reads (recipe, input, size) plus
// kGeneratorVersion. Any change to Generate's output must bump
// kGeneratorVersion; terrain_live_paint_tests pins the output digest of its
// synthetic map so such a change fails the test until both are updated.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "terrain_live_paint.h"

namespace TerrainLivePaintCache
{
    constexpr uint32_t kGeneratorVersion = 1;
    constexpr uint32_t kFileMagic = 0x4C505443; // "CTPL"

    class Fnv64
    {
    public:
        void Bytes(const void* data, std::size_t size)
        {
            const auto* p = static_cast<const uint8_t*>(data);
            for (std::size_t i = 0; i < size; ++i) { hash_ ^= p[i]; hash_ *= 0x100000001B3ull; }
        }
        template <typename T> void Value(const T& value) { Bytes(&value, sizeof(value)); }
        uint64_t Digest() const { return hash_; }

    private:
        uint64_t hash_ = 0xCBF29CE484222325ull;
    };

    inline std::string Hex(uint64_t value)
    {
        static const char digits[] = "0123456789abcdef";
        std::string text(16, '0');
        for (int i = 15; i >= 0; --i, value >>= 4) text[std::size_t(i)] = digits[value & 15];
        return text;
    }

    // File name stem for one generation: same recipe, map and size -> same key.
    inline std::string Key(const nlohmann::json& recipe, const TerrainLivePaint::Input& input, uint32_t size)
    {
        Fnv64 hash;
        hash.Value(kGeneratorVersion);
        const std::string text = recipe.dump();
        hash.Value(uint64_t(text.size()));
        hash.Bytes(text.data(), text.size());
        hash.Value(size);
        hash.Value(input.zonesX); hash.Value(input.zonesZ);
        hash.Bytes(input.bounds.data(), sizeof(float) * input.bounds.size());
        hash.Value(input.seed);
        hash.Value(uint64_t(input.cells.size()));
        hash.Bytes(input.cells.data(), input.cells.size() * sizeof(uint16_t));
        hash.Value(uint64_t(input.plane.size()));
        hash.Bytes(input.plane.data(), input.plane.size() * sizeof(uint16_t));
        return "live_" + Hex(hash.Digest());
    }

    // Header: magic, version, size, image count, then each image (size*size*4
    // bytes), then an FNV-64 of everything before it.
    inline std::vector<uint8_t> Serialize(const std::vector<std::vector<uint8_t>>& images, uint32_t size)
    {
        std::vector<uint8_t> out(16);
        const uint32_t header[4] = {kFileMagic, kGeneratorVersion, size, uint32_t(images.size())};
        std::memcpy(out.data(), header, 16);
        for (const auto& image : images) out.insert(out.end(), image.begin(), image.end());
        Fnv64 hash;
        hash.Bytes(out.data(), out.size());
        const uint64_t digest = hash.Digest();
        const auto* d = reinterpret_cast<const uint8_t*>(&digest);
        out.insert(out.end(), d, d + 8);
        return out;
    }

    // Empty optional for anything that is not a complete, intact file for
    // this size and image count (a stale or torn file is regenerated).
    inline std::optional<std::vector<std::vector<uint8_t>>> Deserialize(const std::vector<uint8_t>& bytes,
        uint32_t size, uint32_t imageCount)
    {
        const std::size_t imageBytes = std::size_t(size) * size * 4;
        if (!size || !imageCount || bytes.size() != 16 + imageBytes * imageCount + 8) return std::nullopt;
        uint32_t header[4] = {};
        std::memcpy(header, bytes.data(), 16);
        if (header[0] != kFileMagic || header[1] != kGeneratorVersion || header[2] != size || header[3] != imageCount)
            return std::nullopt;
        Fnv64 hash;
        hash.Bytes(bytes.data(), bytes.size() - 8);
        uint64_t stored = 0;
        std::memcpy(&stored, bytes.data() + bytes.size() - 8, 8);
        if (stored != hash.Digest()) return std::nullopt;
        std::vector<std::vector<uint8_t>> images(imageCount);
        for (uint32_t i = 0; i < imageCount; ++i)
        {
            const auto* begin = bytes.data() + 16 + imageBytes * i;
            images[i].assign(begin, begin + imageBytes);
        }
        return images;
    }

    // Digest of generated images, for the pinned-output test.
    inline std::string ImagesDigest(const std::vector<std::vector<uint8_t>>& images)
    {
        Fnv64 hash;
        for (const auto& image : images) hash.Bytes(image.data(), image.size());
        return Hex(hash.Digest());
    }
}
