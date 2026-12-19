// legacy_terrain_wave_mask.cpp
//
// Uploads the BZ 1.5 wave corner mask and binds it to vertex-shader slot t40
// for the terrain vertex shader (include/legacy_terrain_wave_mask.h).
#include "legacy_terrain_wave_mask.h"

#include "render_profile_runtime.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <utility>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "terrain-wave";
        constexpr UINT kVertexSlot = 40;

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);

        SRWLOCK g_Lock = SRWLOCK_INIT;
        std::vector<uint8_t> g_Pending;
        int g_PendingX = 0;
        int g_PendingZ = 0;
        std::atomic<bool> g_HasPending{false};

        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> g_View;
        ID3D11Device* g_ViewDevice = nullptr; // identity only, never dereferenced
        std::vector<uint8_t> g_Mask;          // kept to rebuild on a new device
        int g_MaskX = 0;
        int g_MaskZ = 0;
        int g_Backend = 0; // 0 undecided, 1 Direct3D 11, -1 never

        FnRootSingleton g_Root = nullptr;
        FnRootRenderSystem g_RenderSystem = nullptr;
        FnRenderSystemGetDevice g_GetDevice = nullptr;
        FnDeviceGetImmediateContext g_GetContext = nullptr;

        bool Resolve()
        {
            HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
            HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            if (!ogre || !renderer)
                return false;
            g_Root = reinterpret_cast<FnRootSingleton>(GetProcAddress(ogre, "?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
            g_RenderSystem = reinterpret_cast<FnRootRenderSystem>(
                GetProcAddress(ogre, "?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ"));
            g_GetDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_GetContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            return g_Root && g_RenderSystem && g_GetDevice && g_GetContext;
        }

        bool BackendReady()
        {
            if (g_Backend != 0)
                return g_Backend > 0;
            const int backend = RenderProfiles::IdentifyActiveRenderSystem();
            if (backend == 0 || backend == -1)
                return false;
            g_Backend = (backend == 1 && Resolve()) ? 1 : -1;
            if (g_Backend < 0)
                LogShimA(LogLevel::Info, kComponent,
                         "[WAVE] terrain waves need Direct3D 11 (renderer %d); they stay off", backend);
            return g_Backend > 0;
        }

        ID3D11DeviceContext* QueryContextGuarded()
        {
            __try
            {
                void* root = g_Root();
                void* renderSystem = root ? g_RenderSystem(root) : nullptr;
                void* device = renderSystem ? g_GetDevice(renderSystem) : nullptr;
                return device ? g_GetContext(device) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool Upload(ID3D11DeviceContext* context, const std::vector<uint8_t>& mask, int width, int height)
        {
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            context->GetDevice(device.GetAddressOf());
            if (!device)
                return false;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = static_cast<UINT>(width);
            desc.Height = static_cast<UINT>(height);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{};
            data.pSysMem = mask.data();
            data.SysMemPitch = static_cast<UINT>(width);
            Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
            if (FAILED(device->CreateTexture2D(&desc, &data, texture.GetAddressOf())) ||
                FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf())))
            {
                LogShimA(LogLevel::Warn, kComponent, "[WAVE] could not create the %dx%d wave mask; terrain stays still",
                         width, height);
                return false;
            }
            g_View = std::move(view);
            g_ViewDevice = device.Get();
            LogShimA(LogLevel::Info, kComponent, "[WAVE] wave mask %dx%d bound to VS t%u", width, height, kVertexSlot);
            return true;
        }
    }

    void LegacyWaveMaskPublish(std::vector<uint8_t> mask, int cornersX, int cornersZ)
    {
        AcquireSRWLockExclusive(&g_Lock);
        g_Pending = std::move(mask);
        g_PendingX = cornersX;
        g_PendingZ = cornersZ;
        g_HasPending.store(true, std::memory_order_release);
        ReleaseSRWLockExclusive(&g_Lock);
    }

    void LegacyWaveMaskFrameStartedTick()
    {
        // Nothing published yet and nothing to bind: one branch.
        if (!g_HasPending.load(std::memory_order_acquire) && g_Mask.empty())
            return;
        if (!BackendReady())
            return;
        ID3D11DeviceContext* context = QueryContextGuarded();
        if (!context)
            return;

        if (g_HasPending.load(std::memory_order_acquire))
        {
            AcquireSRWLockExclusive(&g_Lock);
            std::vector<uint8_t> mask = std::move(g_Pending);
            const int width = g_PendingX;
            const int height = g_PendingZ;
            g_HasPending.store(false, std::memory_order_release);
            ReleaseSRWLockExclusive(&g_Lock);

            g_View.Reset();
            g_ViewDevice = nullptr;
            const bool valid = width > 0 && height > 0 && width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
                               height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
                               mask.size() == static_cast<size_t>(width) * static_cast<size_t>(height);
            g_Mask = valid ? std::move(mask) : std::vector<uint8_t>{};
            g_MaskX = width;
            g_MaskZ = height;
        }

        // First upload, or the device was recreated (video mode change):
        // build the view on the device the context belongs to now.
        if (!g_Mask.empty())
        {
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            context->GetDevice(device.GetAddressOf());
            if (device.Get() != g_ViewDevice)
            {
                g_View.Reset();
                g_ViewDevice = nullptr;
                if (!Upload(context, g_Mask, g_MaskX, g_MaskZ))
                    g_Mask.clear(); // logged once; stay off for this map
            }
        }

        // Rebound every frame: cheap, and survives anything that clears it.
        ID3D11ShaderResourceView* view = g_View.Get();
        context->VSSetShaderResources(kVertexSlot, 1, &view);
    }
}
