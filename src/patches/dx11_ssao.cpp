// dx11_ssao.cpp
//
// Last-frame screen-space ambient occlusion for DX11 Enhanced
// ([DX11Enhanced] ScreenSpaceAO, include/dx11_ssao.h). Render-only.
//
// The scene pass is the first pass of a frame that renders the main
// viewport's camera, not reflected (Root::getNextFrameNumber marks
// frames). With the compositor chain on (bloom/glow) that is an RTT
// viewport, and the main viewport itself only composites a quad; without
// it, it is the main viewport. Shadow cascades, the glow pass and the composite
// never see the AO.
//
// Frame N, world/HUD seam of the scene pass (first render queue group >= 60;
// its postRenderQueues if no such group is queued):
//   1. the bound DSV's texture is copied into an owned typeless twin with a
//      shader-resource view (the game creates it without one; MSAA depth
//      cannot be resolved, so the AO pass reads sample 0 of the copy),
//   2. a compute pass writes half-resolution AO + clip w (R16G16F), 8
//      directions x 3 steps from depth-reconstructed positions and normals,
//   3. a separable depth-aware 9-tap blur (x, then y) smooths it,
//   4. the main camera's view/projection are kept next to it.
// Frame N+1, scene pass preRenderQueues: the AO goes to PS t34 and a
// current-view -> frame-N-clip matrix to t35 for the Enhanced SM4 base and
// terrain shaders (see OSE_SSAO_BLOCK in those files). Any other viewport,
// and the seam itself, unbind the slots first.
//
// Only compute-shader state is touched, and it is restored. The GPU cost is
// measured with timestamp queries and logged ([SSAO] gpu ...).
// Fails closed: a non-D3D11 renderer, a non-Enhanced profile, a missing or
// unsupported depth buffer or camera leaves the slots unbound (AO = 1) and
// logs one line naming the reason.
#include "dx11_ssao.h"
#include "dx11_ssao_policy.h"
#include "ogre_enhanced_light_selection.h"

#include "bzr_hooks_internal.h"
#include "diagnostic_switch.h"
#include "engine_globals.h"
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
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        using Ssao::Standby;

        constexpr char kComponent[] = "dx11-ssao";
        constexpr char kEnvironmentSwitch[] = "OPENSHIM_DX11_ENHANCED_SSAO";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "ScreenSpaceAO";
        constexpr char kIniStrengthKey[] = "ScreenSpaceAOStrength";
        constexpr char kIniDirectKey[] = "ScreenSpaceAODirect";
        constexpr char kDirectSwitch[] = "OPENSHIM_DX11_ENHANCED_SSAO_DIRECT";
        constexpr char kDebugSwitch[] = "OPENSHIM_SSAO_DEBUG";
        // Groups 60 and up are screen-space (dx11_enhanced_fxaa.cpp).
        constexpr unsigned kFirstScreenSpaceGroup = 60;

        // GTAO tuning (world units are metres).
        constexpr float kWorldRadius = 2.5f;
        constexpr float kIntensity = 1.35f;       // power exponent on analytic GTAO visibility
        constexpr float kMaxScreenRadius = 96.0f; // full-resolution pixels
        constexpr float kMaxDistance = 400.0f;    // clip w; AO fades out before it
        constexpr unsigned kTimingRing = 4;
        constexpr unsigned kTimingBatch = 300;

        constexpr char kShader[] = R"(
#ifdef MULTISAMPLED
Texture2DMS<float> depthInput : register(t0);
float LoadDepth(int2 p) { return depthInput.Load(p, 0); }
#else
Texture2D<float> depthInput : register(t0);
float LoadDepth(int2 p) { return depthInput.Load(int3(p, 0)); }
#endif
Texture2D<float4> blurInput : register(t1);
Texture2D<float> linearDepthHalf : register(t2);
Texture2D<float> linearDepthQuarter : register(t3);
Texture2D<float> contactInput : register(t4);
RWTexture2D<float4> output : register(u0);
RWTexture2D<float> depthOutput : register(u1);
RWTexture2D<unorm float> contactOutput : register(u2);
cbuffer Parameters : register(b0)
{
    float4 projection;  // P00, P11, P22, P23
    float4 projection2; // P32, clear depth, full width, full height
    float4 aoParams;    // world radius, intensity, max screen radius (full px), max distance
    uint4 dims;         // AO width, AO height, quarter width | (quarter height << 16), blur axis (0 = x, 1 = y)
    float4 sunViewDir;  // xyz = normalized view-space direction toward sun, w = 1 if valid else 0
};

static const float kPi = 3.14159265;
static const float kHalfPi = 1.57079633;
// Small tangent-plane angle bias (~11.5 deg) so shallow creases between
// low-poly terrain triangles do not read as facet lines.
static const float kHorizonAngleBias = 0.20;
// Octahedral unit-vector encoding/decoding for compact view-space bent normals.
float2 EncodeOct(float3 n)
{
    float invL1 = 1.0 / max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    float2 p = n.xy * invL1;
    if (n.z < 0.0)
    {
        float2 s = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
        p = (1.0 - abs(p.yx)) * s;
    }
    return p;
}
float3 DecodeOct(float2 e)
{
    float3 v = float3(e.xy, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0)
    {
        float2 s = float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
        v.xy = (1.0 - abs(v.yx)) * s;
    }
    return normalize(v);
}
bool ValidDepth(float d) { return abs(d - projection2.y) > 1.0e-7; }
float ClipW(float d) { return projection2.x * (projection.w / (d * projection2.x - projection.z)); }
float3 ViewPositionFromFullPx(float2 pixel, float w)
{
    float2 ndc = float2((pixel.x + 0.5) / projection2.z * 2.0 - 1.0,
                        1.0 - (pixel.y + 0.5) / projection2.w * 2.0);
    return float3(ndc.x * w / projection.x, ndc.y * w / projection.y, w / projection2.x);
}
bool ViewAtHalf(int2 halfCoord, out float3 position, out float w)
{
    w = linearDepthHalf.Load(int3(halfCoord, 0));
    float2 fullPx = min(float2(halfCoord) * 2.0, projection2.zw - 1.0);
    position = ViewPositionFromFullPx(fullPx, w);
    return w > 0.0;
}
bool ViewAtQuarter(int2 qCoord, out float3 position)
{
    float w = linearDepthQuarter.Load(int3(qCoord, 0));
    float2 fullPx = min(float2(qCoord) * 4.0 + 1.0, projection2.zw - 1.0);
    position = ViewPositionFromFullPx(fullPx, w);
    return w > 0.0;
}

// Pass 1: linearize full-res depth into half-res positive clip-w (0 = sky).
[numthreads(8, 8, 1)]
void DepthHalfMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    int2 limit = int2(projection2.zw) - 1;
    int2 full = min(int2(id.xy) * 2, limit);
    float d = LoadDepth(full);
    float w = ClipW(d);
    depthOutput[id.xy] = (ValidDepth(d) && w > 0.0) ? w : 0.0;
}

// Pass 2: 2x2 min-depth downsample into quarter-res for cache-friendly wide GTAO taps.
[numthreads(8, 8, 1)]
void DepthQuarterMain(uint3 id : SV_DispatchThreadID)
{
    uint qWidth = dims.z & 0xFFFFu;
    uint qHeight = dims.z >> 16;
    if (id.x >= qWidth || id.y >= qHeight)
        return;
    int2 halfLimit = int2(dims.xy) - 1;
    int2 base = int2(id.xy) * 2;
    float w00 = linearDepthHalf.Load(int3(min(base + int2(0, 0), halfLimit), 0));
    float w10 = linearDepthHalf.Load(int3(min(base + int2(1, 0), halfLimit), 0));
    float w01 = linearDepthHalf.Load(int3(min(base + int2(0, 1), halfLimit), 0));
    float w11 = linearDepthHalf.Load(int3(min(base + int2(1, 1), halfLimit), 0));
    float best = 1.0e30;
    if (w00 > 0.0) best = min(best, w00);
    if (w10 > 0.0) best = min(best, w10);
    if (w01 > 0.0) best = min(best, w01);
    if (w11 > 0.0) best = min(best, w11);
    depthOutput[id.xy] = best < 1.0e29 ? best : 0.0;
}

// Per-axis neighbour with the smaller depth step, so edges do not bend it.
float3 NormalHalf(int2 c, float3 p, int2 halfLimit)
{
    float3 a, b, d1, d2;
    float wa, wb, wc, wd;
    bool va = ViewAtHalf(min(c + int2(1, 0), halfLimit), a, wa);
    bool vb = ViewAtHalf(max(c - int2(1, 0), int2(0, 0)), b, wb);
    bool vc = ViewAtHalf(min(c + int2(0, 1), halfLimit), d1, wc);
    bool vd = ViewAtHalf(max(c - int2(0, 1), int2(0, 0)), d2, wd);
    float ea = va ? abs(a.z - p.z) : 1.0e30;
    float eb = vb ? abs(b.z - p.z) : 1.0e30;
    float ec = vc ? abs(d1.z - p.z) : 1.0e30;
    float ed = vd ? abs(d2.z - p.z) : 1.0e30;
    float3 dx = ea < eb ? a - p : p - b;
    float3 dy = ec < ed ? d1 - p : p - d2;
    float3 n = cross(dx, dy);
    float len = length(n);
    n = len > 1.0e-12 ? n / len : normalize(-p);
    return dot(n, p) > 0.0 ? -n : n;
}

// Pass 3: Ground-Truth Ambient Occlusion (Jimenez et al. 2016) over 3 slices x
// 3 steps per side (18 samples total), reading half-res linear depth for near
// taps and quarter-res min-depth for wide taps.
[numthreads(8, 8, 1)]
void AoMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    int2 c = int2(id.xy);
    int2 halfLimit = int2(dims.xy) - 1;
    int2 quarterLimit = int2(dims.z & 0xFFFFu, dims.z >> 16) - 1;
    float3 p;
    float w;
    if (!ViewAtHalf(c, p, w))
    {
        output[id.xy] = float4(1.0, 0.0, 0.0, 0.0);
        contactOutput[id.xy] = 1.0;
        return;
    }
    float radiusPx = min(aoParams.x * projection.x * 0.5 * projection2.z / w, aoParams.z);
    if (w >= aoParams.w || radiusPx < 2.0)
    {
        output[id.xy] = float4(1.0, w, 0.0, 0.0);
        contactOutput[id.xy] = 1.0;
        return;
    }
    float3 n = NormalHalf(c, p, halfLimit);
    float3 V = normalize(-p);
    // Interleaved gradient noise: per-pixel rotation and step jitter, no
    // temporal component, so a still camera gives a still image.
    float noise = frac(52.9829189 * frac(dot(float2(id.xy), float2(0.06711056, 0.00583715))));
    float noiseStep = frac(noise * 7.31 + 0.17);
    float radiusHalfPx = radiusPx * 0.5;
    float radius2 = aoParams.x * aoParams.x;
    float invFalloffRange = 1.0 / max(radius2 * 0.75, 1.0e-4);

    float visibilitySum = 0.0;
    float weightSum = 0.0;
    float3 bentNormalSum = float3(0.0, 0.0, 0.0);

    [unroll] for (int slice = 0; slice < 3; ++slice)
    {
        float phi = (float(slice) + noise) * (kPi / 3.0);
        float2 omega = float2(cos(phi), sin(phi));
        // Screen +Y is down; view +Y is up.
        float3 sliceDir = float3(omega.x, -omega.y, 0.0);
        float3 orthoDir = sliceDir - dot(sliceDir, V) * V;
        float orthoLen = length(orthoDir);
        float3 T = orthoLen > 1.0e-5 ? orthoDir / orthoLen : float3(1.0, 0.0, 0.0);
        float3 B = cross(V, T);
        float3 projN = n - B * dot(n, B);
        float projNLen = length(projN);
        if (projNLen < 1.0e-5)
            continue;
        float3 nSlice = projN / projNLen;
        float cosN = clamp(dot(nSlice, V), -1.0, 1.0);
        float sinN = dot(nSlice, T);
        float gamma = atan2(sinN, cosN);

        float maxCos1 = -1.0;
        float maxCos2 = -1.0;

        [unroll] for (int step = 0; step < 3; ++step)
        {
            // Quadratic step distribution concentrates precision near the surface.
            float u = (float(step) + 0.25 + 0.5 * noiseStep) / 3.0;
            float distHalf = max(u * u * radiusHalfPx, 1.0);
            float2 delta = omega * distHalf;
            bool useQuarter = distHalf > 8.0;

            float3 s1, s2;
            bool v1, v2;
            if (useQuarter)
            {
                int2 q1 = clamp(int2(round((float2(c) + delta) * 0.5)), int2(0, 0), quarterLimit);
                int2 q2 = clamp(int2(round((float2(c) - delta) * 0.5)), int2(0, 0), quarterLimit);
                v1 = ViewAtQuarter(q1, s1);
                v2 = ViewAtQuarter(q2, s2);
            }
            else
            {
                float dummyW;
                int2 h1c = clamp(int2(round(float2(c) + delta)), int2(0, 0), halfLimit);
                int2 h2c = clamp(int2(round(float2(c) - delta)), int2(0, 0), halfLimit);
                v1 = ViewAtHalf(h1c, s1, dummyW);
                v2 = ViewAtHalf(h2c, s2, dummyW);
            }

            if (v1)
            {
                float3 dVec = s1 - p;
                float d2 = dot(dVec, dVec);
                float falloff = saturate((radius2 - d2) * invFalloffRange);
                float hCos = dot(dVec, V) * rsqrt(d2 + 1.0e-6);
                maxCos1 = max(maxCos1, lerp(-1.0, hCos, falloff));
            }
            if (v2)
            {
                float3 dVec = s2 - p;
                float d2 = dot(dVec, dVec);
                float falloff = saturate((radius2 - d2) * invFalloffRange);
                float hCos = dot(dVec, V) * rsqrt(d2 + 1.0e-6);
                maxCos2 = max(maxCos2, lerp(-1.0, hCos, falloff));
            }
        }

        // Convert horizon cosines to polar angles [0, pi], clamp to the surface
        // hemisphere, and apply a small tangent bias against terrain faceting.
        float h1 = acos(clamp(maxCos1, -1.0, 1.0));
        float h2 = acos(clamp(maxCos2, -1.0, 1.0));
        float h1Max = min(kPi, gamma + kHalfPi);
        float h2Max = min(kPi, kHalfPi - gamma);
        h1 = min(h1 + kHorizonAngleBias, h1Max);
        h2 = min(h2 + kHorizonAngleBias, h2Max);

        float v1Int = 0.25 * (-cos(2.0 * h1 - gamma) + cosN + 2.0 * h1 * sinN);
        float v2Int = 0.25 * (-cos(2.0 * h2 + gamma) + cosN - 2.0 * h2 * sinN);
        float flatNorm = max(cosN + gamma * sinN, 1.0e-4);
        float sliceVis = saturate((v1Int + v2Int) / flatNorm);

        visibilitySum += sliceVis * projNLen;
        weightSum += projNLen;
        // Average unoccluded direction in the slice plane (GTAO bent normal).
        float bentAngle = 0.5 * (h1 - h2);
        float3 bentSlice = cos(bentAngle) * V + sin(bentAngle) * T;
        bentNormalSum += bentSlice * projNLen;
    }

    float ao = weightSum > 1.0e-5 ? saturate(visibilitySum / weightSum) : 1.0;
    ao = pow(max(ao, 1.0e-4), aoParams.y);
    ao = lerp(ao, 1.0, saturate((w - aoParams.w * 0.75) / (aoParams.w * 0.25)));
    float bentLen = length(bentNormalSum);
    float3 bentNormal = bentLen > 1.0e-5 ? (bentNormalSum / bentLen) : n;
    // Ensure the bent normal stays in the visible hemisphere.
    if (dot(bentNormal, n) < 0.0)
        bentNormal = n;
    float2 bentOct = EncodeOct(bentNormal);
    output[id.xy] = float4(ao, w, bentOct.x, bentOct.y);

    // Screen-space contact shadow: short 5-step raymarch toward the directional
    // sun in linear half-res depth (near/mid range < 120 m) to catch fine
    // contact shadows under hover-skirts, treads, and walker feet where PSSM's
    // normal-offset bias detaches shadows.
    float contactShadow = 1.0;
    if (sunViewDir.w > 0.5 && w < 120.0 && dot(n, sunViewDir.xyz) > 0.05)
    {
        float rayLen = clamp(1.2 + w * 0.015, 1.2, 2.5);
        float maxThickness = clamp(0.35 + w * 0.005, 0.35, 0.85);
        float minThickness = 0.04 + w * 0.001;
        float occluded = 0.0;
        [unroll] for (int cs = 0; cs < 5; ++cs)
        {
            float t = (float(cs) + 0.35 + 0.5 * noiseStep) / 5.0;
            float3 rayPos = p + sunViewDir.xyz * (t * rayLen);
            float rayW = projection2.x * rayPos.z;
            if (rayW <= 0.1)
                break;
            float2 rayNdc = float2(rayPos.x * projection.x / rayW, rayPos.y * projection.y / rayW);
            if (abs(rayNdc.x) >= 1.0 || abs(rayNdc.y) >= 1.0)
                break;
            float2 fullPx = float2((rayNdc.x * 0.5 + 0.5) * projection2.z - 0.5,
                                   (0.5 - rayNdc.y * 0.5) * projection2.w - 0.5);
            int2 q = clamp(int2(round(fullPx * 0.5)), int2(0, 0), halfLimit);
            float sampleW = linearDepthHalf.Load(int3(q, 0));
            if (sampleW > 0.0)
            {
                float delta = rayW - sampleW;
                if (delta > minThickness && delta < maxThickness)
                {
                    float hit = smoothstep(minThickness, minThickness * 2.5, delta)
                              * (1.0 - smoothstep(maxThickness * 0.65, maxThickness, delta));
                    occluded = max(occluded, hit * (1.0 - t * 0.35));
                }
            }
        }
        float distFade = 1.0 - smoothstep(90.0, 120.0, w);
        contactShadow = 1.0 - occluded * distFade * 0.85;
    }
    contactOutput[id.xy] = contactShadow;
}

[numthreads(8, 8, 1)]
void BlurMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    int2 c = int2(id.xy);
    float4 center = blurInput.Load(int3(c, 0));
    float centerContact = contactInput.Load(int3(c, 0));
    if (center.y <= 0.0)
    {
        output[c] = center;
        contactOutput[c] = centerContact;
        return;
    }
    int2 axis = dims.w == 0 ? int2(1, 0) : int2(0, 1);
    int2 limit = int2(dims.xy) - 1;
    float sumAo = center.x;
    float3 sumBent = DecodeOct(center.zw);
    float weightAo = 1.0;
    float sumContact = centerContact;
    float weightContact = 1.0;
    [unroll] for (int i = -4; i <= 4; ++i)
    {
        if (i == 0)
            continue;
        int2 tapCoord = clamp(c + axis * i, int2(0, 0), limit);
        float4 s = blurInput.Load(int3(tapCoord, 0));
        float gaussian = exp(-(i * i) / 12.5);
        float depth = s.y > 0.0 ? saturate(1.0 - abs(s.y - center.y) / (0.04 * center.y)) : 0.0;
        float wTap = gaussian * depth;
        sumAo += s.x * wTap;
        sumBent += DecodeOct(s.zw) * wTap;
        weightAo += wTap;
        // Keep contact shadows crisp: only blend immediate +/-1 bilateral neighbours.
        if (abs(i) <= 1)
        {
            float cTap = contactInput.Load(int3(tapCoord, 0));
            float wc = 0.5 * depth;
            sumContact += cTap * wc;
            weightContact += wc;
        }
    }
    float bentLen = length(sumBent);
    float2 outBent = bentLen > 1.0e-5 ? EncodeOct(sumBent / bentLen) : center.zw;
    output[c] = float4(sumAo / weightAo, center.y, outBent.x, outBent.y);
    contactOutput[c] = sumContact / weightContact;
}
)";

        struct ComputeConstants
        {
            float projection[4];
            float projection2[4];
            float aoParams[4];
            std::uint32_t dims[4];
            float sunViewDir[4];
        };
        static_assert(sizeof(ComputeConstants) == 80, "constant buffer layout");

        struct Timing
        {
            ComPtr<ID3D11Query> disjoint, start, copied, end;
            bool pending = false;
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11ComputeShader> depthHalfShader, depthQuarterShader, aoShader, blurShader;
            UINT aoShaderSamples = 0;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11Texture2D> paramsTexture;
            ComPtr<ID3D11ShaderResourceView> paramsSrv;
            // Depth copy, keyed by the game texture's description.
            D3D11_TEXTURE2D_DESC depthDesc{};
            ComPtr<ID3D11Texture2D> depthCopy;
            ComPtr<ID3D11ShaderResourceView> depthSrv;
            // Linearized half-res and quarter-res depth pyramid (R32F).
            UINT quarterWidth = 0, quarterHeight = 0;
            ComPtr<ID3D11Texture2D> depthHalf, depthQuarter;
            ComPtr<ID3D11ShaderResourceView> depthHalfSrv, depthQuarterSrv;
            ComPtr<ID3D11UnorderedAccessView> depthHalfUav, depthQuarterUav;
            // aoA holds the result that t34 reads (R16G16B16A16F: ao, clipW, bentOct.xy);
            // contactA holds the crisp contact shadow that t36 reads (R8_UNORM).
            UINT aoWidth = 0, aoHeight = 0;
            UINT depthFullWidth = 0, depthFullHeight = 0; // camera size the AO was computed for
            ComPtr<ID3D11Texture2D> aoA, aoB;
            ComPtr<ID3D11ShaderResourceView> aoASrv, aoBSrv;
            ComPtr<ID3D11UnorderedAccessView> aoAUav, aoBUav;
            ComPtr<ID3D11Texture2D> contactA, contactB;
            ComPtr<ID3D11ShaderResourceView> contactASrv, contactBSrv;
            ComPtr<ID3D11UnorderedAccessView> contactAUav, contactBUav;
            Timing timing[kTimingRing];
            unsigned timingNext = 0;
            bool failed = false;
            // EnsureSized failure, latched on what it was asked for: retried
            // only when the depth description or the camera size changes.
            bool sizedFailed = false;
            D3D11_TEXTURE2D_DESC failedDesc{};
            UINT failedWidth = 0, failedHeight = 0;

            void ReleaseSized()
            {
                depthDesc = {};
                depthCopy.Reset(); depthSrv.Reset();
                quarterWidth = quarterHeight = 0;
                depthHalf.Reset(); depthQuarter.Reset();
                depthHalfSrv.Reset(); depthQuarterSrv.Reset();
                depthHalfUav.Reset(); depthQuarterUav.Reset();
                aoWidth = aoHeight = 0;
                depthFullWidth = depthFullHeight = 0;
                aoA.Reset(); aoB.Reset(); aoASrv.Reset(); aoBSrv.Reset(); aoAUav.Reset(); aoBUav.Reset();
                contactA.Reset(); contactB.Reset();
                contactASrv.Reset(); contactBSrv.Reset();
                contactAUav.Reset(); contactBUav.Reset();
            }

            void Reset()
            {
                ReleaseSized();
                for (Timing& t : timing) t = Timing{};
                timingNext = 0;
                paramsSrv.Reset(); paramsTexture.Reset(); constants.Reset();
                blurShader.Reset(); aoShader.Reset();
                depthQuarterShader.Reset(); depthHalfShader.Reset(); aoShaderSamples = 0;
                context.Reset(); device.Reset();
                failed = false;
                sizedFailed = false;
                failedDesc = {};
                failedWidth = failedHeight = 0;
            }
        };

        struct History
        {
            bool valid = false;
            float view[16] = {};
            float projection[16] = {};
            float origin[3] = {};
            bool hasOrigin = false;
            ID3D11Device* device = nullptr; // identity only
        };

        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<bool> g_WorldChanged{ false };
        float g_Strength = Ssao::kDefaultStrength;
        float g_Direct = Ssao::kDefaultDirect;
        int g_DebugMode = 0;
        std::mutex g_Mutex;
        Runtime g_Runtime;
        History g_History;
        bool g_Bound = false;
        bool g_PassDoneThisFrame = false;
        // The world is the first main-camera pass of a frame: with the
        // compositor chain (bloom/glow) it is an RTT viewport and the main
        // viewport only composites a quad; without the chain the main
        // viewport is the scene pass.
        bool g_InScenePass = false;
        unsigned long g_SceneFrame = ~0ul; // frame whose scene pass was claimed
        // preRenderQueues/postRenderQueues nest (an RTT updated inside a
        // pass): the outer pass's state is restored when the inner one ends.
        constexpr unsigned kMaxPassDepth = 8;
        bool g_PassStack[kMaxPassDepth] = {};
        unsigned g_PassDepth = 0;
        unsigned g_LoggedStandby = 0;
        bool g_LoggedComputed = false;
        bool g_LoggedBound = false;
        bool g_LoggedScene = false;
        Standby g_LastStandby = Standby::None;

        // Timing accumulation.
        double g_TimingCopyMs = 0.0, g_TimingAoMs = 0.0, g_TimingMaxMs = 0.0;
        unsigned g_TimingSamples = 0, g_TimingBatches = 0;
        UINT g_TimingWidth = 0, g_TimingHeight = 0, g_TimingSampleCount = 0;

        // d3dcompiler from System32, loaded once on first use (latched).
        HMODULE g_CompilerModule = nullptr;
        decltype(&D3DCompile) g_Compile = nullptr;
        bool g_CompilerTried = false;

        void LogStandby(Standby reason, const char* detail = nullptr)
        {
            g_LastStandby = reason;
            const unsigned bit = 1u << static_cast<unsigned>(reason);
            if (g_LoggedStandby & bit)
                return;
            g_LoggedStandby |= bit;
            LogShimA(LogLevel::Info, kComponent, "[SSAO] ScreenSpaceAO requested but does nothing: %s%s%s",
                Ssao::Describe(reason), detail ? " - " : "", detail ? detail : "");
        }

        // ---- Ogre access (the same exports refraction and FXAA use) ---------

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemViewport = void*(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);
        using FnRenderQueueListener = void(__thiscall*)(void*, void*);
        using FnViewportCamera = void*(__thiscall*)(void*);
        using FnRootFrameNumber = unsigned long(__thiscall*)(void*);
        using FnFrustumReflected = bool(__thiscall*)(void*);
        // Returns const std::string&; declared as a pointer so the SEH leaf
        // that calls it needs no unwinding (same ABI).
        using FnViewportScheme = const std::string*(__thiscall*)(void*);

        struct OgreApi
        {
            FnRootSingleton root = nullptr;
            FnRootRenderSystem renderSystem = nullptr;
            FnRenderSystemViewport currentViewport = nullptr;
            FnViewportCamera viewportCamera = nullptr;
            FnRootFrameNumber nextFrameNumber = nullptr;
            FnFrustumReflected isReflected = nullptr;
            FnViewportScheme materialScheme = nullptr;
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
            g_Ogre.viewportCamera = reinterpret_cast<FnViewportCamera>(
                GetProcAddress(ogre, "?getCamera@Viewport@Ogre@@QBEPAVCamera@2@XZ"));
            g_Ogre.nextFrameNumber = reinterpret_cast<FnRootFrameNumber>(
                GetProcAddress(ogre, "?getNextFrameNumber@Root@Ogre@@QBEKXZ"));
            g_Ogre.isReflected = reinterpret_cast<FnFrustumReflected>(
                GetProcAddress(ogre, "?isReflected@Frustum@Ogre@@UBE_NXZ"));
            g_Ogre.materialScheme = reinterpret_cast<FnViewportScheme>(GetProcAddress(ogre,
                "?getMaterialScheme@Viewport@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"));
            g_Ogre.addListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.removeListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?removeRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.getDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_Ogre.getContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            return g_Ogre.root && g_Ogre.renderSystem && g_Ogre.currentViewport && g_Ogre.viewportCamera &&
                   g_Ogre.nextFrameNumber && g_Ogre.isReflected && g_Ogre.materialScheme && g_Ogre.addListener &&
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

        // The pass now rendering, relative to the game's main viewport
        // (RenderGlobals record: SceneManager at +0x08, main viewport at +0x1C).
        struct PassFacts
        {
            bool mainCamera = false;    // renders the main viewport's camera, not reflected
            bool mainViewport = false;  // is the main viewport itself
            unsigned long frame = 0;    // Root::getNextFrameNumber
        };

        void CopySchemeGuarded(void* viewport, char (&out)[48])
        {
            __try
            {
                const std::string* scheme = g_Ogre.materialScheme(viewport);
                if (!scheme)
                    return;
                const size_t length = (std::min)(scheme->size(), sizeof(out) - 1);
                std::memcpy(out, scheme->data(), length);
                out[length] = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = 0;
            }
        }

        void LogSchemesGuarded(char (&scheme)[48], char (&mainScheme)[48])
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                void* root = g_Ogre.root();
                void* renderSystem = root ? g_Ogre.renderSystem(root) : nullptr;
                void* current = renderSystem ? g_Ogre.currentViewport(renderSystem) : nullptr;
                void* mainViewport = record ? *reinterpret_cast<void* const*>(record + 0x1C) : nullptr;
                if (current)
                    CopySchemeGuarded(current, scheme);
                if (mainViewport)
                    CopySchemeGuarded(mainViewport, mainScheme);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool CurrentPassGuarded(PassFacts& out)
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                void* root = g_Ogre.root();
                if (!record || !root)
                    return false;
                out.frame = g_Ogre.nextFrameNumber(root);
                void* mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
                void* renderSystem = g_Ogre.renderSystem(root);
                void* current = renderSystem ? g_Ogre.currentViewport(renderSystem) : nullptr;
                if (!mainViewport || !current)
                    return true;
                out.mainViewport = current == mainViewport;
                void* mainCamera = g_Ogre.viewportCamera(mainViewport);
                void* camera = g_Ogre.viewportCamera(current);
                out.mainCamera = mainCamera && camera == mainCamera && !g_Ogre.isReflected(camera);
                return true;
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

        bool ReadRenderOriginGuarded(float (&out)[3])
        {
            const uintptr_t address = Hooks::WorldRenderOriginAddr();
            if (!address)
                return false;
            __try
            {
                const float* origin = reinterpret_cast<const float*>(address);
                out[0] = origin[0];
                out[1] = origin[1];
                out[2] = origin[2];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
        }

        bool PassAllowed()
        {
            return g_Requested.load(std::memory_order_acquire) && !g_ShutdownRequested.load(std::memory_order_acquire);
        }

        bool ProfileIsEnhanced()
        {
            return RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced;
        }

        // ---- D3D resources ---------------------------------------------------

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
                LogShimA(LogLevel::Warn, kComponent, "[SSAO] d3dcompiler_47.dll/D3DCompile unavailable");
            return g_Compile != nullptr;
        }

        bool CompileCompute(const char* entry, bool multisampled, ComPtr<ID3D11ComputeShader>& shader)
        {
            if (!LoadCompiler())
                return false;
            const D3D_SHADER_MACRO defines[] = { { "MULTISAMPLED", "1" }, { nullptr, nullptr } };
            ComPtr<ID3DBlob> bytecode, errors;
            const HRESULT hr = g_Compile(kShader, std::strlen(kShader), "dx11_ssao", multisampled ? defines : nullptr,
                nullptr, entry, "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                &bytecode, &errors);
            if (FAILED(hr))
            {
                const bool text = errors && errors->GetBufferPointer() && errors->GetBufferSize();
                LogShimA(LogLevel::Error, kComponent, "[SSAO] %s compile failed hr=0x%08X: %.*s", entry,
                    static_cast<unsigned>(hr),
                    text ? static_cast<int>((std::min)(static_cast<SIZE_T>(4096), errors->GetBufferSize())) : 0,
                    text ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                return false;
            }
            return SUCCEEDED(g_Runtime.device->CreateComputeShader(
                bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader));
        }

        void Unbind(ID3D11DeviceContext* context)
        {
            if (!g_Bound || !context)
                return;
            ID3D11ShaderResourceView* nulls[3] = {};
            context->PSSetShaderResources(Ssao::kAoSlot, 3, nulls);
            g_Bound = false;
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
                g_History.valid = false;
                g_Bound = false;
                LogStandby(Standby::DeviceRemoved);
                return false;
            }
            if (g_Runtime.device.Get() == device.Get() && g_Runtime.context.Get() == context)
                return !g_Runtime.failed;
            if (g_Runtime.device)
                LogShimA(LogLevel::Info, kComponent, "[SSAO] device or context changed; AO resources recreated");
            g_Runtime.Reset();
            g_History.valid = false;
            g_Bound = false;
            g_Runtime.device = device;
            g_Runtime.context = context;
            bool ok = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0 &&
                      CompileCompute("DepthQuarterMain", false, g_Runtime.depthQuarterShader) &&
                      CompileCompute("AoMain", false, g_Runtime.aoShader) &&
                      CompileCompute("BlurMain", false, g_Runtime.blurShader);
            if (ok)
            {
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = sizeof(ComputeConstants);
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                ok = SUCCEEDED(device->CreateBuffer(&desc, nullptr, &g_Runtime.constants));
            }
            if (ok)
            {
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width = Ssao::kParamsTexels;
                desc.Height = 1;
                desc.MipLevels = 1;
                desc.ArraySize = 1;
                desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
                desc.SampleDesc.Count = 1;
                desc.Usage = D3D11_USAGE_DYNAMIC;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                ok = SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &g_Runtime.paramsTexture)) &&
                     SUCCEEDED(device->CreateShaderResourceView(g_Runtime.paramsTexture.Get(), nullptr, &g_Runtime.paramsSrv));
            }
            for (unsigned i = 0; ok && i < kTimingRing; ++i)
            {
                D3D11_QUERY_DESC disjoint{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
                D3D11_QUERY_DESC stamp{ D3D11_QUERY_TIMESTAMP, 0 };
                Timing& t = g_Runtime.timing[i];
                ok = SUCCEEDED(device->CreateQuery(&disjoint, &t.disjoint)) && SUCCEEDED(device->CreateQuery(&stamp, &t.start)) &&
                     SUCCEEDED(device->CreateQuery(&stamp, &t.copied)) && SUCCEEDED(device->CreateQuery(&stamp, &t.end));
            }
            if (!ok)
            {
                g_Runtime.failed = true;
                LogStandby(Standby::ResourceFailure, "device-level resources");
            }
            return ok;
        }

        bool DepthFormats(DXGI_FORMAT format, DXGI_FORMAT& copyFormat, DXGI_FORMAT& viewFormat)
        {
            switch (format)
            {
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_R24G8_TYPELESS:
                copyFormat = DXGI_FORMAT_R24G8_TYPELESS;
                viewFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                return true;
            case DXGI_FORMAT_D32_FLOAT:
            case DXGI_FORMAT_R32_TYPELESS:
                copyFormat = DXGI_FORMAT_R32_TYPELESS;
                viewFormat = DXGI_FORMAT_R32_FLOAT;
                return true;
            default:
                return false;
            }
        }

        bool SameDepthDesc(const D3D11_TEXTURE2D_DESC& a, const D3D11_TEXTURE2D_DESC& b)
        {
            return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format &&
                   a.SampleDesc.Count == b.SampleDesc.Count && a.SampleDesc.Quality == b.SampleDesc.Quality;
        }

        bool EnsureSized(const D3D11_TEXTURE2D_DESC& source, UINT fullWidth, UINT fullHeight)
        {
            const UINT aoWidth = (fullWidth + 1) / 2;
            const UINT aoHeight = (fullHeight + 1) / 2;
            if (g_Runtime.depthCopy && SameDepthDesc(g_Runtime.depthDesc, source) &&
                g_Runtime.depthFullWidth == fullWidth && g_Runtime.depthFullHeight == fullHeight &&
                g_Runtime.aoShaderSamples == source.SampleDesc.Count)
                return true;
            if (g_Runtime.sizedFailed && SameDepthDesc(g_Runtime.failedDesc, source) &&
                g_Runtime.failedWidth == fullWidth && g_Runtime.failedHeight == fullHeight)
                return false;
            g_Runtime.ReleaseSized();
            g_History.valid = false;
            DXGI_FORMAT copyFormat = DXGI_FORMAT_UNKNOWN, viewFormat = DXGI_FORMAT_UNKNOWN;
            DepthFormats(source.Format, copyFormat, viewFormat);
            ID3D11Device* device = g_Runtime.device.Get();

            D3D11_TEXTURE2D_DESC copy = source;
            copy.Format = copyFormat;
            copy.Usage = D3D11_USAGE_DEFAULT;
            copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            copy.CPUAccessFlags = 0;
            copy.MiscFlags = 0;
            HRESULT hr = device->CreateTexture2D(&copy, nullptr, &g_Runtime.depthCopy);
            D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = viewFormat;
            if (source.SampleDesc.Count > 1)
                srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
            else
            {
                srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                srv.Texture2D.MipLevels = 1;
            }
            if (SUCCEEDED(hr))
                hr = device->CreateShaderResourceView(g_Runtime.depthCopy.Get(), &srv, &g_Runtime.depthSrv);

            const UINT quarterWidth = (aoWidth + 1) / 2;
            const UINT quarterHeight = (aoHeight + 1) / 2;
            D3D11_TEXTURE2D_DESC linDepth{};
            linDepth.Width = aoWidth;
            linDepth.Height = aoHeight;
            linDepth.MipLevels = 1;
            linDepth.ArraySize = 1;
            linDepth.Format = DXGI_FORMAT_R32_FLOAT;
            linDepth.SampleDesc.Count = 1;
            linDepth.Usage = D3D11_USAGE_DEFAULT;
            linDepth.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&linDepth, nullptr, &g_Runtime.depthHalf);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.depthHalf.Get(), nullptr, &g_Runtime.depthHalfSrv);
            if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(g_Runtime.depthHalf.Get(), nullptr, &g_Runtime.depthHalfUav);
            linDepth.Width = quarterWidth;
            linDepth.Height = quarterHeight;
            if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&linDepth, nullptr, &g_Runtime.depthQuarter);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.depthQuarter.Get(), nullptr, &g_Runtime.depthQuarterSrv);
            if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(g_Runtime.depthQuarter.Get(), nullptr, &g_Runtime.depthQuarterUav);

            D3D11_TEXTURE2D_DESC ao{};
            ao.Width = aoWidth;
            ao.Height = aoHeight;
            ao.MipLevels = 1;
            ao.ArraySize = 1;
            ao.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            ao.SampleDesc.Count = 1;
            ao.Usage = D3D11_USAGE_DEFAULT;
            ao.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&ao, nullptr, &g_Runtime.aoA);
            if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&ao, nullptr, &g_Runtime.aoB);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.aoA.Get(), nullptr, &g_Runtime.aoASrv);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.aoB.Get(), nullptr, &g_Runtime.aoBSrv);
            if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(g_Runtime.aoA.Get(), nullptr, &g_Runtime.aoAUav);
            if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(g_Runtime.aoB.Get(), nullptr, &g_Runtime.aoBUav);

            D3D11_TEXTURE2D_DESC contact = ao;
            contact.Format = DXGI_FORMAT_R8_UNORM;
            if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&contact, nullptr, &g_Runtime.contactA);
            if (SUCCEEDED(hr)) hr = device->CreateTexture2D(&contact, nullptr, &g_Runtime.contactB);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.contactA.Get(), nullptr, &g_Runtime.contactASrv);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.contactB.Get(), nullptr, &g_Runtime.contactBSrv);
            if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(g_Runtime.contactA.Get(), nullptr, &g_Runtime.contactAUav);
            if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(g_Runtime.contactB.Get(), nullptr, &g_Runtime.contactBUav);
            const bool multisampled = source.SampleDesc.Count > 1;
            if (SUCCEEDED(hr) && (!g_Runtime.depthHalfShader || g_Runtime.aoShaderSamples != source.SampleDesc.Count))
            {
                g_Runtime.depthHalfShader.Reset();
                if (!CompileCompute("DepthHalfMain", multisampled, g_Runtime.depthHalfShader))
                    hr = E_FAIL;
            }
            if (FAILED(hr))
            {
                g_Runtime.ReleaseSized();
                g_Runtime.sizedFailed = true;
                g_Runtime.failedDesc = source;
                g_Runtime.failedWidth = fullWidth;
                g_Runtime.failedHeight = fullHeight;
                char detail[128];
                sprintf_s(detail, "%ux%u samples=%u hr=0x%08X", source.Width, source.Height, source.SampleDesc.Count,
                    static_cast<unsigned>(hr));
                LogStandby(Standby::ResourceFailure, detail);
                return false;
            }
            g_Runtime.sizedFailed = false;
            g_Runtime.aoShaderSamples = source.SampleDesc.Count;
            g_Runtime.depthDesc = source;
            g_Runtime.quarterWidth = quarterWidth;
            g_Runtime.quarterHeight = quarterHeight;
            g_Runtime.aoWidth = aoWidth;
            g_Runtime.aoHeight = aoHeight;
            g_Runtime.depthFullWidth = fullWidth;
            g_Runtime.depthFullHeight = fullHeight;
            LogShimA(LogLevel::Info, kComponent,
                "[SSAO] GTAO depth copy %ux%u format=%u samples=%u, linear mip %ux%u + %ux%u R32F, AO %ux%u R16G16F",
                source.Width, source.Height, static_cast<unsigned>(source.Format), source.SampleDesc.Count,
                aoWidth, aoHeight, quarterWidth, quarterHeight, aoWidth, aoHeight);
            return true;
        }

        // Saves and restores the compute slots the pass uses.
        struct ComputeState
        {
            explicit ComputeState(ID3D11DeviceContext* value) : context(value)
            {
                context->CSGetShader(&shader, instances, &instanceCount);
                context->CSGetShaderResources(0, 5, views);
                context->CSGetUnorderedAccessViews(0, 3, targets);
                context->CSGetConstantBuffers(0, 1, &constants);
            }
            ~ComputeState()
            {
                ID3D11ShaderResourceView* noViews[5] = {};
                ID3D11UnorderedAccessView* noTargets[3] = {};
                context->CSSetShaderResources(0, 5, noViews);
                context->CSSetUnorderedAccessViews(0, 3, noTargets, nullptr);
                context->CSSetShaderResources(0, 5, views);
                context->CSSetUnorderedAccessViews(0, 3, targets, nullptr);
                context->CSSetConstantBuffers(0, 1, &constants);
                context->CSSetShader(shader, instances, instanceCount);
                if (shader) shader->Release();
                for (auto* view : views) if (view) view->Release();
                for (auto* target : targets) if (target) target->Release();
                if (constants) constants->Release();
                for (UINT i = 0; i < instanceCount; ++i) if (instances[i]) instances[i]->Release();
            }
            ComputeState(const ComputeState&) = delete;
            ComputeState& operator=(const ComputeState&) = delete;
            ID3D11DeviceContext* context;
            ID3D11ComputeShader* shader = nullptr;
            ID3D11ShaderResourceView* views[5] = {};
            ID3D11UnorderedAccessView* targets[3] = {};
            ID3D11Buffer* constants = nullptr;
            ID3D11ClassInstance* instances[D3D11_SHADER_MAX_INTERFACES] = {};
            UINT instanceCount = D3D11_SHADER_MAX_INTERFACES;
        };

        void ReadTimings(ID3D11DeviceContext* context)
        {
            for (unsigned n = 0; n < kTimingRing; ++n)
            {
                Timing& t = g_Runtime.timing[(g_Runtime.timingNext + n) % kTimingRing];
                if (!t.pending)
                    continue;
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
                UINT64 start = 0, copied = 0, end = 0;
                if (context->GetData(t.disjoint.Get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    context->GetData(t.start.Get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    context->GetData(t.copied.Get(), &copied, sizeof(copied), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    context->GetData(t.end.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
                    continue;
                t.pending = false;
                if (disjoint.Disjoint || !disjoint.Frequency || copied < start || end < copied)
                    continue;
                const double toMs = 1000.0 / static_cast<double>(disjoint.Frequency);
                const double copyMs = static_cast<double>(copied - start) * toMs;
                const double aoMs = static_cast<double>(end - copied) * toMs;
                g_TimingCopyMs += copyMs;
                g_TimingAoMs += aoMs;
                g_TimingMaxMs = (std::max)(g_TimingMaxMs, copyMs + aoMs);
                if (++g_TimingSamples < kTimingBatch)
                    continue;
                ++g_TimingBatches;
                // First three batches, then every twentieth (~100 s at 60 fps).
                if (g_TimingBatches <= 3 || g_TimingBatches % 20 == 0)
                    LogShimA(LogLevel::Info, kComponent,
                        "[SSAO] gpu avg over %u frames: depth copy %.3f ms + AO/blur %.3f ms = %.3f ms (max %.3f ms) at %ux%u samples=%u",
                        g_TimingSamples, g_TimingCopyMs / g_TimingSamples, g_TimingAoMs / g_TimingSamples,
                        (g_TimingCopyMs + g_TimingAoMs) / g_TimingSamples, g_TimingMaxMs,
                        g_TimingWidth, g_TimingHeight, g_TimingSampleCount);
                g_TimingCopyMs = g_TimingAoMs = g_TimingMaxMs = 0.0;
                g_TimingSamples = 0;
            }
        }

        void Dispatch(ID3D11DeviceContext* context, ID3D11ComputeShader* shader,
                      ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                      ID3D11ShaderResourceView* srv2, ID3D11ShaderResourceView* srv3,
                      ID3D11ShaderResourceView* srv4,
                      ID3D11UnorderedAccessView* uav0, ID3D11UnorderedAccessView* uav1,
                      ID3D11UnorderedAccessView* uav2,
                      ComputeConstants& constants, UINT dispatchWidth, UINT dispatchHeight, std::uint32_t axis)
        {
            constants.dims[3] = axis;
            context->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, &constants, 0, 0);
            ID3D11ShaderResourceView* noViews[5] = {};
            ID3D11UnorderedAccessView* noTargets[3] = {};
            context->CSSetShaderResources(0, 5, noViews);
            context->CSSetUnorderedAccessViews(0, 3, noTargets, nullptr);
            ID3D11ShaderResourceView* views[5] = { srv0, srv1, srv2, srv3, srv4 };
            ID3D11UnorderedAccessView* targets[3] = { uav0, uav1, uav2 };
            context->CSSetShaderResources(0, 5, views);
            context->CSSetUnorderedAccessViews(0, 3, targets, nullptr);
            ID3D11Buffer* constantBuffer = g_Runtime.constants.Get();
            context->CSSetConstantBuffers(0, 1, &constantBuffer);
            context->CSSetShader(shader, nullptr, 0);
            context->Dispatch((dispatchWidth + 7) / 8, (dispatchHeight + 7) / 8, 1);
        }

        // ---- the two per-frame steps -----------------------------------------

        // World/HUD seam of the scene pass, frame N.
        void ComputeAtSeam()
        {
            ID3D11DeviceContext* context = QueryContextGuarded();
            if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
                return;
            Unbind(context);
            g_History.valid = false;
            if (!EnsureDevice(context))
                return;

            FrameBridge::CameraSnapshot camera{};
            if (!FrameBridge::ObserveViewportCamera(camera))
                return LogStandby(Standby::NoCamera);
            const FrameBridge::ProjectionFacts facts = FrameBridge::InspectPerspective(camera);
            if (!facts.recognized)
                return LogStandby(Standby::ProjectionNotPerspective);

            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11DepthStencilView> dsv;
            context->OMGetRenderTargets(1, &rtv, &dsv);
            if (!dsv)
                return LogStandby(Standby::NoDepthBound);
            D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
            dsv->GetDesc(&dsvDesc);
            ComPtr<ID3D11Resource> resource;
            dsv->GetResource(&resource);
            ComPtr<ID3D11Texture2D> depth;
            if (!resource || FAILED(resource.As(&depth)))
                return LogStandby(Standby::UnsupportedDepth, "not a 2D texture");
            D3D11_TEXTURE2D_DESC desc{};
            depth->GetDesc(&desc);
            D3D11_VIEWPORT viewport{};
            UINT viewports = 1;
            context->RSGetViewports(&viewports, &viewport);
            DXGI_FORMAT copyFormat, viewFormat;
            const bool whole = (dsvDesc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D && dsvDesc.Texture2D.MipSlice == 0) ||
                               dsvDesc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DMS;
            const UINT width = camera.width, height = camera.height;
            if (!DepthFormats(desc.Format, copyFormat, viewFormat) || !whole || desc.ArraySize != 1 ||
                desc.Usage != D3D11_USAGE_DEFAULT || desc.Width < width || desc.Height < height ||
                (desc.SampleDesc.Count != 1 && desc.SampleDesc.Count != 2 && desc.SampleDesc.Count != 4 &&
                 desc.SampleDesc.Count != 8) ||
                viewports < 1 || viewport.TopLeftX != 0.0f || viewport.TopLeftY != 0.0f ||
                viewport.Width != static_cast<float>(width) || viewport.Height != static_cast<float>(height))
            {
                char detail[192];
                sprintf_s(detail, "depth %ux%u format=%u samples=%u arrays=%u view=%u; viewport %.0f,%.0f %.0fx%.0f; camera %ux%u",
                    desc.Width, desc.Height, static_cast<unsigned>(desc.Format), desc.SampleDesc.Count, desc.ArraySize,
                    static_cast<unsigned>(dsvDesc.ViewDimension), viewport.TopLeftX, viewport.TopLeftY,
                    viewport.Width, viewport.Height, width, height);
                return LogStandby(Standby::UnsupportedDepth, detail);
            }
            if (!EnsureSized(desc, width, height))
                return;

            const float* p = camera.projection;
            ComputeConstants constants{};
            constants.projection[0] = p[0];
            constants.projection[1] = p[5];
            constants.projection[2] = p[10];
            constants.projection[3] = p[11];
            constants.projection2[0] = p[14];
            constants.projection2[1] = facts.reversed ? 0.0f : 1.0f;
            constants.projection2[2] = static_cast<float>(width);
            constants.projection2[3] = static_cast<float>(height);
            constants.aoParams[0] = kWorldRadius;
            constants.aoParams[1] = kIntensity;
            constants.aoParams[2] = kMaxScreenRadius;
            constants.aoParams[3] = kMaxDistance;
            constants.dims[0] = g_Runtime.aoWidth;
            constants.dims[1] = g_Runtime.aoHeight;
            constants.dims[2] = (g_Runtime.quarterWidth & 0xFFFFu) | ((g_Runtime.quarterHeight & 0xFFFFu) << 16);
            float sunWorld[3] = {};
            if (TryGetPrimarySunWorldDirection(sunWorld))
            {
                const float* v = camera.view;
                const float vx = v[0] * sunWorld[0] + v[1] * sunWorld[1] + v[2] * sunWorld[2];
                const float vy = v[4] * sunWorld[0] + v[5] * sunWorld[1] + v[6] * sunWorld[2];
                const float vz = v[8] * sunWorld[0] + v[9] * sunWorld[1] + v[10] * sunWorld[2];
                const float lenSq = vx * vx + vy * vy + vz * vz;
                if (lenSq > 1.0e-8f && std::isfinite(lenSq))
                {
                    const float invLen = 1.0f / std::sqrt(lenSq);
                    constants.sunViewDir[0] = vx * invLen;
                    constants.sunViewDir[1] = vy * invLen;
                    constants.sunViewDir[2] = vz * invLen;
                    constants.sunViewDir[3] = 1.0f;
                }
            }

            ReadTimings(context);
            Timing& timing = g_Runtime.timing[g_Runtime.timingNext];
            const bool timed = !timing.pending;
            if (timed)
            {
                context->Begin(timing.disjoint.Get());
                context->End(timing.start.Get());
            }
            context->CopyResource(g_Runtime.depthCopy.Get(), depth.Get());
            if (timed)
                context->End(timing.copied.Get());
            {
                ComputeState saved(context);
                // 1. Linearize depth to half-res R32F.
                Dispatch(context, g_Runtime.depthHalfShader.Get(),
                    g_Runtime.depthSrv.Get(), nullptr, nullptr, nullptr, nullptr,
                    nullptr, g_Runtime.depthHalfUav.Get(), nullptr,
                    constants, g_Runtime.aoWidth, g_Runtime.aoHeight, 0);
                // 2. Min-downsample to quarter-res R32F for wide GTAO taps.
                Dispatch(context, g_Runtime.depthQuarterShader.Get(),
                    nullptr, nullptr, g_Runtime.depthHalfSrv.Get(), nullptr, nullptr,
                    nullptr, g_Runtime.depthQuarterUav.Get(), nullptr,
                    constants, g_Runtime.quarterWidth, g_Runtime.quarterHeight, 0);
                // 3. Half-res GTAO + bent normal + screen-space contact shadow.
                Dispatch(context, g_Runtime.aoShader.Get(),
                    nullptr, nullptr, g_Runtime.depthHalfSrv.Get(), g_Runtime.depthQuarterSrv.Get(), nullptr,
                    g_Runtime.aoBUav.Get(), nullptr, g_Runtime.contactBUav.Get(),
                    constants, g_Runtime.aoWidth, g_Runtime.aoHeight, 0);
                // 4-5. Separable bilateral blur (X then Y).
                Dispatch(context, g_Runtime.blurShader.Get(),
                    nullptr, g_Runtime.aoBSrv.Get(), nullptr, nullptr, g_Runtime.contactBSrv.Get(),
                    g_Runtime.aoAUav.Get(), nullptr, g_Runtime.contactAUav.Get(),
                    constants, g_Runtime.aoWidth, g_Runtime.aoHeight, 0);
                Dispatch(context, g_Runtime.blurShader.Get(),
                    nullptr, g_Runtime.aoASrv.Get(), nullptr, nullptr, g_Runtime.contactASrv.Get(),
                    g_Runtime.aoBUav.Get(), nullptr, g_Runtime.contactBUav.Get(),
                    constants, g_Runtime.aoWidth, g_Runtime.aoHeight, 1);
            }
            if (timed)
            {
                context->End(timing.end.Get());
                context->End(timing.disjoint.Get());
                timing.pending = true;
                g_Runtime.timingNext = (g_Runtime.timingNext + 1) % kTimingRing;
                g_TimingWidth = width;
                g_TimingHeight = height;
                g_TimingSampleCount = desc.SampleDesc.Count;
            }
            // The vertical blur wrote aoB/contactB: swap so t34/t36 always read A.
            g_Runtime.aoA.Swap(g_Runtime.aoB);
            g_Runtime.aoASrv.Swap(g_Runtime.aoBSrv);
            g_Runtime.aoAUav.Swap(g_Runtime.aoBUav);
            g_Runtime.contactA.Swap(g_Runtime.contactB);
            g_Runtime.contactASrv.Swap(g_Runtime.contactBSrv);
            g_Runtime.contactAUav.Swap(g_Runtime.contactBUav);

            std::memcpy(g_History.view, camera.view, sizeof(g_History.view));
            std::memcpy(g_History.projection, camera.projection, sizeof(g_History.projection));
            g_History.hasOrigin = ReadRenderOriginGuarded(g_History.origin);
            g_History.device = g_Runtime.device.Get();
            g_History.valid = true;
            g_LastStandby = Standby::None;
            if (!g_LoggedComputed)
            {
                g_LoggedComputed = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[SSAO] first AO computed at the world/HUD seam: camera '%s' %ux%u near=%.3f far=%.1f %s depth, dsv format=%u samples=%u",
                    camera.name, width, height, camera.nearClip, camera.farClip, facts.reversed ? "reversed" : "standard",
                    static_cast<unsigned>(desc.Format), desc.SampleDesc.Count);
            }
        }

        // Main viewport preRenderQueues, frame N+1: bind last frame's AO.
        void BindForFrame()
        {
            ID3D11DeviceContext* context = QueryContextGuarded();
            if (!context)
                return;
            if (!g_History.valid || g_Runtime.context.Get() != context || g_History.device != g_Runtime.device.Get() ||
                !g_Runtime.aoASrv || !g_Runtime.paramsSrv)
                return Unbind(context);
            FrameBridge::CameraSnapshot camera{};
            if (!FrameBridge::ObserveViewportCamera(camera))
                return Unbind(context);
            float origin[3] = {};
            if (g_History.hasOrigin && (!ReadRenderOriginGuarded(origin) || origin[0] != g_History.origin[0] ||
                                        origin[1] != g_History.origin[1] || origin[2] != g_History.origin[2]))
            {
                // The render origin moved under the camera: last frame's
                // matrices describe another frame of reference.
                g_History.valid = false;
                return Unbind(context);
            }
            float reprojection[16];
            if (!Ssao::BuildReprojection(g_History.view, g_History.projection, camera.view, reprojection))
                return Unbind(context);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(g_Runtime.paramsTexture.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData)
                return Unbind(context);
            float texels[Ssao::kParamsTexels * 4] = {
                Ssao::kParamsMagic, g_Strength, static_cast<float>(g_DebugMode), Ssao::kDepthTolerance,
            };
            std::memcpy(texels + 4, reprojection, sizeof(reprojection));
            texels[20] = static_cast<float>(g_Runtime.aoWidth);
            texels[21] = static_cast<float>(g_Runtime.aoHeight);
            texels[22] = static_cast<float>(g_Runtime.depthFullWidth);
            texels[23] = static_cast<float>(g_Runtime.depthFullHeight);
            texels[24] = g_Direct;
            std::memcpy(mapped.pData, texels, sizeof(texels));
            context->Unmap(g_Runtime.paramsTexture.Get(), 0);
            ID3D11ShaderResourceView* views[3] = { g_Runtime.aoASrv.Get(), g_Runtime.paramsSrv.Get(), g_Runtime.contactASrv.Get() };
            context->PSSetShaderResources(Ssao::kAoSlot, 3, views);
            g_Bound = true;
            if (!g_LoggedBound)
            {
                g_LoggedBound = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[SSAO] active: last-frame AO bound to t34/t35 for the Enhanced shaders, strength=%.2f direct=%.2f debug=%d",
                    g_Strength, g_Direct, g_DebugMode);
            }
        }

        // ---- scene listener ---------------------------------------------------

        void RunSeam()
        {
            g_PassDoneThisFrame = true;
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (!PassAllowed())
                return;
            if (!ProfileIsEnhanced())
            {
                ID3D11DeviceContext* context = QueryContextGuarded();
                Unbind(context);
                g_History.valid = false;
                return LogStandby(Standby::NotEnhancedProfile);
            }
            ComputeAtSeam();
        }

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

        void SceneListener::preRenderQueues()
        {
            // Always pushed, so postRenderQueues can always pop.
            if (g_PassDepth < kMaxPassDepth)
                g_PassStack[g_PassDepth] = g_InScenePass;
            ++g_PassDepth;
            g_InScenePass = false;
            if (!PassAllowed() || !g_RegisteredSceneManager)
                return;
            PassFacts pass{};
            const bool known = CurrentPassGuarded(pass);
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (!PassAllowed())
                return;
            // The scene is the first pass of the frame that renders the main
            // camera (not reflected): an RTT viewport when the compositor chain
            // is on, else the main viewport. Later passes - glow, composite,
            // screenshots - never claim it. A material-scheme match is not
            // required: live, the scene RTT's scheme differs from the main
            // viewport's (the render profile rewrites the main viewport's), so
            // such a check handed the scene slot to the composite.
            const bool scene = known && pass.mainCamera && pass.frame != g_SceneFrame;
            if (scene)
                g_SceneFrame = pass.frame;
            g_InScenePass = scene;
            if (!scene)
            {
                // Shadow cascades, glow/bloom, previews, reflections, the
                // final composite: never with the scene's AO.
                Unbind(QueryContextGuarded());
                return;
            }
            if (!g_LoggedScene)
            {
                g_LoggedScene = true;
                char scheme[48] = {}, mainScheme[48] = {};
                LogSchemesGuarded(scheme, mainScheme);
                LogShimA(LogLevel::Info, kComponent, "[SSAO] scene pass found: %s (scheme '%s', main viewport '%s')",
                    pass.mainViewport ? "the main viewport" : "a main-camera RTT viewport (compositor chain)",
                    scheme, mainScheme);
            }
            g_PassDoneThisFrame = false;
            if (ProfileIsEnhanced())
                BindForFrame();
            else
                Unbind(QueryContextGuarded());
        }

        void SceneListener::postRenderQueues()
        {
            // No screen-space group was queued in the scene pass: its end is the seam.
            if (g_InScenePass && !g_PassDoneThisFrame && PassAllowed() && g_RegisteredSceneManager)
                RunSeam();
            if (g_PassDepth > 0)
                --g_PassDepth;
            const bool outer = g_PassDepth < kMaxPassDepth ? g_PassStack[g_PassDepth] : false;
            g_InScenePass = outer;
            // A nested pass unbound the slots: give the rest of the scene its AO back.
            if (outer && !g_PassDoneThisFrame && PassAllowed() && g_RegisteredSceneManager)
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                if (PassAllowed() && ProfileIsEnhanced())
                    BindForFrame();
            }
        }

        void SceneListener::renderQueueStarted(unsigned char queueGroup, const void*, bool&)
        {
            if (queueGroup < kFirstScreenSpaceGroup || !g_InScenePass || g_PassDoneThisFrame || !PassAllowed() ||
                !g_RegisteredSceneManager)
                return;
            RunSeam();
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
                        "[SSAO] Ogre/D3D11 exports or RenderGlobals unavailable; ScreenSpaceAO does nothing");
                    return;
                }
            }
            void* sceneManager = ReadSceneManagerGuarded();
            if (!sceneManager)
                return;
            const bool worldChanged = g_WorldChanged.exchange(false, std::memory_order_acq_rel);
            if (sceneManager == g_RegisteredSceneManager && !worldChanged)
                return;
            // Off the new manager first, so it is never added twice. A previous,
            // different manager is left alone: it may already be freed, and
            // removing from freed memory is worse than a stale entry in a
            // manager that no longer renders.
            RemoveListenerGuarded(sceneManager);
            g_RegisteredSceneManager = nullptr;
            if (!AddListenerGuarded(sceneManager))
            {
                g_ListenerFailed = true;
                g_RegisteredSceneManager = nullptr;
                LogShimA(LogLevel::Warn, kComponent,
                    "[SSAO] addRenderQueueListener faulted on SceneManager=0x%p; ScreenSpaceAO does nothing", sceneManager);
                return;
            }
            g_RegisteredSceneManager = sceneManager;
            g_PassDoneThisFrame = false;
            g_InScenePass = false;
            g_SceneFrame = ~0ul;
            g_PassDepth = 0;
            LogShimA(LogLevel::Info, kComponent,
                "[SSAO] armed on SceneManager=0x%p: AO computed before render queue group %u of the scene pass, applied next frame",
                sceneManager, kFirstScreenSpaceGroup);
        }
    }

    void Dx11SsaoRenderFrameTick()
    {
        if (PassAllowed())
            EnsureListener();
    }

    void Dx11SsaoNotifyMissionRunStateChanged(bool)
    {
        g_WorldChanged.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_History.valid = false;
    }

    void InitializeDx11Ssao()
    {
        const bool requested = DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey);
        g_ShutdownRequested.store(false, std::memory_order_release);
        char value[64] = {};
        const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
        GetPrivateProfileStringA(kIniSection, kIniStrengthKey, "", value, sizeof(value), iniPath.c_str());
        g_Strength = Ssao::ParseStrength(value);
        // The environment wins over the ini, as for ScreenSpaceAO itself.
        char direct[64] = {};
        const DWORD directLength = GetEnvironmentVariableA(kDirectSwitch, direct, sizeof(direct));
        if (directLength == 0 || directLength >= sizeof(direct))
            GetPrivateProfileStringA(kIniSection, kIniDirectKey, "", direct, sizeof(direct), iniPath.c_str());
        g_Direct = Ssao::ParseDirect(direct);
        char debug[8] = {};
        const DWORD debugLength = GetEnvironmentVariableA(kDebugSwitch, debug, sizeof(debug));
        g_DebugMode = debugLength > 0 && debugLength < sizeof(debug) ? Ssao::ParseDebugMode(debug) : 0;
        g_Requested.store(requested, std::memory_order_release);
        if (requested)
            LogShimA(LogLevel::Info, kComponent,
                "[SSAO] ScreenSpaceAO requested (strength=%.2f, direct=%.2f, debug=%d); waits for Direct3D 11 with the Enhanced profile",
                g_Strength, g_Direct, g_DebugMode);
    }

    // Options > Graphics apply (LiveEngineToggle): re-reads the on/off switch,
    // strength and sun share. Both floats are read per frame, and a pass that
    // turns off unbinds the AO so the world does not keep the last frame's.
    void ReloadDx11SsaoConfig()
    {
        const bool requested = DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey);
        const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
        char value[64] = {};
        GetPrivateProfileStringA(kIniSection, kIniStrengthKey, "", value, sizeof(value), iniPath.c_str());
        const float strength = Ssao::ParseStrength(value);
        char direct[64] = {};
        const DWORD directLength = GetEnvironmentVariableA(kDirectSwitch, direct, sizeof(direct));
        if (directLength == 0 || directLength >= sizeof(direct))
            GetPrivateProfileStringA(kIniSection, kIniDirectKey, "", direct, sizeof(direct), iniPath.c_str());
        const float directShare = Ssao::ParseDirect(direct);
        std::lock_guard<std::mutex> lock(g_Mutex);
        const bool was = g_Requested.load(std::memory_order_acquire);
        if (was == requested && strength == g_Strength && directShare == g_Direct)
            return;
        g_Strength = strength;
        g_Direct = directShare;
        g_Requested.store(requested, std::memory_order_release);
        if (was && !requested)
        {
            Unbind(QueryContextGuarded());
            g_History.valid = false;
        }
        LogShimA(LogLevel::Info, kComponent, "[SSAO] options: ScreenSpaceAO %s (strength=%.2f, direct=%.2f)",
            requested ? "on" : "off", g_Strength, g_Direct);
    }

    void ShutdownDx11Ssao()
    {
        g_Requested.store(false, std::memory_order_release);
        g_ShutdownRequested.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Mutex);
        // Unregister only from a manager known to be alive: Root still exists
        // and the game still holds this manager as its scene manager.
        if (g_RegisteredSceneManager && g_Ogre.root && GetModuleHandleW(L"OgreMain.dll") && RootAliveGuarded() &&
            ReadSceneManagerGuarded() == g_RegisteredSceneManager)
            RemoveListenerGuarded(g_RegisteredSceneManager);
        g_RegisteredSceneManager = nullptr;
        // Ogre may already be gone: release only, no context calls.
        g_Runtime.Reset();
        g_History = History{};
        g_Bound = false;
        g_Compile = nullptr;
        if (g_CompilerModule)
        {
            FreeLibrary(g_CompilerModule);
            g_CompilerModule = nullptr;
        }
    }
}
