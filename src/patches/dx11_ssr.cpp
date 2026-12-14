// dx11_ssr.cpp
//
// Opt-in half-resolution Screen-Space Reflections for DX11 Enhanced
// ([DX11Enhanced] ScreenSpaceReflections = 1 / OPENSHIM_DX11_SSR=1).
// Visual-only, no MP gate, requires DX11 Enhanced + HdrPipeline = 1.
//
// Pipeline (runs inside ResolveAndTonemapHdr right after ResolveSubresource):
//   1. Copies main DSV to an owned typeless twin and extracts half-res linear
//      clip-w depth (R32_FLOAT, sample 0 if MSAA).
//   2. Reconstructs edge-aware view-space normals from depth, traces a 16-step
//      jittered linear raymarch + 4-step binary refinement against half-res
//      depth, samples resolved FP16 HDR color, and weights by grazing Schlick
//      Fresnel + screen-edge fade (cockpit < 2.5m excluded).
//   3. Temporally accumulates via prevViewProj (3x3 clamp) for smooth results.
//   4. Returns half-res SRV for additive grazing composite in PSTonemapComposite.
#include "dx11_ssr.h"
#include "d3d_compile_cache.h"

#include "diagnostic_switch.h"
#include "frame_bridge_camera.h"
#include "frame_bridge_camera_observer.h"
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
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr char kComponent[] = "dx11-ssr";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "ScreenSpaceReflections";
        constexpr char kIniStrengthKey[] = "ScreenSpaceReflectionsStrength";
        constexpr char kEnvSwitch[] = "OPENSHIM_DX11_SSR";

        constexpr float kDefaultStrength = 0.65f;
        constexpr unsigned kTimingRing = 4;
        constexpr unsigned kTimingBatch = 240;

        constexpr char kShader[] = R"(
cbuffer SsrParams : register(b0)
{
    row_major float4x4 proj;
    row_major float4x4 currToPrevClip; // prevProj * prevView * invCurrView
    row_major float4x4 invView;
    float4 projTerms;   // P00, P11, P22, P23
    float4 projTerms2;  // P32, clearDepth, fullW, fullH
    uint4 dims;         // halfW, halfH, frameIdx, resetHistory
};

#ifdef MULTISAMPLED
Texture2DMS<float> rawDepthTex : register(t0);
float LoadRawDepth(int2 p) { return rawDepthTex.Load(p, 0); }
#else
Texture2D<float> rawDepthTex : register(t0);
float LoadRawDepth(int2 p) { return rawDepthTex.Load(int3(p, 0)); }
#endif

Texture2D<float> depthHalfTex : register(t1);
Texture2D<float4> hdrColorTex : register(t2);
Texture2D<float4> ssrRawTex : register(t3);
Texture2D<float4> ssrHistPrevTex : register(t4);

SamplerState linearClamp : register(s0);

RWTexture2D<float> depthHalfOut : register(u0);
RWTexture2D<float4> ssrOut : register(u1);

float ClipW(float d)
{
    return projTerms2.x * (projTerms.w / (d * projTerms2.x - projTerms.z));
}

float3 ViewPosFromUv(float2 uv, float w)
{
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3(ndc.x * w / projTerms.x, ndc.y * w / projTerms.y, w / projTerms2.x);
}

float Ign(float2 px, float frame)
{
    float2 p = px + float2(frame * 5.588238, frame * 5.588238);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// Pass 1: Extract half-resolution linear clip-w depth (0 = sky).
[numthreads(8, 8, 1)]
void CSDepthHalf(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    int2 fullPx = min(int2(id.xy) * 2, int2(projTerms2.zw) - 1);
    float d = LoadRawDepth(fullPx);
    float w = ClipW(d);
    bool valid = (abs(d - projTerms2.y) > 1.0e-7) && (w > 0.0);
    depthHalfOut[id.xy] = valid ? w : 0.0;
}

float3 ReconstructNormal(int2 p, float2 invHalf, float wC, float3 posC)
{
    int2 lim = int2(dims.xy) - 1;
    int2 pL = max(p - int2(1, 0), 0);
    int2 pR = min(p + int2(1, 0), lim);
    int2 pU = max(p - int2(0, 1), 0);
    int2 pD = min(p + int2(0, 1), lim);

    float wL = depthHalfTex.Load(int3(pL, 0));
    float wR = depthHalfTex.Load(int3(pR, 0));
    float wU = depthHalfTex.Load(int3(pU, 0));
    float wD = depthHalfTex.Load(int3(pD, 0));

    float3 posL = ViewPosFromUv((float2(pL) + 0.5) * invHalf, wL > 0.0 ? wL : wC);
    float3 posR = ViewPosFromUv((float2(pR) + 0.5) * invHalf, wR > 0.0 ? wR : wC);
    float3 posU = ViewPosFromUv((float2(pU) + 0.5) * invHalf, wU > 0.0 ? wU : wC);
    float3 posD = ViewPosFromUv((float2(pD) + 0.5) * invHalf, wD > 0.0 ? wD : wC);

    float3 dX = (abs(wR - wC) < abs(wL - wC) && wR > 0.0) ? (posR - posC) : (posC - posL);
    float3 dY = (abs(wD - wC) < abs(wU - wC) && wD > 0.0) ? (posD - posC) : (posC - posU);
    float3 n = cross(dY, dX);
    float lenSq = dot(n, n);
    return (lenSq > 1.0e-8) ? (n * rsqrt(lenSq)) : float3(0, 1, 0);
}

bool ProjectToUvDepth(float3 viewPos, out float2 outUv, out float outW)
{
    float4 clip = mul(proj, float4(viewPos, 1.0));
    outW = clip.w;
    if (clip.w <= 0.1)
    {
        outUv = -1.0;
        return false;
    }
    outUv = float2(0.5 + 0.5 * (clip.x / clip.w), 0.5 - 0.5 * (clip.y / clip.w));
    return (outUv.x >= 0.0 && outUv.x <= 1.0 && outUv.y >= 0.0 && outUv.y <= 1.0);
}

// Estimates local surface smoothness in [0..1] from 5-tap HDR luminance variance
// so smooth ice plates and metallic armor reflect cleanly while cracked ice seams,
// rough snow, and bumpy dirt stay matte.
float EstimateSurfaceSmoothness(float2 uv, float2 invHalf, float3 worldN)
{
    static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
    float2 stepUv = invHalf * 1.5;
    float lC = dot(max(hdrColorTex.SampleLevel(linearClamp, uv, 0).rgb, 0.0), kLuma);
    float lL = dot(max(hdrColorTex.SampleLevel(linearClamp, uv - float2(stepUv.x, 0.0), 0).rgb, 0.0), kLuma);
    float lR = dot(max(hdrColorTex.SampleLevel(linearClamp, uv + float2(stepUv.x, 0.0), 0).rgb, 0.0), kLuma);
    float lU = dot(max(hdrColorTex.SampleLevel(linearClamp, uv - float2(0.0, stepUv.y), 0).rgb, 0.0), kLuma);
    float lD = dot(max(hdrColorTex.SampleLevel(linearClamp, uv + float2(0.0, stepUv.y), 0).rgb, 0.0), kLuma);

    float avg = (lC + lL + lR + lU + lD) * 0.2;
    float spread = (abs(lL - lC) + abs(lR - lC) + abs(lU - lC) + abs(lD - lC)) * 0.25;
    // Normalize contrast so dark ice cracks & rough dirt seams register as high roughness.
    float relRough = spread / max(avg, 0.06);
    float crackSmooth = 1.0 - smoothstep(0.08, 0.34, relRough);

    // Flat horizontal ice/methane plains (worldN.y > 0.85) get full smoothness;
    // steep rocky slopes (0.35..0.80) attenuate reflections; near-vertical metallic
    // hulls/canopies (worldN.y < 0.35) retain crisp grazing Fresnel reflections.
    float flatGround = smoothstep(0.82, 0.96, worldN.y);
    float steepRock = smoothstep(0.30, 0.55, worldN.y) * (1.0 - flatGround);
    float slopeMask = lerp(1.0, 0.12, steepRock);

    return crackSmooth * slopeMask;
}

// Pass 2: 24-step jittered linear view-space raymarch + 4-step binary refine.
[numthreads(8, 8, 1)]
void CSSsrTrace(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;

    float wC = depthHalfTex.Load(int3(id.xy, 0));
    if (wC <= 2.5 || wC > 220.0)
    {
        ssrOut[id.xy] = 0.0;
        return;
    }

    float2 invHalf = 1.0 / float2(dims.xy);
    float2 uv = (float2(id.xy) + 0.5) * invHalf;
    float3 posC = ViewPosFromUv(uv, wC);
    float3 N = ReconstructNormal(int2(id.xy), invHalf, wC, posC);
    float3 worldN = normalize(mul((float3x3)invView, N));
    float smoothness = EstimateSurfaceSmoothness(uv, invHalf, worldN);
    if (smoothness < 0.06)
    {
        ssrOut[id.xy] = 0.0;
        return;
    }

    float3 V = normalize(-posC);
    float NdotV = saturate(dot(N, V));

    // Grazing Fresnel curve weighted by surface smoothness (flat ice / smooth metal).
    float fresnel = (0.18 + 0.82 * pow(1.0 - NdotV, 2.0)) * smoothness;
    if (fresnel < 0.04)
    {
        ssrOut[id.xy] = 0.0;
        return;
    }

    float3 R = reflect(-V, N);
    // Only reject rays going steeply behind the camera; at 35-45 deg pitch down
    // onto flat ice, R points up and slightly toward the camera and still hits
    // tall vertical towers/cliffs cleanly.
    if (R.z * projTerms2.x < -0.80)
    {
        ssrOut[id.xy] = 0.0;
        return;
    }

    float maxDist = min(wC * 1.15, 110.0);
    float stepLen = maxDist / 24.0;
    float jitter = Ign(float2(id.xy), float(dims.z & 63u));
    float t = stepLen * (0.35 + jitter * 0.65);

    bool hit = false;
    float2 hitUv = 0.0;
    float tPrev = 0.0;

    [loop]
    for (int s = 0; s < 24; ++s)
    {
        float3 samplePos = posC + R * t;
        float2 sUv;
        float rayW;
        if (!ProjectToUvDepth(samplePos, sUv, rayW))
            break;

        float sceneW = depthHalfTex.SampleLevel(linearClamp, sUv, 0);
        if (sceneW > 0.0)
        {
            float diff = rayW - sceneW;
            float thickness = max(1.5, 0.12 * rayW);
            if (diff > 0.0 && diff < thickness)
            {
                // Initialize hitUv to the coarse hit before 4-step binary refinement.
                hitUv = sUv;
                float lo = tPrev;
                float hi = t;
                [unroll]
                for (int b = 0; b < 4; ++b)
                {
                    float mid = 0.5 * (lo + hi);
                    float2 mUv;
                    float mRayW;
                    if (ProjectToUvDepth(posC + R * mid, mUv, mRayW))
                    {
                        float mSceneW = depthHalfTex.SampleLevel(linearClamp, mUv, 0);
                        if (mSceneW > 0.0 && mRayW > mSceneW)
                        {
                            hi = mid;
                            hitUv = mUv;
                        }
                        else
                        {
                            lo = mid;
                        }
                    }
                }
                hit = true;
                break;
            }
        }
        tPrev = t;
        t += stepLen;
    }

    if (!hit)
    {
        ssrOut[id.xy] = 0.0;
        return;
    }

    float2 edge = smoothstep(0.0, 0.08, hitUv) * smoothstep(0.0, 0.08, 1.0 - hitUv);
    float nearFade = smoothstep(2.5, 6.0, wC);
    float farFade = 1.0 - smoothstep(140.0, 220.0, wC);
    float weight = fresnel * edge.x * edge.y * nearFade * farFade;

    float3 reflColor = max(hdrColorTex.SampleLevel(linearClamp, hitUv, 0).rgb, 0.0);
    // Clamp extreme HDR fireflies so reflections stay clean.
    reflColor = min(reflColor, 6.0);
    ssrOut[id.xy] = float4(reflColor, saturate(weight));
}

// Pass 3: Temporal accumulation with 3x3 neighborhood clamp.
[numthreads(8, 8, 1)]
void CSSsrTemporal(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;

    float4 curr = ssrRawTex.Load(int3(id.xy, 0));
    if (dims.w != 0)
    {
        ssrOut[id.xy] = curr;
        return;
    }

    float wC = depthHalfTex.Load(int3(id.xy, 0));
    if (wC <= 0.0)
    {
        ssrOut[id.xy] = 0.0;
        return;
    }

    float2 invHalf = 1.0 / float2(dims.xy);
    float2 uv = (float2(id.xy) + 0.5) * invHalf;
    float3 posC = ViewPosFromUv(uv, wC);
    float4 prevClip = mul(currToPrevClip, float4(posC, 1.0));
    if (prevClip.w <= 0.1)
    {
        ssrOut[id.xy] = curr;
        return;
    }

    float2 prevUv = float2(0.5 + 0.5 * (prevClip.x / prevClip.w), 0.5 - 0.5 * (prevClip.y / prevClip.w));
    if (prevUv.x < 0.0 || prevUv.x > 1.0 || prevUv.y < 0.0 || prevUv.y > 1.0)
    {
        ssrOut[id.xy] = curr;
        return;
    }

    int2 lim = int2(dims.xy) - 1;
    float4 nMin = curr;
    float4 nMax = curr;
    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            float4 s = ssrRawTex.Load(int3(clamp(int2(id.xy) + int2(dx, dy), 0, lim), 0));
            nMin = min(nMin, s);
            nMax = max(nMax, s);
        }
    }

    float4 hist = clamp(ssrHistPrevTex.SampleLevel(linearClamp, prevUv, 0), nMin, nMax);
    ssrOut[id.xy] = lerp(hist, curr, 0.22);
}
)";

        struct SsrCb
        {
            float proj[16];
            float currToPrevClip[16];
            float invView[16];
            float projTerms[4];
            float projTerms2[4];
            uint32_t dims[4];
        };

        struct TimingSlot
        {
            ComPtr<ID3D11Query> disjoint, start, end;
            bool inFlight = false;
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11ComputeShader> csDepthHalf, csDepthHalfMsaa, csTrace, csTemporal;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11SamplerState> linearClamp;

            D3D11_TEXTURE2D_DESC depthDesc{};
            uint32_t halfW = 0, halfH = 0;
            ComPtr<ID3D11Texture2D> depthCopy, depthHalf, ssrRaw, ssrHist[2];
            ComPtr<ID3D11ShaderResourceView> depthCopySrv, depthHalfSrv, ssrRawSrv, ssrHistSrv[2];
            ComPtr<ID3D11UnorderedAccessView> depthHalfUav, ssrRawUav, ssrHistUav[2];

            TimingSlot timing[kTimingRing];
            unsigned timingCursor = 0;
            double timingSumMs = 0.0;
            unsigned timingSamples = 0;

            uint32_t histIdx = 0;
            uint32_t frameIdx = 0;
            bool hasPrev = false;
            float prevViewProj[16]{};
            bool failed = false;

            void ReleaseSized()
            {
                depthDesc = {};
                halfW = halfH = 0;
                depthCopySrv.Reset(); depthCopy.Reset();
                depthHalfUav.Reset(); depthHalfSrv.Reset(); depthHalf.Reset();
                ssrRawUav.Reset(); ssrRawSrv.Reset(); ssrRaw.Reset();
                for (int i = 0; i < 2; ++i)
                {
                    ssrHistUav[i].Reset(); ssrHistSrv[i].Reset(); ssrHist[i].Reset();
                }
                hasPrev = false;
            }

            void Reset()
            {
                ReleaseSized();
                for (auto& t : timing)
                {
                    t.disjoint.Reset(); t.start.Reset(); t.end.Reset(); t.inFlight = false;
                }
                timingCursor = 0; timingSumMs = 0.0; timingSamples = 0;
                linearClamp.Reset(); constants.Reset();
                csTemporal.Reset(); csTrace.Reset(); csDepthHalfMsaa.Reset(); csDepthHalf.Reset();
                context.Reset(); device.Reset();
                failed = false;
            }
        };

        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_Shutdown{ false };
        std::mutex g_Mutex;
        float g_Strength = kDefaultStrength;
        bool g_LoggedActive = false;
        Runtime g_Runtime;

        void MultiplyMat4(const float a[16], const float b[16], float out[16])
        {
            float t[16]{};
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    t[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] +
                                   a[r * 4 + 2] * b[2 * 4 + c] + a[r * 4 + 3] * b[3 * 4 + c];
            std::memcpy(out, t, sizeof(t));
        }

        void InvertRigidView(const float v[16], float out[16])
        {
            out[0] = v[0]; out[1] = v[4]; out[2] = v[8];
            out[4] = v[1]; out[5] = v[5]; out[6] = v[9];
            out[8] = v[2]; out[9] = v[6]; out[10] = v[10];
            out[3] = -(out[0] * v[3] + out[1] * v[7] + out[2] * v[11]);
            out[7] = -(out[4] * v[3] + out[5] * v[7] + out[6] * v[11]);
            out[11] = -(out[8] * v[3] + out[9] * v[7] + out[10] * v[11]);
            out[12] = 0.0f; out[13] = 0.0f; out[14] = 0.0f; out[15] = 1.0f;
        }

        bool CompileCS(ID3D11Device* dev, const char* entry, const D3D_SHADER_MACRO* macros, ComPtr<ID3D11ComputeShader>& out)
        {
            ComPtr<ID3DBlob> code, err;
            const HRESULT hr = CompileHlslCached(
                kShader, std::strlen(kShader), "dx11_ssr", macros,
                entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
            if (FAILED(hr) || !code)
            {
                const char* msg = err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown";
                LogShimA(LogLevel::Warn, kComponent, "[SSR] compile %s failed (0x%08lX): %s",
                    entry, static_cast<unsigned long>(hr), msg);
                return false;
            }
            return SUCCEEDED(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &out));
        }

        bool EnsureDevice(ID3D11DeviceContext* ctx)
        {
            ComPtr<ID3D11Device> dev;
            ctx->GetDevice(&dev);
            if (!dev || dev->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                return false;
            }
            if (g_Runtime.device.Get() == dev.Get() && g_Runtime.context.Get() == ctx)
                return !g_Runtime.failed;

            g_Runtime.Reset();
            g_Runtime.device = dev;
            g_Runtime.context = ctx;

            static const D3D_SHADER_MACRO kMsaaMacros[] = { { "MULTISAMPLED", "1" }, { nullptr, nullptr } };
            D3D11_BUFFER_DESC cbDesc{};
            cbDesc.ByteWidth = (sizeof(SsrCb) + 15u) & ~15u;
            cbDesc.Usage = D3D11_USAGE_DEFAULT;
            cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

            D3D11_SAMPLER_DESC lin{};
            lin.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            lin.AddressU = lin.AddressV = lin.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            lin.MaxAnisotropy = 1;
            lin.MaxLOD = D3D11_FLOAT32_MAX;

            const bool ok =
                CompileCS(dev.Get(), "CSDepthHalf", nullptr, g_Runtime.csDepthHalf) &&
                CompileCS(dev.Get(), "CSDepthHalf", kMsaaMacros, g_Runtime.csDepthHalfMsaa) &&
                CompileCS(dev.Get(), "CSSsrTrace", nullptr, g_Runtime.csTrace) &&
                CompileCS(dev.Get(), "CSSsrTemporal", nullptr, g_Runtime.csTemporal) &&
                SUCCEEDED(dev->CreateBuffer(&cbDesc, nullptr, &g_Runtime.constants)) &&
                SUCCEEDED(dev->CreateSamplerState(&lin, &g_Runtime.linearClamp));

            if (!ok)
            {
                g_Runtime.Reset();
                g_Runtime.failed = true;
                return false;
            }
            D3D11_QUERY_DESC qDis{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
            D3D11_QUERY_DESC qTs{ D3D11_QUERY_TIMESTAMP, 0 };
            for (auto& t : g_Runtime.timing)
            {
                dev->CreateQuery(&qDis, &t.disjoint);
                dev->CreateQuery(&qTs, &t.start);
                dev->CreateQuery(&qTs, &t.end);
            }
            return true;
        }

        DXGI_FORMAT DepthTypeless(DXGI_FORMAT f)
        {
            switch (f)
            {
            case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24G8_TYPELESS;
            case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
            case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
            case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_TYPELESS;
            default: return DXGI_FORMAT_UNKNOWN;
            }
        }

        DXGI_FORMAT DepthSrvFmt(DXGI_FORMAT f)
        {
            switch (f)
            {
            case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
            case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
            default: return DXGI_FORMAT_UNKNOWN;
            }
        }

        bool CreateTex2D(ID3D11Device* dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                         ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>& uav)
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &tex)) &&
                   SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv)) &&
                   SUCCEEDED(dev->CreateUnorderedAccessView(tex.Get(), nullptr, &uav));
        }

        bool EnsureSized(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& srcDesc)
        {
            if (g_Runtime.depthCopy &&
                g_Runtime.depthDesc.Width == srcDesc.Width &&
                g_Runtime.depthDesc.Height == srcDesc.Height &&
                g_Runtime.depthDesc.Format == srcDesc.Format &&
                g_Runtime.depthDesc.SampleDesc.Count == srcDesc.SampleDesc.Count &&
                g_Runtime.depthDesc.SampleDesc.Quality == srcDesc.SampleDesc.Quality)
            {
                return true;
            }
            g_Runtime.ReleaseSized();

            const DXGI_FORMAT typeless = DepthTypeless(srcDesc.Format);
            const DXGI_FORMAT srvFmt = DepthSrvFmt(srcDesc.Format);
            if (typeless == DXGI_FORMAT_UNKNOWN || srvFmt == DXGI_FORMAT_UNKNOWN)
                return false;

            D3D11_TEXTURE2D_DESC cd{};
            cd.Width = srcDesc.Width; cd.Height = srcDesc.Height;
            cd.MipLevels = 1; cd.ArraySize = 1;
            cd.Format = typeless; cd.SampleDesc = srcDesc.SampleDesc;
            cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = srvFmt;
            if (srcDesc.SampleDesc.Count > 1)
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
            else
            {
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sd.Texture2D.MipLevels = 1;
            }

            const uint32_t hw = (std::max)(srcDesc.Width / 2u, 1u);
            const uint32_t hh = (std::max)(srcDesc.Height / 2u, 1u);

            const bool ok =
                SUCCEEDED(dev->CreateTexture2D(&cd, nullptr, &g_Runtime.depthCopy)) &&
                SUCCEEDED(dev->CreateShaderResourceView(g_Runtime.depthCopy.Get(), &sd, &g_Runtime.depthCopySrv)) &&
                CreateTex2D(dev, hw, hh, DXGI_FORMAT_R32_FLOAT, g_Runtime.depthHalf, g_Runtime.depthHalfSrv, g_Runtime.depthHalfUav) &&
                CreateTex2D(dev, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, g_Runtime.ssrRaw, g_Runtime.ssrRawSrv, g_Runtime.ssrRawUav) &&
                CreateTex2D(dev, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, g_Runtime.ssrHist[0], g_Runtime.ssrHistSrv[0], g_Runtime.ssrHistUav[0]) &&
                CreateTex2D(dev, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, g_Runtime.ssrHist[1], g_Runtime.ssrHistSrv[1], g_Runtime.ssrHistUav[1]);

            if (!ok)
            {
                g_Runtime.ReleaseSized();
                return false;
            }
            g_Runtime.depthDesc = srcDesc;
            g_Runtime.halfW = hw;
            g_Runtime.halfH = hh;
            return true;
        }

        struct ComputeStateGuard
        {
            explicit ComputeStateGuard(ID3D11DeviceContext* c) : ctx(c)
            {
                ctx->CSGetShader(&cs, csInst, &csInstCount);
                ctx->CSGetShaderResources(0, 5, srvs);
                ctx->CSGetUnorderedAccessViews(0, 2, uavs);
                ctx->CSGetSamplers(0, 1, &sam);
                ctx->CSGetConstantBuffers(0, 1, &cb);
            }
            ~ComputeStateGuard()
            {
                ID3D11ShaderResourceView* nullSrvs[5] = {};
                ID3D11UnorderedAccessView* nullUavs[2] = {};
                ctx->CSSetShaderResources(0, 5, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
                ctx->CSSetShader(cs, csInst, csInstCount);
                ctx->CSSetShaderResources(0, 5, srvs);
                ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
                ctx->CSSetSamplers(0, 1, &sam);
                ctx->CSSetConstantBuffers(0, 1, &cb);
                if (cs) cs->Release();
                for (UINT i = 0; i < csInstCount; ++i) if (csInst[i]) csInst[i]->Release();
                for (auto* s : srvs) if (s) s->Release();
                for (auto* u : uavs) if (u) u->Release();
                if (sam) sam->Release();
                if (cb) cb->Release();
            }
            ID3D11DeviceContext* ctx;
            ID3D11ComputeShader* cs = nullptr;
            ID3D11ClassInstance* csInst[D3D11_SHADER_MAX_INTERFACES] = {};
            UINT csInstCount = D3D11_SHADER_MAX_INTERFACES;
            ID3D11ShaderResourceView* srvs[5] = {};
            ID3D11UnorderedAccessView* uavs[2] = {};
            ID3D11SamplerState* sam = nullptr;
            ID3D11Buffer* cb = nullptr;
        };

        void ReadConfig(bool& outReq, float& outStrength)
        {
            outReq = DiagnosticSwitch::Requested(kEnvSwitch, kIniSection, kIniKey);
            outStrength = kDefaultStrength;
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            char buf[64] = {};
            if (GetPrivateProfileStringA(kIniSection, kIniStrengthKey, "", buf, sizeof(buf), iniPath.c_str()) > 0)
            {
                const float v = std::strtof(buf, nullptr);
                if (std::isfinite(v))
                    outStrength = (std::clamp)(v, 0.0f, 2.0f);
            }
        }
    }

    void InitializeDx11Ssr()
    {
        bool req = false;
        float strength = kDefaultStrength;
        ReadConfig(req, strength);
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Strength = strength;
        }
        g_Requested.store(req, std::memory_order_release);
        if (req)
            LogShimA(LogLevel::Info, kComponent, "[SSR] ScreenSpaceReflections requested (strength=%.2f); waits for DX11 Enhanced + HdrPipeline", strength);
    }

    void ReloadDx11SsrConfig()
    {
        bool req = false;
        float strength = kDefaultStrength;
        ReadConfig(req, strength);
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Strength = strength;
            if (!req)
                g_Runtime.hasPrev = false;
        }
        g_Requested.store(req, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "[SSR] options: ScreenSpaceReflections %s (strength=%.2f)", req ? "on" : "off", strength);
    }

    bool Dx11SsrRender(ID3D11DeviceContext* ctx,
                       ID3D11ShaderResourceView* hdrColorSrv,
                       ID3D11DepthStencilView* mainDsv,
                       uint32_t fullWidth,
                       uint32_t fullHeight,
                       SsrCompositeBinding& outBinding)
    {
        outBinding = {};
        if (!g_Requested.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire))
            return false;
        if (RenderProfiles::Exports::GetEffectiveRenderProfile() != RenderProfiles::Abi::kProfileEnhanced)
            return false;
        if (!ctx || !hdrColorSrv || !mainDsv || fullWidth < 64 || fullHeight < 64)
            return false;

        FrameBridge::CameraSnapshot cam{};
        if (!FrameBridge::ObserveViewportCamera(cam))
            return false;

        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!EnsureDevice(ctx))
            return false;

        ComPtr<ID3D11Resource> dsvRes;
        mainDsv->GetResource(&dsvRes);
        ComPtr<ID3D11Texture2D> dsvTex;
        if (!dsvRes || FAILED(dsvRes.As(&dsvTex)))
            return false;
        D3D11_TEXTURE2D_DESC dsvDesc{};
        dsvTex->GetDesc(&dsvDesc);
        if (dsvDesc.Width != fullWidth || dsvDesc.Height != fullHeight)
            return false;
        if (!EnsureSized(g_Runtime.device.Get(), dsvDesc))
            return false;

        ctx->CopyResource(g_Runtime.depthCopy.Get(), dsvTex.Get());

        float currVP[16]{}, invView[16]{}, currToPrev[16]{};
        MultiplyMat4(cam.projection, cam.view, currVP);
        InvertRigidView(cam.view, invView);
        if (g_Runtime.hasPrev)
            MultiplyMat4(g_Runtime.prevViewProj, invView, currToPrev);
        else
            std::memcpy(currToPrev, cam.projection, sizeof(currToPrev));

        SsrCb cb{};
        std::memcpy(cb.proj, cam.projection, sizeof(cb.proj));
        std::memcpy(cb.currToPrevClip, currToPrev, sizeof(cb.currToPrevClip));
        std::memcpy(cb.invView, invView, sizeof(cb.invView));
        cb.projTerms[0] = cam.projection[0];
        cb.projTerms[1] = cam.projection[5];
        cb.projTerms[2] = cam.projection[10];
        cb.projTerms[3] = cam.projection[11];
        cb.projTerms2[0] = cam.projection[14];
        cb.projTerms2[1] = 1.0f;
        cb.projTerms2[2] = static_cast<float>(fullWidth);
        cb.projTerms2[3] = static_cast<float>(fullHeight);
        cb.dims[0] = g_Runtime.halfW;
        cb.dims[1] = g_Runtime.halfH;
        cb.dims[2] = g_Runtime.frameIdx;
        cb.dims[3] = g_Runtime.hasPrev ? 0u : 1u;
        ctx->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, &cb, 0, 0);

        // Harvest timing.
        TimingSlot& tSlot = g_Runtime.timing[g_Runtime.timingCursor];
        if (tSlot.inFlight && tSlot.disjoint && tSlot.start && tSlot.end)
        {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            UINT64 t0 = 0, t1 = 0;
            if (ctx->GetData(tSlot.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                ctx->GetData(tSlot.start.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                ctx->GetData(tSlot.end.Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK)
            {
                tSlot.inFlight = false;
                if (!dj.Disjoint && dj.Frequency > 0 && t1 >= t0)
                {
                    g_Runtime.timingSumMs += (static_cast<double>(t1 - t0) * 1000.0) / static_cast<double>(dj.Frequency);
                    if (++g_Runtime.timingSamples >= kTimingBatch)
                    {
                        LogShimA(LogLevel::Info, kComponent, "[SSR] gpu avg=%.3f ms over %u frames (%ux%u half-res)",
                            g_Runtime.timingSumMs / static_cast<double>(g_Runtime.timingSamples),
                            g_Runtime.timingSamples, g_Runtime.halfW, g_Runtime.halfH);
                        g_Runtime.timingSumMs = 0.0;
                        g_Runtime.timingSamples = 0;
                    }
                }
            }
        }
        const bool doTime = !tSlot.inFlight && tSlot.disjoint && tSlot.start && tSlot.end;
        if (doTime) { ctx->Begin(tSlot.disjoint.Get()); ctx->End(tSlot.start.Get()); }

        {
            ComputeStateGuard guard(ctx);
            ID3D11Buffer* cbuf = g_Runtime.constants.Get();
            ID3D11SamplerState* sam = g_Runtime.linearClamp.Get();
            ctx->CSSetConstantBuffers(0, 1, &cbuf);
            ctx->CSSetSamplers(0, 1, &sam);

            ID3D11ShaderResourceView* nullSrvs[5] = {};
            ID3D11UnorderedAccessView* nullUavs[2] = {};
            const uint32_t gx = (g_Runtime.halfW + 7u) / 8u;
            const uint32_t gy = (g_Runtime.halfH + 7u) / 8u;

            // Pass 1: half-res linear depth.
            {
                ID3D11ShaderResourceView* srv = g_Runtime.depthCopySrv.Get();
                ID3D11UnorderedAccessView* uav = g_Runtime.depthHalfUav.Get();
                ctx->CSSetShader(dsvDesc.SampleDesc.Count > 1 ? g_Runtime.csDepthHalfMsaa.Get() : g_Runtime.csDepthHalf.Get(), nullptr, 0);
                ctx->CSSetShaderResources(0, 1, &srv);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                ctx->Dispatch(gx, gy, 1);
                ctx->CSSetShaderResources(0, 5, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }

            // Pass 2: SSR raymarch -> ssrRaw.
            {
                ID3D11ShaderResourceView* srvs[2] = { g_Runtime.depthHalfSrv.Get(), hdrColorSrv };
                ID3D11UnorderedAccessView* uav = g_Runtime.ssrRawUav.Get();
                ctx->CSSetShader(g_Runtime.csTrace.Get(), nullptr, 0);
                ctx->CSSetShaderResources(1, 2, srvs);
                ctx->CSSetUnorderedAccessViews(1, 1, &uav, nullptr);
                ctx->Dispatch(gx, gy, 1);
                ctx->CSSetShaderResources(0, 5, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }

            // Pass 3: Temporal accumulate -> ssrHist[currIdx].
            const uint32_t prevIdx = g_Runtime.histIdx;
            const uint32_t currIdx = 1u - prevIdx;
            {
                ID3D11ShaderResourceView* srvs[4] = {
                    g_Runtime.depthHalfSrv.Get(), nullptr, g_Runtime.ssrRawSrv.Get(), g_Runtime.ssrHistSrv[prevIdx].Get()
                };
                ID3D11UnorderedAccessView* uav = g_Runtime.ssrHistUav[currIdx].Get();
                ctx->CSSetShader(g_Runtime.csTemporal.Get(), nullptr, 0);
                ctx->CSSetShaderResources(1, 4, srvs);
                ctx->CSSetUnorderedAccessViews(1, 1, &uav, nullptr);
                ctx->Dispatch(gx, gy, 1);
                ctx->CSSetShaderResources(0, 5, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }
            g_Runtime.histIdx = currIdx;
        }

        if (doTime)
        {
            ctx->End(tSlot.end.Get());
            ctx->End(tSlot.disjoint.Get());
            tSlot.inFlight = true;
            g_Runtime.timingCursor = (g_Runtime.timingCursor + 1u) % kTimingRing;
        }

        std::memcpy(g_Runtime.prevViewProj, currVP, sizeof(currVP));
        g_Runtime.hasPrev = true;
        ++g_Runtime.frameIdx;

        outBinding.ssrSrv = g_Runtime.ssrHistSrv[g_Runtime.histIdx].Get();
        outBinding.strength = g_Strength;
        if (!g_LoggedActive)
        {
            g_LoggedActive = true;
            LogShimA(LogLevel::Info, kComponent, "[SSR] active: half-res %ux%u, strength=%.2f",
                g_Runtime.halfW, g_Runtime.halfH, g_Strength);
        }
        return true;
    }

    void ShutdownDx11Ssr()
    {
        g_Requested.store(false, std::memory_order_release);
        g_Shutdown.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Runtime.Reset();
    }
}
