// bzrnet_json_utf8_fix.h
// BZR Open Shim - fix non-ASCII UTF-8 serialization in BZRNet JSON (#1077).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // Replaces the signed-char CRT isprint() predicate (0x007D7050) used by
    // Redux's Boost.Spirit.Karma JSON string serializer so UTF-8 profile names
    // (e.g. "DFØ:") serialize as valid UTF-8 JSON regardless of CRT locale.
    // Default ON; OPENSHIM_DISABLE_BZRNET_JSON_UTF8_FIX=1 leaves stock intact.
    void InitializeBzrNetJsonUtf8Fix();
} // namespace BZROpenShim
