// dx11_brightness.cpp
//
// "Brightness" post pass for Direct3D 11 ([Graphics] Brightness,
// include/dx11_brightness.h, issue #1473). Render-only.
//
// Runs once per frame at the world/HUD seam of the main viewport, on the
// colour target it is drawing into (the backbuffer, or Glow's rt_output),
// after FXAA, the HDR resolve and the Cinematic Look. Two steps on a
// full-screen triangle with no depth target:
//   0. copy (or resolve) the bound target into an owned SRV texture,
//   1. write it back raised to 1 / Brightness.
// Every D3D state the pass touches is captured first and restored before
// Ogre draws the UI. Only ordinary 8-bit UNORM targets are accepted (the
// encoded scene colour the curve expects); anything else fails closed with
// one log line. At Brightness = 1.0 the pass does not run, and until the
// setting first leaves 1.0 in a session no listener is registered and no
// device resource is created.
#include "dx11_brightness.h"
#include "d3d_compile_cache.h"
#include "dx11_brightness_policy.h"

#include "diagnostic_switch.h"
#include "dx11_cinematic_look.h"
#include "dx11_enhanced_fxaa.h"
#include "dx11_enhanced_refraction.h"
#include "dx11_hdr_pipeline.h"
#include "engine_globals.h"
#include "render_profile_runtime.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr char kComponent[] = "dx11-brightness";
        constexpr char kIniSection[] = "Graphics";
        constexpr char kIniKey[] = "Brightness";
        // Groups 60 and up are screen-space (dx11_enhanced_fxaa.cpp).
        constexpr unsigned kFirstScreenSpaceGroup = 60;
        constexpr UINT kMaxShaderClassInstances = 256;

        // tests/dx11_brightness_policy_tests.cpp reads this text from the
        // source and pins the curve against include/dx11_brightness_policy.h.
        constexpr char kShader[] = R"(
Texture2D<float4> sceneInput : register(t0);
cbuffer Brightness : register(b0)
{
    float4 curve; // exponent (1 / Brightness), unused x3
};

void VSMain(uint id : SV_VertexID, out float4 position : SV_Position)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 PSMain(float4 position : SV_Position) : SV_Target
{
    float4 center = sceneInput.Load(int3(int2(position.xy), 0));
    return float4(pow(saturate(center.rgb), curve.x), center.a);
}
)";

        struct BrightnessConstants
        {
            float curve[4];
        };
        static_assert(sizeof(BrightnessConstants) == 16, "constant buffer layout");

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11VertexShader> vertexShader;
            ComPtr<ID3D11PixelShader> pixelShader;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11RasterizerState> rasterizer;
            ComPtr<ID3D11DepthStencilState> depthState;
            // Size resource, keyed by the target's size and view format.
            UINT width = 0, height = 0;
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            ComPtr<ID3D11Texture2D> input;
            ComPtr<ID3D11ShaderResourceView> inputSrv;
            bool failed = false;
            bool sizedFailed = false;
            UINT failedWidth = 0, failedHeight = 0;
            DXGI_FORMAT failedFormat = DXGI_FORMAT_UNKNOWN;

            void ReleaseSized()
            {
                width = height = 0;
                format = DXGI_FORMAT_UNKNOWN;
                input.Reset();
                inputSrv.Reset();
            }

            void Reset()
            {
                ReleaseSized();
                depthState.Reset(); rasterizer.Reset(); constants.Reset();
                pixelShader.Reset(); vertexShader.Reset();
                context.Reset(); device.Reset();
                failed = false;
                sizedFailed = false;
                failedWidth = failedHeight = 0;
                failedFormat = DXGI_FORMAT_UNKNOWN;
            }
        };

        enum class Standby : unsigned
        {
            NotDirect3D11,
            UnsupportedTarget,
            ResourceFailure,
            DeviceRemoved,
            Count
        };

        const char* Describe(Standby reason)
        {
            switch (reason)
            {
            case Standby::NotDirect3D11: return "renderer is not Direct3D 11";
            case Standby::UnsupportedTarget: return "scene target is not a whole 8-bit UNORM 2D surface";
            case Standby::ResourceFailure: return "shader or resource creation failed";
            case Standby::DeviceRemoved: return "device removed; resources dropped until a new device";
            default: return "unknown";
            }
        }

        // True while Brightness is not 1.0.
        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<bool> g_WorldChanged{ false };
        float g_Brightness = Brightness::kDefault;
        std::mutex g_Mutex;
        Runtime g_Runtime;
        bool g_PassDoneThisFrame = false;
        unsigned g_LoggedStandby = 0;
        bool g_LoggedFirstPass = false;

        void LogStandby(Standby reason, const char* detail = nullptr)
        {
            const unsigned bit = 1u << static_cast<unsigned>(reason);
            if (g_LoggedStandby & bit)
                return;
            g_LoggedStandby |= bit;
            LogShimA(LogLevel::Info, kComponent, "[Brightness] requested but does nothing: %s%s%s",
                Describe(reason), detail ? " - " : "", detail ? detail : "");
        }

        // ---- Ogre access (the same exports the Cinematic Look uses) ----------

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemViewport = void*(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);
        using FnRenderQueueListener = void(__thiscall*)(void*, void*);

        struct OgreApi
        {
            FnRootSingleton root = nullptr;
            FnRootRenderSystem renderSystem = nullptr;
            FnRenderSystemViewport currentViewport = nullptr;
            FnRenderSystemGetDevice getDevice = nullptr;
            FnDeviceGetImmediateContext getContext = nullptr;
            FnRenderQueueListener addListener = nullptr;
            FnRenderQueueListener removeListener = nullptr;
        };
        OgreApi g_Ogre;
        uintptr_t g_RenderGlobalsSlot = 0;
        void* g_RegisteredSceneManager = nullptr;
        bool g_ListenerFailed = false;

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
            g_Ogre.currentViewport = reinterpret_cast<FnRenderSystemViewport>(
                GetProcAddress(ogre, "?_getViewport@RenderSystem@Ogre@@UAEPAVViewport@2@XZ"));
            g_Ogre.addListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.removeListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?removeRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.getDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_Ogre.getContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            return g_Ogre.root && g_Ogre.renderSystem && g_Ogre.currentViewport && g_Ogre.addListener &&
                   g_Ogre.getDevice && g_Ogre.getContext;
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

        // RenderGlobals record: SceneManager at +0x08, main viewport at +0x1C.
        bool IsMainViewportRenderingGuarded()
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                if (!record)
                    return false;
                void* mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
                void* root = g_Ogre.root();
                void* renderSystem = root ? g_Ogre.renderSystem(root) : nullptr;
                return mainViewport && renderSystem && g_Ogre.currentViewport(renderSystem) == mainViewport;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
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

        bool PassAllowed()
        {
            return g_Requested.load(std::memory_order_acquire) && !g_ShutdownRequested.load(std::memory_order_acquire);
        }

        bool IsSupportedEncodedLdrFormat(DXGI_FORMAT format)
        {
            // The curve is meant for encoded colour; an _SRGB view would hand
            // it linear values, and 10-bit/float targets may be HDR.
            return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                   format == DXGI_FORMAT_B8G8R8X8_UNORM;
        }

        // ---- D3D resources -------------------------------------------------

        bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& bytecode)
        {
            ComPtr<ID3DBlob> errors;
            const HRESULT hr = CompileHlslCached(kShader, std::strlen(kShader), "dx11_brightness", nullptr, entry,
                target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, &errors);
            if (FAILED(hr))
            {
                const bool text = errors && errors->GetBufferPointer() && errors->GetBufferSize();
                LogShimA(LogLevel::Error, kComponent, "[Brightness] %s compile failed hr=0x%08X: %.*s", entry,
                    static_cast<unsigned>(hr),
                    text ? static_cast<int>((std::min)(static_cast<SIZE_T>(4096), errors->GetBufferSize())) : 0,
                    text ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                return false;
            }
            return true;
        }

        // Keeps device and context referenced, so their addresses cannot be
        // reused; a new device (device loss recovery) drops everything.
        bool EnsureDevice(ID3D11DeviceContext* context)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            if (!device)
                return false;
            if (device->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                LogStandby(Standby::DeviceRemoved);
                return false;
            }
            if (g_Runtime.device.Get() == device.Get() && g_Runtime.context.Get() == context)
                return !g_Runtime.failed;
            if (g_Runtime.device)
                LogShimA(LogLevel::Info, kComponent, "[Brightness] device or context changed; resources recreated");
            g_Runtime.Reset();
            g_Runtime.device = device;
            g_Runtime.context = context;

            bool ok = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_0;
            if (ok)
            {
                ComPtr<ID3DBlob> vs;
                ok = Compile("VSMain", "vs_4_0", vs) &&
                     SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                         &g_Runtime.vertexShader));
            }
            if (ok)
            {
                ComPtr<ID3DBlob> ps;
                ok = Compile("PSMain", "ps_4_0", ps) &&
                     SUCCEEDED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr,
                         &g_Runtime.pixelShader));
            }
            if (ok)
            {
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = sizeof(BrightnessConstants);
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                ok = SUCCEEDED(device->CreateBuffer(&desc, nullptr, &g_Runtime.constants));
            }
            if (ok)
            {
                D3D11_RASTERIZER_DESC desc{};
                desc.FillMode = D3D11_FILL_SOLID;
                desc.CullMode = D3D11_CULL_NONE;
                desc.DepthClipEnable = TRUE;
                ok = SUCCEEDED(device->CreateRasterizerState(&desc, &g_Runtime.rasterizer));
            }
            if (ok)
            {
                D3D11_DEPTH_STENCIL_DESC desc{};
                desc.DepthEnable = FALSE;
                desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
                ok = SUCCEEDED(device->CreateDepthStencilState(&desc, &g_Runtime.depthState));
            }
            if (!ok)
            {
                g_Runtime.failed = true;
                LogStandby(Standby::ResourceFailure, "device-level resources");
            }
            return ok;
        }

        // Resize and format changes rebuild the copy texture; a failure is
        // latched on what was asked for and retried only when that changes.
        bool EnsureSized(UINT width, UINT height, DXGI_FORMAT format)
        {
            if (g_Runtime.input && g_Runtime.width == width && g_Runtime.height == height && g_Runtime.format == format)
                return true;
            if (g_Runtime.sizedFailed && g_Runtime.failedWidth == width && g_Runtime.failedHeight == height &&
                g_Runtime.failedFormat == format)
                return false;
            g_Runtime.ReleaseSized();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ID3D11Device* device = g_Runtime.device.Get();
            const bool ok = SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &g_Runtime.input)) &&
                            SUCCEEDED(device->CreateShaderResourceView(g_Runtime.input.Get(), nullptr, &g_Runtime.inputSrv));
            if (!ok)
            {
                g_Runtime.ReleaseSized();
                g_Runtime.sizedFailed = true;
                g_Runtime.failedWidth = width;
                g_Runtime.failedHeight = height;
                g_Runtime.failedFormat = format;
                char detail[96];
                sprintf_s(detail, "%ux%u format=%u", width, height, static_cast<unsigned>(format));
                LogStandby(Standby::ResourceFailure, detail);
                return false;
            }
            g_Runtime.sizedFailed = false;
            g_Runtime.width = width;
            g_Runtime.height = height;
            g_Runtime.format = format;
            return true;
        }

        // Every pipeline state the pass touches (the Cinematic Look's set,
        // with one PS resource slot and no sampler). Restored in the
        // destructor.
        struct SavedState
        {
            explicit SavedState(ID3D11DeviceContext* ctx) : context(ctx)
            {
                context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets.data(), &depthStencil);
                context->OMGetBlendState(&blend, blendFactor, &sampleMask);
                context->OMGetDepthStencilState(&depthState, &stencilRef);
                context->RSGetState(&rasterizer);
                viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
                context->RSGetViewports(&viewportCount, viewports.data());
                context->IAGetInputLayout(&inputLayout);
                context->IAGetPrimitiveTopology(&topology);
                vsCount = kMaxShaderClassInstances;
                context->VSGetShader(&vs, vsClasses.data(), &vsCount);
                psCount = kMaxShaderClassInstances;
                context->PSGetShader(&ps, psClasses.data(), &psCount);
                gsCount = kMaxShaderClassInstances;
                context->GSGetShader(&gs, gsClasses.data(), &gsCount);
                hsCount = kMaxShaderClassInstances;
                context->HSGetShader(&hs, hsClasses.data(), &hsCount);
                dsCount = kMaxShaderClassInstances;
                context->DSGetShader(&ds, dsClasses.data(), &dsCount);
                context->PSGetShaderResources(0, 1, &psSrv);
                context->PSGetConstantBuffers(0, 1, &psConstants);
                context->GetPredication(&predicate, &predicateValue);
            }

            ~SavedState()
            {
                context->SetPredication(predicate, predicateValue);
                context->IASetInputLayout(inputLayout);
                context->IASetPrimitiveTopology(topology);
                context->VSSetShader(vs, vsClasses.data(), vsCount);
                context->PSSetShader(ps, psClasses.data(), psCount);
                context->GSSetShader(gs, gsClasses.data(), gsCount);
                context->HSSetShader(hs, hsClasses.data(), hsCount);
                context->DSSetShader(ds, dsClasses.data(), dsCount);
                context->PSSetShaderResources(0, 1, &psSrv);
                context->PSSetConstantBuffers(0, 1, &psConstants);
                context->RSSetState(rasterizer);
                if (viewportCount > 0)
                    context->RSSetViewports(viewportCount, viewports.data());
                context->OMSetBlendState(blend, blendFactor, sampleMask);
                context->OMSetDepthStencilState(depthState, stencilRef);
                context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets.data(), depthStencil);

                for (auto* view : renderTargets) if (view) view->Release();
                Release(depthStencil); Release(blend); Release(depthState); Release(rasterizer); Release(inputLayout);
                Release(vs); Release(ps); Release(gs); Release(hs); Release(ds);
                for (UINT i = 0; i < vsCount; ++i) Release(vsClasses[i]);
                for (UINT i = 0; i < psCount; ++i) Release(psClasses[i]);
                for (UINT i = 0; i < gsCount; ++i) Release(gsClasses[i]);
                for (UINT i = 0; i < hsCount; ++i) Release(hsClasses[i]);
                for (UINT i = 0; i < dsCount; ++i) Release(dsClasses[i]);
                Release(psSrv); Release(psConstants); Release(predicate);
            }

            SavedState(const SavedState&) = delete;
            SavedState& operator=(const SavedState&) = delete;

            template <typename T>
            static void Release(T*& object)
            {
                if (object)
                {
                    object->Release();
                    object = nullptr;
                }
            }

            ID3D11DeviceContext* context;
            std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> renderTargets = {};
            ID3D11DepthStencilView* depthStencil = nullptr;
            ID3D11BlendState* blend = nullptr;
            FLOAT blendFactor[4] = {};
            UINT sampleMask = 0xFFFFFFFFu;
            ID3D11DepthStencilState* depthState = nullptr;
            UINT stencilRef = 0;
            ID3D11RasterizerState* rasterizer = nullptr;
            std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
            UINT viewportCount = 0;
            ID3D11InputLayout* inputLayout = nullptr;
            D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
            ID3D11VertexShader* vs = nullptr;
            ID3D11PixelShader* ps = nullptr;
            ID3D11GeometryShader* gs = nullptr;
            ID3D11HullShader* hs = nullptr;
            ID3D11DomainShader* ds = nullptr;
            std::array<ID3D11ClassInstance*, kMaxShaderClassInstances> vsClasses = {}, psClasses = {}, gsClasses = {},
                                                                       hsClasses = {}, dsClasses = {};
            UINT vsCount = 0, psCount = 0, gsCount = 0, hsCount = 0, dsCount = 0;
            ID3D11ShaderResourceView* psSrv = nullptr;
            ID3D11Buffer* psConstants = nullptr;
            ID3D11Predicate* predicate = nullptr;
            BOOL predicateValue = FALSE;
        };

        // Applies the curve to the colour target bound on `context`. The
        // caller holds g_Mutex.
        void AdjustBoundTarget(ID3D11DeviceContext* context, unsigned queueGroup)
        {
            ComPtr<ID3D11RenderTargetView> rtv;
            context->OMGetRenderTargets(1, &rtv, nullptr);
            if (!rtv)
                return;
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
            rtv->GetDesc(&rtvDesc);
            ComPtr<ID3D11Resource> resource;
            rtv->GetResource(&resource);
            ComPtr<ID3D11Texture2D> texture;
            if (!resource || FAILED(resource.As(&texture)))
                return LogStandby(Standby::UnsupportedTarget, "not a 2D texture");
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            const bool whole = desc.ArraySize == 1 &&
                ((rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && rtvDesc.Texture2D.MipSlice == 0) ||
                 rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DMS);
            if (!whole || !IsSupportedEncodedLdrFormat(rtvDesc.Format) || desc.Width == 0 || desc.Height == 0)
            {
                char detail[96];
                sprintf_s(detail, "%ux%u format=%u view=%u arrays=%u", desc.Width, desc.Height,
                    static_cast<unsigned>(rtvDesc.Format), static_cast<unsigned>(rtvDesc.ViewDimension), desc.ArraySize);
                return LogStandby(Standby::UnsupportedTarget, detail);
            }
            if (!EnsureSized(desc.Width, desc.Height, rtvDesc.Format))
                return;

            BrightnessConstants constants{};
            constants.curve[0] = Brightness::Exponent(g_Brightness);
            {
                SavedState saved(context);
                context->SetPredication(nullptr, FALSE);
                context->OMSetRenderTargets(0, nullptr, nullptr);
                if (desc.SampleDesc.Count > 1)
                    context->ResolveSubresource(g_Runtime.input.Get(), 0, texture.Get(), 0, rtvDesc.Format);
                else
                    context->CopySubresourceRegion(g_Runtime.input.Get(), 0, 0, 0, 0, texture.Get(), 0, nullptr);

                context->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, &constants, 0, 0);
                const FLOAT blendFactor[4] = {};
                context->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFFu);
                context->OMSetDepthStencilState(g_Runtime.depthState.Get(), 0);
                context->RSSetState(g_Runtime.rasterizer.Get());
                context->IASetInputLayout(nullptr);
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->VSSetShader(g_Runtime.vertexShader.Get(), nullptr, 0);
                context->GSSetShader(nullptr, nullptr, 0);
                context->HSSetShader(nullptr, nullptr, 0);
                context->DSSetShader(nullptr, nullptr, 0);
                ID3D11Buffer* constantBuffer = g_Runtime.constants.Get();
                context->PSSetConstantBuffers(0, 1, &constantBuffer);

                ID3D11RenderTargetView* target = rtv.Get();
                context->OMSetRenderTargets(1, &target, nullptr);
                D3D11_VIEWPORT viewport{};
                viewport.Width = static_cast<float>(desc.Width);
                viewport.Height = static_cast<float>(desc.Height);
                viewport.MaxDepth = 1.0f;
                context->RSSetViewports(1, &viewport);
                ID3D11ShaderResourceView* scene = g_Runtime.inputSrv.Get();
                context->PSSetShaderResources(0, 1, &scene);
                context->PSSetShader(g_Runtime.pixelShader.Get(), nullptr, 0);
                context->Draw(3, 0);

                // Our view leaves the pipeline before the game's state returns.
                ID3D11ShaderResourceView* none = nullptr;
                context->PSSetShaderResources(0, 1, &none);
            }
            if (!g_LoggedFirstPass)
            {
                g_LoggedFirstPass = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[Brightness] first pass at render queue group %u: %ux%u format=%u samples=%u brightness=%.2f",
                    queueGroup, desc.Width, desc.Height, static_cast<unsigned>(rtvDesc.Format), desc.SampleDesc.Count,
                    g_Brightness);
            }
        }

        void RunSeam(unsigned queueGroup)
        {
            g_PassDoneThisFrame = true;
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (!PassAllowed() || Brightness::IsNeutral(g_Brightness))
                return;
            ID3D11DeviceContext* context = QueryContextGuarded();
            if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !EnsureDevice(context))
                return;
            AdjustBoundTarget(context, queueGroup);
        }

        // ---- scene listener ---------------------------------------------------

        // Ogre::RenderQueueListener's five virtual slots (see the FXAA
        // SceneBoundaryListener, checked against the stock listeners).
        class SceneListener
        {
        public:
            virtual ~SceneListener() = default;
            virtual void preRenderQueues();
            virtual void postRenderQueues();
            virtual void renderQueueStarted(unsigned char queueGroup, const void*, bool&);
            virtual void renderQueueEnded(unsigned char, const void*, bool&) {}
        };
        SceneListener g_Listener;
        bool g_InMainViewport = false;
        // A screen-space (HUD) group started on this main-viewport pass, so
        // the end of the pass is no longer the world/HUD seam.
        bool g_SawScreenSpaceGroup = false;

        // The seam passes that must come first when this listener is the one
        // that reaches the seam, in the FXAA listener's order: special
        // refraction, the HDR resolve back to the 8-bit target and the
        // Cinematic Look. Each is a no-op when off or already done this frame,
        // whichever listener Ogre runs first.
        void RunEarlierSeamPasses(unsigned queueGroup)
        {
            RunDx11EnhancedRefractionAtSceneBoundary(queueGroup);
            ResolveDx11HdrPipelineAtSceneBoundary();
            RunDx11CinematicLookAtSceneBoundary(queueGroup);
        }

        void SceneListener::preRenderQueues()
        {
            g_InMainViewport = PassAllowed() && g_RegisteredSceneManager && IsMainViewportRenderingGuarded();
            if (g_InMainViewport)
            {
                g_PassDoneThisFrame = false;
                g_SawScreenSpaceGroup = false;
            }
        }

        void SceneListener::postRenderQueues()
        {
            // No screen-space group was queued on the main viewport (no HUD):
            // its end is the seam, so the setting does not drop out. Once a
            // HUD group has started the seam is behind us; running here would
            // brighten the HUD, so the pass is skipped for that frame instead.
            if (g_InMainViewport && !g_PassDoneThisFrame && !g_SawScreenSpaceGroup && PassAllowed())
            {
                RunEarlierSeamPasses(0xFFu);
                RunSeam(0xFFu);
            }
            g_InMainViewport = false;
        }

        void SceneListener::renderQueueStarted(unsigned char queueGroup, const void*, bool&)
        {
            if (queueGroup < kFirstScreenSpaceGroup)
                return;
            if (g_InMainViewport)
                g_SawScreenSpaceGroup = true;
            // With the FXAA scene pass armed, its listener calls in after
            // FXAA and the Cinematic Look, whichever listener Ogre runs first.
            if (Dx11EnhancedFxaaScenePassArmed())
                return;
            if (g_PassDoneThisFrame || !g_RegisteredSceneManager || !PassAllowed() || !IsMainViewportRenderingGuarded())
                return;
            RunEarlierSeamPasses(queueGroup);
            RunSeam(queueGroup);
        }

        void RemoveListenerGuarded(void* sceneManager)
        {
            if (!g_Ogre.removeListener)
                return;
            __try
            {
                g_Ogre.removeListener(sceneManager, &g_Listener);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool RootAliveGuarded()
        {
            __try
            {
                return g_Ogre.root() != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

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

        void EnsureListener()
        {
            if (g_ListenerFailed)
                return;
            static int s_backend = 0;
            if (s_backend == 0 || s_backend == -1)
            {
                s_backend = RenderProfiles::IdentifyActiveRenderSystem();
                if (s_backend == 0 || s_backend == -1)
                    return;
                if (s_backend != 1)
                {
                    g_ListenerFailed = true;
                    LogStandby(Standby::NotDirect3D11);
                    return;
                }
                if (!ResolveOgreApi())
                {
                    g_ListenerFailed = true;
                    LogShimA(LogLevel::Warn, kComponent,
                        "[Brightness] Ogre/D3D11 exports or RenderGlobals unavailable; Brightness does nothing");
                    return;
                }
            }
            void* sceneManager = ReadSceneManagerGuarded();
            if (!sceneManager)
                return;
            const bool worldChanged = g_WorldChanged.exchange(false, std::memory_order_acq_rel);
            if (sceneManager == g_RegisteredSceneManager && !worldChanged)
                return;
            if (g_RegisteredSceneManager && g_RegisteredSceneManager != sceneManager)
                RemoveListenerGuarded(g_RegisteredSceneManager);
            RemoveListenerGuarded(sceneManager);
            g_RegisteredSceneManager = nullptr;
            if (!AddListenerGuarded(sceneManager))
            {
                g_ListenerFailed = true;
                LogShimA(LogLevel::Warn, kComponent,
                    "[Brightness] addRenderQueueListener faulted on SceneManager=0x%p; Brightness does nothing",
                    sceneManager);
                return;
            }
            g_RegisteredSceneManager = sceneManager;
            g_PassDoneThisFrame = false;
            g_InMainViewport = false;
            g_SawScreenSpaceGroup = false;
            LogShimA(LogLevel::Info, kComponent,
                "[Brightness] armed on SceneManager=0x%p: adjusts the main viewport before render queue group %u, after FXAA and the Cinematic Look",
                sceneManager, kFirstScreenSpaceGroup);
        }

        float ReadBrightness()
        {
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            char value[64] = {};
            GetPrivateProfileStringA(kIniSection, kIniKey, "", value, sizeof(value), iniPath.c_str());
            return Brightness::Parse(value);
        }
    }

    void RunDx11BrightnessAtSceneBoundary(unsigned queueGroup)
    {
        if (queueGroup < kFirstScreenSpaceGroup || g_PassDoneThisFrame || !g_RegisteredSceneManager || !PassAllowed() ||
            !IsMainViewportRenderingGuarded())
            return;
        RunSeam(queueGroup);
    }

    void Dx11BrightnessRenderFrameTick()
    {
        if (!PassAllowed())
            return;
        EnsureListener();
    }

    void Dx11BrightnessNotifyMissionRunStateChanged(bool)
    {
        g_WorldChanged.store(true, std::memory_order_release);
    }

    void InitializeDx11Brightness()
    {
        g_ShutdownRequested.store(false, std::memory_order_release);
        g_Brightness = ReadBrightness();
        const bool requested = !Brightness::IsNeutral(g_Brightness);
        g_Requested.store(requested, std::memory_order_release);
        if (requested)
            LogShimA(LogLevel::Info, kComponent, "[Brightness] requested (brightness=%.2f); waits for Direct3D 11",
                g_Brightness);
    }

    // Options apply (LiveEngineToggle): re-reads the value; the pass reads it
    // every frame.
    void ReloadDx11BrightnessConfig()
    {
        const float brightness = ReadBrightness();
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (brightness == g_Brightness)
            return;
        g_Brightness = brightness;
        g_Requested.store(!Brightness::IsNeutral(brightness), std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "[Brightness] options: brightness=%.2f%s", g_Brightness,
            Brightness::IsNeutral(brightness) ? " (no change, pass off)" : "");
    }

    void ShutdownDx11Brightness()
    {
        g_Requested.store(false, std::memory_order_release);
        g_ShutdownRequested.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Mutex);
        // Unregister while Ogre's Root still exists; once it is gone the
        // SceneManager went with it and there is nothing to remove from.
        if (g_RegisteredSceneManager && g_Ogre.root && GetModuleHandleW(L"OgreMain.dll") && RootAliveGuarded())
            RemoveListenerGuarded(g_RegisteredSceneManager);
        g_RegisteredSceneManager = nullptr;
        // Ogre may already be gone: release only, no context calls.
        g_Runtime.Reset();
    }
}
