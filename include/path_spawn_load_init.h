#pragma once
// Pure reset of a PathSpawn the save loader has just constructed (#1738).
// Used by src/patches/path_spawn_load_init.cpp; no game or Windows dependency.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace PathSpawnLoad
    {
        // GOG Redux 2.2.301 layout. Below kStateOffset are the vtable and the
        // AiProcess base fields, which the constructor and Load own.
        constexpr size_t kStateOffset = 0x18;
        constexpr size_t kItemsOffset = 0x1C;
        constexpr size_t kItemsSize = 100 * 0x2C;
        constexpr size_t kCountOffset = 0x114C;
        constexpr size_t kObjectSize = 0x1150;
        static_assert(kItemsOffset + kItemsSize == kCountOffset, "the items end at the count");
        static_assert(kCountOffset + sizeof(int32_t) == kObjectSize, "the count is the last field");

        // What the reset fields held before.
        struct Leftover
        {
            uint32_t state;
            int32_t count;
            uint32_t itemBytes; // non-zero bytes in the item array

            // The engine only uses states 0 and 1.
            bool IsJunk() const { return state > 1 || count != 0 || itemBytes != 0; }
        };

        inline Leftover ResetDerivedState(void* pathSpawn)
        {
            uint8_t* bytes = static_cast<uint8_t*>(pathSpawn);
            Leftover old = {};
            std::memcpy(&old.state, bytes + kStateOffset, sizeof(old.state));
            std::memcpy(&old.count, bytes + kCountOffset, sizeof(old.count));
            for (size_t i = 0; i < kItemsSize; ++i)
                old.itemBytes += bytes[kItemsOffset + i] != 0 ? 1u : 0u;
            std::memset(bytes + kStateOffset, 0, kObjectSize - kStateOffset);
            return old;
        }
    }
}
