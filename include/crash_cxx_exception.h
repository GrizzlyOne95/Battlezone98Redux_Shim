// crash_cxx_exception.h
// BZR Open Shim - pure MSVC C++ exception RTTI name classifier (#1525).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Header-only, no Windows headers, no heap allocation: safe for both crash
// handlers and host CTest.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace BZROpenShim::CrashCxxException
{
    constexpr uint32_t kMsvcCxxExceptionCode = 0xE06D7363u;
    constexpr uint32_t kMsvcEhMagic = 0x19930520u;

    // Decodes a 32-bit MSVC RTTI TypeDescriptor::name (e.g. ".?AVbad_alloc@std@@",
    // ".?AVbad_array_new_length@std@@", ".?AVInternalErrorException@Ogre@@") into
    // a short readable type name in `out`.
    //
    // Standard allocation-failure types normalize to "bad_alloc" so crash logs
    // name them consistently (#1525). Returns false if `decorated` is empty or
    // not a recognized MSVC decorated class/struct name.
    inline bool FormatMsvcTypeName(std::string_view decorated, char* out, size_t capacity)
    {
        if (!out || capacity < 2)
            return false;
        out[0] = '\0';

        // MSVC RTTI names for classes/structs start with ".?AV" or ".?AU".
        if (decorated.size() < 6 || decorated[0] != '.' || decorated[1] != '?' ||
            decorated[2] != 'A' || (decorated[3] != 'V' && decorated[3] != 'U'))
        {
            return false;
        }

        // Strip prefix ".?AV"/".?AU" and trailing "@@" if present.
        std::string_view body = decorated.substr(4);
        if (body.size() >= 2 && body[body.size() - 2] == '@' && body[body.size() - 1] == '@')
            body.remove_suffix(2);
        if (body.empty())
            return false;

        // Components are separated by '@' in reverse scope order:
        // "bad_alloc@std" -> parts ["bad_alloc", "std"] -> "std::bad_alloc".
        constexpr size_t kMaxParts = 8;
        std::string_view parts[kMaxParts];
        size_t partCount = 0;
        size_t pos = 0;
        while (pos < body.size() && partCount < kMaxParts)
        {
            const size_t at = body.find('@', pos);
            const std::string_view part = (at == std::string_view::npos)
                ? body.substr(pos)
                : body.substr(pos, at - pos);
            if (!part.empty())
                parts[partCount++] = part;
            if (at == std::string_view::npos)
                break;
            pos = at + 1;
        }
        if (partCount == 0)
            return false;

        // Normalize std::bad_alloc and std::bad_array_new_length to "bad_alloc".
        if (parts[0] == "bad_alloc" || parts[0] == "bad_array_new_length")
        {
            static constexpr char kBadAlloc[] = "bad_alloc";
            size_t len = sizeof(kBadAlloc) - 1;
            if (len >= capacity)
                len = capacity - 1;
            std::memcpy(out, kBadAlloc, len);
            out[len] = '\0';
            return true;
        }

        size_t offset = 0;
        auto appendStr = [&](std::string_view s) {
            for (char c : s)
            {
                if (offset + 1 >= capacity)
                    return;
                out[offset++] = c;
            }
        };

        for (size_t i = partCount; i > 0; --i)
        {
            if (i < partCount)
                appendStr("::");
            appendStr(parts[i - 1]);
        }
        out[offset] = '\0';
        return offset > 0;
    }
} // namespace BZROpenShim::CrashCxxException
