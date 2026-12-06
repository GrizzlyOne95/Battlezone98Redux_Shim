// precise_timestep.cpp
// BZR Open Shim - QPC-precise simulation step (experimental, single player)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// SetLoopTimes (GOG 0x00822AE0, void(void)) spins Sleep(1) until the
// millisecond system clock changes, then stores:
//   integer ms dt (clamped to 200)   -> TimestepClampedMs
//   the same before the clamp        -> TimestepRawMs
//   clamped dt * 0.001 (float)       -> TimestepSeconds, read by the getter
//                                       0x00822D60 that physics, input and AI use
//   unclamped dt * 0.001 (float)     -> TimestepUnclampedSeconds
//   1 / step (float)                 -> TimestepInverse (no readers found)
// The integer game clocks are accumulated from the integer dt inside the same
// function, so replacing only the floats afterwards cannot move game time.
//
// Test-only OPENSHIM_FRAME_CAPTURE_STEP_MS=N (1..200, single player) makes each
// frame advance game time by exactly N ms, however long the frame took: before
// SetLoopTimes runs, its previous-clock global is set to (clock now - N), so its
// own dt comes out as N (N+1 if the millisecond ticks in between). Frame
// captures that take seconds to write then still play back smoothly.
// See reverse_engineering/notes/frame_hitch_va_measurement_20261020.md.
//
// [SinglePlayer] GameSpeed (0.25..4, default 1.0 = inert) scales game time
// through the same previous-clock global: each frame the real interval
// (clock now - previous clock) times the speed, plus the carried fraction
// (GameSpeedPolicy::Step), becomes the dt SetLoopTimes measures, so the
// integer game clocks and the float steps agree. A step that would pass the
// engine's 200 ms clamp is capped there and the excess dropped, so below
// 5*speed fps (20 fps at 4x, 10 fps at 2x) the game simply runs slower
// than asked rather than taking longer steps or catching up later. Slow
// motion at a very high frame rate waits for a whole game millisecond.
// Single player only, in a live mission (the shell and loading keep real
// time); the capture step wins over it, and PreciseTimestep's float rewrite
// stands aside while it runs. Pause is the engine's: it zeroes dt itself.

#include "precise_timestep.h"

#include "bzr_hooks_internal.h"
#include "game_speed_policy.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "timestep";

        // The engine's own interval is whole milliseconds of wall-clock time,
        // so a genuine frame differs from the QPC interval by under 1 ms. A
        // larger gap means the two clocks are not measuring the same frame
        // (first frame, pause, the menu loop's own SetLoopTimes call, a clock
        // adjustment): keep the engine value.
        constexpr double kAgreementToleranceMs = 1.5;
        constexpr uint32_t kEngineClampMs = 200;
        // Bytes from the SetLoopTimes entry in which its clock spin-wait must sit.
        constexpr uint32_t kOwnSpinWindow = 0x30;
        // Fraction of the accumulated difference between the integer and the
        // precise step totals fed back per frame, and its per-frame cap. Keeps
        // simulated time within about a millisecond of the engine's clock.
        constexpr double kDriftGain = 0.1;
        constexpr double kDriftCapMs = 0.25;

        struct Globals
        {
            uint32_t clampedMs = 0;
            uint32_t rawMs = 0;
            uint32_t seconds = 0;
            uint32_t unclampedSeconds = 0;
            uint32_t inverse = 0;
            uint32_t isNetGame = 0;
        };

        Globals g_Globals;
        std::atomic<int> g_GlobalsState{0};   // 0 unresolved, 1 bound, -1 failed

        using FnSetLoopTimes = void(__cdecl*)();
        FnSetLoopTimes g_RealSetLoopTimes = nullptr;

        // Main thread only.
        uint64_t g_LastQpc = 0;
        double g_QpcToMs = 0.0;
        double g_DebtMs = 0.0;   // sum(engine ms) - sum(precise ms)
        bool g_LastPrecise = false;

        // OPENSHIM_FRAME_CAPTURE_STEP_MS; 0 when off.
        using FnClockMs = uint32_t(__cdecl*)();
        FnClockMs g_ClockMs = nullptr;
        uint32_t g_LastClockMs = 0;
        uint32_t g_CaptureStepMs = 0;

        // The openshim.ini answer, and that answer AND'd with the single-player
        // predicate by the multiplayer gate (RefreshPreciseTimestepState).
        bool g_Enabled = false;
        std::atomic<bool> g_Active{false};

        // [SinglePlayer] GameSpeed in thousandths (GameSpeedPolicy::kUnity =
        // 1.0x, inert), and the single-player half of its gate.
        std::atomic<uint32_t> g_SpeedMilli{GameSpeedPolicy::kUnity};
        std::atomic<bool> g_SpeedAllowed{false};
        bool g_HookInstalled = false;
        bool g_SpeedClockBound = false;
        // Main thread only.
        double g_SpeedRemainder = 0.0;
        // The configured speed the wrapper last saw, and whether the last
        // frame was scaled.
        uint32_t g_SeenSpeedMilli = GameSpeedPolicy::kUnity;
        bool g_LastFrameScaled = false;
        double g_StatRealMs = 0.0;
        uint64_t g_StatGameMs = 0;
        uint32_t g_StatClampedFrames = 0;
        constexpr double kSpeedLogIntervalMs = 5000.0;

        uint64_t ReadQpc()
        {
            LARGE_INTEGER value{};
            QueryPerformanceCounter(&value);
            return static_cast<uint64_t>(value.QuadPart);
        }

        bool BindGlobals()
        {
            const int state = g_GlobalsState.load(std::memory_order_acquire);
            if (state != 0)
                return state > 0;

            Globals bound;
            bound.clampedMs = HookEngine::ResolveNamedAddress("Timestep::ClampedMs");
            bound.rawMs = HookEngine::ResolveNamedAddress("Timestep::RawMs");
            bound.seconds = HookEngine::ResolveNamedAddress("Timestep::Seconds");
            bound.unclampedSeconds = HookEngine::ResolveNamedAddress("Timestep::UnclampedSeconds");
            bound.inverse = HookEngine::ResolveNamedAddress("Timestep::Inverse");
            bound.isNetGame = HookEngine::EngineAddress("IsNetGameFlag");
            const bool ok = bound.clampedMs && bound.rawMs && bound.seconds &&
                            bound.unclampedSeconds && bound.inverse && bound.isNetGame;
            if (ok)
            {
                g_Globals = bound;
            }
            else
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "Timestep globals unresolved (clamped=0x%08X raw=0x%08X step=0x%08X "
                         "unclamped=0x%08X inverse=0x%08X net=0x%08X)",
                         bound.clampedMs, bound.rawMs, bound.seconds,
                         bound.unclampedSeconds, bound.inverse, bound.isNetGame);
            }
            g_GlobalsState.store(ok ? 1 : -1, std::memory_order_release);
            return ok;
        }

        template <typename T>
        T& At(uint32_t address)
        {
            return *reinterpret_cast<T*>(static_cast<uintptr_t>(address));
        }

        void FlushSpeedStats()
        {
            if (g_StatRealMs > 0.0 && g_SeenSpeedMilli != GameSpeedPolicy::kUnity)
                LogShimA(LogLevel::Info, kComponent,
                         "[GameSpeed] %.2fx: %llu game ms in %.0f real ms = %.3fx (%u frames capped at %u ms)",
                         g_SeenSpeedMilli / 1000.0, static_cast<unsigned long long>(g_StatGameMs),
                         g_StatRealMs, static_cast<double>(g_StatGameMs) / g_StatRealMs,
                         g_StatClampedFrames, GameSpeedPolicy::kEngineClampMs);
            g_StatRealMs = 0.0;
            g_StatGameMs = 0;
            g_StatClampedFrames = 0;
        }

        // A change of the configured speed (the options menu) flushes the rate
        // log and restarts the carried fraction. A frame that merely is not
        // scaled (player object briefly absent at death or respawn, shell,
        // loading) holds both.
        void NoteConfiguredSpeed(uint32_t speed)
        {
            if (speed == g_SeenSpeedMilli)
                return;
            FlushSpeedStats();
            LogShimA(LogLevel::Info, kComponent, "[GameSpeed] wrapper now %.2fx (was %.2fx)",
                     speed / 1000.0, g_SeenSpeedMilli / 1000.0);
            g_SeenSpeedMilli = speed;
            g_SpeedRemainder = 0.0;
        }

        // One frame at `speed`: SetLoopTimes measures (clock now - previous
        // clock), so setting the previous clock to (now - game ms) makes its
        // own integer dt, game clocks and float steps all come out scaled.
        void RunScaledFrame(uint32_t speed)
        {
            auto& lastClock = At<uint32_t>(g_LastClockMs);
            const uint32_t previous = lastClock;
            uint32_t now = g_ClockMs();
            GameSpeedPolicy::StepResult step = GameSpeedPolicy::Step(now - previous, speed, g_SpeedRemainder);
            // Under a game millisecond so far: wait as the engine's own spin
            // does. Bounded in case the clock stops.
            for (int spins = 0; step.gameMs == 0; ++spins)
            {
                if (spins >= 1000)
                {
                    step.gameMs = 1;
                    break;
                }
                Sleep(1);
                now = g_ClockMs();
                step = GameSpeedPolicy::Step(now - previous, speed, g_SpeedRemainder);
            }
            lastClock = now - step.gameMs;
            g_RealSetLoopTimes();
            const uint32_t engineMs = At<uint32_t>(g_Globals.clampedMs);
            GameSpeedPolicy::ChargeOvershoot(step.gameMs, engineMs, speed, g_SpeedRemainder);

            // PreciseTimestep restarts from a clean interval when 1x returns.
            const uint64_t qpc = ReadQpc();
            if (g_LastQpc != 0)
                g_StatRealMs += static_cast<double>(qpc - g_LastQpc) * g_QpcToMs;
            g_LastQpc = qpc;
            g_DebtMs = 0.0;
            g_LastPrecise = false;

            g_StatGameMs += engineMs;
            if (step.clamped)
                ++g_StatClampedFrames;
            if (g_StatRealMs >= kSpeedLogIntervalMs)
                FlushSpeedStats();
        }

        void __cdecl SetLoopTimesHook()
        {
            if (g_CaptureStepMs != 0)
            {
                // The test-only capture step wins over GameSpeed.
                if (Hooks::IsSinglePlayerSession() && At<uint8_t>(g_Globals.isNetGame) == 0)
                    At<uint32_t>(g_LastClockMs) = g_ClockMs() - g_CaptureStepMs;
                g_RealSetLoopTimes();
                g_LastPrecise = false;
                return;
            }

            const uint32_t speed = g_SpeedMilli.load(std::memory_order_relaxed);
            const bool scaled = speed != GameSpeedPolicy::kUnity && g_SpeedClockBound &&
                                g_SpeedAllowed.load(std::memory_order_relaxed) &&
                                At<uint8_t>(g_Globals.isNetGame) == 0 && Hooks::SatelliteWorldIsLive();
            NoteConfiguredSpeed(speed);
            // The last QPC stamp can be from before a load; drop it on entry so
            // neither the rate log nor PreciseTimestep measures across the gap.
            if (scaled != g_LastFrameScaled)
                g_LastQpc = 0;
            g_LastFrameScaled = scaled;
            if (scaled)
            {
                RunScaledFrame(speed);
                return;
            }

            g_RealSetLoopTimes();

            const uint64_t now = ReadQpc();
            const uint64_t last = g_LastQpc;
            g_LastQpc = now;
            g_LastPrecise = false;

            const uint32_t engineMs = At<uint32_t>(g_Globals.clampedMs);
            const uint32_t rawMs = At<uint32_t>(g_Globals.rawMs);
            // The registry gate can lag a session change by one reconcile, so
            // the engine's own net-game byte is checked here as well.
            const bool netGame = !g_Active.load(std::memory_order_relaxed) ||
                                 At<uint8_t>(g_Globals.isNetGame) != 0;
            if (last == 0 || netGame || engineMs == 0 || rawMs >= kEngineClampMs)
            {
                g_DebtMs = 0.0;
                return;
            }

            const double measuredMs = static_cast<double>(now - last) * g_QpcToMs;
            if (std::fabs(measuredMs - static_cast<double>(engineMs)) > kAgreementToleranceMs)
            {
                g_DebtMs = 0.0;
                return;
            }

            double correction = g_DebtMs * kDriftGain;
            if (correction > kDriftCapMs)
                correction = kDriftCapMs;
            else if (correction < -kDriftCapMs)
                correction = -kDriftCapMs;
            const double stepMs = measuredMs + correction;
            g_DebtMs += static_cast<double>(engineMs) - stepMs;

            const float stepSeconds = static_cast<float>(stepMs * 0.001);
            At<float>(g_Globals.seconds) = stepSeconds;
            At<float>(g_Globals.unclampedSeconds) = stepSeconds;
            At<float>(g_Globals.inverse) = 1.0f / stepSeconds;
            g_LastPrecise = true;
        }

        // [Fixes] PreciseTimestep, default ON. The kill-switch name maps to
        // the inverted ini key in openshim_env_mapping.cpp.
        bool ReadEnabledSetting()
        {
            return !EnvFlagEnabled("OPENSHIM_DISABLE_PRECISE_TIMESTEP");
        }

        // 0 when unset; out-of-range values are rejected with a warning.
        uint32_t ReadCaptureStepMs()
        {
            char text[16] = {};
            const DWORD length = GetEnvironmentVariableA("OPENSHIM_FRAME_CAPTURE_STEP_MS",
                                                         text, static_cast<DWORD>(sizeof(text)));
            if (length == 0)
                return 0;
            char* end = nullptr;
            const unsigned long value = length < sizeof(text) ? std::strtoul(text, &end, 10) : 0;
            if (end == text || end == nullptr || *end != '\0' || value == 0 || value > kEngineClampMs)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[CaptureStep] OPENSHIM_FRAME_CAPTURE_STEP_MS must be 1..%u ms; ignored",
                         kEngineClampMs);
                return 0;
            }
            return static_cast<uint32_t>(value);
        }

        // [SinglePlayer] GameSpeed in thousandths; absent or invalid = 1.0x.
        uint32_t ReadGameSpeedSetting()
        {
            uint32_t speed = GameSpeedPolicy::kUnity;
            std::string text;
            if (TryGetUserConfigString(Hooks::kUserConfigSinglePlayerSection, "GameSpeed", text) &&
                !GameSpeedPolicy::ParseSpeed(text.c_str(), speed))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[GameSpeed] [SinglePlayer] GameSpeed=\"%s\" ignored (accepted 0.25 to 4); using 1.0",
                         text.c_str());
                speed = GameSpeedPolicy::kUnity;
            }
            return speed;
        }

        bool BindCaptureClock()
        {
            g_ClockMs = reinterpret_cast<FnClockMs>(static_cast<uintptr_t>(
                HookEngine::ResolveNamedAddress("SetLoopTimes::Clock")));
            g_LastClockMs = HookEngine::ResolveNamedAddress("SetLoopTimes::LastClockMs");
            if (g_ClockMs == nullptr || g_LastClockMs == 0)
                return false;
            // Fail closed unless the matched spin-wait is SetLoopTimes' own:
            // its first bytes must hold `cmp [LastClockMs],eax` (39 05 imm32).
            const uint32_t target = HookEngine::ResolveNamedAddress("SetLoopTimes");
            if (target == 0)
                return false;
            const auto* code = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(target));
            for (uint32_t i = 0; i + 6 <= kOwnSpinWindow; ++i)
            {
                if (code[i] == 0x39 && code[i + 1] == 0x05 &&
                    *reinterpret_cast<const uint32_t*>(code + i + 2) == g_LastClockMs)
                    return true;
            }
            return false;
        }
    }

    namespace Hooks
    {
        void RefreshPreciseTimestepState()
        {
            const bool singlePlayer = IsSinglePlayerSession();
            g_Active.store(g_Enabled && singlePlayer, std::memory_order_relaxed);
            g_SpeedAllowed.store(singlePlayer, std::memory_order_relaxed);
        }

        void ReloadGameSpeedConfig()
        {
            const uint32_t speed = ReadGameSpeedSetting();
            const uint32_t previous = g_SpeedMilli.exchange(speed, std::memory_order_relaxed);
            if (speed == GameSpeedPolicy::kUnity)
            {
                if (previous != speed)
                    LogShimA(LogLevel::Info, kComponent, "[GameSpeed] set to 1.0x (inert)");
                return;
            }
            if (!g_HookInstalled)
                LogShimA(LogLevel::Info, kComponent,
                         "[GameSpeed] %.2fx takes effect after a restart (the frame wrapper is not installed)",
                         speed / 1000.0);
            else if (!g_SpeedClockBound)
                LogShimA(LogLevel::Warn, kComponent,
                         "[GameSpeed] %.2fx unavailable: the SetLoopTimes clock did not bind", speed / 1000.0);
            else if (previous != speed)
                LogShimA(LogLevel::Info, kComponent,
                         "[GameSpeed] set to %.2fx (single-player missions only)", speed / 1000.0);
        }
    }

    void InitializePreciseTimestep()
    {
        const bool precise = ReadEnabledSetting();
        uint32_t captureStepMs = ReadCaptureStepMs();
        g_SpeedMilli.store(ReadGameSpeedSetting(), std::memory_order_relaxed);
        const bool speedSet = g_SpeedMilli.load(std::memory_order_relaxed) != GameSpeedPolicy::kUnity;
        if (!precise)
            LogShimA(LogLevel::Info, kComponent, "[PreciseTimestep] disabled by [Fixes] PreciseTimestep = 0");
        if (!precise && captureStepMs == 0 && !speedSet)
            return;
        if (!BindGlobals())
        {
            LogShimA(LogLevel::Warn, kComponent, "[PreciseTimestep] stands down: globals unresolved");
            return;
        }
        // GameSpeed can be switched on later from the options menu, so the
        // clock is bound whenever the wrapper goes in.
        const bool clockBound = BindCaptureClock();
        if (!clockBound)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[CaptureStep/GameSpeed] stand down: clock 0x%08X or last-clock global 0x%08X unresolved",
                     static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_ClockMs)), g_LastClockMs);
            captureStepMs = 0;
            if (!precise)
                return;
        }

        const uint32_t callSite = HookEngine::ResolveNamedAddress("SetLoopTimes::FrameCall");
        const uint32_t target = HookEngine::ResolveNamedAddress("SetLoopTimes");
        if (callSite == 0 || target == 0)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[PreciseTimestep] stands down: call site 0x%08X target 0x%08X", callSite, target);
            return;
        }

        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        g_QpcToMs = 1000.0 / static_cast<double>(frequency.QuadPart);
        g_RealSetLoopTimes = reinterpret_cast<FnSetLoopTimes>(static_cast<uintptr_t>(target));
        g_CaptureStepMs = captureStepMs;
        g_SpeedClockBound = clockBound;
        g_Enabled = precise;
        Hooks::RefreshPreciseTimestepState();
        if (!Hooks::RedirectCallTarget(callSite, target, reinterpret_cast<uintptr_t>(&SetLoopTimesHook)))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[PreciseTimestep] stands down: call at 0x%08X does not target 0x%08X",
                     callSite, target);
            g_Enabled = false;
            g_CaptureStepMs = 0;
            g_SpeedClockBound = false;
            Hooks::RefreshPreciseTimestepState();
            return;
        }
        g_HookInstalled = true;
        if (g_SpeedMilli.load(std::memory_order_relaxed) != GameSpeedPolicy::kUnity)
            LogShimA(LogLevel::Info, kComponent, "[GameSpeed] %.2fx in single-player missions%s",
                     g_SpeedMilli.load(std::memory_order_relaxed) / 1000.0,
                     g_CaptureStepMs != 0 ? " (the capture step wins while it runs)" : "");
        if (g_CaptureStepMs != 0)
            LogShimA(LogLevel::Info, kComponent,
                     "[CaptureStep] enabled: every frame advances game time by %u ms (single player; "
                     "PreciseTimestep off while it runs)", g_CaptureStepMs);
        if (precise)
            LogShimA(LogLevel::Info, kComponent,
                     "[PreciseTimestep] enabled: frame call 0x%08X -> wrapper (single player only)", callSite);
    }

    uint32_t GameSpeedMilli()
    {
        return g_SpeedMilli.load(std::memory_order_relaxed);
    }

    bool ReadTimestepSample(TimestepSample& out)
    {
        if (!BindGlobals())
            return false;
        out.rawMs = At<uint32_t>(g_Globals.rawMs);
        out.stepSeconds = At<float>(g_Globals.seconds);
        out.precise = g_LastPrecise;
        return true;
    }
}
