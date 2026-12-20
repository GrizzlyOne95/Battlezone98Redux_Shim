#pragma once
// long_map_name_fix.h
// BZR Open Shim - widen QueuedLoadNameBuffer (16 -> 64) and MpMapCrcNameBuffer
// (20 -> 64) so multiplayer, Instant Action, and campaign maps with filenames
// longer than 15 characters load without truncation, buffer overrun, or CRC
// mismatch (#1671).
//
// Pure C++17 policy helpers live in this header so the cross-platform test
// suite can cover them directly.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace BZROpenShim
{
    namespace LongMapNameFix
    {
        inline constexpr size_t kStockQueuedLoadNameCapacity = 16;
        inline constexpr size_t kStockMpMapCrcNameCapacity = 20;
        inline constexpr size_t kWidenedBufferCapacity = 64;

        inline constexpr size_t kStockMaxNameChars = kStockQueuedLoadNameCapacity - 1;   // 15
        inline constexpr size_t kWidenedMaxNameChars = kWidenedBufferCapacity - 1;       // 63

        inline constexpr size_t kQueuedRefCount = 61;
        inline constexpr size_t kCrcRefCount = 5;
        inline constexpr size_t kBoundPatchCount = 9;

        // Maximum map filename length (including ".bzn") accepted by the engine
        // given whether the widened buffers are active.
        inline constexpr size_t EffectiveMaxMapNameChars(bool longMapNameFixActive) noexcept
        {
            return longMapNameFixActive ? kWidenedMaxNameChars : kStockMaxNameChars;
        }

        inline constexpr bool IsMapFileNameWithinLimit(std::string_view fileName,
                                                       bool longMapNameFixActive) noexcept
        {
            return fileName.size() <= EffectiveMaxMapNameChars(longMapNameFixActive);
        }

        // Bounded copy of a C-string from a fixed-capacity buffer into a 64-byte
        // destination, always null-terminated.
        inline size_t BoundedCopyString(char (&dst)[kWidenedBufferCapacity],
                                        const char* src,
                                        size_t srcCapacity) noexcept
        {
            std::memset(dst, 0, sizeof(dst));
            if (!src || srcCapacity == 0)
                return 0;
            const size_t limit = (std::min)(srcCapacity, kWidenedMaxNameChars);
            size_t len = 0;
            while (len < limit && src[len] != '\0')
            {
                dst[len] = src[len];
                ++len;
            }
            dst[len] = '\0';
            return len;
        }

        // Boot-order safety (CLI launch race): FUN_007d5120 can populate the
        // stock 16-byte QueuedLoadNameBuffer before the patcher installs. Copy
        // the stock buffer into the widened buffer; if it hit the 15-char cap
        // and QueuedLoadPathBuffer starts with those 15 chars with no path
        // separator, recover the full filename (up to 63 chars) from it.
        inline void SeedWidenedQueuedName(char (&dst)[kWidenedBufferCapacity],
                                          const char* stockQueued,
                                          size_t stockQueuedCapacity,
                                          const char* stockPath,
                                          size_t stockPathCapacity) noexcept
        {
            const size_t copied = BoundedCopyString(dst, stockQueued, stockQueuedCapacity);
            if (copied != kStockMaxNameChars || !stockPath || stockPathCapacity == 0)
                return;

            size_t pathLen = 0;
            while (pathLen < stockPathCapacity && stockPath[pathLen] != '\0')
            {
                const char c = stockPath[pathLen];
                if (c == '/' || c == '\\' || c == ':')
                    return;
                ++pathLen;
            }
            if (pathLen <= kStockMaxNameChars)
                return;
            if (std::memcmp(stockPath, dst, kStockMaxNameChars) != 0)
                return;

            const size_t fullLen = (std::min)(pathLen, kWidenedMaxNameChars);
            std::memcpy(dst, stockPath, fullLen);
            dst[fullLen] = '\0';
        }

        inline void SeedWidenedCrcName(char (&dst)[kWidenedBufferCapacity],
                                       const char* stockCrc,
                                       size_t stockCrcCapacity) noexcept
        {
            BoundedCopyString(dst, stockCrc, stockCrcCapacity);
        }

        // True when `name` is a flat filename (no path separators, drive prefix,
        // or "..") whose length exceeds stock ZIX/UseItem's 15-char name field.
        inline bool IsLongFileName(const char* name) noexcept
        {
            if (!name)
                return false;
            size_t len = 0;
            for (const char* p = name; *p != '\0'; ++p)
            {
                const char c = *p;
                if (c == '\\' || c == '/' || c == ':')
                    return false;
                if (c == '.' && p[1] == '.')
                    return false;
                ++len;
                if (len > 255)
                    return false;
            }
            return len > kStockMaxNameChars;
        }

        // Runtime installation and queries (src/patches/long_map_name_fix.cpp).
        void InstallLongMapNameFixIfPossible();
        bool IsActive() noexcept;
        uintptr_t QueuedLoadNameBufferAddr() noexcept;
        uintptr_t MpMapCrcNameBufferAddr() noexcept;
        size_t QueuedLoadNameBufferCapacity() noexcept;

        // UseItem / GetItemSize / UnlockItem detours for >=16-char loose files
        // in active ZIX directory search paths (stock UseItem truncates its
        // cache key to 15 chars via strncpy(..., 0xf)).
        bool AcquireItem(const char* name, void*& data);
        bool ItemSize(const char* name, size_t& size);
        bool ReleaseItem(const char* name);

        // Scoped thread-local alias active during LuaMission::ScriptSetup
        // (FUN_005090a0), which truncates the map stem to 8 chars before
        // appending ".lua". When the full "<stem>.lua" exists for a map with
        // stem length > 8, remaps "<stem8>.lua" -> "<stem>.lua" for ZIX and
        // UseItem lookups on this thread; falls back to stock 8-char scripts
        // when no full-stem script exists.
        class ScopedLuaScriptAlias
        {
        public:
            ScopedLuaScriptAlias() noexcept;
            ~ScopedLuaScriptAlias() noexcept;
            ScopedLuaScriptAlias(const ScopedLuaScriptAlias&) = delete;
            ScopedLuaScriptAlias& operator=(const ScopedLuaScriptAlias&) = delete;

        private:
            bool m_Active = false;
            bool m_PrevActive = false;
            char m_PrevFrom[kWidenedBufferCapacity] = {};
            char m_PrevTo[kWidenedBufferCapacity] = {};
        };

        const char* ResolveLuaScriptAlias(const char* name) noexcept;
    }
}
