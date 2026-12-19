// legacy_cliff_avoidance.cpp -- cliff avoidance as in 1.4 (#1569).
//
// AddCliffForce steers a moving unit away from cliffs and buildings. Since 1.5
// it adds a push for every steep or blocked cell inside the unit's bounding
// box, and Redux halved the cell size, so about four times as many cells push.
// A large unit in a narrow canyon is then held still by its own walls. 1.4 only
// looked at the eight 10 m cells around the unit, whatever its size.
//
// [SinglePlayer] LegacyCliffAvoidance (default 1) replaces the function with the 1.4
// rule (include/legacy_cliff_avoidance.h). Single player only: the stock
// function runs in network games.

#include "legacy_cliff_avoidance_install.h"

#include "legacy_cliff_avoidance.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace LegacyCliff
    {
        namespace
        {
            constexpr const char* kComponent = "LEGACYCLIFF";

            constexpr size_t kPrologueLength = 9; // push ebp; mov ebp,esp; sub esp,174h

            constexpr size_t kPositionableOffset = 0x18;
            constexpr size_t kGetPositionSlot = 3;
            constexpr size_t kVelocityOffset = 0x12C; // world velocity
            constexpr int kMaterialBuilding = 5;
            constexpr float kMaxCoordinate = 1.0e6f; // far beyond any map

            using AddCliffForceFn = void(__cdecl*)(uint8_t* unit, const float* goal, float range, float* force);
            using HeightAtFn = uint32_t(__cdecl*)(int x, int z);
            using CellMaterialFn = int(__cdecl*)(uint32_t cellType);
            using GetPositionFn = const float*(__thiscall*)(void* positionable);

            InlineDetour32 g_Detour;
            AddCliffForceFn g_Original = nullptr;
            HeightAtFn g_HeightAt = nullptr;
            CellMaterialFn g_CellMaterial = nullptr;
            uint8_t** g_CellType = nullptr;
            const int* g_MinX = nullptr;
            const int* g_MaxX = nullptr;
            const int* g_MinZ = nullptr;
            const int* g_MaxZ = nullptr;

            // One 1.4 cell covers two Redux cells each way. Cells that are not
            // wholly on the map never block, as in 1.4.
            bool IsBlocked(int cellX, int cellZ)
            {
                const int x = cellX * 2;
                const int z = cellZ * 2;
                if (x < *g_MinX || z < *g_MinZ || x + 2 > *g_MaxX || z + 2 > *g_MaxZ)
                    return false;

                const int stride = *g_MaxX - *g_MinX;
                const uint8_t* types = *g_CellType;
                for (int dz = 0; dz < 2; ++dz)
                    for (int dx = 0; dx < 2; ++dx)
                        if (g_CellMaterial(types[(z + dz - *g_MinZ) * stride + (x + dx - *g_MinX)]) ==
                            kMaterialBuilding)
                            return true;

                // The far corner of the last cell lies in the next terrain zone,
                // which may not exist.
                const int x1 = x + 2 < *g_MaxX ? x + 2 : x + 1;
                const int z1 = z + 2 < *g_MaxZ ? z + 2 : z + 1;
                const int corner[4] = {
                    static_cast<int>(g_HeightAt(x, z) & 0xFFF),
                    static_cast<int>(g_HeightAt(x1, z) & 0xFFF),
                    static_cast<int>(g_HeightAt(x1, z1) & 0xFFF),
                    static_cast<int>(g_HeightAt(x, z1) & 0xFFF),
                };
                return IsSteep(corner);
            }

            void __cdecl AddCliffForceHook(uint8_t* unit, const float* goal, float range, float* force)
            {
                if (!Hooks::IsSinglePlayerSession() || *g_CellType == nullptr)
                {
                    g_Original(unit, goal, range, force);
                    return;
                }
                void* positionable = unit + kPositionableOffset;
                const auto getPosition = (*reinterpret_cast<GetPositionFn**>(positionable))[kGetPositionSlot];
                const float* position = getPosition(positionable);
                const float x = position[0];
                const float z = position[2];
                // False for NaN too; keeps the cell arithmetic in range.
                if (!(std::fabs(x) < kMaxCoordinate && std::fabs(z) < kMaxCoordinate))
                {
                    g_Original(unit, goal, range, force);
                    return;
                }
                const float* velocity = reinterpret_cast<const float*>(unit + kVelocityOffset);

                const int cellX = static_cast<int>(std::floor(x / kCellSize));
                const int cellZ = static_cast<int>(std::floor(z / kCellSize));
                const int dominant = DominantDirection(goal[0] - x, goal[2] - z);
                const uint32_t blocked = BlockedMask(dominant, cellX, cellZ, IsBlocked);

                const Push push = ComputePush(blocked, dominant, range, x, z, cellX, cellZ, velocity[0], velocity[2]);
                if (push.replace)
                {
                    force[0] = push.x;
                    force[1] = 0.0f;
                    force[2] = push.z;
                }
                else
                {
                    force[0] += push.x;
                    force[2] += push.z;
                }
            }
        }

        void InstallLegacyCliffAvoidanceIfPossible()
        {
            static std::atomic<bool> s_done{ false };
            if (s_done.exchange(true))
                return;
            // On unless the ini says 0 (absent key = on).
            bool enabled = true;
            TryGetUserConfigBool(Hooks::kUserConfigSinglePlayerSection, "LegacyCliffAvoidance", enabled);
            if (!enabled)
                return;

            uint32_t site = 0;
            uint32_t heightAt = 0;
            uint32_t cellMaterial = 0;
            const HookEngine::EngineRow rows[] = {
                { "AddCliffForce", &site },
                { "TerrainHeightAt", &heightAt },
                { "CellMaterial", &cellMaterial },
            };
            if (!HookEngine::BindEngineRows("LegacyCliffAvoidance", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "engine rows failed their byte guard; leaving stock");
                return;
            }
            const uint32_t cellType = HookEngine::ResolveNamedAddress("PathBlock::CellType");
            const uint32_t minX = HookEngine::ResolveNamedAddress("PathBlock::GridMinX");
            const uint32_t maxX = HookEngine::ResolveNamedAddress("PathBlock::GridMaxX");
            const uint32_t minZ = HookEngine::ResolveNamedAddress("PathBlock::GridMinZ");
            const uint32_t maxZ = HookEngine::ResolveNamedAddress("PathBlock::GridMaxZ");
            if (!cellType || !minX || !maxX || !minZ || !maxZ)
            {
                LogShimA(LogLevel::Warn, kComponent, "path grid not resolved; leaving stock");
                return;
            }
            g_HeightAt = reinterpret_cast<HeightAtFn>(heightAt);
            g_CellMaterial = reinterpret_cast<CellMaterialFn>(cellMaterial);
            g_CellType = reinterpret_cast<uint8_t**>(cellType);
            g_MinX = reinterpret_cast<const int*>(minX);
            g_MaxX = reinterpret_cast<const int*>(maxX);
            g_MinZ = reinterpret_cast<const int*>(minZ);
            g_MaxZ = reinterpret_cast<const int*>(maxZ);

            // The row's byte guard has just confirmed these bytes.
            uint8_t prologue[kPrologueLength];
            std::memcpy(prologue, reinterpret_cast<const void*>(site), sizeof(prologue));
            const bool ok = InstallInlineDetour32(g_Detour, site, reinterpret_cast<void*>(&AddCliffForceHook),
                                                  sizeof(prologue), prologue, sizeof(prologue),
                                                  PublishTrampolineSlot(g_Original));
            LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "AddCliffForce 0x%08X %s (single player only)",
                     site, ok ? "replaced with the 1.4 rule" : "could not be hooked");
        }
    }
}
