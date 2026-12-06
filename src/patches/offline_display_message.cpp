// offline_display_message.cpp
// BZR Open Shim - offline DisplayMessage() HUD fallback (Issue #1112)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock DisplayMessage (FUN_00624550, void __cdecl(short sender, const char* text))
// checks DAT_00920168 (MessageBoxPointer) and returns immediately when it is null,
// which is always the case in Instant Action / single-player offline mode.
//
// When [Display] OfflineDisplayMessage = 1, this detour lets the original function
// run untouched whenever the native message box is present (multiplayer), and when
// the native box is absent (offline IA/SP), queues the message into a small fading
// feed rendered through HudGaugeOverlay::Slot::OfflineMessages.

#include "offline_display_message.h"
#include "offline_display_message_policy.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "hud_gauge_overlay.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace BZROpenShim::OfflineDisplayMessage
{
    namespace
    {
        using DisplayMessageFn = void(__cdecl*)(int16_t sender, const char* text);

        constexpr const char* kComponent = "offlinemsg";
        constexpr uint32_t kPanelMaxAlpha = 140;

        SRWLOCK g_lock = SRWLOCK_INIT;
        Feed g_feed;
        std::atomic<bool> g_enabled{false};
        int g_installState = 0; // 0 untried, 1 installed, -1 unavailable
        uint32_t g_entryAddr = 0;
        uint32_t g_boxPtrAddr = 0;
        InlineDetour32 g_detour;
        void* volatile g_trampoline = nullptr;
        LONG g_logBudget = 8;

        bool HasNativeMessageBoxSeh() noexcept
        {
            __try
            {
                return g_boxPtrAddr != 0 &&
                    *reinterpret_cast<void* const*>(static_cast<uintptr_t>(g_boxPtrAddr)) != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return true; // fail closed: do not intercept if unreadable
            }
        }

        bool CopyMessageSeh(const char* raw, char (&out)[kMaxLineChars + 1]) noexcept
        {
            out[0] = '\0';
            if (!raw)
                return false;
            __try
            {
                size_t i = 0;
                for (; i < kMaxLineChars && raw[i] != '\0'; ++i)
                    out[i] = raw[i];
                out[i] = '\0';
                return i > 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = '\0';
                return false;
            }
        }

        void __cdecl DisplayMessageHook(int16_t sender, const char* text)
        {
            const auto original = reinterpret_cast<DisplayMessageFn>(g_trampoline);
            if (g_enabled.load(std::memory_order_relaxed) && text && !HasNativeMessageBoxSeh())
            {
                char rawCopy[kMaxLineChars + 1] = {};
                if (CopyMessageSeh(text, rawCopy))
                {
                    const uint64_t now = GetTickCount64();
                    AcquireSRWLockExclusive(&g_lock);
                    const bool pushed = g_feed.Push(rawCopy, ColorForSender(sender), now);
                    ReleaseSRWLockExclusive(&g_lock);
                    if (pushed && InterlockedDecrement(&g_logBudget) >= 0)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "queued offline DisplayMessage (sender=%d): %.80s",
                                 static_cast<int>(sender), rawCopy);
                    }
                }
            }
            if (original)
                original(sender, text);
        }

        bool PaintOfflineMessages(const HudGaugeOverlay::Frame& frame) noexcept
        {
            if (!g_enabled.load(std::memory_order_relaxed))
                return true;

            const uint64_t now = GetTickCount64();
            Entry snapshot[kMaxLines] = {};
            size_t count = 0;
            AcquireSRWLockExclusive(&g_lock);
            g_feed.Prune(now);
            count = g_feed.count;
            for (size_t i = 0; i < count; ++i)
                snapshot[i] = g_feed.lines[i];
            ReleaseSRWLockExclusive(&g_lock);

            if (count == 0)
                return true;

            const int leftX = std::max(12, frame.viewW / 64);
            // Below the stock command menu (it ends near 39% of the view height).
            int curY = std::max(110, (frame.viewH * 41) / 100);
            const int padX = 5;
            const int padY = 2;
            const int gapY = 3;

            for (size_t i = 0; i < count; ++i)
            {
                const uint8_t alpha = AlphaFor(snapshot[i].createdMs, now);
                if (alpha == 0)
                    continue;
                float textW = 0.0f, textH = 0.0f;
                __try { frame.measure(frame.style, snapshot[i].text, &textW, &textH); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }

                const int w = std::max(1, static_cast<int>(std::ceil(std::isfinite(textW) && textW > 0.0f ? textW : 80.0f)));
                const int h = std::max(10, static_cast<int>(std::ceil(std::isfinite(textH) && textH > 0.0f ? textH : 12.0f)));
                const int x1 = leftX;
                const int y1 = curY;
                const int x2 = std::min(frame.viewW - 8, x1 + w + padX * 2);
                const int y2 = y1 + h + padY * 2;
                if (y2 >= frame.viewH - 8)
                    break;

                const uint32_t textArgb = (static_cast<uint32_t>(alpha) << 24) | snapshot[i].rgb;
                const uint32_t panelAlpha = (static_cast<uint32_t>(alpha) * kPanelMaxAlpha) / 255u;
                const uint32_t panelArgb = (panelAlpha << 24) | 0x000000u;
                if (!HudGaugeOverlay::DrawPanelText(
                        frame, x1, y1, x2, y2, panelArgb,
                        x1 + padX, y1 + padY, snapshot[i].text, textArgb, 0))
                {
                    return false;
                }
                curY = y2 + gapY;
            }
            return true;
        }

        bool EnsureInstalled() noexcept
        {
            if (g_installState != 0)
                return g_installState > 0;

            const HookEngine::EngineRow rows[] = {
                { "DisplayMessageEntry", &g_entryAddr },
                { "DisplayMessageBoxPointer", &g_boxPtrAddr },
            };
            if (!HookEngine::BindEngineRows("Offline DisplayMessage", rows) || !HudGaugeOverlay::Ensure())
            {
                g_installState = -1;
                return false;
            }

            // Prologue of FUN_00624550: push ebp; mov ebp,esp; sub esp,8 (6 bytes).
            static const uint8_t expected[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
            HookEngine::FrameThreadSitesScope frameSites;
            HookEngine::CodePatchLock lock;
            if (!InstallInlineDetour32(g_detour, g_entryAddr,
                                       reinterpret_cast<void*>(&DisplayMessageHook), 6,
                                       expected, sizeof(expected), &g_trampoline))
            {
                LogShimA(LogLevel::Warn, kComponent, "DisplayMessage detour install failed");
                g_installState = -1;
                return false;
            }

            g_installState = 1;
            LogShimA(LogLevel::Info, kComponent, "Offline DisplayMessage HUD fallback installed");
            return true;
        }
    }

    bool Configure(bool enabled) noexcept
    {
        if (!enabled)
        {
            g_enabled.store(false, std::memory_order_relaxed);
            HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::OfflineMessages, nullptr);
            ResetMission();
            return true;
        }
        if (!EnsureInstalled())
        {
            g_enabled.store(false, std::memory_order_relaxed);
            return false;
        }
        HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::OfflineMessages, &PaintOfflineMessages);
        g_enabled.store(true, std::memory_order_relaxed);
        return true;
    }

    void ResetMission() noexcept
    {
        AcquireSRWLockExclusive(&g_lock);
        g_feed.Reset();
        ReleaseSRWLockExclusive(&g_lock);
        InterlockedExchange(&g_logBudget, 8);
    }
}
