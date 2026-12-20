// ia_launch.cpp
// BZR Open Shim - start a map as Instant Action from native shell code.
// See include/ia_launch.h.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "ia_launch.h"

#include "../patches/bzr_hooks_internal.h"
#include "bzr_string.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace IaLaunch
    {
        namespace
        {
            constexpr char kComponent[] = "ialaunch";
            constexpr int kScreenRequestLoading = 0x17;     // FUN_00789b00: push 0x17 for Request
            constexpr uint32_t kWrapperScreenOffset = 0x14; // wrapper -> current screen

            uint32_t g_WrapperGlobalAddr = 0;
            uint32_t g_ScreenTypeAddr = 0;
            uint32_t g_GuardIaLaunch = 0;
            int g_State = 0;  // 0 unbound, 1 ready, -1 unavailable

            const char* MissingEngineFunction()
            {
                if (!g_BzrFn_SetShellState) return "SetShellState";
                if (!g_BzrFn_UiDialogSetEnabled) return "UiDialogSetEnabled";
                if (!g_BzrFn_UiDialogAdvance) return "ShellRequest";
                if (!g_BzrFn_LoadScreenPrep) return "LoadScreenPrep";
                if (!g_BzrFn_BzrStringCtorFromCStr) return "BzrStringCtorFromCStr";
                if (!g_BzrFn_BzrStringDtor) return "BzrStringDtor";
                if (!g_BzrFn_LoadScreenClearSelection) return "LoadScreenClearSelection";
                return nullptr;
            }

            void* ReadWrapper()
            {
                __try
                {
                    void* wrapper = *reinterpret_cast<void* const volatile*>(g_WrapperGlobalAddr);
                    if (!wrapper)
                        return nullptr;
                    // A wrapper without a current screen is mid-transition.
                    void* screen = *reinterpret_cast<void* const volatile*>(
                        static_cast<uint8_t*>(wrapper) + kWrapperScreenOffset);
                    return screen ? wrapper : nullptr;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }
        }

        bool Available()
        {
            if (g_State != 0)
                return g_State > 0;
            const HookEngine::EngineRow rows[] = {
                { "UiPerfShellWrapperGlobal", &g_WrapperGlobalAddr },
                { "UiCurrentScreenType", &g_ScreenTypeAddr },
                // Guard: the stock bytes this replays (FUN_00789b00 tail).
                { "ModeStressIaLaunchSequence", &g_GuardIaLaunch },
            };
            const char* missing = MissingEngineFunction();
            const bool ok = HookEngine::BindEngineRows("Instant Action launch", rows) &&
                            Hooks::QueuedLoadNameBufferAddr() != 0 && !missing;
            g_State = ok ? 1 : -1;
            if (!ok)
                LogShimA(LogLevel::Warn, kComponent, "unavailable on this build (%s)",
                         missing ? missing : "engine rows");
            return ok;
        }

        bool WriteQueuedName(const char* bzn)
        {
            auto* queued = reinterpret_cast<char*>(Hooks::QueuedLoadNameBufferAddr());
            const size_t capacity = Hooks::QueuedLoadNameBufferCapacity();
            if (!queued || !bzn || std::strlen(bzn) >= capacity)
                return false;
            __try
            {
                return strncpy_s(queued, capacity, bzn, _TRUNCATE) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SetCampaign(const char* campaign)
        {
            BzrString text = {};
            __try
            {
                g_BzrFn_BzrStringCtorFromCStr(&text, campaign);
                g_BzrFn_LoadScreenClearSelection(&text);  // 0x00482860: assign 0x0094FEE0
                g_BzrFn_BzrStringDtor(&text);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool CallLaunch(void* wrapper)
        {
            __try
            {
                g_BzrFn_SetShellState(Hooks::kBzrRunStateStarted);
                *reinterpret_cast<volatile uint32_t*>(g_ScreenTypeAddr) = 0;
                g_BzrFn_UiDialogSetEnabled(wrapper, 0);
                g_BzrFn_LoadScreenPrep();
                g_BzrFn_UiDialogAdvance(wrapper, kScreenRequestLoading);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool Launch(const char* bzn, const char** why)
        {
            const char* reason = nullptr;
            void* wrapper = nullptr;
            if (!Available())
                reason = "unavailable on this build";
            else if (!bzn || !*bzn || std::strlen(bzn) >= Hooks::QueuedLoadNameBufferCapacity())
                reason = "bad map name";
            else if (!(wrapper = ReadWrapper()))
                reason = "no live shell screen";
            else if (!WriteQueuedName(bzn))
                reason = "queued name write failed";
            else if (!SetCampaign("instant_action"))  // FUN_00789b00 sets this literal
                reason = "campaign set faulted";
            else if (!CallLaunch(wrapper))
                reason = "engine call faulted";

            if (why)
                *why = reason;
            if (reason)
            {
                LogShimA(LogLevel::Warn, kComponent, "launch %s refused: %s", bzn ? bzn : "<null>", reason);
                return false;
            }
            LogShimA(LogLevel::Info, kComponent, "launched %s as Instant Action", bzn);
            return true;
        }
    }
}
