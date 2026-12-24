// dx11_cinematic_look.cpp
//
// "Cinematic Look" LDR post pass for DX11 Enhanced ([DX11Enhanced]
// CinematicLook, include/dx11_cinematic_look.h). Render-only.
//
// Runs once per frame at the world/HUD seam of the main viewport, on the
// colour target it is drawing into (the backbuffer, or Glow's rt_output),
// after FXAA when FXAA is on (the FXAA scene listener calls in here after its
// own pass). Four draws, all on a full-screen triangle with no depth target:
//   0. copy (or resolve) the bound target into an owned SRV texture,
//   1. scene luminance of each 8x8 block into a 1/8-size R16F target,
//   2./3. separable Gaussian blur of it (sigma 1.2% of the width), the local
//      mean for clarity,
//   4. CAS + curve + clarity + per-world grade back into the bound target.
// Every D3D state the pass touches is captured first and restored before
// Ogre draws the UI. Only ordinary 8-bit UNORM targets are accepted (the
// encoded-sRGB scene colour the curve expects); anything else fails closed
// with one log line. GPU time is measured with timestamp queries and logged
// ([CinematicLook] gpu ...).
#include "dx11_cinematic_look.h"
#include "d3d_compile_cache.h"
#include "dx11_cinematic_look_policy.h"

#include "diagnostic_switch.h"
#include "dx11_enhanced_fxaa.h"
#include "dx11_enhanced_refraction.h"
#include "dx11_hdr_pipeline.h"
#include "engine_globals.h"
#include "planet_environment.h"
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
        namespace Look = CinematicLook;

        constexpr char kComponent[] = "dx11-cinematic-look";
        constexpr char kEnvironmentSwitch[] = "OPENSHIM_DX11_CINEMATIC_LOOK";
        constexpr char kDebugAlternateSwitch[] = "OPENSHIM_CINEMATIC_LOOK_DEBUG_ALTERNATE";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "CinematicLook";
        constexpr char kIniStrengthKey[] = "CinematicLookStrength";
        constexpr char kIniSharpenKey[] = "CinematicSharpen";
        // Groups 60 and up are screen-space (dx11_enhanced_fxaa.cpp).
        constexpr unsigned kFirstScreenSpaceGroup = 60;
        constexpr unsigned kTimingRing = 4;
        constexpr unsigned kTimingBatch = 300;
        constexpr UINT kMaxShaderClassInstances = 256;

        constexpr char kShader[] = R"(
Texture2D<float4> sceneInput : register(t0);
Texture2D<float> lumaInput : register(t1);
SamplerState linearClamp : register(s0);
cbuffer Look : register(b0)
{
    float4 full;      // 1/W, 1/H, W, H
    float4 low;       // 1/w, 1/h, w, h
    float4 curve;     // inverse K, exposure, toe strength, toe end
    float4 clarity;   // amount, epsilon, blur sigma (low texels), blur radius
    float4 gainGamma; // gain rgb, 1/gamma
    float4 liftSat;   // lift rgb, saturation
    float4 mixing;    // strength, CAS sharpness, downsample factor, unused
};
static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

void VSMain(uint id : SV_VertexID, out float4 position : SV_Position)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float3 SrgbToLinear(float3 x) { return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4); }
float3 LinearToSrgb(float3 x)
{
    x = saturate(x);
    return x <= 0.0031308 ? x * 12.92 : 1.055 * pow(x, 1.0 / 2.4) - 0.055;
}
float3 SceneFromLinear(float3 l) { return l / (1.0 - curve.x * min(l, 0.999)) * curve.y; }
float3 Aces(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }

// One low texel = the 8x8 source block, as 4x4 bilinear taps on 2x2 quads.
float PSDownsample(float4 position : SV_Position) : SV_Target
{
    float2 origin = floor(position.xy) * mixing.z;
    float sum = 0.0;
    [unroll] for (int y = 0; y < 4; ++y)
    {
        [unroll] for (int x = 0; x < 4; ++x)
        {
            float2 corner = origin + float2(x * 2 + 1, y * 2 + 1);
            float3 c = sceneInput.SampleLevel(linearClamp, corner * full.xy, 0).rgb;
            sum += dot(SceneFromLinear(SrgbToLinear(c)), kLuma);
        }
    }
    return sum / 16.0;
}

float Blur(float2 position, int2 axis)
{
    int2 c = int2(position);
    int2 limit = int2(low.zw) - 1;
    float k = -0.5 / (clarity.z * clarity.z);
    float sum = lumaInput.Load(int3(c, 0));
    float weight = 1.0;
    int radius = (int)clarity.w;
    [loop] for (int i = 1; i <= radius; ++i)
    {
        float w = exp(float(i * i) * k);
        sum += w * (lumaInput.Load(int3(clamp(c + axis * i, int2(0, 0), limit), 0)) +
                    lumaInput.Load(int3(clamp(c - axis * i, int2(0, 0), limit), 0)));
        weight += 2.0 * w;
    }
    return sum / weight;
}
float PSBlurX(float4 position : SV_Position) : SV_Target { return Blur(position.xy, int2(1, 0)); }
float PSBlurY(float4 position : SV_Position) : SV_Target { return Blur(position.xy, int2(0, 1)); }

float4 PSFinal(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy);
    int2 limit = int2(full.zw) - 1;
    float4 center = sceneInput.Load(int3(p, 0));
    float3 e = center.rgb;
    if (mixing.y > 0.0)
    {
        // AMD FidelityFX CAS on the encoded colour (prototype formula).
        float3 b = sceneInput.Load(int3(clamp(p + int2(0, -1), int2(0, 0), limit), 0)).rgb;
        float3 d = sceneInput.Load(int3(clamp(p + int2(-1, 0), int2(0, 0), limit), 0)).rgb;
        float3 f = sceneInput.Load(int3(clamp(p + int2(1, 0), int2(0, 0), limit), 0)).rgb;
        float3 h = sceneInput.Load(int3(clamp(p + int2(0, 1), int2(0, 0), limit), 0)).rgb;
        float3 mn = min(e, min(min(b, d), min(f, h)));
        float3 mx = max(e, max(max(b, d), max(f, h)));
        float3 amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1.0e-4)));
        float3 w = -amp / (8.0 - 3.0 * mixing.y);
        e = saturate((e + w * (b + d + f + h)) / (1.0 + 4.0 * w));
    }
    float3 l = SrgbToLinear(e);
    float3 s = SceneFromLinear(l);
    // Clarity: midtone-weighted log ratio to the local mean.
    float y = dot(s, kLuma);
    float mean = lumaInput.SampleLevel(linearClamp, position.xy * low.xy / mixing.z, 0);
    float t = saturate(abs(log2((y + 1.0e-4) / 0.18)) / 4.0);
    s *= exp(clarity.x * (log(y + clarity.y) - log(mean + clarity.y)) * (1.0 - t * t));
    float3 c = Aces(s);
    // Toe: back toward the original below mid grey, so shadows keep detail.
    float3 toe = 1.0 - saturate(l / curve.w);
    c = lerp(c, l, curve.z * toe * toe);
    c = pow(max(c * gainGamma.rgb + liftSat.rgb, 0.0), gainGamma.w);
    float cy = dot(c, kLuma);
    c = max(cy + (c - cy) * liftSat.w, 0.0);
    // Interleaved gradient noise dither (+/-0.5/255 in sRGB) to eliminate
    // 8-bit banding in smooth skies, fog gradients, and dark shadows.
    float ign = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));
    float dither = (ign - 0.5) / 255.0;
    return float4(saturate(lerp(center.rgb, LinearToSrgb(c), mixing.x) + dither * mixing.x), center.a);
}
)";

        struct LookConstants
        {
            float full[4];
            float low[4];
            float curve[4];
            float clarity[4];
            float gainGamma[4];
            float liftSat[4];
            float mixing[4];
            float padding[4];
        };
        // Field order matches the HLSL cbuffer Look (seven float4s, then padding).
        static_assert(sizeof(LookConstants) == 128, "constant buffer layout");

        struct Timing
        {
            ComPtr<ID3D11Query> disjoint, start, end;
            bool pending = false;
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11VertexShader> vertexShader;
            ComPtr<ID3D11PixelShader> downsample, blurX, blurY, finalPass;
            ComPtr<ID3D11SamplerState> sampler;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11RasterizerState> rasterizer;
            ComPtr<ID3D11DepthStencilState> depthState;
            // Size resources, keyed by the target's size and view format.
            UINT width = 0, height = 0, lowWidth = 0, lowHeight = 0;
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            ComPtr<ID3D11Texture2D> input;
            ComPtr<ID3D11ShaderResourceView> inputSrv;
            ComPtr<ID3D11Texture2D> lowA, lowB;
            ComPtr<ID3D11ShaderResourceView> lowASrv, lowBSrv;
            ComPtr<ID3D11RenderTargetView> lowARtv, lowBRtv;
            Timing timing[kTimingRing];
            unsigned timingNext = 0;
            bool failed = false;
            bool sizedFailed = false;
            UINT failedWidth = 0, failedHeight = 0;
            DXGI_FORMAT failedFormat = DXGI_FORMAT_UNKNOWN;

            void ReleaseSized()
            {
                width = height = lowWidth = lowHeight = 0;
                format = DXGI_FORMAT_UNKNOWN;
                input.Reset(); inputSrv.Reset();
                lowA.Reset(); lowB.Reset(); lowASrv.Reset(); lowBSrv.Reset(); lowARtv.Reset(); lowBRtv.Reset();
            }

            void Reset()
            {
                ReleaseSized();
                for (Timing& t : timing) t = Timing{};
                timingNext = 0;
                depthState.Reset(); rasterizer.Reset(); constants.Reset(); sampler.Reset();
                finalPass.Reset(); blurY.Reset(); blurX.Reset(); downsample.Reset(); vertexShader.Reset();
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
            NotEnhancedProfile,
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
            case Standby::NotEnhancedProfile: return "render profile is not Enhanced";
            case Standby::UnsupportedTarget: return "scene target is not a whole 8-bit UNORM 2D surface";
            case Standby::ResourceFailure: return "shader or resource creation failed";
            case Standby::DeviceRemoved: return "device removed; resources dropped until a new device";
            default: return "unknown";
            }
        }

        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<bool> g_WorldChanged{ false };
        float g_Strength = Look::kDefaultStrength;
        float g_Sharpen = Look::kDefaultSharpen;
        bool g_DebugAlternate = false;
        unsigned g_SeamFrames = 0;
        std::mutex g_Mutex;
        Runtime g_Runtime;
        bool g_PassDoneThisFrame = false;
        unsigned g_LoggedStandby = 0;
        bool g_LoggedFirstPass = false;

        // World grade, picked on the render tick from the last terrain atlas.
        char g_WorldCode[8] = {};
        const Look::Grade* g_Grade = &Look::kNeutralGrade;

        double g_TimingMs = 0.0, g_TimingMaxMs = 0.0;
        unsigned g_TimingSamples = 0, g_TimingBatches = 0;
        UINT g_TimingWidth = 0, g_TimingHeight = 0;

        HMODULE g_CompilerModule = nullptr;
        decltype(&D3DCompile) g_Compile = nullptr;
        bool g_CompilerTried = false;

        void LogStandby(Standby reason, const char* detail = nullptr)
        {
            const unsigned bit = 1u << static_cast<unsigned>(reason);
            if (g_LoggedStandby & bit)
                return;
            g_LoggedStandby |= bit;
            LogShimA(LogLevel::Info, kComponent, "[CinematicLook] requested but does nothing: %s%s%s",
                Describe(reason), detail ? " - " : "", detail ? detail : "");
        }

        // ---- Ogre access (the same exports FXAA, refraction and SSAO use) ----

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

        bool ProfileIsEnhanced()
        {
            return RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced;
        }

        bool IsSupportedEncodedLdrFormat(DXGI_FORMAT format)
        {
            // The curve decodes sRGB itself; an _SRGB view would hand it
            // linear values, and 10-bit/float targets may be HDR.
            return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                   format == DXGI_FORMAT_B8G8R8X8_UNORM;
        }

        // ---- D3D resources -------------------------------------------------

        bool LoadCompiler()
        {
            if (g_Compile)
                return true;
            if (g_CompilerTried)
                return false;
            g_CompilerTried = true;
            g_CompilerModule = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            g_Compile = g_CompilerModule
                ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(g_CompilerModule, "D3DCompile"))
                : nullptr;
            if (!g_Compile)
                LogShimA(LogLevel::Warn, kComponent, "[CinematicLook] d3dcompiler_47.dll/D3DCompile unavailable");
            return g_Compile != nullptr;
        }

        bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& bytecode)
        {
            ComPtr<ID3DBlob> errors;
            const HRESULT hr = CompileHlslCached(kShader, std::strlen(kShader), "dx11_cinematic_look", nullptr, entry,
                target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, &errors);
            if (FAILED(hr))
            {
                const bool text = errors && errors->GetBufferPointer() && errors->GetBufferSize();
                LogShimA(LogLevel::Error, kComponent, "[CinematicLook] %s compile failed hr=0x%08X: %.*s", entry,
                    static_cast<unsigned>(hr),
                    text ? static_cast<int>((std::min)(static_cast<SIZE_T>(4096), errors->GetBufferSize())) : 0,
                    text ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                return false;
            }
            return true;
        }

        bool CreatePixelShader(const char* entry, ComPtr<ID3D11PixelShader>& shader)
        {
            ComPtr<ID3DBlob> bytecode;
            return Compile(entry, "ps_5_0", bytecode) &&
                   SUCCEEDED(g_Runtime.device->CreatePixelShader(
                       bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader));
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
                LogShimA(LogLevel::Info, kComponent, "[CinematicLook] device or context changed; resources recreated");
            g_Runtime.Reset();
            g_Runtime.device = device;
            g_Runtime.context = context;

            bool ok = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0;
            if (ok)
            {
                ComPtr<ID3DBlob> vs;
                ok = Compile("VSMain", "vs_5_0", vs) &&
                     SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                         &g_Runtime.vertexShader));
            }
            ok = ok && CreatePixelShader("PSDownsample", g_Runtime.downsample) &&
                 CreatePixelShader("PSBlurX", g_Runtime.blurX) && CreatePixelShader("PSBlurY", g_Runtime.blurY) &&
                 CreatePixelShader("PSFinal", g_Runtime.finalPass);
            if (ok)
            {
                D3D11_SAMPLER_DESC desc{};
                desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                desc.MaxAnisotropy = 1;
                desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
                desc.MaxLOD = D3D11_FLOAT32_MAX;
                ok = SUCCEEDED(device->CreateSamplerState(&desc, &g_Runtime.sampler));
            }
            if (ok)
            {
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = sizeof(LookConstants);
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
            for (unsigned i = 0; ok && i < kTimingRing; ++i)
            {
                D3D11_QUERY_DESC disjoint{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
                D3D11_QUERY_DESC stamp{ D3D11_QUERY_TIMESTAMP, 0 };
                Timing& t = g_Runtime.timing[i];
                ok = SUCCEEDED(device->CreateQuery(&disjoint, &t.disjoint)) &&
                     SUCCEEDED(device->CreateQuery(&stamp, &t.start)) && SUCCEEDED(device->CreateQuery(&stamp, &t.end));
            }
            if (!ok)
            {
                g_Runtime.failed = true;
                LogStandby(Standby::ResourceFailure, "device-level resources");
            }
            return ok;
        }

        bool CreateLowTarget(UINT width, UINT height, ComPtr<ID3D11Texture2D>& texture,
                             ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11RenderTargetView>& rtv)
        {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R16_FLOAT;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            ID3D11Device* device = g_Runtime.device.Get();
            return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)) &&
                   SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &srv)) &&
                   SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &rtv));
        }

        // Resize and format changes rebuild the size resources; a failure is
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
            const UINT lowWidth = Look::LowResolution(width), lowHeight = Look::LowResolution(height);
            ID3D11Device* device = g_Runtime.device.Get();
            const bool ok = SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &g_Runtime.input)) &&
                            SUCCEEDED(device->CreateShaderResourceView(g_Runtime.input.Get(), nullptr, &g_Runtime.inputSrv)) &&
                            CreateLowTarget(lowWidth, lowHeight, g_Runtime.lowA, g_Runtime.lowASrv, g_Runtime.lowARtv) &&
                            CreateLowTarget(lowWidth, lowHeight, g_Runtime.lowB, g_Runtime.lowBSrv, g_Runtime.lowBRtv);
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
            g_Runtime.lowWidth = lowWidth;
            g_Runtime.lowHeight = lowHeight;
            g_Runtime.format = format;
            LogShimA(LogLevel::Info, kComponent, "[CinematicLook] resources ready %ux%u format=%u, clarity mean at %ux%u",
                width, height, static_cast<unsigned>(format), lowWidth, lowHeight);
            return true;
        }

        // Every pipeline state the pass touches (the FXAA pass's set, with two
        // PS resource slots). Restored in the destructor.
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
                context->PSGetShaderResources(0, 2, psSrvs);
                context->PSGetSamplers(0, 1, &psSampler);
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
                context->PSSetShaderResources(0, 2, psSrvs);
                context->PSSetSamplers(0, 1, &psSampler);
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
                Release(psSrvs[0]); Release(psSrvs[1]); Release(psSampler); Release(psConstants); Release(predicate);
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
            ID3D11ShaderResourceView* psSrvs[2] = {};
            ID3D11SamplerState* psSampler = nullptr;
            ID3D11Buffer* psConstants = nullptr;
            ID3D11Predicate* predicate = nullptr;
            BOOL predicateValue = FALSE;
        };

        void ReadTimings(ID3D11DeviceContext* context)
        {
            for (unsigned n = 0; n < kTimingRing; ++n)
            {
                Timing& t = g_Runtime.timing[(g_Runtime.timingNext + n) % kTimingRing];
                if (!t.pending)
                    continue;
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
                UINT64 start = 0, end = 0;
                if (context->GetData(t.disjoint.Get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    context->GetData(t.start.Get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    context->GetData(t.end.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
                    continue;
                t.pending = false;
                if (disjoint.Disjoint || !disjoint.Frequency || end < start)
                    continue;
                const double ms = static_cast<double>(end - start) * 1000.0 / static_cast<double>(disjoint.Frequency);
                g_TimingMs += ms;
                g_TimingMaxMs = (std::max)(g_TimingMaxMs, ms);
                if (++g_TimingSamples < kTimingBatch)
                    continue;
                ++g_TimingBatches;
                // First three batches, then every twentieth (~100 s at 60 fps).
                if (g_TimingBatches <= 3 || g_TimingBatches % 20 == 0)
                    LogShimA(LogLevel::Info, kComponent,
                        "[CinematicLook] gpu avg over %u frames: %.3f ms (max %.3f ms) at %ux%u, copy + 4 draws",
                        g_TimingSamples, g_TimingMs / g_TimingSamples, g_TimingMaxMs, g_TimingWidth, g_TimingHeight);
                g_TimingMs = g_TimingMaxMs = 0.0;
                g_TimingSamples = 0;
            }
        }

        void FillConstants(LookConstants& k)
        {
            const Look::Grade& grade = *g_Grade;
            const float sigma = Look::BlurSigmaTexels(g_Runtime.width);
            k = LookConstants{};
            k.full[0] = 1.0f / static_cast<float>(g_Runtime.width);
            k.full[1] = 1.0f / static_cast<float>(g_Runtime.height);
            k.full[2] = static_cast<float>(g_Runtime.width);
            k.full[3] = static_cast<float>(g_Runtime.height);
            k.low[0] = 1.0f / static_cast<float>(g_Runtime.lowWidth);
            k.low[1] = 1.0f / static_cast<float>(g_Runtime.lowHeight);
            k.low[2] = static_cast<float>(g_Runtime.lowWidth);
            k.low[3] = static_cast<float>(g_Runtime.lowHeight);
            k.curve[0] = Look::kInverseK;
            k.curve[1] = Look::kExposure;
            k.curve[2] = Look::kToeStrength;
            k.curve[3] = Look::kToeEnd;
            k.clarity[0] = Look::kClarityAmount;
            k.clarity[1] = Look::kClarityEpsilon;
            k.clarity[2] = (std::max)(sigma, 0.5f);
            k.clarity[3] = static_cast<float>(Look::BlurRadius(sigma));
            for (int i = 0; i < 3; ++i)
            {
                k.gainGamma[i] = grade.gain[i];
                k.liftSat[i] = grade.lift[i];
            }
            k.gainGamma[3] = 1.0f / grade.gamma;
            k.liftSat[3] = grade.saturation;
            k.mixing[0] = g_Strength;
            k.mixing[1] = g_Sharpen;
            k.mixing[2] = static_cast<float>(Look::kLumaDownsample);
        }

        void Draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target, UINT width, UINT height,
                  ID3D11PixelShader* shader, ID3D11ShaderResourceView* scene, ID3D11ShaderResourceView* luma)
        {
            ID3D11ShaderResourceView* none[2] = {};
            context->PSSetShaderResources(0, 2, none);
            context->OMSetRenderTargets(1, &target, nullptr);
            D3D11_VIEWPORT viewport{};
            viewport.Width = static_cast<float>(width);
            viewport.Height = static_cast<float>(height);
            viewport.MaxDepth = 1.0f;
            context->RSSetViewports(1, &viewport);
            ID3D11ShaderResourceView* views[2] = { scene, luma };
            context->PSSetShaderResources(0, 2, views);
            context->PSSetShader(shader, nullptr, 0);
            context->Draw(3, 0);
        }

        // Grades the colour target bound on `context`. The caller holds g_Mutex.
        void GradeBoundTarget(ID3D11DeviceContext* context, unsigned queueGroup)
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

            LookConstants constants;
            FillConstants(constants);

            ReadTimings(context);
            Timing& timing = g_Runtime.timing[g_Runtime.timingNext];
            const bool timed = !timing.pending;
            if (timed)
            {
                context->Begin(timing.disjoint.Get());
                context->End(timing.start.Get());
            }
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
                ID3D11SamplerState* sampler = g_Runtime.sampler.Get();
                context->PSSetSamplers(0, 1, &sampler);
                ID3D11Buffer* constantBuffer = g_Runtime.constants.Get();
                context->PSSetConstantBuffers(0, 1, &constantBuffer);

                const UINT lw = g_Runtime.lowWidth, lh = g_Runtime.lowHeight;
                Draw(context, g_Runtime.lowARtv.Get(), lw, lh, g_Runtime.downsample.Get(), g_Runtime.inputSrv.Get(), nullptr);
                Draw(context, g_Runtime.lowBRtv.Get(), lw, lh, g_Runtime.blurX.Get(), nullptr, g_Runtime.lowASrv.Get());
                Draw(context, g_Runtime.lowARtv.Get(), lw, lh, g_Runtime.blurY.Get(), nullptr, g_Runtime.lowBSrv.Get());
                Draw(context, rtv.Get(), desc.Width, desc.Height, g_Runtime.finalPass.Get(), g_Runtime.inputSrv.Get(),
                    g_Runtime.lowASrv.Get());

                // Our views leave the pipeline before the game's state returns.
                ID3D11ShaderResourceView* none[2] = {};
                context->PSSetShaderResources(0, 2, none);
            }
            if (timed)
            {
                context->End(timing.end.Get());
                context->End(timing.disjoint.Get());
                timing.pending = true;
                g_Runtime.timingNext = (g_Runtime.timingNext + 1) % kTimingRing;
                g_TimingWidth = desc.Width;
                g_TimingHeight = desc.Height;
            }
            if (!g_LoggedFirstPass)
            {
                g_LoggedFirstPass = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[CinematicLook] first pass at render queue group %u: %ux%u format=%u samples=%u world='%s' strength=%.2f sharpen=%.2f%s",
                    queueGroup, desc.Width, desc.Height, static_cast<unsigned>(rtvDesc.Format), desc.SampleDesc.Count,
                    g_WorldCode, g_Strength, g_Sharpen, g_DebugAlternate ? " (debug: every other frame)" : "");
            }
        }

        void RunSeam(unsigned queueGroup)
        {
            g_PassDoneThisFrame = true;
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (!PassAllowed() || g_Strength <= 0.0f)
                return;
            if (!ProfileIsEnhanced())
                return LogStandby(Standby::NotEnhancedProfile);
            if (g_DebugAlternate && (g_SeamFrames++ & 1u) == 0)
                return;
            ID3D11DeviceContext* context = QueryContextGuarded();
            if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || !EnsureDevice(context))
                return;
            GradeBoundTarget(context, queueGroup);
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

        // The seam passes that must come before the grade when this listener is
        // the first to reach the seam: special refraction, then the HDR resolve
        // back to the 8-bit target (#1854). Each is a no-op when off or already
        // done this frame.
        void RunEarlierSeamPasses(unsigned queueGroup)
        {
            RunDx11EnhancedRefractionAtSceneBoundary(queueGroup);
            ResolveDx11HdrPipelineAtSceneBoundary();
        }

        void SceneListener::preRenderQueues()
        {
            g_InMainViewport = PassAllowed() && g_RegisteredSceneManager && IsMainViewportRenderingGuarded();
            if (g_InMainViewport)
                g_PassDoneThisFrame = false;
        }

        void SceneListener::postRenderQueues()
        {
            // No screen-space group was queued on the main viewport (no HUD):
            // its end is the seam, so the grade does not drop out.
            if (g_InMainViewport && !g_PassDoneThisFrame && PassAllowed())
            {
                RunEarlierSeamPasses(0xFFu);
                RunSeam(0xFFu);
            }
            g_InMainViewport = false;
        }

        void SceneListener::renderQueueStarted(unsigned char queueGroup, const void*, bool&)
        {
            // With the FXAA scene pass armed, its listener calls in after
            // FXAA, whichever listener Ogre runs first.
            if (queueGroup < kFirstScreenSpaceGroup || Dx11EnhancedFxaaScenePassArmed())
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
                        "[CinematicLook] Ogre/D3D11 exports or RenderGlobals unavailable; CinematicLook does nothing");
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
                    "[CinematicLook] addRenderQueueListener faulted on SceneManager=0x%p; CinematicLook does nothing",
                    sceneManager);
                return;
            }
            g_RegisteredSceneManager = sceneManager;
            g_PassDoneThisFrame = false;
            g_InMainViewport = false;
            LogShimA(LogLevel::Info, kComponent,
                "[CinematicLook] armed on SceneManager=0x%p: grades the main viewport before render queue group %u, after FXAA",
                sceneManager, kFirstScreenSpaceGroup);
        }

        // Picks the grade for the last terrain atlas's world prefix.
        void RefreshWorldGrade()
        {
            const std::string code = LastTerrainWorldCode(); // two letters: no heap
            char next[sizeof(g_WorldCode)] = {};
            strncpy_s(next, code.c_str(), _TRUNCATE);
            if (std::strcmp(next, g_WorldCode) == 0)
                return;
            std::lock_guard<std::mutex> lock(g_Mutex);
            std::memcpy(g_WorldCode, next, sizeof(g_WorldCode));
            const Look::WorldGrade* entry = Look::FindWorldGrade(g_WorldCode);
            g_Grade = entry ? &entry->grade : &Look::kNeutralGrade;
            LogShimA(LogLevel::Info, kComponent, "[CinematicLook] world '%s': %s grade", g_WorldCode,
                entry ? entry->name : "neutral");
        }
    }

    void RunDx11CinematicLookAtSceneBoundary(unsigned queueGroup)
    {
        if (queueGroup < kFirstScreenSpaceGroup || g_PassDoneThisFrame || !g_RegisteredSceneManager || !PassAllowed() ||
            !IsMainViewportRenderingGuarded())
            return;
        RunSeam(queueGroup);
    }

    void Dx11CinematicLookRenderFrameTick()
    {
        if (!PassAllowed())
            return;
        EnsureListener();
        RefreshWorldGrade();
    }

    void Dx11CinematicLookNotifyMissionRunStateChanged(bool)
    {
        g_WorldChanged.store(true, std::memory_order_release);
    }

    void InitializeDx11CinematicLook()
    {
        const bool requested = DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey);
        g_ShutdownRequested.store(false, std::memory_order_release);
        const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
        char value[64] = {};
        GetPrivateProfileStringA(kIniSection, kIniStrengthKey, "", value, sizeof(value), iniPath.c_str());
        g_Strength = Look::ParseStrength(value);
        char sharpen[64] = {};
        GetPrivateProfileStringA(kIniSection, kIniSharpenKey, "", sharpen, sizeof(sharpen), iniPath.c_str());
        g_Sharpen = Look::ParseSharpen(sharpen);
        char debug[8] = {};
        const DWORD debugLength = GetEnvironmentVariableA(kDebugAlternateSwitch, debug, sizeof(debug));
        g_DebugAlternate = debugLength == 1 && debug[0] == '1';
        g_Requested.store(requested, std::memory_order_release);
        if (requested)
            LogShimA(LogLevel::Info, kComponent,
                "[CinematicLook] requested (strength=%.2f, sharpen=%.2f%s); waits for Direct3D 11 with the Enhanced profile",
                g_Strength, g_Sharpen, g_DebugAlternate ? ", debug every other frame" : "");
    }

    // Options > Graphics apply (LiveEngineToggle): re-reads the switch,
    // strength and sharpen amount; the pass reads them every frame.
    void ReloadDx11CinematicLookConfig()
    {
        const bool requested = DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey);
        const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
        char value[64] = {};
        GetPrivateProfileStringA(kIniSection, kIniStrengthKey, "", value, sizeof(value), iniPath.c_str());
        const float strength = Look::ParseStrength(value);
        char sharpenText[64] = {};
        GetPrivateProfileStringA(kIniSection, kIniSharpenKey, "", sharpenText, sizeof(sharpenText), iniPath.c_str());
        const float sharpen = Look::ParseSharpen(sharpenText);
        std::lock_guard<std::mutex> lock(g_Mutex);
        const bool was = g_Requested.load(std::memory_order_acquire);
        if (was == requested && strength == g_Strength && sharpen == g_Sharpen)
            return;
        g_Strength = strength;
        g_Sharpen = sharpen;
        g_Requested.store(requested, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "[CinematicLook] options: CinematicLook %s (strength=%.2f, sharpen=%.2f)",
            requested ? "on" : "off", g_Strength, g_Sharpen);
    }

    void ShutdownDx11CinematicLook()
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
        g_Compile = nullptr;
        if (g_CompilerModule)
        {
            FreeLibrary(g_CompilerModule);
            g_CompilerModule = nullptr;
        }
    }
}
