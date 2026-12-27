// intro_radar_grid.cpp
// BZR Open Shim - the terrain mesh on the 1998 intro dash's radar dish
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Called from the HudPaletteGridCall adapter in hud_palette.cpp, in place of
// the stock grid submitter, while the dash is up. No hook of its own: it reads
// the radar the stock code has just set up and submits line strips through the
// stock strip function. Anything unexpected returns false, and the caller
// draws the stock grid.
#include "intro_radar_grid.h"

#include "hook_engine.h"
#include "intro_cockpit_policy.h"
#include "intro_radar_grid_policy.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstring>
#include <vector>

namespace BZROpenShim::Hooks { bool IsSinglePlayerSession(); }

namespace BZROpenShim::IntroRadarGrid
{
    namespace
    {
        using HeightCell = const uint16_t*(__cdecl*)(int cellX, int cellZ);
        using LineStrip = void(__cdecl*)(const Pixel*, int count, uint32_t argb);

        uint32_t g_height = 0, g_strip = 0, g_cellSize = 0, g_cellsPerMetre = 0;
        uint32_t g_radius = 0, g_centreX = 0, g_centreY = 0;
        // Render thread only, like the radar itself. The lines are kept while the radar stands still, but no
        // longer than the stock grid is on a slow machine, so changed ground still shows.
        constexpr uint64_t kKeepMs = 200;
        Work g_work;
        Radar g_builtFor;
        uint64_t g_builtAt = 0;
        std::vector<Pixel> g_pixels;
        std::vector<int> g_strips;

        void Build(const Radar& r)
        {
            g_pixels.clear();
            g_strips.clear();
            DrawLines(r, g_work, [](const Pixel* p, int n) {
                g_pixels.insert(g_pixels.end(), p, p + n);
                g_strips.push_back(n);
            });
            g_builtFor = r;
            g_builtAt = GetTickCount64();
        }

        void Submit(uint32_t argb)
        {
            const Pixel* p = g_pixels.data();
            for (const int n : g_strips) { reinterpret_cast<LineStrip>(g_strip)(p, n, argb); p += n; }
        }

        bool Bound()
        {
            static const bool bound = [] {
                const HookEngine::EngineRow rows[] = {
                    {"RadarTerrainHeightCell", &g_height}, {"HudLineStrip", &g_strip},
                    {"TerrainCellSize", &g_cellSize}, {"TerrainCellsPerMetre", &g_cellsPerMetre},
                    {"RadarProjRadius", &g_radius}, {"RadarProjCentreX", &g_centreX}, {"RadarProjCentreY", &g_centreY},
                };
                return HookEngine::BindEngineRows("Intro dash radar terrain", rows);
            }();
            return bound;
        }

        // The grid block sits inside the radar object; the builder keeps what it built from in front of it.
        bool ReadRadar(const uint8_t* grid, Radar& r)
        {
            const uint8_t* radar = grid - 0x74;
            r.range = *reinterpret_cast<const float*>(radar + 0x10);
            for (int i = 0; i < 3; ++i) r.eye[i] = *reinterpret_cast<const float*>(radar + 0x20 + 4 * i);
            for (int i = 0; i < 9; ++i) r.axes[i] = *reinterpret_cast<const float*>(radar + 0x30 + 4 * i);
            r.cellSize = *reinterpret_cast<const float*>(g_cellSize);
            r.cellsPerMetre = *reinterpret_cast<const float*>(g_cellsPerMetre);
            r.radius = static_cast<float>(*reinterpret_cast<const int*>(g_radius));
            r.centreX = static_cast<float>(*reinterpret_cast<const int*>(g_centreX));
            r.centreY = static_cast<float>(*reinterpret_cast<const int*>(g_centreY));
            r.halfWidth = r.radius * kDishFill;
            r.halfHeight = r.halfWidth * static_cast<float>(IntroCockpitPolicy::kDishHalfHeight / IntroCockpitPolicy::kDishRadius);
            // The stock grid says where its own first line is. If ours would start elsewhere, the layout is not what we think.
            return Usable(r) &&
                StockStart(r, 0) == *reinterpret_cast<const int*>(grid + 0x20008) &&
                StockStart(r, 2) == *reinterpret_cast<const int*>(grid + 0x2000C);
        }

        bool DrawGuarded(const uint8_t* grid, uint32_t argb)
        {
            Radar r;
            __try
            {
                if (!ReadRadar(grid, r)) return false;
                if (r.centreX < 0) return true;    // static on the dish: the radar is off screen
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            if (g_builtAt && GetTickCount64() - g_builtAt < kKeepMs && !std::memcmp(&r, &g_builtFor, sizeof r)) { Submit(argb); return true; }
            const auto height = [](int x, int z) {
                const uint16_t* cell = reinterpret_cast<HeightCell>(g_height)(x, z);
                return static_cast<float>(*cell & 0x0FFF) * 0.1f;
            };
            __try { if (!Project(r, g_work, height)) return false; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            Build(r);
            Submit(argb);
            return true;
        }
    }

    bool Draw(const void* grid, uint32_t argb)
    {
        // It shows ground past the radar's range, which other players do not see: single player only.
        if (!grid || !Hooks::IsSinglePlayerSession() || !Bound()) return false;
        const bool drawn = DrawGuarded(static_cast<const uint8_t*>(grid), argb);
        static int logged = -1;
        if (logged != static_cast<int>(drawn))
        {
            logged = drawn;
            LogShimA(drawn ? LogLevel::Info : LogLevel::Warn, "intro-cockpit",
                drawn ? "[INTRO] radar terrain fills the dish" : "[INTRO] radar layout not recognised; stock terrain grid stays");
        }
        return drawn;
    }
}
