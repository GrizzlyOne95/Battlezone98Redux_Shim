// mp_loading_screen.cpp -- MP loading screen corners + diagnostics (#11).
//
// Stock cUI_Loading (ctor 0x0078BBA0) builds three text widgets:
//   this+0x148 "AdditionalInfo" design rect (900, 32, 400, 43) flags 0x820
//     -- the status line ("Running" / "Connecting: n of m"), top area.
//   this+0x14C "xofy"           -- the connecting counter label next to it.
//   this+0x150 "TimeRemaining"  design rect (980, 922, 400, 43) flags 0x20
//     -- the countdown, bottom area.
// (Rects read from the ctor's pushes: AdditionalInfo floats come from the
// globals at 0x008A2D0C/0x8A2944/0x8A2B94/0x8A2960 = 900/32/400/43 in arg
// order; TimeRemaining from 0x8A2D24/0x8A2D14/0x8A2B94/0x8A2960 =
// 980/922/400/43. Design rects land at widget+0xEC/+0xF0/+0xF4/+0xF8 in the
// FUN_007D1CC0 base ctor; the draw rect is the cUI_View floats at +0x04.)
//
// In network games only, this detours the ctor, then moves AdditionalInfo
// (and xofy by the same delta) to the top-left corner and TimeRemaining to
// the bottom-right corner, and adds a diagnostics label bottom-left that
// Tick (from the version handshake) keeps updated: timeout remaining,
// peers connected, and the current phase text. SP loading screens are
// untouched. Kill switch: OPENSHIM_DISABLE_MP_LOADING_SCREEN=1.

#include "mp_loading_screen.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "shell_screens.h"
#include "shim_log.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace MpLoadingScreen
    {
        namespace
        {
            namespace Shell = ShellScreens;
            constexpr const char* kComponent = "LOADSCREEN";

            // Widget offsets inside cUI_Loading (ctor stores above).
            constexpr uint32_t kLoadingAdditionalInfo = 0x148;
            constexpr uint32_t kLoadingXofY = 0x14C;
            constexpr uint32_t kLoadingTimeRemaining = 0x150;
            // cUI_View draw rect floats and the design rect copy.
            constexpr uint32_t kViewRectX = 0x04;
            constexpr uint32_t kViewRectY = 0x08;
            constexpr uint32_t kDesignRectX = 0xEC;
            constexpr uint32_t kDesignRectY = 0xF0;
            // cUI_Text text buffer (memset +0x144, 2000 bytes, in the ctor).
            constexpr uint32_t kTextBufferOffset = 0x144;
            constexpr size_t kTextBufferMax = 200;

            constexpr float kCornerMargin = 24.0f;
            constexpr float kInfoW = 400.0f;
            constexpr float kInfoH = 43.0f;
            constexpr float kDesignW = 1440.0f;
            constexpr float kDesignH = 1080.0f;

            using FnLoadingCtor = void*(__thiscall*)(void* self, int arg);
            // UiWidgetLayout (row UiWidgetLayout): lays out a view from its
            // design rect, as the options column move does.
            using FnUiWidgetLayout = void(__thiscall*)(void* view, float x, float y, float w, float h);

            InlineDetour32 g_CtorDetour = {};
            FnLoadingCtor g_CtorTrampoline = nullptr;
            FnUiWidgetLayout g_Layout = nullptr;
            uint32_t g_WrapperGlobalAddr = 0;
            bool g_Installed = false;
            bool g_Done = false;

            uint8_t* g_LoadingScreen = nullptr;
            void* g_DiagLabel = nullptr;
            uint8_t* g_AdditionalInfo = nullptr;
            uint8_t* g_TimeRemaining = nullptr;
            std::string g_DiagText;

            bool Enabled()
            {
                return !EnvFlagEnabled("OPENSHIM_DISABLE_MP_LOADING_SCREEN");
            }

            float ReadFloat(const uint8_t* base, uint32_t off)
            {
                return *reinterpret_cast<const float*>(base + off);
            }

            // Re-set a text widget's current text so its glyphs rebuild at
            // the new rect (the caption pattern in bzr_options_ui.cpp).
            // Runs inside the caller's SEH.
            void ResetWidgetText(uint8_t* widget)
            {
                char text[kTextBufferMax + 1] = {};
                const char* src = reinterpret_cast<const char*>(widget + kTextBufferOffset);
                size_t n = 0;
                while (n < kTextBufferMax && src[n] != '\0')
                    ++n;
                std::memcpy(text, src, (std::min)(n, sizeof(text) - 1));
                Shell::SetLabelText(widget, text);
            }

            // Moves a widget by rewriting its design rect and re-running
            // the layout, as built widgets must be moved (see
            // RespaceStockOptionsColumn). Only when the design x/y still
            // hold the stock ctor values; otherwise leaves the widget.
            void MoveWidget(uint8_t* widget, float x, float y, float expectDesignX, float expectDesignY)
            {
                if (ReadFloat(widget, kDesignRectX) != expectDesignX ||
                    ReadFloat(widget, kDesignRectY) != expectDesignY)
                    return;
                float* design = reinterpret_cast<float*>(widget + kDesignRectX);
                design[0] = x;
                design[1] = y;
                if (g_Layout)
                    g_Layout(widget, design[0], design[1], design[2], design[3]);
                ResetWidgetText(widget);
            }

            void MoveWidgetDelta(uint8_t* widget, float dx, float dy)
            {
                float* design = reinterpret_cast<float*>(widget + kDesignRectX);
                design[0] += dx;
                design[1] += dy;
                if (g_Layout)
                    g_Layout(widget, design[0], design[1], design[2], design[3]);
                ResetWidgetText(widget);
            }

            void DressLoadingScreen(uint8_t* screen)
            {
                __try
                {
                    uint8_t* info = *reinterpret_cast<uint8_t**>(screen + kLoadingAdditionalInfo);
                    uint8_t* xofy = *reinterpret_cast<uint8_t**>(screen + kLoadingXofY);
                    uint8_t* timeLeft = *reinterpret_cast<uint8_t**>(screen + kLoadingTimeRemaining);
                    if (info)
                    {
                        const float dx = kCornerMargin - ReadFloat(info, kDesignRectX);
                        const float dy = kCornerMargin - ReadFloat(info, kDesignRectY);
                        MoveWidget(info, kCornerMargin, kCornerMargin, 900.0f, 32.0f);
                        if (xofy)
                            MoveWidgetDelta(xofy, dx, dy);
                    }
                    if (timeLeft)
                        MoveWidget(timeLeft, kDesignW - kCornerMargin - kInfoW,
                                   kDesignH - kCornerMargin - kInfoH, 980.0f, 922.0f);
                    g_LoadingScreen = screen;
                    g_AdditionalInfo = info;
                    g_TimeRemaining = timeLeft;
                    g_DiagLabel = Shell::AddLabel(screen, screen, "OpenShimLoadDiag",
                        Shell::Rect{ kCornerMargin, kDesignH - kCornerMargin - kInfoH, 760.0f, kInfoH },
                        "", Shell::kControlFlags);
                    g_DiagText.clear();
                    LogShimA(LogLevel::Info, kComponent,
                             "[LOADSCREEN] MP loading screen: status/countdown moved to corners, diagnostics label %s",
                             g_DiagLabel ? "added" : "unavailable");
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    g_LoadingScreen = nullptr;
                    g_DiagLabel = nullptr;
                    g_AdditionalInfo = nullptr;
                    g_TimeRemaining = nullptr;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[LOADSCREEN] loading screen dress faulted code=0x%08X; stock layout stays",
                             static_cast<uint32_t>(GetExceptionCode()));
                }
            }

            void* __fastcall LoadingCtorHook(void* self, void* edx, int arg)
            {
                void* result = g_CtorTrampoline
                    ? reinterpret_cast<FnLoadingCtor>(g_CtorTrampoline)(self, arg)
                    : self;
                (void)edx;
                if (self && !Hooks::IsSinglePlayerSession())
                    DressLoadingScreen(static_cast<uint8_t*>(self));
                return result;
            }

            bool ReadWidgetText(const uint8_t* widget, char* out, size_t outSize)
            {
                if (!widget || !out || outSize == 0)
                    return false;
                __try
                {
                    const char* text = reinterpret_cast<const char*>(widget + kTextBufferOffset);
                    size_t n = 0;
                    while (n < kTextBufferMax && text[n] != '\0')
                        ++n;
                    const size_t copy = (std::min)(n, outSize - 1);
                    std::memcpy(out, text, copy);
                    out[copy] = '\0';
                    return copy > 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void ClearLoadingState()
            {
                g_LoadingScreen = nullptr;
                g_DiagLabel = nullptr;
                g_AdditionalInfo = nullptr;
                g_TimeRemaining = nullptr;
                g_DiagText.clear();
            }

            // Live only while the shell wrapper's current screen (wrapper
            // +0x14) is still the screen we dressed -- freed heap keeps
            // its vtable, so the RTTI check alone is not enough.
            bool LoadingScreenLive()
            {
                if (!g_LoadingScreen || !g_DiagLabel)
                    return false;
                __try
                {
                    if (g_WrapperGlobalAddr)
                    {
                        void* wrapper = *reinterpret_cast<void**>(
                            static_cast<uintptr_t>(g_WrapperGlobalAddr));
                        if (!wrapper)
                            return false;
                        void* current = *reinterpret_cast<void**>(
                            static_cast<uint8_t*>(wrapper) + 0x14);
                        if (current != g_LoadingScreen)
                            return false;
                    }
                    // Probe only after the wrapper confirmed the screen is
                    // still current, so it never reads a freed object.
                    if (!Hooks::VtableTypeNameMatches(
                        *reinterpret_cast<uintptr_t*>(g_LoadingScreen), ".?AVcUI_Loading@@"))
                        return false;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }
        }

        void InstallMpLoadingScreenIfPossible()
        {
            if (g_Done)
                return;
            g_Done = true;
            if (!Enabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled (OPENSHIM_DISABLE_MP_LOADING_SCREEN)");
                return;
            }
            uint32_t ctor = 0;
            uint32_t layoutAddr = 0;
            const HookEngine::EngineRow rows[] = {
                { "LoadingScreenCtor", &ctor },
                { "UiWidgetLayout", &layoutAddr },
                { "UiPerfShellWrapperGlobal", &g_WrapperGlobalAddr },
            };
            if (!HookEngine::BindEngineRows("MP loading screen", rows) || !ctor || !layoutAddr)
            {
                LogShimA(LogLevel::Warn, kComponent, "LoadingScreenCtor/UiWidgetLayout did not resolve; MP loading layout stays stock");
                return;
            }
            g_Layout = reinterpret_cast<FnUiWidgetLayout>(static_cast<uintptr_t>(layoutAddr));
            // push ebp; mov ebp,esp; push -1 -- instruction-complete, and
            // short on purpose: the full prologue's SEH-handler immediate
            // would spell an engine address as bytes (literal ratchet).
            static constexpr uint8_t kCtorPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            if (!InstallInlineDetour32(g_CtorDetour, ctor,
                                       reinterpret_cast<void*>(&LoadingCtorHook),
                                       sizeof(kCtorPrologue), kCtorPrologue, sizeof(kCtorPrologue),
                                       reinterpret_cast<void* volatile*>(&g_CtorTrampoline)))
            {
                LogShimA(LogLevel::Warn, kComponent, "cUI_Loading ctor detour refused; MP loading layout stays stock");
                return;
            }
            g_Installed = true;
            LogShimA(LogLevel::Info, kComponent, "MP loading screen corners + diagnostics installed");
        }

        void Tick()
        {
            if (!g_Installed)
                return;
            if (!LoadingScreenLive())
            {
                ClearLoadingState();
                return;
            }
            char phase[kTextBufferMax + 1] = {};
            char timeout[kTextBufferMax + 1] = {};
            ReadWidgetText(g_AdditionalInfo, phase, sizeof(phase));
            ReadWidgetText(g_TimeRemaining, timeout, sizeof(timeout));
            // Show only what is known. Stock's countdown widget is empty until
            // the game starts counting, and the handshake has no peer list
            // until the session is in game (it reads 0 for the whole load), so
            // an empty timeout or zero peers is left out rather than shown as
            // "?" / 0. The stock phase text ("Connecting: n of m") already
            // carries the connect progress.
            char text[320] = {};
            int used = 0;
            auto append = [&](const char* part) {
                if (!part[0] || used >= static_cast<int>(sizeof(text)) - 1)
                    return;
                const int w = std::snprintf(text + used, sizeof(text) - used, "%s%s", used ? " | " : "", part);
                if (w > 0)
                    used = (std::min)(used + w, static_cast<int>(sizeof(text)) - 1);
            };
            char part[96] = {};
            if (timeout[0])
            {
                std::snprintf(part, sizeof(part), "Timeout: %s", timeout);
                append(part);
            }
            const int peers = OsVersionHandshake::PeerCount();
            if (peers > 0)
            {
                std::snprintf(part, sizeof(part), "Peers: %d", peers);
                append(part);
            }
            append(phase);
            if (g_DiagText != text)
            {
                g_DiagText = text;
                __try
                {
                    Shell::SetLabelText(g_DiagLabel, text);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ClearLoadingState();
                    LogShimA(LogLevel::Warn, kComponent,
                             "[LOADSCREEN] diagnostics update faulted code=0x%08X; label forgotten",
                             static_cast<uint32_t>(GetExceptionCode()));
                }
            }
        }
    }
}
