// dx11_enhanced_shadow_pcf.cpp
//
// Binds a real D3D11 hardware comparison sampler (s15) and 1x1 magic flag
// texture (t31) during the DX11 Enhanced scene pass so openshim_enhanced_base
// and openshim_enhanced_terrain PSSM v2 shaders can run 8-tap rotated
// Vogel-disk SampleCmpLevelZero() PCF instead of manual depth reads.
//
// Strictly gated to DX11 + Enhanced profile (Retro and Redux/Default never see
// s15/t31 bound). Fails closed to the existing 9-tap manual PCF if unavailable.
#include "dx11_enhanced_shadow_pcf.h"

#include "diagnostic_switch.h"
#include "engine_globals.h"
#include "render_profile_runtime.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr char kComponent[] = "dx11-shadow-pcf";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "HardwareShadowPCF";
        constexpr char kEnvSwitch[] = "OPENSHIM_DX11_HW_SHADOW_PCF";
        constexpr UINT kSamplerSlot = 15;
        constexpr UINT kFlagSrvSlot = 31;
        constexpr float kMagicValue = 4097.5f;

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);
        using FnRenderQueueListener = void(__thiscall*)(void*, void*);

        struct OgreApi
        {
            FnRootSingleton root = nullptr;
            FnRootRenderSystem renderSystem = nullptr;
            FnRenderSystemGetDevice getDevice = nullptr;
            FnDeviceGetImmediateContext getContext = nullptr;
            FnRenderQueueListener addListener = nullptr;
            FnRenderQueueListener removeListener = nullptr;
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11SamplerState> cmpSampler;
            ComPtr<ID3D11Texture2D> flagTexture;
            ComPtr<ID3D11ShaderResourceView> flagSrv;
            bool failed = false;

            void Reset()
            {
                flagSrv.Reset();
                flagTexture.Reset();
                cmpSampler.Reset();
                context.Reset();
                device.Reset();
                failed = false;
            }
        };

        std::atomic<bool> g_Enabled{ true };
        std::atomic<bool> g_Shutdown{ false };
        std::mutex g_Mutex;
        OgreApi g_Ogre;
        uintptr_t g_RenderGlobalsSlot = 0;
        void* g_RegisteredSceneManager = nullptr;
        bool g_ListenerFailed = false;
        bool g_Bound = false;
        bool g_LoggedActive = false;
        Runtime g_Runtime;

        bool ResolveOgreApi()
        {
            HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
            HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            g_RenderGlobalsSlot = EngineGlobals::RenderGlobals();
            if (!ogre || !renderer || !g_RenderGlobalsSlot)
                return false;
            g_Ogre.root = reinterpret_cast<FnRootSingleton>(GetProcAddress(ogre, "?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
            g_Ogre.renderSystem = reinterpret_cast<FnRootRenderSystem>(
                GetProcAddress(ogre, "?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ"));
            g_Ogre.addListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.removeListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?removeRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.getDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_Ogre.getContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            return g_Ogre.root && g_Ogre.renderSystem && g_Ogre.addListener &&
                   g_Ogre.removeListener && g_Ogre.getDevice && g_Ogre.getContext;
        }

        ID3D11DeviceContext* QueryContextGuarded()
        {
            __try
            {
                void* root = g_Ogre.root();
                void* renderSystem = root ? g_Ogre.renderSystem(root) : nullptr;
                void* device = renderSystem ? g_Ogre.getDevice(renderSystem) : nullptr;
                return device ? g_Ogre.getContext(device) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void* ReadSceneManagerGuarded()
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                return record ? *reinterpret_cast<void* const*>(record + 0x08) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool ProfileIsEnhanced()
        {
            return RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced;
        }

        bool EnsureDevice(ID3D11DeviceContext* context)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            if (!device)
                return false;
            if (device->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                g_Bound = false;
                return false;
            }
            if (g_Runtime.device.Get() == device.Get() && g_Runtime.context.Get() == context)
                return !g_Runtime.failed;

            g_Runtime.Reset();
            g_Bound = false;
            g_Runtime.device = device;
            g_Runtime.context = context;

            D3D11_SAMPLER_DESC sam{};
            sam.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
            sam.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
            sam.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
            sam.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
            sam.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
            sam.BorderColor[0] = 1.0f;
            sam.BorderColor[1] = 1.0f;
            sam.BorderColor[2] = 1.0f;
            sam.BorderColor[3] = 1.0f;
            sam.MaxAnisotropy = 1;
            sam.MinLOD = 0.0f;
            sam.MaxLOD = D3D11_FLOAT32_MAX;

            D3D11_TEXTURE2D_DESC tex{};
            tex.Width = 1;
            tex.Height = 1;
            tex.MipLevels = 1;
            tex.ArraySize = 1;
            tex.Format = DXGI_FORMAT_R32_FLOAT;
            tex.SampleDesc.Count = 1;
            tex.Usage = D3D11_USAGE_IMMUTABLE;
            tex.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const float magic = kMagicValue;
            D3D11_SUBRESOURCE_DATA init{ &magic, sizeof(magic), 0 };

            const bool ok =
                SUCCEEDED(device->CreateSamplerState(&sam, &g_Runtime.cmpSampler)) &&
                SUCCEEDED(device->CreateTexture2D(&tex, &init, &g_Runtime.flagTexture)) &&
                SUCCEEDED(device->CreateShaderResourceView(g_Runtime.flagTexture.Get(), nullptr, &g_Runtime.flagSrv));
            if (!ok)
            {
                g_Runtime.Reset();
                g_Runtime.failed = true;
                LogShimA(LogLevel::Warn, kComponent, "[HW-PCF] failed to create D3D11 comparison sampler; falling back to manual PCF");
            }
            return ok;
        }

        void Unbind(ID3D11DeviceContext* context)
        {
            if (!g_Bound || !context)
                return;
            ID3D11SamplerState* nullSam = nullptr;
            ID3D11ShaderResourceView* nullSrv = nullptr;
            context->PSSetSamplers(kSamplerSlot, 1, &nullSam);
            context->PSSetShaderResources(kFlagSrvSlot, 1, &nullSrv);
            g_Bound = false;
        }

        void Bind()
        {
            ID3D11DeviceContext* context = QueryContextGuarded();
            if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
                return;
            if (!g_Enabled.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || !ProfileIsEnhanced())
            {
                Unbind(context);
                return;
            }
            if (!EnsureDevice(context))
                return;
            ID3D11SamplerState* sam = g_Runtime.cmpSampler.Get();
            ID3D11ShaderResourceView* srv = g_Runtime.flagSrv.Get();
            context->PSSetSamplers(kSamplerSlot, 1, &sam);
            context->PSSetShaderResources(kFlagSrvSlot, 1, &srv);
            g_Bound = true;
            if (!g_LoggedActive)
            {
                g_LoggedActive = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[HW-PCF] active on DX11 Enhanced: comparison sampler bound to s%u, magic flag to t%u",
                    kSamplerSlot, kFlagSrvSlot);
            }
        }

        // Ogre::RenderQueueListener ABI-compatible listener (same layout as dx11_ssao.cpp).
        class ShadowPcfQueueListener
        {
        public:
            virtual ~ShadowPcfQueueListener() = default;
            virtual void preRenderQueues()
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                Bind();
            }
            virtual void postRenderQueues()
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                if (ID3D11DeviceContext* context = QueryContextGuarded())
                    Unbind(context);
            }
            virtual void renderQueueStarted(std::uint8_t, const std::string&, bool&) {}
            virtual void renderQueueEnded(std::uint8_t, const std::string&, bool&) {}
        };

        ShadowPcfQueueListener g_Listener;

        bool AddListenerGuarded(void* sceneManager)
        {
            __try
            {
                g_Ogre.addListener(sceneManager, &g_Listener);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void RemoveListenerGuarded(void* sceneManager)
        {
            __try
            {
                g_Ogre.removeListener(sceneManager, &g_Listener);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }
    }

    void InitializeDx11EnhancedShadowPcf()
    {
        bool enabled = true;
        const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
        char iniBuf[32] = {};
        if (GetPrivateProfileStringA(kIniSection, kIniKey, "", iniBuf, sizeof(iniBuf), iniPath.c_str()) > 0)
            enabled = (iniBuf[0] != '0' && iniBuf[0] != 'f' && iniBuf[0] != 'F');
        char envBuf[32] = {};
        if (GetEnvironmentVariableA(kEnvSwitch, envBuf, sizeof(envBuf)) > 0)
            enabled = (envBuf[0] != '0' && envBuf[0] != 'f' && envBuf[0] != 'F');
        g_Enabled.store(enabled, std::memory_order_release);
    }

    void Dx11EnhancedShadowPcfRenderFrameTick()
    {
        if (!g_Enabled.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || g_ListenerFailed)
            return;
        if (g_RegisteredSceneManager)
            return;
        // Identify the ACTIVE render system before touching any D3D11 export.
        // RenderSystem_Direct3D11.dll is loaded in D3D9 and OpenGL processes
        // too, so ResolveOgreApi() succeeds there; D3D11RenderSystem::_getDevice
        // on a D3D9RenderSystem then returns a non-null pointer that is not an
        // ID3D11DeviceContext, and Bind()'s GetType() call faults on the first
        // frame. Same gate as dx11_ssao.cpp / dx11_enhanced_refraction.cpp.
        static int s_backend = 0;
        if (s_backend == 0 || s_backend == -1)
        {
            s_backend = RenderProfiles::IdentifyActiveRenderSystem();
            if (s_backend == 0 || s_backend == -1)
                return;
            if (s_backend != 1)
            {
                g_ListenerFailed = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[HW-PCF] renderer is not Direct3D 11 (backend=%d); hardware PCF stays off", s_backend);
                return;
            }
        }
        if (!ResolveOgreApi())
            return;
        void* sceneManager = ReadSceneManagerGuarded();
        if (!sceneManager)
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_RegisteredSceneManager || g_ListenerFailed)
            return;
        if (!AddListenerGuarded(sceneManager))
        {
            g_ListenerFailed = true;
            LogShimA(LogLevel::Warn, kComponent, "[HW-PCF] addRenderQueueListener faulted; staying on manual PCF");
            return;
        }
        g_RegisteredSceneManager = sceneManager;
    }

    void ShutdownDx11EnhancedShadowPcf()
    {
        g_Enabled.store(false, std::memory_order_release);
        g_Shutdown.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_RegisteredSceneManager && g_Ogre.removeListener && GetModuleHandleW(L"OgreMain.dll") &&
            ReadSceneManagerGuarded() == g_RegisteredSceneManager)
        {
            RemoveListenerGuarded(g_RegisteredSceneManager);
        }
        g_RegisteredSceneManager = nullptr;
        g_Bound = false;
        g_Runtime.Reset();
    }
}
