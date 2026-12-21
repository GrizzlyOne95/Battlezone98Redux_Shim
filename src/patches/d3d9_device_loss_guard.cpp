// Direct3D 9 device-loss recovery guard: keep duplicate DeviceLost notifications
// from aborting D3D9Device::reset() with an Ogre::ItemIdentityException.
//
// Why: when a D3D9 device enters the lost state, Ogre's D3D9Device::notifyDeviceLost()
// calls D3D9RenderSystem::notifyOnDeviceLost(), which fires the "DeviceLost" event.
// OgreOverlay's OverlaySystem::eventOccurred("DeviceLost") responds by calling
// OverlayManager::_releaseManualHardwareResources(), which calls
// VertexBufferBinding::unsetBinding(0) (and 1) on every initialized
// PanelOverlayElement, BorderPanelOverlayElement and TextAreaOverlayElement without
// clearing mInitialised or checking isBufferBound().
//
// On the next frame, D3D9Device::reset() calls D3D9RenderSystem::notifyOnDeviceLost()
// a second time BEFORE calling IDirect3DDevice9::Reset(). OverlaySystem runs
// _releaseManualHardwareResources() again, unsetBinding(0) throws
// OGRE EXCEPTION(5:ItemIdentityException): Cannot find buffer binding for index 0,
// and the exception unwinds out of D3D9Device::reset() before Reset() is ever
// reached. The device stays lost forever (every ~100 ms attempt throws again),
// "DeviceRestored" never fires, DynamicGeometry context +0xd8 stays 0, and the
// next shell transition spins in Sleep(50) forever (#1688).
//
// What: hook RenderSystem_Direct3D9.dll's D3D9RenderSystem::notifyOnDeviceLost and
// OgreMain.dll's VertexBufferBinding::unsetBinding via their exported 5-byte jump
// thunks (atomic 8-byte compare-exchange, matching d3d11_buffer_restore.cpp so no
// thread suspension occurs during plugin load). While notifyOnDeviceLost is on the
// current thread's call stack, unsetBinding checks VertexBufferBinding::isBufferBound
// first and returns cleanly if the slot is already unbound. Outside D3D9
// notifyOnDeviceLost, unsetBinding forwards untouched to stock OgreMain.
//
// Config: enabled by default; OPENSHIM_DISABLE_D3D9_DEVICE_LOSS_GUARD=1 turns it off.
//
// Open-scene recovery (#1691): the game's three render catches (UI frame 0x007C7340,
// gameplay 0x0068326E / 0x00684D9B) log an Ogre exception and drop the frame. When the
// throw happens inside a viewport render, after D3D9RenderSystem::_beginFrame
// (IDirect3DDevice9::BeginScene) and before _endFrame (EndScene), the D3D9 scene stays
// open and every later BeginScene returns D3DERR_INVALIDCALL: "Error beginning frame:
// Invalid call" each frame and nothing drawn again (seen on the second MP host load,
// when a Modable reload drops mload.png mid-frame). D3D11 has no scene state, so only
// DX9 is affected. The _beginFrame thunk hook below retries once after EndScene when
// the stock call throws and EndScene succeeds (proving a scene was left open). The
// normal path is a single extra call frame. Kill-switch:
// OPENSHIM_DISABLE_D3D9_SCENE_RECOVERY=1.
#include "d3d9_device_loss_guard.h"
#include "bool_token.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <d3d9.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "dx9-recovery";

        constexpr unsigned kDiscoveryAttempts = 600;  // 600 x 100 ms
        constexpr DWORD kDiscoverySleepMs = 100;

        using FnNotifyOnDeviceLost = void(__fastcall*)(void*, void*, void*);
        using FnUnsetBinding = void(__fastcall*)(void*, void*, uint16_t);
        using FnIsBufferBound = bool(__fastcall*)(const void*, void*, uint16_t);

        FnNotifyOnDeviceLost g_RealNotifyOnDeviceLost = nullptr;
        FnUnsetBinding g_RealUnsetBinding = nullptr;
        FnIsBufferBound g_IsBufferBound = nullptr;

        using FnBeginFrame = void(__fastcall*)(void*, void*);
        using FnGetActiveDeviceIfExists = IDirect3DDevice9*(__cdecl*)();
        FnBeginFrame g_RealBeginFrame = nullptr;
        FnGetActiveDeviceIfExists g_GetActiveDeviceIfExists = nullptr;
        std::atomic<uint64_t> g_SceneRecoveries{0};
        bool g_GuardEnabled = true;
        bool g_SceneRecoveryEnabled = true;

        std::atomic<bool> g_Initialized{false};
        std::atomic<uint64_t> g_SkippedCount{0};
        thread_local int t_InNotifyOnDeviceLostDepth = 0;

        struct ThunkSite
        {
            const char* exportName;
            void* hook;
            void** original;
            uint32_t thunk;
            uint8_t bytes[5];
        };

        bool ReadThunk(HMODULE module, ThunkSite& site)
        {
            const auto address = reinterpret_cast<uint32_t>(GetProcAddress(module, site.exportName));
            if (!address || !HookEngine::ReadMemory(address, site.bytes, sizeof(site.bytes)) || site.bytes[0] != 0xE9)
                return false;
            int32_t rel = 0;
            std::memcpy(&rel, site.bytes + 1, sizeof(rel));
            site.thunk = address;
            *site.original = reinterpret_cast<void*>(address + 5 + rel);
            return true;
        }

        // Atomic 5-byte jump swap inside a single 64-byte cache line (see
        // d3d11_buffer_restore.cpp for why we avoid NtSuspendThread here).
        bool SwapThunk(uint32_t address, const uint8_t* from, const uint8_t* to)
        {
            if ((address & 63u) > 56u)
                return false;
            auto* target = reinterpret_cast<volatile LONG64*>(address);
            DWORD oldProtect = 0;
            if (!VirtualProtect(reinterpret_cast<void*>(address), 8, PAGE_EXECUTE_READWRITE, &oldProtect))
                return false;
            LONG64 current = 0;
            std::memcpy(&current, reinterpret_cast<const void*>(address), sizeof(current));
            bool swapped = false;
            if (std::memcmp(&current, from, 5) == 0)
            {
                LONG64 replacement = current;
                std::memcpy(&replacement, to, 5);
                swapped = InterlockedCompareExchange64(target, replacement, current) == current;
            }
            DWORD ignored = 0;
            VirtualProtect(reinterpret_cast<void*>(address), 8, oldProtect, &ignored);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), 8);
            return swapped;
        }

        void __fastcall HookNotifyOnDeviceLost(void* renderSystem, void*, void* device)
        {
            struct DepthScope
            {
                DepthScope() { ++t_InNotifyOnDeviceLostDepth; }
                ~DepthScope() { --t_InNotifyOnDeviceLostDepth; }
            } scope;
            g_RealNotifyOnDeviceLost(renderSystem, nullptr, device);
        }

        void __fastcall HookUnsetBinding(void* binding, void*, uint16_t index)
        {
            if (t_InNotifyOnDeviceLostDepth > 0 && binding != nullptr && g_IsBufferBound != nullptr &&
                !g_IsBufferBound(binding, nullptr, index))
            {
                const uint64_t count = g_SkippedCount.fetch_add(1, std::memory_order_relaxed) + 1;
                if (count <= 4 || (count & (count - 1)) == 0)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DX9 Recovery] skipped duplicate VertexBufferBinding::unsetBinding(index=%u) during D3D9 notifyOnDeviceLost (count=%llu)",
                             static_cast<unsigned>(index), static_cast<unsigned long long>(count));
                }
                return;
            }
            g_RealUnsetBinding(binding, nullptr, index);
        }

        bool TryRealBeginFrame(void* renderSystem)
        {
            try
            {
                g_RealBeginFrame(renderSystem, nullptr);
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        void __fastcall HookBeginFrame(void* renderSystem, void*)
        {
            if (TryRealBeginFrame(renderSystem))
                return;
            IDirect3DDevice9* device = g_GetActiveDeviceIfExists ? g_GetActiveDeviceIfExists() : nullptr;
            if (device != nullptr && SUCCEEDED(device->EndScene()))
            {
                const uint64_t count = g_SceneRecoveries.fetch_add(1, std::memory_order_relaxed) + 1;
                if (count <= 4 || (count & (count - 1)) == 0)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DX9 Recovery] closed a D3D9 scene left open by an earlier render exception; retrying _beginFrame (count=%llu)",
                             static_cast<unsigned long long>(count));
                }
            }
            // Retry (or, when no scene was open, reproduce the stock exception for the caller).
            g_RealBeginFrame(renderSystem, nullptr);
        }

        bool PinSelf()
        {
            HMODULE pinned = nullptr;
            return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                      reinterpret_cast<LPCWSTR>(&PinSelf), &pinned) != FALSE;
        }

        bool InstallSceneRecovery(HMODULE d3d9Renderer)
        {
            g_GetActiveDeviceIfExists = reinterpret_cast<FnGetActiveDeviceIfExists>(GetProcAddress(
                d3d9Renderer, "?getActiveD3D9DeviceIfExists@D3D9RenderSystem@Ogre@@SAPAUIDirect3DDevice9@@XZ"));
            if (!g_GetActiveDeviceIfExists)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] getActiveD3D9DeviceIfExists export missing; scene recovery not installed");
                return false;
            }
            ThunkSite beginSite{
                "?_beginFrame@D3D9RenderSystem@Ogre@@UAEXXZ",
                reinterpret_cast<void*>(&HookBeginFrame),
                reinterpret_cast<void**>(&g_RealBeginFrame),
                0,
                {},
            };
            if (!ReadThunk(d3d9Renderer, beginSite))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] %s is not a jump thunk; scene recovery not installed", beginSite.exportName);
                return false;
            }
            if (!PinSelf())
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] could not pin openshim.dll; scene recovery not installed");
                return false;
            }
            HookEngine::CodePatchLock lock;
            const auto jump = HookEngine::MakeJmp5Payload(beginSite.thunk, reinterpret_cast<uint32_t>(beginSite.hook));
            if (!SwapThunk(beginSite.thunk, beginSite.bytes, jump.data()))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] could not patch %s; scene recovery not installed", beginSite.exportName);
                return false;
            }
            LogShimA(LogLevel::Info, kComponent,
                     "[DX9 Recovery] scene recovery installed: a D3D9 scene left open by a render exception is closed at the next _beginFrame");
            return true;
        }

        bool InstallGuard(HMODULE d3d9Renderer, HMODULE ogreMain)
        {
            if (!d3d9Renderer || !ogreMain)
                return false;

            g_IsBufferBound = reinterpret_cast<FnIsBufferBound>(
                GetProcAddress(ogreMain, "?isBufferBound@VertexBufferBinding@Ogre@@UBE_NG@Z"));
            if (!g_IsBufferBound)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] OgreMain isBufferBound export missing; guard not installed");
                return false;
            }

            ThunkSite notifySite{
                "?notifyOnDeviceLost@D3D9RenderSystem@Ogre@@IAEXPAVD3D9Device@2@@Z",
                reinterpret_cast<void*>(&HookNotifyOnDeviceLost),
                reinterpret_cast<void**>(&g_RealNotifyOnDeviceLost),
                0,
                {},
            };
            ThunkSite unsetSite{
                "?unsetBinding@VertexBufferBinding@Ogre@@UAEXG@Z",
                reinterpret_cast<void*>(&HookUnsetBinding),
                reinterpret_cast<void**>(&g_RealUnsetBinding),
                0,
                {},
            };

            if (!ReadThunk(d3d9Renderer, notifySite))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] %s is not a jump thunk; guard not installed", notifySite.exportName);
                return false;
            }
            if (!ReadThunk(ogreMain, unsetSite))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] %s is not a jump thunk; guard not installed", unsetSite.exportName);
                return false;
            }

            // Pin openshim.dll so patched renderer/Ogre thunks cannot jump into
            // an unloaded module during late process teardown.
            HMODULE pinned = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                    reinterpret_cast<LPCWSTR>(&InstallGuard), &pinned))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] could not pin openshim.dll; guard not installed");
                return false;
            }

            HookEngine::CodePatchLock lock;
            const auto notifyJump = HookEngine::MakeJmp5Payload(notifySite.thunk, reinterpret_cast<uint32_t>(notifySite.hook));
            const auto unsetJump = HookEngine::MakeJmp5Payload(unsetSite.thunk, reinterpret_cast<uint32_t>(unsetSite.hook));

            if (!SwapThunk(unsetSite.thunk, unsetSite.bytes, unsetJump.data()))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] could not patch %s; guard not installed", unsetSite.exportName);
                return false;
            }
            if (!SwapThunk(notifySite.thunk, notifySite.bytes, notifyJump.data()))
            {
                SwapThunk(unsetSite.thunk, unsetJump.data(), unsetSite.bytes);
                LogShimA(LogLevel::Warn, kComponent,
                         "[DX9 Recovery] could not patch %s; guard not installed", notifySite.exportName);
                return false;
            }

            LogShimA(LogLevel::Info, kComponent,
                     "[DX9 Recovery] installed: duplicate VertexBufferBinding::unsetBinding calls during D3D9 notifyOnDeviceLost are skipped");
            return true;
        }

        struct ModuleRef
        {
            HMODULE handle = nullptr;
            ~ModuleRef()
            {
                if (handle)
                    FreeLibrary(handle);
            }
        };

        DWORD WINAPI DiscoveryThreadProc(LPVOID param)
        {
            const auto selfModule = reinterpret_cast<HMODULE>(param);
            for (unsigned attempt = 0; attempt < kDiscoveryAttempts; ++attempt)
            {
                ModuleRef d3d9Renderer;
                ModuleRef ogreMain;
                if (GetModuleHandleExW(0, L"RenderSystem_Direct3D9.dll", &d3d9Renderer.handle) &&
                    GetModuleHandleExW(0, L"OgreMain.dll", &ogreMain.handle))
                {
                    if (g_GuardEnabled)
                        InstallGuard(d3d9Renderer.handle, ogreMain.handle);
                    if (g_SceneRecoveryEnabled)
                        InstallSceneRecovery(d3d9Renderer.handle);
                    break;
                }
                Sleep(kDiscoverySleepMs);
            }
            if (selfModule)
                FreeLibraryAndExitThread(selfModule, 0);
            return 0;
        }
    }

    void InitializeD3D9DeviceLossGuard()
    {
        if (g_Initialized.exchange(true, std::memory_order_acq_rel))
            return;
        const auto envTruthy = [](const char* name) {
            char value[16] = {};
            const DWORD n = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
            return n > 0 && n < sizeof(value) && BoolToken::IsTruthy(value, n);
        };
        g_GuardEnabled = !envTruthy("OPENSHIM_DISABLE_D3D9_DEVICE_LOSS_GUARD");
        g_SceneRecoveryEnabled = !envTruthy("OPENSHIM_DISABLE_D3D9_SCENE_RECOVERY");
        if (!g_GuardEnabled)
            LogShimA(LogLevel::Info, kComponent,
                     "[DX9 Recovery] device-loss guard disabled by OPENSHIM_DISABLE_D3D9_DEVICE_LOSS_GUARD");
        if (!g_SceneRecoveryEnabled)
            LogShimA(LogLevel::Info, kComponent,
                     "[DX9 Recovery] scene recovery disabled by OPENSHIM_DISABLE_D3D9_SCENE_RECOVERY");
        if (!g_GuardEnabled && !g_SceneRecoveryEnabled)
            return;
        HMODULE selfModule = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(&DiscoveryThreadProc), &selfModule))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[DX9 Recovery] could not reference openshim.dll; discovery thread not started");
            return;
        }
        HANDLE thread = CreateThread(nullptr, 0, DiscoveryThreadProc, selfModule, 0, nullptr);
        if (thread)
        {
            CloseHandle(thread);
        }
        else
        {
            FreeLibrary(selfModule);
        }
    }
}
