// bzrnet_json_utf8_fix.cpp
// BZR Open Shim - fix non-ASCII UTF-8 serialization in BZRNet JSON (#1077).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock BZRNet Authorization (FUN_006c6e60) serializes Steam's UTF-8 persona
// name (SteamFriends()->GetPersonaName()) into JSON via FUN_007d7970
// (Boost.Spirit.Karma grammar FUN_007d8c80). After checking its escape-symbol
// table (\" \\ \b \f \n \r \t), the grammar tests each byte with FUN_007d7050,
// which passes a sign-extended char to MSVCR120!isprint().
//
// Because char is signed on x86 MSVC, UTF-8 bytes >= 0x80 arrive as negative
// ints. Under non-C locales, isprint() can accept the UTF-8 lead byte raw and
// reject a continuation byte (or vice versa), emitting broken UTF-8 that
// websocketpp rejects with "Invalid UTF-8" so Authorization is never sent and
// the Multiplayer button stays stuck on "Not Ready (Yet)". Even in the C
// locale, stock byte-escapes multi-byte UTF-8 (e.g. "Ø" = C3 98 -> "\u00c3\u0098",
// mojibake containing C1 control U+0098).
//
// FUN_007d7050 has a single caller in the entire executable (FUN_007f1b50, the
// Karma string generator's print predicate). Detouring it to
// BzrNetJsonUtf8::IsJsonPassThroughByte keeps UTF-8 intact and locale-free.

#include "bzrnet_json_utf8_fix.h"

#include "bzr_hooks_internal.h"
#include "bzrnet_json_utf8_policy.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <cstdint>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "bzrnet";

        // First 5 bytes of FUN_007d7050:
        //   55       push ebp
        //   8B EC    mov ebp, esp
        //   51       push ecx
        //   8B 45 08 mov eax, [ebp+8]
        constexpr uint8_t kExpectedPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x8B };

        bool __cdecl HookedJsonIsPrint(int ch)
        {
            return BzrNetJsonUtf8::IsJsonPassThroughByte(ch);
        }
    } // namespace

    void InitializeBzrNetJsonUtf8Fix()
    {
        if (EnvFlagEnabled("OPENSHIM_DISABLE_BZRNET_JSON_UTF8_FIX"))
        {
            LogShimA(LogLevel::Info, kComponent,
                     "[BzrNetJsonUtf8] disabled by OPENSHIM_DISABLE_BZRNET_JSON_UTF8_FIX=1");
            return;
        }

        const uint32_t target = HookEngine::ResolveNamedAddress("BzrNetJson::IsPrintPredicate");
        if (target == 0)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[BzrNetJsonUtf8] stands down: BzrNetJson::IsPrintPredicate unresolved");
            return;
        }

        HookEngine::PatchDef patch;
        patch.address = target;
        patch.type = HookEngine::PatchType::JMP5;
        patch.name = "BzrNetJson::IsPrintPredicate/utf8";
        patch.verified = true;
        patch.expected_original.assign(kExpectedPrologue, kExpectedPrologue + 5);
        patch.payload = HookEngine::MakeJmp5Payload(
            target,
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookedJsonIsPrint)));

        if (!HookEngine::ApplyPatch(patch))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[BzrNetJsonUtf8] stands down: failed to patch 0x%08X", target);
            return;
        }

        LogShimA(LogLevel::Info, kComponent,
                 "[BzrNetJsonUtf8] enabled: locale-free UTF-8 JSON pass-through at 0x%08X", target);
    }
} // namespace BZROpenShim
