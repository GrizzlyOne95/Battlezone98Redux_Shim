// galaxy_resend_guard.cpp -- Galaxy.dll: keep a queued message whose send failed.
//
// Defect in GOG's Galaxy.dll: once its connection to the local Galaxy helper
// (127.0.0.1:9977) is up, it sends every message queued while there was no
// connection, in three loops (ad-hoc, requests, responses). When the helper
// goes away right after accepting, a send fails synchronously and the failure
// path clears the connection pointer (this+7Ch). The loop does not notice:
//   - with another message queued, the next pass reads through null and the
//     game dies at startup (Galaxy.dll+0xBB891);
//   - the message whose send failed is removed from its queue, but was only
//     registered with the dead connection, so no error or timeout ever comes
//     back for it. If it was the only one, nothing makes Galaxy connect again
//     and the game waits at startup forever.
// The helper exits by itself within a fraction of a second when no Galaxy
// client is running, so this is a race any start without the client can lose.
//
// Mechanism (rows GalaxyResend* in scripts/patches.json, module_addresses):
// right after each loop's send, the first instruction of the removal, a 6-byte
// `mov eax,[edi+list]`, becomes a jmp to a thunk plus a NOP. If the connection
// is still there the thunk repeats the instruction and resumes. If it is gone,
// the message stays queued, Galaxy's own delayed reconnect is started (the one
// it uses when a connection attempt is refused), and the thunk leaves through
// the function's epilogue. Galaxy sends the queue again once it is connected.
// The frame at all three sites is as the prologue left it, with no C++ cleanup
// pending, so the epilogue is valid there; nothing jumps into the replaced
// bytes past their start.
//
// The one call of the resend function goes through a check of its own, for a
// connection that is already gone before the first send.
//
// Only a case that otherwise crashes or hangs changes, so it runs everywhere,
// MP included.

#include "galaxy_resend_guard_install.h"

#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace GalaxyResend
    {
        namespace
        {
            constexpr const char* kComponent = "GALAXYRESEND";
            constexpr uint32_t kPatchLength = 6;

            std::atomic<bool> g_Done{ false };
            volatile long g_LogBudget = 3;
            // Galaxy's "Requesting for a new connection in %f s": thiscall, no
            // stack arguments, which __fastcall matches.
            using ReconnectLaterFn = void(__fastcall*)(void* self);
            ReconnectLaterFn g_ReconnectLater = nullptr;
            constexpr size_t kMayReconnectOffset = 0x50;
            constexpr size_t kConnectionOffset = 0x7C;
            constexpr size_t kQueueCountOffsets[] = { 0x9C, 0xA4, 0xAC };

            // The resend function itself: thiscall, no stack arguments.
            using ResendFn = void(__fastcall*)(void* self);
            ResendFn g_Resend = nullptr;

            uint32_t g_AdHocResume = 0;
            uint32_t g_RequestResume = 0;
            uint32_t g_ResponseResume = 0;
            uint32_t g_Exit = 0;

            // Runs on Galaxy's own thread, inside its resend function.
            void __cdecl OnConnectionLost(uint8_t* self)
            {
                // The closing connection has already set this from the object's
                // settings. Clear means Galaxy is connecting again already, or
                // was told not to; either way it is not ours to start.
                const bool mayReconnect = self[kMayReconnectOffset] != 0;
                if (mayReconnect)
                    g_ReconnectLater(self);
                if (InterlockedDecrement(&g_LogBudget) >= 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "Galaxy helper closed the connection before a queued message was sent; message kept, reconnect %s",
                             mayReconnect ? "scheduled" : "left to Galaxy");
            }

            // Replaces the only call of the resend function.
            void __fastcall ResendIfConnected(void* manager)
            {
                uint8_t* self = static_cast<uint8_t*>(manager);
                if (*reinterpret_cast<void**>(self + kConnectionOffset))
                {
                    g_Resend(manager);
                    return;
                }
                // With nothing queued, the next message connects by itself.
                for (const size_t offset : kQueueCountOffsets)
                {
                    if (*reinterpret_cast<const uint32_t*>(self + offset) != 0)
                    {
                        OnConnectionLost(self);
                        return;
                    }
                }
            }

            // edi = the Galaxy connection manager in all three. eax, ecx, edx
            // and flags are dead at the hooked instructions and in the epilogue.
            __declspec(naked) void ConnectionGone()
            {
                __asm
                {
                    push edi
                    call OnConnectionLost
                    add esp, 4
                    jmp dword ptr [g_Exit]
                }
            }

            __declspec(naked) void AdHocSentThunk()
            {
                __asm
                {
                    cmp dword ptr [edi + 0x7C], 0
                    jne connected
                    jmp ConnectionGone
                connected:
                    mov eax, dword ptr [edi + 0x98]
                    jmp dword ptr [g_AdHocResume]
                }
            }

            __declspec(naked) void RequestSentThunk()
            {
                __asm
                {
                    cmp dword ptr [edi + 0x7C], 0
                    jne connected
                    jmp ConnectionGone
                connected:
                    mov eax, dword ptr [edi + 0xA0]
                    jmp dword ptr [g_RequestResume]
                }
            }

            __declspec(naked) void ResponseSentThunk()
            {
                __asm
                {
                    cmp dword ptr [edi + 0x7C], 0
                    jne connected
                    jmp ConnectionGone
                connected:
                    mov eax, dword ptr [edi + 0xA8]
                    jmp dword ptr [g_ResponseResume]
                }
            }

            // Debug kill switch only (live A/B); there is no ini key.
            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch, "OPENSHIM_DISABLE_GALAXY_RESEND_GUARD",
                      "BZR_DISABLE_GALAXY_RESEND_GUARD" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            bool WriteJump(uint32_t site, void (*thunk)())
            {
                uint8_t jump[kPatchLength];
                std::memset(jump, 0x90, sizeof(jump));
                jump[0] = 0xE9;
                const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(thunk) -
                                                         (static_cast<uintptr_t>(site) + 5));
                std::memcpy(jump + 1, &rel, sizeof(rel));
                return HookEngine::WriteMemory(site, jump, sizeof(jump));
            }
        }

        void InstallGalaxyResendGuardIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled (OPENSHIM_DISABLE_GALAXY_RESEND_GUARD)");
                return;
            }
            const HMODULE galaxy = GetModuleHandleA("Galaxy.dll");
            if (!galaxy)
            {
                LogShimA(LogLevel::Debug, kComponent, "Galaxy.dll not loaded; nothing to guard");
                return;
            }

            uint32_t adHoc = 0, request = 0, response = 0, call = 0, reconnectLater = 0;
            const HookEngine::EngineRow rows[] = {
                { "GalaxyResendAdHocSent", &adHoc },
                { "GalaxyResendRequestSent", &request },
                { "GalaxyResendResponseSent", &response },
                { "GalaxyResendCall", &call },
                { "GalaxyResendReconnectLater", &reconnectLater },
                { "GalaxyResendExit", &g_Exit },
            };
            if (!HookEngine::BindModuleRows("Galaxy resend guard", galaxy, rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "Galaxy.dll is not the known build; leaving it alone");
                return;
            }
            g_ReconnectLater = reinterpret_cast<ReconnectLaterFn>(static_cast<uintptr_t>(reconnectLater));
            int32_t resendRel = 0;
            std::memcpy(&resendRel, reinterpret_cast<const void*>(static_cast<uintptr_t>(call) + 1), sizeof(resendRel));
            g_Resend = reinterpret_cast<ResendFn>(static_cast<uintptr_t>(call) + 5 + resendRel);
            g_AdHocResume = adHoc + kPatchLength;
            g_RequestResume = request + kPatchLength;
            g_ResponseResume = response + kPatchLength;

            // Each site stands alone, so a failed write leaves that loop stock.
            const bool a = WriteJump(adHoc, &AdHocSentThunk);
            const bool b = WriteJump(request, &RequestSentThunk);
            const bool c = WriteJump(response, &ResponseSentThunk);
            const int32_t callRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ResendIfConnected) -
                                                         (static_cast<uintptr_t>(call) + 5));
            const bool d = HookEngine::WriteMemory(call + 1, &callRel, sizeof(callRel));
            LogShimA(a && b && c && d ? LogLevel::Info : LogLevel::Warn, kComponent,
                     "Galaxy.dll=0x%08X guarded sends: adhoc=%d request=%d response=%d entry=%d",
                     static_cast<uint32_t>(reinterpret_cast<uintptr_t>(galaxy)), a ? 1 : 0, b ? 1 : 0, c ? 1 : 0, d ? 1 : 0);
        }
    }
}
