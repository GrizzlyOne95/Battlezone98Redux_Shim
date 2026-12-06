// failed_mesh_retry.cpp -- retry a mesh that failed to load at most every 5 s
// instead of every frame.
//
// Site: the render-node sync FUN_00680BD0 (void __cdecl(renderData*); only
// caller GameObject::UpdatePosition 0x004DB498) checks renderData+0x98 (the
// SceneNode). While it is null and the name byte at renderData+0x74 is set,
// it calls FUN_0067F480 (`push ecx; call rel32; add esp,4` at row
// RenderNodeSyncCreateCall), which builds "%.*s.mesh" (precision 10) from
// +0x74 and calls SceneManager::createEntity. When the mesh names a material
// that does not exist, createEntity throws, FUN_0067F480 catches it and logs
// "could not load <name>.mesh" (catch at 0x0067F582), and +0x98 stays null,
// so the next sync tries again: about 3 times a frame for the rest of the
// match (84,524 attempts in 8 minutes of a community game), each a C++
// exception through Ogre plus a flushed line in BZLogger.txt and another in
// the Ogre log. FUN_0067F480 has one other caller, the first build in
// FUN_004E1190; that one is left alone, so every object still gets one
// honest attempt and log line.
//
// Only this rel32 is redirected. The hook calls the stock function unless the
// same mesh name failed less than 5 s ago (rules in
// include/failed_mesh_retry_policy.h). A skipped call leaves the object as a
// failed call does: +0x98 null, and the stock code after the call
// (FUN_006802B0 on the object's owner, then re-reading +0x98/+0x94) runs
// either way.
//
// Multiplayer: this runs in network games too. It changes rendering only:
// the object is invisible whether the build is skipped or fails, and the
// simulation never reads the Ogre entity or node, so peers stay in step.
//
// Thread safety: the sync runs from GameObject::UpdatePosition on the game
// thread, and the mission reset runs on it too; the table is still behind an
// SRWLOCK (never held across the stock call), which costs nothing
// uncontended. The skip path takes no heap; the one log line per name does.
//
// [Fixes] FailedMeshRetryLimit = 0 or OPENSHIM_DISABLE_MESH_RETRY_LIMIT=1
// leaves the call untouched.

#include "failed_mesh_retry_install.h"
#include "failed_mesh_retry_policy.h"

#include "bzr_hooks_internal.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>

namespace BZROpenShim
{
    namespace FailedMeshRetry
    {
        namespace
        {
            constexpr const char* kComponent = "MESHRETRY";
            constexpr uint32_t kNameOffset = 0x74;
            constexpr uint32_t kNodeOffset = 0x98;

            using FnCreateRender = void(__cdecl*)(void* renderData);

            std::atomic<bool> g_Done{ false };
            FnCreateRender g_Stock = nullptr;

            SRWLOCK g_Lock = SRWLOCK_INIT;
            FailureTable g_Table;
            volatile LONG g_Skipped = 0;

            void __cdecl CreateRenderHook(void* renderData)
            {
                const uint8_t* rd = static_cast<const uint8_t*>(renderData);
                const MeshName name = MakeName(reinterpret_cast<const char*>(rd + kNameOffset));

                AcquireSRWLockExclusive(&g_Lock);
                const Decision d = g_Table.Before(name, GetTickCount64());
                ReleaseSRWLockExclusive(&g_Lock);
                if (!d.call)
                {
                    InterlockedIncrement(&g_Skipped);
                    if (d.firstLimit)
                        LogShimA(LogLevel::Info, kComponent,
                                 "%s.mesh failed to load; retrying at most every %llu s", name.text,
                                 static_cast<unsigned long long>(kRetryIntervalMs / 1000));
                    return;
                }

                g_Stock(renderData);
                const bool loaded = *reinterpret_cast<void* const volatile*>(rd + kNodeOffset) != nullptr;
                AcquireSRWLockExclusive(&g_Lock);
                g_Table.After(name, loaded, GetTickCount64());
                ReleaseSRWLockExclusive(&g_Lock);
            }

            bool IsEnabled()
            {
                bool enabled = true;
                const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_MESH_RETRY_LIMIT", "BZR_DISABLE_MESH_RETRY_LIMIT" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            bool DoInstall()
            {
                uint32_t call = 0, stock = 0;
                const HookEngine::EngineRow rows[] = {
                    { "RenderNodeSyncCreateCall", &call },
                    { "RenderObjectCreate", &stock },
                };
                if (!HookEngine::BindEngineRows("failed mesh retry limit", rows))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "not installed: a byte guard did not match; leaving the stock retry call");
                    return false;
                }
                g_Stock = reinterpret_cast<FnCreateRender>(static_cast<uintptr_t>(stock));
                if (!Hooks::RedirectCallTarget(call, stock, reinterpret_cast<uintptr_t>(&CreateRenderHook)))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "not installed: the call at 0x%08X no longer targets 0x%08X; leaving it", call, stock);
                    return false;
                }
                LogShimA(LogLevel::Info, kComponent,
                         "installed: call 0x%08X -> limiter (stock 0x%08X; a failed mesh retries at most every "
                         "%llu s, %u names)",
                         call, stock, static_cast<unsigned long long>(kRetryIntervalMs / 1000),
                         static_cast<unsigned>(kMaxNames));
                return true;
            }
        }

        void InstallFailedMeshRetryLimitIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent,
                         "disabled ([Fixes] FailedMeshRetryLimit = 0 or OPENSHIM_DISABLE_MESH_RETRY_LIMIT)");
                return;
            }
            DoInstall();
        }

        void ResetMission()
        {
            AcquireSRWLockExclusive(&g_Lock);
            const size_t names = g_Table.Size();
            g_Table.Clear();
            ReleaseSRWLockExclusive(&g_Lock);
            const LONG skipped = InterlockedExchange(&g_Skipped, 0);
            if (names != 0 || skipped != 0)
                LogShimA(LogLevel::Info, kComponent, "mission edge: forgot %u failed mesh name(s); %ld retries skipped",
                         static_cast<unsigned>(names), static_cast<long>(skipped));
        }
    }
}
