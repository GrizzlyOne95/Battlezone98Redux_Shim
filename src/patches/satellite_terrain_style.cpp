// satellite_terrain_style.cpp
// BZR Open Shim - satellite view terrain look ([Display] SatelliteTerrainStyle, #1106).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Satellite is the main camera moved overhead: view mode [0x008EAAD8] == 3.
// Statically traced against GOG Redux 2.2.301:
//  - Submit_Terrain_Mesh 0x00780C70, cdecl(CAMERA*): in mode 3 it calls the
//    satellite line grid 0x00782C20 (every 2nd vertex, 32-shade palettes) at
//    0x00780D32. With the SITE camera flag [0x009454BC] set it calls the
//    full-density grid 0x007829B0 instead (0x00780D69) and sets the hide flag
//    [0x02CD9980]. Both grids are cdecl(CAMERA*). 0x007829B0 colours each cell
//    from the 256-entry RGB table 0x02CD9140 (r,g,b bytes; read at 0x00782AF8),
//    indexed by terrain material.
//  - The frame render 0x00682540, at 0x006831D3: if mode == 3, mode == 9,
//    [0x02CD9980] or [0x009454AC], it hides the Ogre terrain (0x0077C5F0(6),
//    0x006864F0(0)); otherwise it shows it (0x0077C5F0(7), 0x006864F0(1)).
//
// Styles (display only: terrain the player already sees, so no MP gate):
//  0 stock: untouched (the redirect, if installed, calls the stock grid).
//  1 dense: the SITE grid with one dull-green colour (the table is swapped
//    for the call and put back), so every grid vertex is drawn. Single
//    colour: no brightness shading and no alternate palette, unlike stock.
//    Capacity: both grids write one 12-byte vertex per grid point into the
//    scratch malloc(0x400000) at [0x02CECF70] (0x00618D96) with no bounds
//    check. In mode 3 the cell range (0x00780FF0) is the camera's ground
//    footprint clamped to +/- [0x02CE99C8] (3000 m in satellite, from
//    0x008F05F0) x cells/metre, so the dense count can pass ~349k points at
//    wide zoom. The thunk asks 0x00780FF0 for the same range first and draws
//    the stock grid instead when (x1-x0+1)*(z1-z0+1)*12 would not fit.
//  2 shaded: the render compare's `3` becomes a mode that never exists, so
//    satellite takes the shaded-terrain branch, and the redirect draws no
//    lines. It also clears [0x02CD9980] (as Submit_Terrain_Mesh's normal
//    camera path 0x00780D8B -> 0x00782EE0 does) so a SITE frame just before
//    cannot leave the Ogre terrain hidden.
#include "satellite_terrain_style.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim::SatelliteTerrain
{
    namespace
    {
        constexpr const char* kComponent = "satterrain";
        constexpr size_t kGridCallOffset = 0xD;      // E8 rel32 -> 0x00782C20
        constexpr size_t kSiteCallOffset = 0x16;     // E8 rel32 -> 0x007829B0
        constexpr size_t kSiteHideFlagOffset = 0x2A; // mov [0x02CD9980],1 operand
        constexpr size_t kRenderModeImmOffset = 6;   // cmp [mode],3 immediate
        constexpr size_t kColorTableOffset = 5;      // add ecx,0x02CD9140 operand
        constexpr uint8_t kStockSatelliteMode = 3;
        constexpr uint8_t kNoSuchMode = 0x7F;
        constexpr size_t kColorEntries = 256;
        // Dull green, like an old vector display at low brightness.
        constexpr uint8_t kDenseRgb[3] = { 0x2E, 0x66, 0x34 };

        constexpr size_t kBoundsCallOffset = 0x14;   // E8 rel32 -> 0x00780FF0
        constexpr size_t kScratchSizeOffset = 1;     // push 0x400000 immediate
        constexpr uint32_t kVertexBytes = 12;        // x, height, z floats (0x007825E0)

        using FnBuilder = void(__cdecl*)(void* camera);
        // cdecl(camera, &x0, &z0, &x1, &z1): the grid-cell range both builders loop.
        using FnBounds = void(__cdecl*)(void* camera, int* x0, int* z0, int* x1, int* z1);

        FnBounds g_Bounds = nullptr;
        uint64_t g_ScratchBytes = 0;
        uint64_t g_PeakDense = 0;  // largest dense point count seen (for the log)
        bool g_OverflowLogged = false;

        int g_Style = 0;
        int g_LoggedStyle = -1;
        int g_BindState = 0; // 0 untried, 1 bound + redirected, -1 failed
        FnBuilder g_SatelliteGrid = nullptr;
        FnBuilder g_SiteGrid = nullptr;
        volatile uint32_t* g_HideFlag = nullptr;
        uint8_t* g_RenderModeImm = nullptr;
        uint8_t* g_ColorTable = nullptr;
        uint8_t g_SavedColors[kColorEntries * 3];
        uint8_t g_DenseColors[kColorEntries * 3];

        // Same cell range the SITE grid loops (0x007829B0: z0..z1 by x0..x1,
        // one vertex each, written from index 0 since Submit_Terrain_Mesh
        // zeroes the counter first). False: the scratch would overflow.
        bool DenseFits(void* camera)
        {
            int x0 = 0, z0 = 0, x1 = -1, z1 = -1;
            g_Bounds(camera, &x0, &z0, &x1, &z1);
            const int64_t w = static_cast<int64_t>(x1) - x0 + 1;
            const int64_t h = static_cast<int64_t>(z1) - z0 + 1;
            const uint64_t points = (w > 0 && h > 0) ? static_cast<uint64_t>(w * h) : 0;
            const bool fits = points * kVertexBytes <= g_ScratchBytes;
            if (points > g_PeakDense + g_PeakDense / 8)
            {
                g_PeakDense = points;
                LogShimA(LogLevel::Info, kComponent,
                         "[SATTERRAIN] dense peak %llu points (%llu bytes of %llu)",
                         points, points * kVertexBytes, g_ScratchBytes);
            }
            if (!fits && !g_OverflowLogged)
            {
                g_OverflowLogged = true;
                LogShimA(LogLevel::Warn, kComponent,
                         "[SATTERRAIN] dense grid needs %llu points, over the %llu-byte scratch; "
                         "drawing the stock grid while that lasts",
                         points, g_ScratchBytes);
            }
            return fits;
        }

        void __cdecl TerrainGridThunk(void* camera)
        {
            switch (g_Style)
            {
            case 1:
                if (!DenseFits(camera))
                {
                    g_SatelliteGrid(camera);
                    return;
                }
                std::memcpy(g_SavedColors, g_ColorTable, sizeof(g_SavedColors));
                std::memcpy(g_ColorTable, g_DenseColors, sizeof(g_DenseColors));
                g_SiteGrid(camera);
                std::memcpy(g_ColorTable, g_SavedColors, sizeof(g_SavedColors));
                return;
            case 2:
                *g_HideFlag = 0;
                return;
            default:
                g_SatelliteGrid(camera);
                return;
            }
        }

        uint32_t Rel32Target(uint32_t call)
        {
            return call + 5 + *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(call) + 1);
        }

        bool WriteCodeByte(uint8_t* at, uint8_t value)
        {
            if (*at == value)
                return true;
            DWORD old = 0;
            if (!VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old))
                return false;
            *at = value;
            DWORD ignored = 0;
            VirtualProtect(at, 1, old, &ignored);
            FlushInstructionCache(GetCurrentProcess(), at, 1);
            return true;
        }

        bool Bind()
        {
            if (g_BindState != 0)
                return g_BindState > 0;
            g_BindState = -1;
            uint32_t grid = 0, site = 0, render = 0, color = 0, bounds = 0, scratch = 0;
            const HookEngine::EngineRow rows[] = {
                { "SatelliteTerrainGridCall", &grid },
                { "SatelliteTerrainSiteBranch", &site },
                { "SatelliteTerrainRenderModeCmp", &render },
                { "SatelliteTerrainSiteColorLoad", &color },
                { "SatelliteTerrainSiteBoundsCall", &bounds },
                { "SatelliteTerrainScratchAlloc", &scratch },
            };
            if (!HookEngine::BindEngineRows("Satellite terrain style", rows))
            {
                Hooks::MarkOptionHookFailed("SatelliteTerrainStyle",
                    "Unavailable: Satellite terrain did not hook on this game build (see openshim.log).");
                return false;
            }
            const uint32_t gridCall = grid + kGridCallOffset;
            g_SatelliteGrid = reinterpret_cast<FnBuilder>(static_cast<uintptr_t>(Rel32Target(gridCall)));
            g_SiteGrid = reinterpret_cast<FnBuilder>(static_cast<uintptr_t>(Rel32Target(site + kSiteCallOffset)));
            g_HideFlag = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(
                *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(site) + kSiteHideFlagOffset)));
            g_RenderModeImm = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(render) + kRenderModeImmOffset);
            g_ColorTable = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(
                *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(color) + kColorTableOffset)));
            g_Bounds = reinterpret_cast<FnBounds>(static_cast<uintptr_t>(Rel32Target(bounds + kBoundsCallOffset)));
            g_ScratchBytes = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(scratch) + kScratchSizeOffset);
            for (size_t i = 0; i < kColorEntries; ++i)
                std::memcpy(g_DenseColors + i * 3, kDenseRgb, 3);
            if (!Hooks::RedirectCallTarget(gridCall, reinterpret_cast<uintptr_t>(g_SatelliteGrid),
                                           reinterpret_cast<uintptr_t>(&TerrainGridThunk)))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[SATTERRAIN] stands down: call at 0x%08X not redirected", gridCall);
                Hooks::MarkOptionHookFailed("SatelliteTerrainStyle",
                    "Unavailable: Satellite terrain did not hook on this game build (see openshim.log).");
                return false;
            }
            g_BindState = 1;
            LogShimA(LogLevel::Info, kComponent,
                     "[SATTERRAIN] installed: grid call 0x%08X, SITE grid 0x%08X, render cmp 0x%08X, "
                     "bounds 0x%08X, scratch %llu bytes",
                     gridCall, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_SiteGrid)),
                     static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_RenderModeImm)),
                     static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_Bounds)), g_ScratchBytes);
            return true;
        }

        int ReadStyle()
        {
            std::string value;
            if (!TryGetUserConfigString("Display", "SatelliteTerrainStyle", value))
                return 0;
            value = TrimAsciiCopy(value);
            if (value == "1")
                return 1;
            if (value == "2")
                return 2;
            return 0;
        }

        void Apply(int style)
        {
            if (style != 0 && !Bind())
                style = 0;
            if (g_BindState > 0 &&
                !WriteCodeByte(g_RenderModeImm, style == 2 ? kNoSuchMode : kStockSatelliteMode))
            {
                // Keep the style in step with the byte that is really there:
                // shaded while it still reads kNoSuchMode, else not shaded.
                const int kept = *g_RenderModeImm == kNoSuchMode ? 2 : (style == 2 ? 0 : style);
                LogShimA(LogLevel::Warn, kComponent,
                         "[SATTERRAIN] could not write the render compare at 0x%08X; style %d kept as %d",
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_RenderModeImm)), style, kept);
                style = kept;
            }
            g_Style = style;
            if (style != g_LoggedStyle)
            {
                g_LoggedStyle = style;
                LogShimA(LogLevel::Info, kComponent, "[SATTERRAIN] style %d (%s)", style,
                         style == 1 ? "dense" : style == 2 ? "shaded" : "stock");
            }
        }
    }

    void Initialize()
    {
        Apply(ReadStyle());
    }

    void ReloadConfig()
    {
        Apply(ReadStyle());
    }
}
