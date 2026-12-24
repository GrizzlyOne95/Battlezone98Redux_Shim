// private_chat_bounds.cpp
// BZR Open Shim - keep a received ally or whisper chat line inside its buffer (#1835).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Net::Receive 0x00570500 builds "<From: name> text" for a private chat
// message at 0x0057119A, `call dword ptr [sprintf]`, into a 100-byte stack
// buffer. The name is limited to 32 characters and the text to the message
// length, so a long line overruns the buffer and the stack cookie check ends
// the game. Public chat uses a 300-byte buffer and a bounded call.
//
// Entry contract of the call (cdecl, caller cleans 0x18; the result in eax is
// not read): out, format, 32, name, text length, text. Only the operand of the
// call changes: it reads our pointer instead of the import slot.

#include "private_chat_bounds.h"

#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <cstdint>

namespace BZROpenShim
{
    namespace PrivateChatBounds
    {
        namespace
        {
            constexpr const char* kComponent = "CHATBOUNDS";

            using FnFormat = int(__cdecl*)(char*, const char*, int, const char*, int, const char*);

            int __cdecl FormatReceivedLine(char* out, const char* /*format*/, int nameMax, const char* name,
                                           int textLen, const char* text)
            {
                static bool logged = false;
                if (FormatLine(out, kStockLineBytes, nameMax, name, textLen, text) && !logged)
                {
                    logged = true;
                    LogShimA(LogLevel::Info, kComponent,
                             "cut a private chat line that does not fit (%d characters of text); logged once", textLen);
                }
                return 0;
            }

            // The patched call reads its target from here.
            FnFormat g_FormatSlot = &FormatReceivedLine;
        }

        void InstallPrivateChatBoundsIfPossible()
        {
            static bool attempted = false;
            if (attempted)
                return;
            attempted = true;

            uint32_t call = 0;
            const HookEngine::EngineRow rows[] = { {"Net::Receive::PrivateChatFormatCall", &call} };
            if (!HookEngine::BindEngineRows("Private chat line bounds", rows))
                return;
            // FF 15 <slot>: keep the opcode, replace the slot address.
            const uint32_t slot = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_FormatSlot));
            const bool ok = Hooks::WritePatchBytes(call + 2, reinterpret_cast<const uint8_t*>(&slot), sizeof(slot));
            LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "private chat line bounds %s",
                     ok ? "installed" : "not installed (write failed)");
        }
    }
}
