// sun_flare_occlusion.cpp
// BZR Open Shim - soft occlusion for the sun lens flare (visual only).
//
// LensFlare::Render (0x004F95D0, vtable slot +0x24) submits two hardware
// occlusion queries over a small screen box centred on the sun ("QueryArea"
// without depth test, "QueryVisible" with it). The listener stores the visible
// pixel count at this+0x48 and 1/area at this+0x4C, so px * scale is the
// visible fraction 0..1 that scales the six flare sprites' alpha and the sun's
// ScreenFlash contribution. Live trace (GOG misn03): px=100 scale=0.01.
//
// Two problems with how that fraction behaves:
//   - The box half-size is the projected 0.00436 rad (0.25 deg) constant at
//     0x008A24DC, about 10x10 px at 1600x900, far smaller than the drawn sun
//     glow. The flare only fades while the sun's very centre crosses an edge.
//   - The fraction is used raw each frame, so a unit or tree crossing the sun
//     strobes the rings.
//
// With [Display] SunFlareSoftOcclusion = 1 (default 0, restart required):
//   - the one instruction that loads that constant (mulss at 0x004F97BB) is
//     repointed to our own float, kQueryBoxScale times larger, so the query
//     box covers the bright sun core;
//   - Render is wrapped through its vtable slot: the wrapper exponentially
//     smooths this+0x48 (tau kSmoothingSeconds) for the stock call and puts the
//     raw value back afterwards, so the query listener's own bookkeeping never
//     sees the smoothed count.
// Off installs nothing. The flare is drawn only from what the player's own
// camera sees, so the option is not gated in multiplayer.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include "sun_flare_occlusion_policy.h"

#include <Windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr float kStockQueryHalfSizeRad = 0.00436332f;
            constexpr float kQueryBoxScale = 3.0f;
            using SunFlareOcclusion::kSmoothingSeconds;
            constexpr uintptr_t kVisiblePixelsOffset = 0x48;
            constexpr uintptr_t kScaleOffset = 0x4C; // float, 1 / query area

            // mulss xmm0,[disp32] -- the operand is 4 bytes in.
            constexpr uint32_t kQueryLoadOperandOffset = 4;

            using FnLensFlareRender = void(__fastcall*)(void* self, void* edx);

            // The repointed mulss reads this; it must outlive the process.
            float g_QueryHalfSizeRad = kStockQueryHalfSizeRad * kQueryBoxScale;

            FnLensFlareRender g_StockRender = nullptr;
            bool g_ConfigInitialized = false;
            bool g_Installed = false;

            double g_Smoothed = 0.0;
            LARGE_INTEGER g_LastTick{};
            bool g_HaveLast = false;

            double SecondsSince(const LARGE_INTEGER& now, const LARGE_INTEGER& then)
            {
                static LARGE_INTEGER freq{};
                if (freq.QuadPart == 0)
                    QueryPerformanceFrequency(&freq);
                return static_cast<double>(now.QuadPart - then.QuadPart) /
                       static_cast<double>(freq.QuadPart);
            }

            int ReadInt(uintptr_t address, bool& ok)
            {
                int value = 0;
                __try
                {
                    value = *reinterpret_cast<volatile int*>(address);
                    ok = true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = false;
                }
                return value;
            }

            void WriteInt(uintptr_t address, int value)
            {
                __try
                {
                    *reinterpret_cast<volatile int*>(address) = value;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // 1/scale, or 0 when the scale is not a usable positive value.
            int QueryArea(void* self)
            {
                float scale = 0.0f;
                __try
                {
                    scale = *reinterpret_cast<volatile float*>(reinterpret_cast<uintptr_t>(self) + kScaleOffset);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
                if (!(scale > 0.0f) || !std::isfinite(scale))
                    return 0;
                const double area = 1.0 / static_cast<double>(scale);
                return area < 1.0 || area > 1.0e8 ? 0 : static_cast<int>(std::floor(area + 1e-3));
            }

            void __fastcall LensFlareRenderHook(void* self, void* edx)
            {
                const uintptr_t pixelsAddr = reinterpret_cast<uintptr_t>(self) + kVisiblePixelsOffset;
                bool ok = false;
                const int raw = self ? ReadInt(pixelsAddr, ok) : 0;
                if (!ok)
                {
                    g_StockRender(self, edx);
                    return;
                }

                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                const double dt = g_HaveLast ? SecondsSince(now, g_LastTick) : 0.0;
                const SunFlareOcclusion::SmoothResult step =
                    SunFlareOcclusion::Smooth(g_Smoothed, raw, dt, g_HaveLast, QueryArea(self));
                g_LastTick = now;
                g_HaveLast = true;
                g_Smoothed = step.smoothed;
                const int smoothed = step.pixels;

                WriteInt(pixelsAddr, smoothed);
                g_StockRender(self, edx);

                // Put the raw count back unless something wrote a new one during
                // the call.
                bool stillOk = false;
                if (ReadInt(pixelsAddr, stillOk) == smoothed && stillOk)
                    WriteInt(pixelsAddr, raw);
            }

            bool Install()
            {
                uint32_t vtableSlot = 0;
                uint32_t queryLoad = 0;
                const HookEngine::EngineRow rows[] = {
                    { "LensFlareRenderVtableSlot", &vtableSlot },
                    { "LensFlareQueryHalfSizeLoad", &queryLoad },
                };
                if (!HookEngine::BindEngineRows("Sun flare soft occlusion", rows))
                    return false;

                uint32_t stockRender = 0;
                std::memcpy(&stockRender, reinterpret_cast<const void*>(static_cast<uintptr_t>(vtableSlot)),
                            sizeof(stockRender));
                if (stockRender == 0)
                    return false;
                g_StockRender = reinterpret_cast<FnLensFlareRender>(static_cast<uintptr_t>(stockRender));

                const uint32_t newOperand = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_QueryHalfSizeRad));
                const uintptr_t operandAddr = static_cast<uintptr_t>(queryLoad) + kQueryLoadOperandOffset;

                const uint32_t hook = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&LensFlareRenderHook));
                if (!WritePatchBytes(vtableSlot, reinterpret_cast<const uint8_t*>(&hook), sizeof(hook)))
                    return false;
                if (!WritePatchBytes(operandAddr, reinterpret_cast<const uint8_t*>(&newOperand), sizeof(newOperand)))
                {
                    // Fail closed: the smoothing alone is still correct, but
                    // keep the feature all-or-nothing so the log stays simple.
                    WritePatchBytes(vtableSlot, reinterpret_cast<const uint8_t*>(&stockRender), sizeof(stockRender));
                    return false;
                }
                return true;
            }
        }

        void InitializeSunFlareOcclusionConfig()
        {
            if (g_ConfigInitialized)
                return;
            g_ConfigInitialized = true;

            bool enabled = false;
            if (!TryGetUserConfigBool(kUserConfigDisplaySection, "SunFlareSoftOcclusion", enabled) || !enabled)
                return;

            g_Installed = Install();
            if (g_Installed)
                Log(L"[SUNFLARE] soft occlusion installed (query box x%.1f, smoothing %.0f ms)\n",
                    static_cast<double>(kQueryBoxScale), kSmoothingSeconds * 1000.0);
            else
                Log(L"[SUNFLARE] soft occlusion unavailable on this build; stock flare kept\n");
        }
    }
}
