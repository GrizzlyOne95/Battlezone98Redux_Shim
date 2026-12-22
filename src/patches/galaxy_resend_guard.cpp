// galaxy_resend_guard.cpp -- Galaxy.dll queued-message resend null guard.
//
// Defect in GOG's Galaxy.dll: once its connection to the local Galaxy helper
// (127.0.0.1:9977) is up, it sends every message queued while there was no
// connection, in three loops (ad-hoc, requests, responses). The loops use the
// connection pointer (this+7Ch) without a null check. When the helper goes
// away right after accepting, a send fails synchronously, the failure path
// clears that pointer, and the next pass reads through null: the game dies at
// startup (Galaxy.dll+0xBB891). The helper exits by itself within a fraction
// of a second when no Galaxy client is running, so this is a race any GOG
// start without the client can lose.
//
// Mechanism (rows GalaxyResend* in scripts/patches.json, module_addresses):
// each loop's first instruction, a 6-byte `mov reg,[edi+list]`, becomes a jmp
// to a thunk plus a NOP. The thunk leaves through the function's own epilogue
// when the pointer is null, and otherwise repeats the instruction and resumes.
// Every loop top has the frame as the prologue left it, so the epilogue is
// valid from there; nothing jumps into the replaced bytes. Messages not
// yet sent stay queued. Galaxy.dll does not reconnect by itself here: it
// connects again, and sends them, when the next message is queued or a request
// is retried. The message whose send failed is lost, as in stock.
//
// Only an otherwise-crashing case changes, so it runs everywhere, MP included.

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
            volatile long g_LogBudget = 8;
            uint32_t g_AdHocResume = 0;
            uint32_t g_RequestResume = 0;
            uint32_t g_ResponseResume = 0;
            uint32_t g_Exit = 0;

            void __cdecl NoteDropped()
            {
                if (InterlockedDecrement(&g_LogBudget) >= 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "Galaxy helper connection closed during a resend; unsent messages stay queued until Galaxy connects again");
            }

            // edi = the Galaxy connection manager in all three. eax, ecx, edx
            // and flags are dead at the loop tops and in the epilogue.
            __declspec(naked) void ConnectionGone()
            {
                __asm
                {
                    call NoteDropped
                    jmp dword ptr [g_Exit]
                }
            }

            __declspec(naked) void AdHocLoopThunk()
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

            __declspec(naked) void RequestLoopThunk()
            {
                __asm
                {
                    cmp dword ptr [edi + 0x7C], 0
                    jne connected
                    jmp ConnectionGone
                connected:
                    mov esi, dword ptr [edi + 0xA0]
                    jmp dword ptr [g_RequestResume]
                }
            }

            __declspec(naked) void ResponseLoopThunk()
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

            uint32_t adHoc = 0, request = 0, response = 0;
            const HookEngine::EngineRow rows[] = {
                { "GalaxyResendAdHocLoop", &adHoc },
                { "GalaxyResendRequestLoop", &request },
                { "GalaxyResendResponseLoop", &response },
                { "GalaxyResendExit", &g_Exit },
            };
            if (!HookEngine::BindModuleRows("Galaxy resend guard", galaxy, rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "Galaxy.dll is not the known build; leaving it alone");
                return;
            }
            g_AdHocResume = adHoc + kPatchLength;
            g_RequestResume = request + kPatchLength;
            g_ResponseResume = response + kPatchLength;

            // Each site stands alone, so a failed write leaves that loop stock.
            const bool a = WriteJump(adHoc, &AdHocLoopThunk);
            const bool b = WriteJump(request, &RequestLoopThunk);
            const bool c = WriteJump(response, &ResponseLoopThunk);
            LogShimA(a && b && c ? LogLevel::Info : LogLevel::Warn, kComponent,
                     "Galaxy.dll=0x%08X guarded loops: adhoc=%d request=%d response=%d",
                     static_cast<uint32_t>(reinterpret_cast<uintptr_t>(galaxy)), a ? 1 : 0, b ? 1 : 0, c ? 1 : 0);
        }
    }
}
