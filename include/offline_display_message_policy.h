// offline_display_message_policy.h
// BZR Open Shim - engine-independent message feed policy for offline
// DisplayMessage() HUD fallback (Issue #1112). Header-only so host unit tests
// exercise the exact queue, sanitization, color, and fade rules.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim::OfflineDisplayMessage
{
    inline constexpr size_t kMaxLines = 6;
    inline constexpr size_t kMaxLineChars = 255;
    inline constexpr uint64_t kDisplayDurationMs = 8000;
    inline constexpr uint64_t kFadeDurationMs = 1500;
    inline constexpr uint32_t kDefaultRgb = 0xFFF0C0u; // warm HUD white-gold (sender 0)
    inline constexpr uint32_t kSenderRgb = 0xA0E8FFu;  // soft sky-cyan (non-zero sender)

    struct Entry
    {
        char text[kMaxLineChars + 1] = {};
        uint32_t rgb = kDefaultRgb;
        uint64_t createdMs = 0;
    };

    inline uint32_t ColorForSender(int16_t sender) noexcept
    {
        return sender == 0 ? kDefaultRgb : kSenderRgb;
    }

    // Copies `raw` into `out`, normalizing control chars (CR/LF/TAB) to spaces,
    // trimming leading/trailing whitespace, and capping at kMaxLineChars.
    // Returns false when the resulting string is empty.
    inline bool SanitizeText(const char* raw, char (&out)[kMaxLineChars + 1]) noexcept
    {
        out[0] = '\0';
        if (!raw)
            return false;

        size_t len = 0;
        const char* p = raw;
        while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            ++p;

        while (*p && len < kMaxLineChars)
        {
            unsigned char ch = static_cast<unsigned char>(*p++);
            if (ch == '\r' || ch == '\n' || ch == '\t')
                ch = ' ';
            else if (ch < 0x20u)
                continue;
            out[len++] = static_cast<char>(ch);
        }

        while (len > 0 && out[len - 1] == ' ')
            --len;
        out[len] = '\0';
        return len > 0;
    }

    // Alpha in [0, 255] for an entry at `nowMs`. Returns 0 once expired or if
    // the clock moved backwards.
    inline uint8_t AlphaFor(uint64_t createdMs, uint64_t nowMs) noexcept
    {
        if (nowMs < createdMs)
            return 0;
        const uint64_t age = nowMs - createdMs;
        if (age >= kDisplayDurationMs)
            return 0;
        const uint64_t fadeStart = kDisplayDurationMs - kFadeDurationMs;
        if (age <= fadeStart)
            return 255;
        const uint64_t remaining = kDisplayDurationMs - age;
        return static_cast<uint8_t>((remaining * 255u) / kFadeDurationMs);
    }

    struct Feed
    {
        Entry lines[kMaxLines] = {};
        size_t count = 0;

        void Reset() noexcept
        {
            count = 0;
        }

        void Prune(uint64_t nowMs) noexcept
        {
            size_t write = 0;
            for (size_t i = 0; i < count; ++i)
            {
                if (AlphaFor(lines[i].createdMs, nowMs) > 0)
                {
                    if (write != i)
                        lines[write] = lines[i];
                    ++write;
                }
            }
            count = write;
        }

        bool Push(const char* rawText, uint32_t rgb, uint64_t nowMs) noexcept
        {
            char clean[kMaxLineChars + 1] = {};
            if (!SanitizeText(rawText, clean))
                return false;

            Prune(nowMs);
            if (count == kMaxLines)
            {
                for (size_t i = 1; i < kMaxLines; ++i)
                    lines[i - 1] = lines[i];
                count = kMaxLines - 1;
            }

            Entry& slot = lines[count++];
            std::memcpy(slot.text, clean, sizeof(slot.text));
            slot.rgb = rgb & 0xFFFFFFu;
            slot.createdMs = nowMs;
            return true;
        }
    };
}
