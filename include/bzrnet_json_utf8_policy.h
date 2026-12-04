// bzrnet_json_utf8_policy.h
// BZR Open Shim - locale-independent UTF-8 pass-through predicate for Redux's
// Boost.Spirit.Karma JSON string serializer (#1077).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Pure logic kept free of Windows headers so CTest can exercise every byte
// value including sign-extended negative char values.

#pragma once

#include <cstdint>

namespace BZROpenShim::BzrNetJsonUtf8
{
    // Replaces stock FUN_007d7050(int ch) which passed a sign-extended char
    // directly to CRT isprint(). In non-C locales that can pass one byte of a
    // multi-byte UTF-8 sequence raw while \u00XX-escaping the next byte,
    // producing invalid UTF-8 that websocketpp rejects ("Invalid UTF-8") and
    // leaving BZRNet Authorization stuck on "Not Ready (Yet)". Even in the C
    // locale, stock byte-escapes UTF-8 characters like "Ø" (0xC3 0x98) into
    // mojibake + C1 control characters ("\u00c3\u0098").
    //
    // RFC 8259 permits all printable ASCII (except '"' and '\', already handled
    // by the serializer's preceding symbols table) and all UTF-8 multi-byte
    // bytes (0x80..0xFF) to appear unescaped inside JSON strings.
    inline bool IsJsonPassThroughByte(int ch) noexcept
    {
        const uint8_t b = static_cast<uint8_t>(ch & 0xFF);
        if (b < 0x20u || b == 0x7Fu || b == 0x22u || b == 0x5Cu)
            return false;
        return true;
    }
} // namespace BZROpenShim::BzrNetJsonUtf8
