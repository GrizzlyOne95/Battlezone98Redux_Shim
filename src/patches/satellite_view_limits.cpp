// satellite_view_limits.cpp
// BZR Open Shim - satellite view limits (max zoom-out and pan speed,
// SinglePlayer tier), split out of bzr_hooks.cpp. Its baselines are parsed
// by InitializeGlobalImprovementConfig there.
#include "bzr_hooks.h"
#include "coop_gameplay_gate.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        // --- Satellite view limits ---------------------------------------------
        //
        // Traced statically against the shipped GOG v2.2.301 executable. The two
        // zoom bounds are identified by the comparisons that enforce them in the
        // zoom step 0x00587B90:
        //   0x00587E68  comiss xmm0(zoom),[0x008723F4] -> clamp to MAXIMUM 8.0
        //   0x00587EBA  movss xmm0,[0x00872400]; comiss xmm0,[sat+0x40]
        //               -> clamp to MINIMUM 2.0
        // The zoom (OverView +0x40, default 4.0) is a magnification: '+' raises
        // it, '-' lowers it, and the edge-pan speed divides by it. So the
        // MINIMUM is the furthest the view pulls out, and that is the bound
        // SatelliteZoomOut moves. (Before this fix it raised the maximum,
        // which let the player zoom further IN.)
        // The minimum sits in .rdata (0x00869000 + 0x7D218), mapped read-only,
        // so every write needs VirtualProtect. Pan speed at 0x009C91D0 is
        // ordinary .data and needs no such dance.
        //
        // Expressed as multipliers of whatever the build ships rather than as
        // absolute distances, so the setting keeps its meaning if a future patch
        // retunes the stock values.
        //
        // Gated to single player: a shim player who can pull further out than a
        // stock peer sees more of the map, which is the same reasoning that
        // keeps SatelliteVisibilityFix single-player only.
        //
        // Both written globals are taken from the operands of instructions
        // that read them -- the movss in the zoom clamp above and the movss
        // in the pan step -- whose rows' guards prove the opcodes, so neither
        // is ever a bare address into .rdata.
        static uintptr_t g_SatelliteMinZoomAddr = 0;
        static uintptr_t g_SatellitePanSpeedAddr = 0;

        static bool SatelliteViewAddressesBound()
        {
            static const bool bound = [] {
                uint32_t minZoomLoad = 0;
                uint32_t panSpeedLoad = 0;
                const HookEngine::EngineRow rows[] = {
                    { "SatelliteMinZoomLoad", &minZoomLoad },    // movss xmm0,[m32]
                    { "SatellitePanSpeedLoad", &panSpeedLoad },  // movss xmm0,[m32]
                };
                if (!HookEngine::BindEngineRows("Satellite view limits", rows))
                {
                    MarkOptionHookFailed("SatelliteZoomOut", "Unavailable: Satellite zoom-out did not hook on this game build (see openshim.log).");
                    MarkOptionHookFailed("SatellitePanSpeed", "Unavailable: Satellite pan speed did not hook on this game build (see openshim.log).");
                    return false;
                }
                g_SatelliteMinZoomAddr = *reinterpret_cast<const uint32_t*>(minZoomLoad + 4);
                g_SatellitePanSpeedAddr = *reinterpret_cast<const uint32_t*>(panSpeedLoad + 4);
                return true;
            }();
            return bound;
        }
        constexpr float kSatelliteMultiplierMin = 0.25f;
        constexpr float kSatelliteMultiplierMax = 8.0f;

        float g_SatelliteZoomOutMultiplier = 1.0f;
        float g_SatelliteZoomOutMultiplierBaseline = 1.0f;
        float g_SatellitePanSpeedMultiplier = 1.0f;
        float g_SatellitePanSpeedMultiplierBaseline = 1.0f;
        static float g_SatelliteStockMinZoom = 0.0f;
        static float g_SatelliteStockPanSpeed = 0.0f;
        static bool g_SatelliteStockCaptured = false;
        static bool g_SatelliteApplied = false;
        static bool g_SatelliteWriteFailureLogged = false;

        float ClampSatelliteMultiplier(float value)
        {
            if (!std::isfinite(value) || value <= 0.0f)
                return 1.0f;
            return (std::clamp)(value, kSatelliteMultiplierMin, kSatelliteMultiplierMax);
        }

        // Writes a float into a page the loader mapped read-only (.rdata).
        static bool WriteReadOnlyFloat(uintptr_t address, float value)
        {
            auto* target = reinterpret_cast<uint8_t*>(address);
            DWORD oldProtect = 0;
            if (!VirtualProtect(target, sizeof(float), PAGE_READWRITE, &oldProtect))
                return false;
            bool ok = true;
            __try
            {
                *reinterpret_cast<float*>(target) = value;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            DWORD restoreProtect = 0;
            VirtualProtect(target, sizeof(float), oldProtect, &restoreProtect);
            return ok;
        }

        // Snapshot the shipped values before anything writes over them, so the
        // multipliers always compose against stock rather than against whatever
        // was applied last.
        static bool TryCaptureSatelliteStockValues()
        {
            if (g_SatelliteStockCaptured)
                return true;

            __try
            {
                const float minZoom = *reinterpret_cast<const float*>(g_SatelliteMinZoomAddr);
                const float panSpeed = *reinterpret_cast<const float*>(g_SatellitePanSpeedAddr);
                if (!std::isfinite(minZoom) || minZoom <= 0.0f ||
                    !std::isfinite(panSpeed) || panSpeed <= 0.0f)
                {
                    return false;
                }
                g_SatelliteStockMinZoom = minZoom;
                g_SatelliteStockPanSpeed = panSpeed;
                g_SatelliteStockCaptured = true;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void RefreshSatelliteViewState()
        {
            // Camera only: co-op follows each player's own ini.
            const bool singlePlayer = CoopGameplay::LocalAllowed();
            const float zoomOut =
                singlePlayer ? ClampSatelliteMultiplier(g_SatelliteZoomOutMultiplier) : 1.0f;
            const float panSpeed =
                singlePlayer ? ClampSatelliteMultiplier(g_SatellitePanSpeedMultiplier) : 1.0f;

            const bool wantStock =
                std::fabs(zoomOut - 1.0f) < 0.001f && std::fabs(panSpeed - 1.0f) < 0.001f;

            // Never touch the globals just to write their own stock values back:
            // until something has actually been applied there is nothing to undo.
            if (wantStock && !g_SatelliteApplied)
                return;
            if (!SatelliteViewAddressesBound())
                return;
            if (!TryCaptureSatelliteStockValues())
                return;

            // Only the minimum moves. Lowering it lets the player pull further
            // out (zoomOut 2 halves the floor); the maximum stays stock so the
            // closest zoom is unchanged.
            bool ok = WriteReadOnlyFloat(g_SatelliteMinZoomAddr,
                                         g_SatelliteStockMinZoom / zoomOut);
            __try
            {
                *reinterpret_cast<float*>(g_SatellitePanSpeedAddr) =
                    g_SatelliteStockPanSpeed * panSpeed;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }

            if (!ok)
            {
                if (!g_SatelliteWriteFailureLogged)
                {
                    g_SatelliteWriteFailureLogged = true;
                    Log(L"[SATELLITE] Could not write view limits at 0x%08X / 0x%08X\n",
                        static_cast<uint32_t>(g_SatelliteMinZoomAddr),
                        static_cast<uint32_t>(g_SatellitePanSpeedAddr));
                    MarkOptionHookFailed("SatelliteZoomOut", "Unavailable: Satellite zoom-out did not hook on this game build (see openshim.log).");
                    MarkOptionHookFailed("SatellitePanSpeed", "Unavailable: Satellite pan speed did not hook on this game build (see openshim.log).");
                }
                return;
            }

            if (g_SatelliteApplied == wantStock)
                Log(L"[SATELLITE] view limits min zoom %.2f (stock %.2f, widest view), pan speed x%.2f\n",
                    g_SatelliteStockMinZoom / zoomOut, g_SatelliteStockMinZoom, panSpeed);
            g_SatelliteApplied = !wantStock;
        }

        void RevertSatelliteViewToBaseline()
        {
            g_SatelliteZoomOutMultiplier = g_SatelliteZoomOutMultiplierBaseline;
            g_SatellitePanSpeedMultiplier = g_SatellitePanSpeedMultiplierBaseline;
            RefreshSatelliteViewState();
        }
    }
}
