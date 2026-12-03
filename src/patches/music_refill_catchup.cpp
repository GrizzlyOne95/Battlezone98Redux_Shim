// music_refill_catchup.cpp
// BZR Open Shim - refill the music ring from the play cursor, not from
// DirectSound's notification timing
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock streaming path (GOG 2.2.301, verified against the decompile in
// Battlezone_Source BZ1/Redux/Raw .C):
//   * Music init 0x0043E980 gives each of the two streams an auto-reset
//     notification event plus a shared manual-reset quit event, and starts the
//     "OggDecoder" thread 0x0043E8A0 for it. The thread's argument is the
//     stream context: [+0x00] notification event, [+0x04] quit event, [+0x10]
//     loop flag (byte), [+0x1C] CStreamingOggSound*, [+0x2F4] stream lock.
//   * CreateStreamingOgg 0x0043EC90 builds the DirectSound buffer at the .ogg's
//     own rate (from ov_info): 16 chunks of 3/16 s, one notification on the
//     last byte of each chunk.
//   * The thread loops on MsgWaitForMultipleObjects(2, ctx, FALSE, INFINITE, 0).
//     On the notification event it takes the lock and, if ctx[+0x1C] is set,
//     calls Refill 0x00416AA0 once. If ctx[+0x1C] is null, or Refill fails, the
//     thread EXITS and that stream slot never refills again.
//   * Refill writes the one chunk at the write cursor (+0x20) and advances it
//     a chunk modulo the ring (+0x08). It never compares that with the play
//     cursor.
// So the stock stream is only correct if DirectSound delivers exactly one
// wake per chunk, at the chunk's end. A merged pair of notifications leaves the
// writer a chunk behind for the rest of the track; an early, duplicate or
// spurious wake refills the chunk that is still playing. The music stutter
// players report at 44.1 kHz output (issue #1059) goes away when the device
// matches the 48 kHz music, i.e. when DirectSound no longer resamples the
// stream, which points at exactly this timing.
//
// This patch makes the refill depend on the play cursor only:
//   1. The decoder's call to Refill (0x0043E924) is redirected here. Each wake
//      refills every chunk playback has finished and nothing else
//      (include/music_refill_policy.h). A writer that is already ahead of
//      playback is left alone.
//   2. The decoder thread's MsgWaitForMultipleObjects import is wrapped (only
//      for calls returning into the decoder thread with the stock arguments)
//      so the thread also wakes every kPollMs. The refill no longer needs any
//      notification to arrive on time.
//   3. The same wrapper takes the stream lock before letting a wake through.
//      A wake with no stream (a notification left over from a stopped track,
//      or a poll between tracks) is swallowed instead of ending the thread.
//      The lock is held across the return, so the stream cannot be released
//      between the check and the thread's own check; the redirected Refill
//      drops that extra hold first thing.
//   4. A failed Refill is logged and reported to the thread as success, so a
//      transient Lock failure no longer stops the music for the session.
// Lost buffers on a real notification still take the stock single call, which
// restores and refills the whole ring.
//
// [Diagnostics] TraceMusicRefill = 1 logs every notification wake and every
// poll that had to refill, with play/write cursors and the time since the
// previous notification, plus the device mix format at startup.

#include "music_refill_catchup.h"

#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "iat_patch.h"
#include "music_refill_policy.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <objbase.h>
#include <audioclient.h>
#include <intrin.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <cstdint>
#include <thread>

#pragma comment(lib, "ole32.lib")

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "music";

        // CStreamingOggSound fields used by Refill (0x00416AA0).
        constexpr uintptr_t kBufferHolderOffset = 0x04; // -> IDirectSoundBuffer*
        constexpr uintptr_t kRingBytesOffset = 0x08;
        constexpr uintptr_t kChunkBytesOffset = 0x1C;
        constexpr uintptr_t kWriteCursorOffset = 0x20;

        // Decoder thread context (the HANDLE array passed to the thread).
        constexpr uintptr_t kCtxSoundOffset = 0x1C;  // CStreamingOggSound*, null between tracks
        constexpr uintptr_t kCtxLockOffset = 0x2F4;  // CRITICAL_SECTION used by Play/Stop/Release

        // IDirectSoundBuffer vtable slots.
        constexpr size_t kGetCurrentPositionSlot = 4; // +0x10
        constexpr size_t kGetStatusSlot = 9;          // +0x24
        constexpr uint32_t kStatusPlaying = 0x1;      // DSBSTATUS_PLAYING
        constexpr uint32_t kStatusBufferLost = 0x2;   // DSBSTATUS_BUFFERLOST

        // The decoder's MsgWaitForMultipleObjects call sits between the thread
        // entry 0x0043E8A0 and the Refill call 0x0043E924; any return address
        // in this window below the Refill call is the decoder's wait.
        constexpr uintptr_t kDecoderWaitWindow = 0x100;
        // 25 ms is under a seventh of a 187.5 ms chunk, so a missed or early
        // notification costs at most one poll interval of slack.
        constexpr DWORD kPollMs = 25;

        // Log the first few events of each kind, then every Nth.
        constexpr uint32_t kLogFirst = 10;
        constexpr uint32_t kLogEvery = 100;
        // A summary line every this many notification wakes (~3 minutes).
        constexpr uint32_t kSummaryEvery = 1024;

        using RefillFn = int(__thiscall*)(void* sound, uint32_t loop);
        using GetCurrentPositionFn = long(__stdcall*)(void* buffer, uint32_t* play, uint32_t* write);
        using GetStatusFn = long(__stdcall*)(void* buffer, uint32_t* status);
        using MsgWaitFn = DWORD(WINAPI*)(DWORD, const HANDLE*, BOOL, DWORD, DWORD);

        RefillFn g_Refill = nullptr;
        MsgWaitFn g_RealMsgWait = nullptr;
        uintptr_t g_DecoderWaitLo = 0;
        uintptr_t g_DecoderWaitHi = 0;
        bool g_Trace = false;

        // Set by the wait wrapper for the Refill call that follows it on the
        // same thread.
        thread_local CRITICAL_SECTION* t_HeldLock = nullptr;
        thread_local bool t_PollWake = false;
        thread_local ULONGLONG t_LastNotifyMs = 0;

        std::atomic<uint32_t> g_NotifyWakes{0};
        std::atomic<uint32_t> g_PollWakes{0};
        std::atomic<uint32_t> g_PollRefills{0};      // polls that found finished chunks
        std::atomic<uint32_t> g_EarlyWakes{0};       // notifications with the chunk still playing
        std::atomic<uint32_t> g_WriterAhead{0};      // wakes that found the writer ahead
        std::atomic<uint32_t> g_MultiRefills{0};     // wakes that refilled more than one chunk
        std::atomic<uint32_t> g_OrphanWakes{0};      // notifications with no stream
        std::atomic<uint32_t> g_RefillFailures{0};

        bool ShouldLog(uint32_t count)
        {
            return count <= kLogFirst || count % kLogEvery == 0;
        }

        template <typename Fn>
        Fn Slot(void* com, size_t slot)
        {
            return reinterpret_cast<Fn>((*reinterpret_cast<void***>(com))[slot]);
        }

        uint32_t Field(void* sound, uintptr_t offset)
        {
            return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(sound) + offset);
        }

        void* BufferOf(void* sound)
        {
            auto* holder = *reinterpret_cast<void***>(static_cast<uint8_t*>(sound) + kBufferHolderOffset);
            return holder ? *holder : nullptr;
        }

        enum class BufferState { Playing, Stopped, Lost, Unreadable };

        struct Snapshot
        {
            BufferState state = BufferState::Unreadable;
            uint32_t ring = 0;
            uint32_t chunk = 0;
            uint32_t write = 0;
            uint32_t play = 0;
        };

        Snapshot Read(void* sound)
        {
            Snapshot s;
            void* buffer = BufferOf(sound);
            if (!buffer)
                return s;
            uint32_t status = 0;
            if (Slot<GetStatusFn>(buffer, kGetStatusSlot)(buffer, &status) < 0)
                return s;
            if (status & kStatusBufferLost)
            {
                s.state = BufferState::Lost;
                return s;
            }
            if ((status & kStatusPlaying) == 0)
            {
                s.state = BufferState::Stopped;
                return s;
            }
            s.ring = Field(sound, kRingBytesOffset);
            s.chunk = Field(sound, kChunkBytesOffset);
            s.write = Field(sound, kWriteCursorOffset);
            uint32_t ignored = 0;
            if (Slot<GetCurrentPositionFn>(buffer, kGetCurrentPositionSlot)(buffer, &s.play, &ignored) < 0 ||
                !MusicRefill::IsValidRing(s.ring, s.chunk, s.write, s.play))
                return s;
            s.state = BufferState::Playing;
            return s;
        }

        int KeepThreadAlive(int result, const char* where)
        {
            if (result >= 0)
                return result;
            const uint32_t n = g_RefillFailures.fetch_add(1, std::memory_order_relaxed) + 1;
            if (ShouldLog(n))
                LogShimA(LogLevel::Warn, kComponent,
                         "[MusicRefillCatchUp] Refill failed hr=0x%08X (%s; #%u); keeping the decoder thread alive",
                         static_cast<unsigned>(result), where, n);
            return 0;
        }

        void MaybeSummary(uint32_t notifyWakes)
        {
            if (notifyWakes % kSummaryEvery != 0)
                return;
            LogShimA(LogLevel::Info, kComponent,
                     "[MusicRefillCatchUp] summary: %u notification wakes, %u polls (%u refilled), "
                     "%u early, %u writer-ahead, %u multi-chunk, %u orphan, %u refill failures",
                     notifyWakes, g_PollWakes.load(std::memory_order_relaxed),
                     g_PollRefills.load(std::memory_order_relaxed), g_EarlyWakes.load(std::memory_order_relaxed),
                     g_WriterAhead.load(std::memory_order_relaxed), g_MultiRefills.load(std::memory_order_relaxed),
                     g_OrphanWakes.load(std::memory_order_relaxed), g_RefillFailures.load(std::memory_order_relaxed));
        }

        // Replaces the decoder thread's "call Refill" (ecx = sound, one stack
        // argument, callee pops it): __fastcall with an unused edx matches.
        int __fastcall RefillCatchUp(void* sound, void* /*edx*/, uint32_t loop)
        {
            const bool poll = t_PollWake;
            t_PollWake = false;
            if (CRITICAL_SECTION* held = t_HeldLock)
            {
                // The thread entered the lock itself on top of the wrapper's
                // hold; drop the wrapper's so the thread's Leave frees it.
                t_HeldLock = nullptr;
                LeaveCriticalSection(held);
            }

            const ULONGLONG now = GetTickCount64();
            ULONGLONG sinceNotify = 0;
            uint32_t notifyWakes = 0;
            if (poll)
            {
                g_PollWakes.fetch_add(1, std::memory_order_relaxed);
            }
            else
            {
                notifyWakes = g_NotifyWakes.fetch_add(1, std::memory_order_relaxed) + 1;
                sinceNotify = t_LastNotifyMs ? now - t_LastNotifyMs : 0;
                t_LastNotifyMs = now;
            }

            Snapshot s = Read(sound);
            if (s.state != BufferState::Playing)
            {
                // A stopped or paused buffer needs nothing. A lost or unreadable
                // one gets the stock call on a real notification only: it
                // restores and refills the ring, and it blocks until the device
                // is back, which a timer poll must not do.
                if (g_Trace && !poll)
                    LogShimA(LogLevel::Info, kComponent, "[MusicRefillTrace] notify +%llums state=%s",
                             static_cast<unsigned long long>(sinceNotify),
                             s.state == BufferState::Stopped ? "stopped"
                             : s.state == BufferState::Lost  ? "lost"
                                                             : "unreadable");
                if (poll || s.state == BufferState::Stopped)
                    return 0;
                return KeepThreadAlive(g_Refill(sound, loop), "stock path");
            }

            const MusicRefill::Verdict first = MusicRefill::Classify(s.ring, s.chunk, s.write, s.play);
            // Keep the first reading for the logs: a later Read can find the
            // buffer stopped (end of track) and return zero geometry.
            const uint32_t firstPlay = s.play;
            const uint32_t firstWrite = s.write;
            const uint32_t ring = s.ring;
            const uint32_t chunk = s.chunk;
            const uint32_t firstBehind = MusicRefill::BytesBehind(ring, firstWrite, firstPlay);
            int result = 0;
            uint32_t refills = 0;
            MusicRefill::Verdict v = first;
            while (v == MusicRefill::Verdict::Refill && refills < MusicRefill::kMaxRefillsPerWake)
            {
                const uint32_t before = s.write;
                result = g_Refill(sound, loop);
                ++refills;
                if (result < 0)
                    break;
                s = Read(sound);
                // Stop on anything but a normal one-chunk advance of a playing
                // ring (end of track stops the buffer inside Refill).
                if (s.state != BufferState::Playing || s.write != (before + s.chunk) % s.ring)
                    break;
                v = MusicRefill::Classify(s.ring, s.chunk, s.write, s.play);
            }

            if (first == MusicRefill::Verdict::WriterAhead)
            {
                const uint32_t n = g_WriterAhead.fetch_add(1, std::memory_order_relaxed) + 1;
                if (ShouldLog(n))
                    LogShimA(LogLevel::Info, kComponent,
                             "[MusicRefillCatchUp] writer ahead of playback (play %u, write %u, ring %u); refilled nothing (#%u)",
                             firstPlay, firstWrite, ring, n);
            }
            else if (!poll && first == MusicRefill::Verdict::Wait)
            {
                const uint32_t n = g_EarlyWakes.fetch_add(1, std::memory_order_relaxed) + 1;
                if (ShouldLog(n))
                    LogShimA(LogLevel::Info, kComponent,
                             "[MusicRefillCatchUp] notification with the chunk still playing (%u of %u bytes played); waiting (#%u)",
                             firstBehind, chunk, n);
            }
            if (poll && refills > 0)
            {
                const uint32_t n = g_PollRefills.fetch_add(1, std::memory_order_relaxed) + 1;
                if (ShouldLog(n))
                    LogShimA(LogLevel::Info, kComponent,
                             "[MusicRefillCatchUp] poll refilled %u chunk(s) no notification had asked for (#%u)",
                             refills, n);
            }
            if (refills > 1)
            {
                const uint32_t n = g_MultiRefills.fetch_add(1, std::memory_order_relaxed) + 1;
                if (ShouldLog(n))
                    LogShimA(LogLevel::Info, kComponent,
                             "[MusicRefillCatchUp] writer was %u chunks behind playback; refilled them (#%u)",
                             refills, n);
            }
            if (g_Trace && (!poll || refills > 0))
                LogShimA(LogLevel::Info, kComponent,
                         "[MusicRefillTrace] %s +%llums play=%u write=%u behind=%u chunk=%u ring=%u verdict=%s refills=%u",
                         poll ? "poll" : "notify", static_cast<unsigned long long>(sinceNotify), firstPlay,
                         firstWrite, firstBehind, chunk, ring,
                         MusicRefill::VerdictName(first), refills);
            if (notifyWakes)
                MaybeSummary(notifyWakes);
            return KeepThreadAlive(result, "catch-up");
        }

        // Wraps the exe's MsgWaitForMultipleObjects import. Only the decoder
        // thread's call (return address just below the Refill call, stock
        // arguments) is changed.
        DWORD WINAPI DecoderWait(DWORD count, const HANDLE* handles, BOOL waitAll, DWORD ms, DWORD mask)
        {
            const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
            if (ret < g_DecoderWaitLo || ret >= g_DecoderWaitHi || count != 2 || waitAll || ms != INFINITE ||
                mask != 0 || !handles)
                return g_RealMsgWait(count, handles, waitAll, ms, mask);

            if (CRITICAL_SECTION* stale = t_HeldLock)
            {
                // Refill was not reached after the last wake; never keep the
                // lock across a wait.
                t_HeldLock = nullptr;
                LeaveCriticalSection(stale);
            }

            auto* ctx = reinterpret_cast<uint8_t*>(const_cast<HANDLE*>(handles));
            auto* lock = reinterpret_cast<CRITICAL_SECTION*>(ctx + kCtxLockOffset);
            for (;;)
            {
                const DWORD r = g_RealMsgWait(count, handles, FALSE, kPollMs, 0);
                const bool poll = r == WAIT_TIMEOUT;
                if (r != WAIT_OBJECT_0 && !poll)
                    return r;  // quit event, or a failure: stock handling

                EnterCriticalSection(lock);
                if (*reinterpret_cast<void**>(ctx + kCtxSoundOffset) == nullptr)
                {
                    LeaveCriticalSection(lock);
                    if (!poll)
                    {
                        const uint32_t n = g_OrphanWakes.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (ShouldLog(n))
                            LogShimA(LogLevel::Info, kComponent,
                                     "[MusicRefillCatchUp] notification with no stream swallowed; stock would end the decoder thread (#%u)",
                                     n);
                    }
                    continue;
                }
                t_HeldLock = lock;
                t_PollWake = poll;
                return WAIT_OBJECT_0;
            }
        }

        void LogDeviceMixFormat()
        {
            // On its own MTA thread so the game's COM apartment is untouched.
            std::thread([] {
                if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
                    return;
                IMMDeviceEnumerator* enumerator = nullptr;
                IMMDevice* device = nullptr;
                IAudioClient* client = nullptr;
                WAVEFORMATEX* mix = nullptr;
                if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                               __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) &&
                    SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
                    SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                               reinterpret_cast<void**>(&client))) &&
                    SUCCEEDED(client->GetMixFormat(&mix)) && mix)
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "[MusicRefillCatchUp] default output mixes at %lu Hz, %u channel(s); stock music is 48000 Hz stereo%s",
                             static_cast<unsigned long>(mix->nSamplesPerSec), static_cast<unsigned>(mix->nChannels),
                             mix->nSamplesPerSec == 48000 ? "" : ", so DirectSound resamples the music stream");
                }
                if (mix)
                    CoTaskMemFree(mix);
                if (client)
                    client->Release();
                if (device)
                    device->Release();
                if (enumerator)
                    enumerator->Release();
                CoUninitialize();
            }).detach();
        }

        void InstallDecoderWait(uint32_t refillCallSite)
        {
            g_DecoderWaitHi = refillCallSite;
            g_DecoderWaitLo = refillCallSite - kDecoderWaitWindow;
            void* original = nullptr;
            const IatPatch::Result result = IatPatch::PatchImportFromAnyDll(
                GetModuleHandleW(nullptr), "MsgWaitForMultipleObjects", reinterpret_cast<void*>(&DecoderWait),
                &original);
            if (result != IatPatch::Result::Patched || !original)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[MusicRefillCatchUp] decoder poll not installed (import patch result %d); refills follow notifications only",
                         static_cast<int>(result));
                return;
            }
            g_RealMsgWait = reinterpret_cast<MsgWaitFn>(original);
            LogShimA(LogLevel::Info, kComponent,
                     "[MusicRefillCatchUp] decoder also wakes every %lu ms; orphan wakes no longer end the thread",
                     static_cast<unsigned long>(kPollMs));
        }

        // [Fixes] MusicRefillCatchUp, default ON. The kill-switch name maps
        // to the inverted ini key in openshim_env_mapping.cpp.
        bool ReadEnabledSetting()
        {
            return !EnvFlagEnabled("OPENSHIM_DISABLE_MUSIC_REFILL_CATCHUP");
        }
    }

    void InitializeMusicRefillCatchUp()
    {
        if (!ReadEnabledSetting())
        {
            LogShimA(LogLevel::Info, kComponent, "[MusicRefillCatchUp] disabled by [Fixes] MusicRefillCatchUp = 0");
            return;
        }
        g_Trace = EnvFlagEnabled("OPENSHIM_TRACE_MUSIC_REFILL");

        const uint32_t callSite = HookEngine::ResolveNamedAddress("OggDecoder::RefillCall");
        const uint32_t target = HookEngine::ResolveNamedAddress("StreamingOggSound::Refill");
        if (callSite == 0 || target == 0)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[MusicRefillCatchUp] stands down: call site 0x%08X target 0x%08X", callSite, target);
            return;
        }

        g_Refill = reinterpret_cast<RefillFn>(static_cast<uintptr_t>(target));
        if (!Hooks::RedirectCallTarget(callSite, target, reinterpret_cast<uintptr_t>(&RefillCatchUp)))
        {
            g_Refill = nullptr;
            LogShimA(LogLevel::Warn, kComponent,
                     "[MusicRefillCatchUp] stands down: 0x%08X is not a call to 0x%08X", callSite, target);
            return;
        }
        LogShimA(LogLevel::Info, kComponent,
                 "[MusicRefillCatchUp] enabled: decoder refill at 0x%08X follows the play cursor%s", callSite,
                 g_Trace ? " (trace on)" : "");

        // Only after the redirect: the wait wrapper's lock hold is released
        // by RefillCatchUp, so it must never run without it.
        InstallDecoderWait(callSite);
        LogDeviceMixFormat();
    }
}
