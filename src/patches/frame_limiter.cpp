// frame_limiter.cpp
// BZR Open Shim - optional frame-rate limit
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The executable calls Ogre::Root::renderOneFrame once per main-loop pass on
// both render systems, and the call returns after the frame is presented.
// This redirects that import (the same seam perf_telemetry.cpp and
// thread_scheduling.cpp use), calls the original, and then holds the frame
// thread until the next frame is allowed to start. Waiting after the present
// rather than before it keeps the input the next frame reads as fresh as the
// cap allows.
//
// The wait is a waitable-timer sleep that stops a little early plus a short
// spin on the performance counter, because a timer alone wakes late by up to
// its granularity. Pacing rules live in include/frame_limiter_policy.h.

#include "frame_limiter.h"

#include "bzr_hooks_internal.h"
#include "frame_limiter_policy.h"
#include "iat_patch.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <string>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "frame-limit";
        constexpr char kRenderOneFrameExport[] = "?renderOneFrame@Root@Ogre@@QAE_NXZ";

        using FnRenderOneFrame = bool(__thiscall*)(void*);

        void* g_RealRenderOneFrame = nullptr;
        void** g_RenderOneFrameSlot = nullptr;
        std::atomic<bool> g_HookInstalled{false};

        // Written by the patch thread at start-up and by the Options screen;
        // read by the frame thread every frame.
        std::atomic<uint32_t> g_LimitFps{FrameLimiterPolicy::kOff};

        // Frame-thread state: only the hook touches these.
        FrameLimiterPolicy::PaceState g_Pace;
        int64_t g_TicksPerSecond = 0;
        HANDLE g_Timer = nullptr;
        bool g_TimerTried = false;
        bool g_TimerHighResolution = false;
        uint32_t g_LoggedLimitFps = FrameLimiterPolicy::kOff;

        int64_t ReadCounter()
        {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            return now.QuadPart;
        }

        // Frame thread, first limited frame. A high-resolution timer (Windows
        // 10 1803 and later) wakes within a fraction of a millisecond; the
        // plain one follows the system timer period. The executable imports
        // timeBeginPeriod, so that period is expected to be about 1 ms, but
        // this is not verified at runtime: on the standard timer a coarser
        // period shows as a rate below the cap.
        void EnsureTimer()
        {
            if (g_TimerTried)
                return;
            g_TimerTried = true;

            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            g_TicksPerSecond = frequency.QuadPart;

            g_Timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                             TIMER_ALL_ACCESS);
            g_TimerHighResolution = g_Timer != nullptr;
            if (!g_Timer)
                g_Timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
            LogShimA(LogLevel::Info, kComponent, "[FrameLimit] wait timer: %s",
                     g_TimerHighResolution ? "high resolution"
                                           : (g_Timer ? "standard resolution" : "unavailable; plain Sleep fallback"));
        }

        // Blocks the frame thread until the counter reaches |deadline|.
        void WaitUntil(int64_t now, int64_t deadline)
        {
            // How early the sleep stops: 1 ms for the high-resolution timer,
            // 2 ms for anything that follows the system timer period.
            const int64_t margin = g_TimerHighResolution ? g_TicksPerSecond / 1000 : g_TicksPerSecond / 500;
            const int64_t sleepTicks = FrameLimiterPolicy::SleepTicks(deadline - now, margin);
            if (sleepTicks > 0)
            {
                const int64_t sleep100ns = sleepTicks * 10000000ll / g_TicksPerSecond;
                bool slept = false;
                if (g_Timer && sleep100ns > 0)
                {
                    LARGE_INTEGER due{};
                    due.QuadPart = -sleep100ns;  // negative = relative
                    if (SetWaitableTimer(g_Timer, &due, 0, nullptr, nullptr, FALSE))
                    {
                        // Bounded: a timer that never fires must not hang
                        // the frame loop.
                        const DWORD timeoutMs = static_cast<DWORD>(sleep100ns / 10000) + 4;
                        WaitForSingleObject(g_Timer, timeoutMs);
                        slept = true;
                    }
                }
                if (!slept)
                {
                    const DWORD sleepMs = static_cast<DWORD>(sleep100ns / 10000);
                    if (sleepMs > 0)
                        Sleep(sleepMs);
                }
            }
            // Spin out the remainder. Bounded by the deadline itself, and by
            // one second of counter time in case the counter misbehaves.
            const int64_t giveUp = now + g_TicksPerSecond;
            for (;;)
            {
                const int64_t current = ReadCounter();
                if (current >= deadline || current < now || current >= giveUp)
                    break;
                YieldProcessor();
            }
        }

        bool __fastcall RenderOneFrameHook(void* self, void* /*edx*/)
        {
            const bool result = reinterpret_cast<FnRenderOneFrame>(g_RealRenderOneFrame)(self);

            const uint32_t limit = g_LimitFps.load(std::memory_order_relaxed);
            if (limit == FrameLimiterPolicy::kOff)
            {
                g_Pace.armed = false;
                return result;
            }

            EnsureTimer();
            const int64_t interval = FrameLimiterPolicy::IntervalTicks(limit, g_TicksPerSecond);
            const int64_t now = ReadCounter();
            const int64_t wait = FrameLimiterPolicy::Advance(g_Pace, now, interval);
            if (limit != g_LoggedLimitFps)
            {
                g_LoggedLimitFps = limit;
                LogShimA(LogLevel::Info, kComponent, "[FrameLimit] limiting to %u fps on frame thread %lu",
                         limit, GetCurrentThreadId());
            }
            if (wait > 0)
                WaitUntil(now, now + wait);
            return result;
        }

        // [Graphics] FrameLimit, default 0 (off). A value that does not parse
        // leaves the limiter off rather than guessing a cap.
        uint32_t ReadLimitSetting()
        {
            uint32_t fps = FrameLimiterPolicy::kOff;
            std::string text;
            if (TryGetUserConfigString("Graphics", "FrameLimit", text) &&
                !FrameLimiterPolicy::ParseLimit(text.c_str(), fps))
            {
                // Every live Options change re-reads this key; say it once
                // per refused value, not once per change.
                static std::string lastRefused;
                if (text != lastRefused)
                {
                    lastRefused = text;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[FrameLimit] [Graphics] FrameLimit=\"%s\" ignored (accepted 0 or %u to %u); limiter off",
                             text.c_str(), FrameLimiterPolicy::kMinFps, FrameLimiterPolicy::kMaxFps);
                }
                fps = FrameLimiterPolicy::kOff;
            }
            return fps;
        }
    }

    namespace Hooks
    {
        void ReloadFrameLimitConfig()
        {
            const uint32_t fps = ReadLimitSetting();
            const uint32_t previous = g_LimitFps.exchange(fps, std::memory_order_relaxed);
            if (previous == fps)
                return;
            if (fps == FrameLimiterPolicy::kOff)
                LogShimA(LogLevel::Info, kComponent, "[FrameLimit] set to off");
            else if (!g_HookInstalled.load(std::memory_order_relaxed))
                LogShimA(LogLevel::Warn, kComponent,
                         "[FrameLimit] %u fps unavailable: the frame hook is not installed", fps);
            else
                LogShimA(LogLevel::Info, kComponent, "[FrameLimit] set to %u fps", fps);
        }
    }

    void InitializeFrameLimiter()
    {
        const uint32_t fps = ReadLimitSetting();
        g_LimitFps.store(fps, std::memory_order_relaxed);

        // Installed even when the limit is off so the Options row applies
        // live; with no limit the hook is one atomic load after the original
        // call. Chains whatever already owns the slot (perf telemetry and
        // thread scheduling install their own renderOneFrame hooks earlier
        // in the patch stage).
        const IatPatch::Result result = IatPatch::PatchImport(
            GetModuleHandleW(nullptr), "OgreMain.dll", kRenderOneFrameExport,
            reinterpret_cast<void*>(&RenderOneFrameHook), &g_RealRenderOneFrame,
            &g_RenderOneFrameSlot);
        if (result != IatPatch::Result::Patched || !g_RealRenderOneFrame)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[FrameLimit] import %s not redirected (result=%d); no frame limit",
                     kRenderOneFrameExport, static_cast<int>(result));
            // The Options row says so instead of looking like a working cap.
            Hooks::MarkOptionHookFailed(
                "FrameLimit", "Unavailable: the frame limiter did not hook on this game build (see openshim.log).");
            return;
        }
        g_HookInstalled.store(true, std::memory_order_relaxed);
        if (fps == FrameLimiterPolicy::kOff)
            LogShimA(LogLevel::Info, kComponent, "[FrameLimit] off ([Graphics] FrameLimit = 0)");
        else
            LogShimA(LogLevel::Info, kComponent, "[FrameLimit] %u fps from [Graphics] FrameLimit", fps);
    }

    void ShutdownFrameLimiter()
    {
        // The import slot keeps pointing at the hook, which is a plain
        // pass-through once the limit is off. The timer handle stays open:
        // the frame thread may still be inside a wait on it.
        g_LimitFps.store(FrameLimiterPolicy::kOff, std::memory_order_relaxed);
    }
}
