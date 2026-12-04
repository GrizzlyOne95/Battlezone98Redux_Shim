// music_restore_buffer_guard.cpp
// BZR Open Shim - bound DirectSound RestoreBuffer retries (#1068).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock CSound::RestoreBuffer (0x004394A0 on GOG Redux 2.2.301) is called by
// StreamingOggSound::Refill (0x00416AA0), Reset (0x00416CF0),
// FillBufferWithSound (0x00416E10), and the sound Play/restore helpers
// (0x004392B0, 0x00439650). When IDirectSoundBuffer::GetStatus reports
// DSBSTATUS_BUFFERLOST, stock enters:
//
//   do {
//       hr = pDSB->Restore();
//       if (hr == DSERR_BUFFERLOST) Sleep(10);
//       hr = pDSB->Restore();
//   } while (hr != DS_OK);
//
// Every music caller holds the stream's critical section (+0x2F4). If the
// output device is unplugged or disabled and Restore() keeps returning another
// error, stock spins at 100% CPU without sleeping and never returns, hanging
// the main thread on its next music call.
//
// This patch detours 0x004394A0 to a bounded loop that calls Restore() once
// per attempt, sleeps 10 ms between retries for any non-DS_OK error, and
// returns failure after kDefaultMaxAttempts so callers cleanly skip the
// refill/play and release the stream lock.

#include "music_restore_buffer_guard.h"

#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "music_restore_buffer_policy.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstdint>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "music";

        // IDirectSoundBuffer vtable slots.
        constexpr size_t kGetStatusSlot = 9; // +0x24
        constexpr size_t kRestoreSlot = 20;  // +0x50

        // First 6 bytes of 0x004394A0:
        //   55             push ebp
        //   8B EC          mov ebp, esp
        //   83 EC 0C       sub esp, 0Ch
        constexpr uint8_t kExpectedPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

        using GetStatusFn = int32_t(__stdcall*)(void* buffer, uint32_t* status);
        using RestoreFn = int32_t(__stdcall*)(void* buffer);

        std::atomic<uint32_t> g_FailureLogs{ 0 };
        constexpr uint32_t kLogFirst = 5;
        constexpr uint32_t kLogEvery = 100;

        bool ShouldLog(uint32_t count)
        {
            return count <= kLogFirst || (count % kLogEvery) == 0;
        }

        // Matches stock __thiscall (ecx = this [unused], stack: pDSB, bool* pbWasRestored, ret 8).
        // Calling __fastcall with (ecx, edx, stack1, stack2) uses the exact same x86 ABI.
        int32_t __fastcall HookedRestoreBuffer(
            void* /*thisPtr*/,
            void* /*edx*/,
            void* dsBuffer,
            uint8_t* pbWasRestored)
        {
            auto getStatus = [dsBuffer](uint32_t* outStatus) -> int32_t {
                void** vtable = *reinterpret_cast<void***>(dsBuffer);
                auto fn = reinterpret_cast<GetStatusFn>(vtable[kGetStatusSlot]);
                return fn(dsBuffer, outStatus);
            };
            auto restore = [dsBuffer]() -> int32_t {
                void** vtable = *reinterpret_cast<void***>(dsBuffer);
                auto fn = reinterpret_cast<RestoreFn>(vtable[kRestoreSlot]);
                return fn(dsBuffer);
            };
            auto sleepMs = [](uint32_t ms) {
                Sleep(ms);
            };

            const auto outcome = MusicRestoreBuffer::RestoreLostBufferBounded(
                dsBuffer != nullptr,
                pbWasRestored,
                getStatus,
                restore,
                sleepMs);

            if (outcome.exhausted)
            {
                const uint32_t n = g_FailureLogs.fetch_add(1, std::memory_order_relaxed) + 1;
                if (ShouldLog(n))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MusicRestoreGuard] IDirectSoundBuffer::Restore failed after %u attempts "
                             "(hr=0x%08X); returning failure instead of spinning (#%u)",
                             outcome.attempts, static_cast<uint32_t>(outcome.lastRestoreHr), n);
                }
            }

            return outcome.hr;
        }
    } // namespace

    void InitializeMusicRestoreBufferGuard()
    {
        if (EnvFlagEnabled("OPENSHIM_DISABLE_MUSIC_RESTORE_GUARD"))
        {
            LogShimA(LogLevel::Info, kComponent,
                     "[MusicRestoreGuard] disabled by OPENSHIM_DISABLE_MUSIC_RESTORE_GUARD=1");
            return;
        }

        const uint32_t target = HookEngine::ResolveNamedAddress("DirectSound::RestoreBuffer");
        if (target == 0)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[MusicRestoreGuard] stands down: DirectSound::RestoreBuffer unresolved");
            return;
        }

        HookEngine::PatchDef patch;
        patch.address = target;
        patch.type = HookEngine::PatchType::JMP5;
        patch.name = "DirectSound::RestoreBuffer/bounded";
        patch.verified = true;
        patch.expected_original.assign(kExpectedPrologue, kExpectedPrologue + 5);
        patch.payload = HookEngine::MakeJmp5Payload(
            target,
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookedRestoreBuffer)));

        if (!HookEngine::ApplyPatch(patch))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[MusicRestoreGuard] stands down: failed to patch 0x%08X", target);
            return;
        }

        LogShimA(LogLevel::Info, kComponent,
                 "[MusicRestoreGuard] enabled: bounded RestoreBuffer retries (%u x %u ms) at 0x%08X",
                 MusicRestoreBuffer::kDefaultMaxAttempts,
                 MusicRestoreBuffer::kRetrySleepMs,
                 target);
    }
} // namespace BZROpenShim
