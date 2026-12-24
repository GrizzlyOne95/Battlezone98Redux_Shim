// private_chat_bounds.h
// BZR Open Shim - bounded text for a received ally or whisper chat line (#1835).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdio>

namespace BZROpenShim
{
    namespace PrivateChatBounds
    {
        // The stack buffer Net::Receive builds the line in.
        constexpr std::size_t kStockLineBytes = 100;

        // Writes "<From: name> text" into out, never past `capacity` bytes and
        // always terminated. Neither name nor text needs a terminator within
        // its given length. Returns true when the line had to be cut.
        inline bool FormatLine(char* out, std::size_t capacity, int nameMax, const char* name,
                               int textLen, const char* text) noexcept
        {
            if (!out || capacity == 0)
                return false;
            const int written = std::snprintf(out, capacity, "<From: %.*s> %.*s",
                                              (std::max)(nameMax, 0), name ? name : "",
                                              (std::max)(textLen, 0), text ? text : "");
            if (written < 0)
            {
                out[0] = '\0';
                return true;
            }
            if (static_cast<std::size_t>(written) < capacity)
                return false;

            // Do not leave half a UTF-8 character at the cut.
            std::size_t end = capacity - 1;
            std::size_t lead = end;
            while (lead > 0 && end - lead < 3 && (static_cast<unsigned char>(out[lead - 1]) & 0xC0) == 0x80)
                --lead;
            if (lead > 0)
            {
                const unsigned char c = static_cast<unsigned char>(out[lead - 1]);
                const std::size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
                if (need > 1 && end - (lead - 1) < need)
                    out[lead - 1] = '\0';
            }
            return true;
        }

        void InstallPrivateChatBoundsIfPossible();
    }
}
