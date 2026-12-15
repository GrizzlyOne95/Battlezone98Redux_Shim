// dx11_volumetric_fog.cpp
//
// Opt-in 3D froxel volumetric lighting & fog for DX11 Enhanced
// ([DX11Enhanced] VolumetricFog = 1 / OPENSHIM_DX11_VOLUMETRIC_FOG=1).
// Visual-only, no MP gate, requires DX11 Enhanced + HdrPipeline = 1.
//
// Pipeline (160x90x64 R16G16B16A16_FLOAT exponential Z 0.5m..256m):
//   - Ogre::SceneManager::Listener::shadowTextureCasterPreViewProj captures
//     the 3 PSSM cascade texture-view-proj matrices and sun diffuse colour.
//   - At the HDR group-60 seam (inside ResolveAndTonemapHdr):
//       1. Queries Ogre fog parameters; airless/black-sky worlds early-out (0 ms).
//       2. Queries PSSM shadow texture SRVs (SceneManager::getShadowTexture ->
//          D3D11Texture::getTexture) and active frustum local lights
//          (SceneManager::_getLightsAffectingFrustum) for headlights & explosions.
//       3. Copies/resolves main DSV to a single-sample R32_FLOAT SRV (for depth
//          lookup in PSTonemapComposite).
//       4. CSInjectLights: sun PSSM (SampleCmpLevelZero, dual-lobe HG phase) +
//          up to 32 spot/point lights + height-modulated fog density.
//       5. CSTemporalBlend3D: reprojects froxel centers via prevViewProj.
//       6. CSAccumulate3D: analytic front-to-back scattering integration.
//   - Returns integrated 3D SRV + depth SRV for a single trilinear 3D fetch
//     fused into PSTonemapComposite before ACES tonemapping.
#include "dx11_volumetric_fog.h"
#include "dx11_volumetric_fog_policy.h"
#include "d3d_compile_cache.h"

#include "diagnostic_switch.h"
#include "engine_globals.h"
#include "frame_bridge_camera.h"
#include "frame_bridge_camera_observer.h"
#include "ogre_enhanced_light_selection.h"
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
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        namespace VF = VolumetricFog;

        constexpr char kComponent[] = "dx11-volfog";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "VolumetricFog";
        constexpr char kIniIntensityKey[] = "VolumetricFogIntensity";
        constexpr char kEnvSwitch[] = "OPENSHIM_DX11_VOLUMETRIC_FOG";
        constexpr char kEnvDebugSwitch[] = "OPENSHIM_VOLFOG_DEBUG";
        constexpr char kEnvIntensitySwitch[] = "OPENSHIM_VOLFOG_INTENSITY";

        constexpr float kDefaultIntensity = 1.0f;
        constexpr unsigned kTimingRing = 4;
        constexpr unsigned kTimingBatch = 240;

        // ---- Embedded HLSL compute shaders ----------------------------------
        constexpr char kShader[] = R"(
#define FROXEL_W 160
#define FROXEL_H 90
#define FROXEL_D 64
#define MAX_LOCAL_LIGHTS 32

struct LocalLight
{
    float4 posRange;   // xyz = world pos, w = range
    float4 colorKind;  // rgb = linear radiance, w = 0 point / 1 spot
    float4 dirCones;   // xyz = spot dir, w = unused
    float4 spotParams; // x = cosOuter, y = invCosSpan, z = invRange, w = unused
};

cbuffer VolFogParams : register(b0)
{
    row_major float4x4 invView;
    row_major float4x4 prevView;
    row_major float4x4 prevProj;
    row_major float4x4 shadowTexVP[3];
    float4 projParams;      // P00, P11, P22, P23
    float4 projParams2;     // P32, prevP32, fullW, fullH
    float4 froxelParams;    // nearZ, farZ, invNearZ, invLogRatio
    float4 sunDirCount;     // xyz = dir toward sun, w = shadowCascadeCount
    float4 sunColorDensity; // rgb = linear sun * fog tint, w = baseExtinction (sigma_t)
    float4 fogColorRange;   // rgb = linear world fog colour (ambient), w = fogStart
    float4 fogMeta;         // x = camWorldY, y = fogEnd, z = frameIdx, w = resetHistory
    float4 animParams;      // x = elapsedSec, y = windX, z = windZ, w = cloudShadowStrength
    uint4 lightCounts;      // x = localLightCount, y = fullW, z = fullH, w = debugMode
    LocalLight localLights[MAX_LOCAL_LIGHTS];
};

Texture2D<float> shadowMap0 : register(t0);
Texture2D<float> shadowMap1 : register(t1);
Texture2D<float> shadowMap2 : register(t2);
Texture3D<float4> injectTex : register(t3);
Texture3D<float4> historyPrevTex : register(t4);
Texture2DMS<float> depthMsTex : register(t5);

SamplerComparisonState shadowCmpSam : register(s0);
SamplerState linearClampSam : register(s1);

RWTexture3D<float4> froxelOut : register(u0);
RWTexture2D<float> depthOut : register(u1);

static const float kPi = 3.14159265;
static const float kInvFourPi = 0.07957747;

float SliceNormToDepth(float t)
{
    return froxelParams.x * pow(froxelParams.y * froxelParams.z, saturate(t));
}

float DepthToSliceNorm(float d)
{
    return log2(max(d, froxelParams.x) * froxelParams.z) * froxelParams.w;
}

// Unit-scale Henyey-Greenstein (without 1/4pi) so artistic intensity is ~1.0.
float PhaseHGUnit(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1.0e-4);
    return (1.0 - g2) / (denom * sqrt(denom));
}

float PhaseSun(float cosTheta)
{
    // Forward Mie lobe (g=0.74) with warm side-scatter so sunlit air clearly
    // beats shadowed air at any angle while blazing dramatically toward the sun.
    return 0.78 * min(PhaseHGUnit(cosTheta, 0.74), 6.5) + 0.22;
}

float InterleavedGradientNoise(float2 px, float frame)
{
    float2 p = px + float2(frame * 5.588238, frame * 5.588238);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float Noise2D(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + float2(1.0, 0.0));
    float c = Hash21(i + float2(0.0, 1.0));
    float d = Hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float Hash31(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
}

float Noise3D(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = Hash31(i + float3(0, 0, 0));
    float n100 = Hash31(i + float3(1, 0, 0));
    float n010 = Hash31(i + float3(0, 1, 0));
    float n110 = Hash31(i + float3(1, 1, 0));
    float n001 = Hash31(i + float3(0, 0, 1));
    float n101 = Hash31(i + float3(1, 0, 1));
    float n011 = Hash31(i + float3(0, 1, 1));
    float n111 = Hash31(i + float3(1, 1, 1));
    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    return lerp(lerp(nx00, nx10, f.y), lerp(nx01, nx11, f.y), f.z);
}

// Projects worldPos along the sun ray up to a virtual cloud deck so cloud gaps
// carve coherent, slanted 3D shafts of sunlight from sky to valley floor.
float SampleCloudShadow(float3 worldPos, float3 sunDir)
{
    if (animParams.w <= 0.001)
        return 1.0;
    float cloudDeckY = fogMeta.x + 180.0;
    float tCloud = max(cloudDeckY - worldPos.y, 0.0) / max(sunDir.y, 0.25);
    float2 cloudXZ = worldPos.xz + sunDir.xz * tCloud;
    float2 uv = cloudXZ * 0.0045 + animParams.yz * (animParams.x * 0.025);
    float c1 = Noise2D(uv);
    float c2 = Noise2D(uv * 2.31 + float2(11.4, -7.2));
    float cloud = c1 * 0.65 + c2 * 0.35;
    float vis = lerp(0.18, 1.0, smoothstep(0.36, 0.66, cloud));
    return lerp(1.0, vis, animParams.w);
}

// Drifting 3D layered fog wisps (Mars dust, Titan methane strata, Venus haze).
float SampleFogWisp(float3 worldPos)
{
    float3 p = worldPos * float3(0.020, 0.045, 0.020) + float3(animParams.y, 0.0, animParams.z) * (animParams.x * 0.16);
    float n1 = Noise3D(p);
    float n2 = Noise3D(p * 2.13 + float3(17.3, 5.1, -9.7));
    float wisp = n1 * 0.68 + n2 * 0.32;
    return lerp(0.55, 1.55, smoothstep(0.18, 0.82, wisp));
}

float3 ReconstructWorldPos(float2 uv, float linearDepth)
{
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 viewPos = float3(
        ndc.x * linearDepth / projParams.x,
        ndc.y * linearDepth / projParams.y,
        linearDepth / projParams2.x);
    return mul(invView, float4(viewPos, 1.0)).xyz;
}

float SamplePssmShadowEx(float3 worldPos, out float outCascade)
{
    outCascade = 0.0;
    int count = (int)sunDirCount.w;
    if (count <= 0)
        return 1.0;

    float4 wp = float4(worldPos, 1.0);
    float4 sp0 = mul(shadowTexVP[0], wp);
    if (abs(sp0.w) > 1.0e-5)
    {
        float3 uvw = sp0.xyz / sp0.w;
        if (uvw.x >= 0.01 && uvw.x <= 0.99 && uvw.y >= 0.01 && uvw.y <= 0.99 && uvw.z >= 0.0 && uvw.z <= 1.0)
        {
            outCascade = 0.33;
            return shadowMap0.SampleCmpLevelZero(shadowCmpSam, uvw.xy, min(uvw.z - 0.0015, 1.0));
        }
    }
    if (count >= 2)
    {
        float4 sp1 = mul(shadowTexVP[1], wp);
        if (abs(sp1.w) > 1.0e-5)
        {
            float3 uvw = sp1.xyz / sp1.w;
            if (uvw.x >= 0.01 && uvw.x <= 0.99 && uvw.y >= 0.01 && uvw.y <= 0.99 && uvw.z >= 0.0 && uvw.z <= 1.0)
            {
                outCascade = 0.66;
                return shadowMap1.SampleCmpLevelZero(shadowCmpSam, uvw.xy, min(uvw.z - 0.0020, 1.0));
            }
        }
    }
    if (count >= 3)
    {
        float4 sp2 = mul(shadowTexVP[2], wp);
        if (abs(sp2.w) > 1.0e-5)
        {
            float3 uvw = sp2.xyz / sp2.w;
            if (uvw.x >= 0.01 && uvw.x <= 0.99 && uvw.y >= 0.01 && uvw.y <= 0.99 && uvw.z >= 0.0 && uvw.z <= 1.0)
            {
                outCascade = 1.0;
                return shadowMap2.SampleCmpLevelZero(shadowCmpSam, uvw.xy, min(uvw.z - 0.0025, 1.0));
            }
        }
    }
    return 1.0;
}

float SamplePssmShadow(float3 worldPos)
{
    float c;
    return SamplePssmShadowEx(worldPos, c);
}

// Pass 0: MSAA sample-0 depth extract into single-sample R32F (only when MSAA > 1).
[numthreads(8, 8, 1)]
void CSResolveDepthMsaa(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= lightCounts.y || id.y >= lightCounts.z)
        return;
    depthOut[id.xy] = depthMsTex.Load(int2(id.xy), 0);
}

// Pass 1: Inject sun PSSM + local spot/point lights into 160x90x64 froxel grid.
[numthreads(8, 8, 1)]
void CSInjectLights(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= FROXEL_W || id.y >= FROXEL_H || id.z >= FROXEL_D)
        return;

    float2 uv = (float2(id.xy) + 0.5) / float2(FROXEL_W, FROXEL_H);
    float jitter = (InterleavedGradientNoise(float2(id.xy), fogMeta.z) - 0.5) * 0.9;
    float sliceNorm = (float(id.z) + 0.5 + jitter) / float(FROXEL_D);
    float linearDepth = SliceNormToDepth(sliceNorm);

    float3 worldPos = ReconstructWorldPos(uv, linearDepth);
    if (lightCounts.w == 2)
    {
        float casc = 0.0;
        float vis = SamplePssmShadowEx(ReconstructWorldPos(uv, SliceNormToDepth((float(id.z) + 0.5) / float(FROXEL_D))), casc);
        froxelOut[id] = float4(vis, casc, 0.0, 1.0);
        return;
    }
    float3 camPos = float3(invView._14, invView._24, invView._34);
    float3 viewDir = normalize(worldPos - camPos);

    // Ground-hugging Beer-Lambert extinction density:
    // - Zero inside cockpit (1.5..4m nearFade).
    // - Lighter foreground haze (0.28x) before fogStart so close tanks stay crisp
    //   while still catching sunbeams, headlights, and explosions.
    // - Full authored extinction across [fogStart..fogEnd] so distant terrain fades
    //   seamlessly into the skybox horizon.
    float relY = worldPos.y - fogMeta.x;
    float heightFactor = (relY >= 0.0) ? exp(-relY * 0.008) : exp(min(-relY * 0.012, 0.85));
    float nearFade = smoothstep(1.5, 4.0, linearDepth);
    float distRamp = lerp(0.28, 1.0, smoothstep(fogColorRange.w * 0.4, max(fogMeta.y * 0.70, fogColorRange.w + 20.0), linearDepth));
    float wispMod = SampleFogWisp(worldPos);
    float sigma = sunColorDensity.w * distRamp * heightFactor * wispMod * nearFade;

    // 1. Ambient atmospheric fog (present in shadow so shadow tunnels are rich,
    //    moody dark-tinted mist rather than pure black).
    float3 scatter = fogColorRange.rgb * (0.34 + 0.14 * heightFactor);

    // 2. Direct PSSM-shadowed + cloud-shadowed sunlight (carves dramatic 3D
    //    god-ray shafts from both terrain/buildings and overhead cloud gaps).
    if (dot(sunDirCount.xyz, sunDirCount.xyz) > 0.5 && sigma > 1.0e-6)
    {
        float vis = SamplePssmShadow(worldPos);
        // Smoothly transition past the 256m PSSM outer split to soft sunlit fog.
        vis = lerp(vis, 0.75, smoothstep(232.0, 256.0, linearDepth));
        vis *= SampleCloudShadow(worldPos, sunDirCount.xyz);
        float cosSun = dot(viewDir, sunDirCount.xyz);
        float phase = PhaseSun(cosSun);
        scatter += sunColorDensity.rgb * (vis * phase * 1.10);
    }

    // 3. Local lights (headlights = spot, explosions/flashes = point).
    uint nLights = min(lightCounts.x, (uint)MAX_LOCAL_LIGHTS);
    float localSigma = max(sigma, sunColorDensity.w * 0.45 * nearFade);
    [loop]
    for (uint i = 0; i < nLights; ++i)
    {
        LocalLight l = localLights[i];
        float3 toL = l.posRange.xyz - worldPos;
        float distSq = dot(toL, toL);
        float range = l.posRange.w;
        if (distSq >= range * range)
            continue;
        float dist = sqrt(max(distSq, 1.0e-4));
        float3 L = toL / dist;

        float q = saturate(dist * l.spotParams.z);
        float win = saturate(1.0 - q * q);
        float atten = (win * win) / (distSq + 3.0);

        float phase = 1.0;
        if (l.colorKind.w > 0.5)
        {
            float cosAng = dot(-L, l.dirCones.xyz);
            float cone = saturate((cosAng - l.spotParams.x) * l.spotParams.y);
            atten *= cone * cone;
            phase = 0.65 * min(PhaseHGUnit(dot(viewDir, L), 0.45), 4.0) + 0.35;
            scatter += l.colorKind.rgb * (atten * phase * 22.0);
        }
        else
        {
            phase = 0.40 * min(PhaseHGUnit(dot(viewDir, L), 0.30), 3.0) + 0.60;
            scatter += l.colorKind.rgb * (atten * phase * 18.0);
        }
    }

    // Store rgb = scattering radiance * extinction, a = extinction density (sigma_t).
    froxelOut[id] = float4(scatter * localSigma, sigma);
}

// Pass 2: Temporal reprojection in 3D froxel space.
[numthreads(8, 8, 1)]
void CSTemporalBlend3D(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= FROXEL_W || id.y >= FROXEL_H || id.z >= FROXEL_D)
        return;

    float4 curr = injectTex.Load(int4(id, 0));
    if (fogMeta.w > 0.5)
    {
        froxelOut[id] = curr;
        return;
    }

    float2 uv = (float2(id.xy) + 0.5) / float2(FROXEL_W, FROXEL_H);
    float sliceNorm = (float(id.z) + 0.5) / float(FROXEL_D);
    float linearDepth = SliceNormToDepth(sliceNorm);
    float3 worldPos = ReconstructWorldPos(uv, linearDepth);
    if (lightCounts.w == 2)
    {
        float casc = 0.0;
        float vis = SamplePssmShadowEx(ReconstructWorldPos(uv, SliceNormToDepth((float(id.z) + 0.5) / float(FROXEL_D))), casc);
        froxelOut[id] = float4(vis, casc, 0.0, 1.0);
        return;
    }

    float4 prevV = mul(prevView, float4(worldPos, 1.0));
    float prevDepth = prevV.z * projParams2.y;
    float4 prevClip = mul(prevProj, prevV);

    if (prevClip.w > froxelParams.x && prevDepth >= froxelParams.x && prevDepth <= froxelParams.y)
    {
        float2 prevUv = float2(
            0.5 + 0.5 * (prevClip.x / prevClip.w),
            0.5 - 0.5 * (prevClip.y / prevClip.w));
        float prevSlice = DepthToSliceNorm(prevDepth);
        if (prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0 && prevUv.y <= 1.0 &&
            prevSlice >= 0.0 && prevSlice <= 1.0)
        {
            float4 hist = historyPrevTex.SampleLevel(linearClampSam, float3(prevUv, prevSlice), 0);
            froxelOut[id] = lerp(hist, curr, 0.14);
            return;
        }
    }
    froxelOut[id] = curr;
}

// Pass 3: Analytic front-to-back integration along Z slices.
[numthreads(8, 8, 1)]
void CSAccumulate3D(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= FROXEL_W || id.y >= FROXEL_H)
        return;

    float3 accumScatter = 0.0;
    float transmittance = 1.0;

    [loop]
    for (uint z = 0; z < FROXEL_D; ++z)
    {
        float4 cell = historyPrevTex.Load(int4(id.xy, z, 0));
        if (lightCounts.w == 2)
        {
            froxelOut[uint3(id.xy, z)] = cell;
            continue;
        }
        float z0 = SliceNormToDepth(float(z) / float(FROXEL_D));
        float z1 = SliceNormToDepth(float(z + 1) / float(FROXEL_D));
        float ds = max(z1 - z0, 1.0e-4);

        // Energy-conserving Beer-Lambert analytic slice integration (Hillaire 2015).
        float sigma = max(cell.a, 0.0);
        float sliceTrans = exp(-sigma * ds);
        float3 sliceInt = cell.rgb * ((1.0 - sliceTrans) / max(sigma, 1.0e-5));
        accumScatter += transmittance * sliceInt;
        transmittance *= sliceTrans;

        froxelOut[uint3(id.xy, z)] = float4(accumScatter, transmittance);
    }
}
)";

        struct VolFogCb
        {
            float invView[16];
            float prevView[16];
            float prevProj[16];
            float shadowTexVP[3][16];
            float projParams[4];
            float projParams2[4];
            float froxelParams[4];
            float sunDirCount[4];
            float sunColorDensity[4];
            float fogColorRange[4];
            float fogMeta[4];
            float animParams[4];
            uint32_t lightCounts[4];
            VF::PackedVolumetricLight localLights[VF::kMaxLocalLights];
        };

        // ---- Ogre ABI types & function pointers -----------------------------
        struct OgreVector3 { float x, y, z; };
        struct OgreColourValue { float r, g, b, a; };
        struct OgreMatrix4 { float m[16]; };
        struct OgreSharedPtr { void* rep = nullptr; void* info = nullptr; };

        // Verified MSVC120 OgreMain HashedVector<Light*> layout (ogre_enhanced_light_selection.cpp).
        struct RawLightList32
        {
            void** begin;
            void** end;
            void** capacityEnd;
            uint32_t vectorPadding;
            uint32_t hash;
            uint8_t hashDirty;
        };

        using FnSceneListener = void(__thiscall*)(void*, void*);
        using FnGetShadowTexCount = size_t(__thiscall*)(const void*);
        using FnGetShadowTex = const OgreSharedPtr*(__thiscall*)(void*, size_t);
        using FnD3D11TexGetSrv = ID3D11ShaderResourceView*(__thiscall*)(void*);
        using FnGetFogMode = int(__thiscall*)(const void*);
        using FnGetFogColour = const OgreColourValue*(__thiscall*)(const void*);
        using FnGetFogFloat = float(__thiscall*)(const void*);
        using FnGetFrustumLights = const RawLightList32*(__thiscall*)(const void*);

        using FnCamGetMatrix = const OgreMatrix4*(__thiscall*)(const void*);
        using FnLightGetType = int(__thiscall*)(const void*);
        using FnLightGetDerivedPos = const OgreVector3*(__thiscall*)(const void*, bool);
        using FnLightGetDerivedDir = const OgreVector3*(__thiscall*)(const void*);
        using FnLightGetColour = const OgreColourValue*(__thiscall*)(const void*);
        using FnLightGetFloat = float(__thiscall*)(const void*);
        using FnLightGetRadian = const float*(__thiscall*)(const void*);

        struct OgreApi
        {
            FnSceneListener addListener = nullptr;
            FnSceneListener removeListener = nullptr;
            FnGetShadowTexCount getShadowTexCount = nullptr;
            FnGetShadowTex getShadowTex = nullptr;
            FnD3D11TexGetSrv getTexSrv = nullptr;
            FnGetFogMode getFogMode = nullptr;
            FnGetFogColour getFogColour = nullptr;
            FnGetFogFloat getFogStart = nullptr;
            FnGetFogFloat getFogEnd = nullptr;
            FnGetFogFloat getFogDensity = nullptr;
            FnGetFrustumLights getFrustumLights = nullptr;
            FnCamGetMatrix camGetView = nullptr;
            FnCamGetMatrix frustumGetProjRS = nullptr;
            FnLightGetType lightGetType = nullptr;
            FnLightGetDerivedPos lightGetPos = nullptr;
            FnLightGetDerivedDir lightGetDir = nullptr;
            FnLightGetColour lightGetDiffuse = nullptr;
            FnLightGetFloat lightGetPower = nullptr;
            FnLightGetFloat lightGetRange = nullptr;
            FnLightGetRadian lightGetSpotInner = nullptr;
            FnLightGetRadian lightGetSpotOuter = nullptr;
        };

        // Ogre::SceneManager::Listener ABI-compatible class (OgreSceneManager.h lines 216-345).
        class ShadowCaptureListener
        {
        public:
            virtual ~ShadowCaptureListener() = default;
            virtual void preUpdateSceneGraph(void*, void*) {}
            virtual void postUpdateSceneGraph(void*, void*) {}
            virtual void preFindVisibleObjects(void*, int, void*) {}
            virtual void postFindVisibleObjects(void*, int, void*) {}
            virtual void shadowTexturesUpdated(size_t) {}
            virtual void shadowTextureCasterPreViewProj(void* light, void* camera, size_t iteration);
            virtual void shadowTextureReceiverPreViewProj(void*, void*) {}
            virtual bool sortLightsAffectingFrustum(void*) { return false; }
            virtual void sceneManagerDestroyed(void*) {}
        };

        struct ShadowState
        {
            float texVP[VF::kMaxShadowCascades][16]{};
            bool cascadeValid[VF::kMaxShadowCascades]{};
            uint32_t cascadeCount = 0;
            float sunDiffuse[3] = { 1.0f, 0.96f, 0.88f };
            bool hasSunDiffuse = false;
        };

        struct TimingSlot
        {
            ComPtr<ID3D11Query> disjoint;
            ComPtr<ID3D11Query> start;
            ComPtr<ID3D11Query> end;
            bool inFlight = false;
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11ComputeShader> csResolveDepth;
            ComPtr<ID3D11ComputeShader> csInject;
            ComPtr<ID3D11ComputeShader> csTemporal;
            ComPtr<ID3D11ComputeShader> csAccumulate;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11SamplerState> shadowCmpSam;
            ComPtr<ID3D11SamplerState> linearClampSam;

            ComPtr<ID3D11Texture3D> injectTex;
            ComPtr<ID3D11ShaderResourceView> injectSrv;
            ComPtr<ID3D11UnorderedAccessView> injectUav;

            ComPtr<ID3D11Texture3D> historyTex[2];
            ComPtr<ID3D11ShaderResourceView> historySrv[2];
            ComPtr<ID3D11UnorderedAccessView> historyUav[2];

            ComPtr<ID3D11Texture3D> integratedTex;
            ComPtr<ID3D11ShaderResourceView> integratedSrv;
            ComPtr<ID3D11UnorderedAccessView> integratedUav;

            // Depth copy / MSAA resolve resources (sized to main DSV).
            D3D11_TEXTURE2D_DESC depthDesc{};
            ComPtr<ID3D11Texture2D> depthCopy;
            ComPtr<ID3D11ShaderResourceView> depthCopySrv;
            ComPtr<ID3D11Texture2D> depthResolved;
            ComPtr<ID3D11ShaderResourceView> depthResolvedSrv;
            ComPtr<ID3D11UnorderedAccessView> depthResolvedUav;

            TimingSlot timing[kTimingRing];
            unsigned timingCursor = 0;
            double timingSumMs = 0.0;
            unsigned timingSamples = 0;

            uint32_t historyIndex = 0;
            uint32_t frameIndex = 0;
            bool hasPrevCamera = false;
            float prevView[16]{};
            float prevProj[16]{};
            float prevCamPos[3]{};
            float prevCamFwd[3]{};
            bool failed = false;

            void ReleaseDepth()
            {
                depthDesc = {};
                depthResolvedUav.Reset();
                depthResolvedSrv.Reset();
                depthResolved.Reset();
                depthCopySrv.Reset();
                depthCopy.Reset();
                hasPrevCamera = false;
            }

            void Reset()
            {
                ReleaseDepth();
                for (auto& t : timing)
                {
                    t.disjoint.Reset();
                    t.start.Reset();
                    t.end.Reset();
                    t.inFlight = false;
                }
                timingCursor = 0;
                timingSumMs = 0.0;
                timingSamples = 0;
                integratedUav.Reset(); integratedSrv.Reset(); integratedTex.Reset();
                for (int i = 0; i < 2; ++i)
                {
                    historyUav[i].Reset(); historySrv[i].Reset(); historyTex[i].Reset();
                }
                injectUav.Reset(); injectSrv.Reset(); injectTex.Reset();
                linearClampSam.Reset(); shadowCmpSam.Reset();
                constants.Reset();
                csAccumulate.Reset(); csTemporal.Reset(); csInject.Reset(); csResolveDepth.Reset();
                context.Reset(); device.Reset();
                hasPrevCamera = false;
                failed = false;
            }
        };

        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_Shutdown{ false };
        // The world shaders skip their own fog only while this pass owns it.
        // Ownership is decided before the frame draws and the pass runs at the
        // resolve, so a failed pass (no camera snapshot, depth size change,
        // device trouble) would leave a frame with no fog at all. Own the fog
        // only while the last attempt succeeded: a failure costs at most one
        // frame, then the world's stock fog draws until the pass recovers (the
        // recovering frame adds the volumetric fog over the stock fog once).
        std::atomic<bool> g_LastRenderOk{ true };
        // Intensity <= 0 composites nothing, so the pass must not own the fog.
        std::atomic<bool> g_IntensityPositive{ true };
        std::mutex g_Mutex;
        float g_Intensity = kDefaultIntensity;
        int g_DebugMode = 0;
        OgreApi g_Ogre;
        uintptr_t g_RenderGlobalsSlot = 0;
        void* g_RegisteredSceneManager = nullptr;
        bool g_ListenerFailed = false;
        bool g_LoggedActive = false;
        bool g_LoggedAirless = false;
        ShadowState g_Shadow;
        ShadowCaptureListener g_Listener;
        Runtime g_Runtime;

        bool ResolveOgreApi()
        {
            if (g_Ogre.addListener)
                return true;
            HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
            HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            g_RenderGlobalsSlot = EngineGlobals::RenderGlobals();
            if (!ogre || !renderer || !g_RenderGlobalsSlot)
                return false;

            auto getO = [ogre](const char* name) { return GetProcAddress(ogre, name); };
            auto getR = [renderer](const char* name) { return GetProcAddress(renderer, name); };

            g_Ogre.addListener = reinterpret_cast<FnSceneListener>(getO("?addListener@SceneManager@Ogre@@UAEXPAVListener@12@@Z"));
            g_Ogre.removeListener = reinterpret_cast<FnSceneListener>(getO("?removeListener@SceneManager@Ogre@@UAEXPAVListener@12@@Z"));
            g_Ogre.getShadowTexCount = reinterpret_cast<FnGetShadowTexCount>(getO("?getShadowTextureCount@SceneManager@Ogre@@QBEIXZ"));
            g_Ogre.getShadowTex = reinterpret_cast<FnGetShadowTex>(getO("?getShadowTexture@SceneManager@Ogre@@UAEABV?$SharedPtr@VTexture@Ogre@@@2@I@Z"));
            g_Ogre.getTexSrv = reinterpret_cast<FnD3D11TexGetSrv>(getR("?getTexture@D3D11Texture@Ogre@@QAEPAUID3D11ShaderResourceView@@XZ"));
            g_Ogre.getFogMode = reinterpret_cast<FnGetFogMode>(getO("?getFogMode@SceneManager@Ogre@@UBE?AW4FogMode@2@XZ"));
            g_Ogre.getFogColour = reinterpret_cast<FnGetFogColour>(getO("?getFogColour@SceneManager@Ogre@@UBEABVColourValue@2@XZ"));
            g_Ogre.getFogStart = reinterpret_cast<FnGetFogFloat>(getO("?getFogStart@SceneManager@Ogre@@UBEMXZ"));
            g_Ogre.getFogEnd = reinterpret_cast<FnGetFogFloat>(getO("?getFogEnd@SceneManager@Ogre@@UBEMXZ"));
            g_Ogre.getFogDensity = reinterpret_cast<FnGetFogFloat>(getO("?getFogDensity@SceneManager@Ogre@@UBEMXZ"));
            g_Ogre.getFrustumLights = reinterpret_cast<FnGetFrustumLights>(getO("?_getLightsAffectingFrustum@SceneManager@Ogre@@UBEABV?$HashedVector@PAVLight@Ogre@@@2@XZ"));
            g_Ogre.camGetView = reinterpret_cast<FnCamGetMatrix>(getO("?getViewMatrix@Camera@Ogre@@UBEABVMatrix4@2@XZ"));
            g_Ogre.frustumGetProjRS = reinterpret_cast<FnCamGetMatrix>(getO("?getProjectionMatrixWithRSDepth@Frustum@Ogre@@UBEABVMatrix4@2@XZ"));
            g_Ogre.lightGetType = reinterpret_cast<FnLightGetType>(getO("?getType@Light@Ogre@@QBE?AW4LightTypes@12@XZ"));
            g_Ogre.lightGetPos = reinterpret_cast<FnLightGetDerivedPos>(getO("?getDerivedPosition@Light@Ogre@@QBEABVVector3@2@_N@Z"));
            g_Ogre.lightGetDir = reinterpret_cast<FnLightGetDerivedDir>(getO("?getDerivedDirection@Light@Ogre@@QBEABVVector3@2@XZ"));
            g_Ogre.lightGetDiffuse = reinterpret_cast<FnLightGetColour>(getO("?getDiffuseColour@Light@Ogre@@QBEABVColourValue@2@XZ"));
            g_Ogre.lightGetPower = reinterpret_cast<FnLightGetFloat>(getO("?getPowerScale@Light@Ogre@@QBEMXZ"));
            g_Ogre.lightGetRange = reinterpret_cast<FnLightGetFloat>(getO("?getAttenuationRange@Light@Ogre@@QBEMXZ"));
            g_Ogre.lightGetSpotInner = reinterpret_cast<FnLightGetRadian>(getO("?getSpotlightInnerAngle@Light@Ogre@@QBEABVRadian@2@XZ"));
            g_Ogre.lightGetSpotOuter = reinterpret_cast<FnLightGetRadian>(getO("?getSpotlightOuterAngle@Light@Ogre@@QBEABVRadian@2@XZ"));

            return g_Ogre.addListener && g_Ogre.removeListener &&
                   g_Ogre.getShadowTexCount && g_Ogre.getShadowTex && g_Ogre.getTexSrv &&
                   g_Ogre.getFogMode && g_Ogre.getFogColour && g_Ogre.getFogStart &&
                   g_Ogre.getFogEnd && g_Ogre.getFogDensity &&
                   g_Ogre.camGetView && g_Ogre.frustumGetProjRS && g_Ogre.lightGetType;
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

        bool ReadShadowCascadeGuarded(void* light, void* camera, float outTexVP[16], float outSunDiff[3], bool& outHasDiff)
        {
            outHasDiff = false;
            __try
            {
                if (g_Ogre.lightGetType(light) != 1) // LT_DIRECTIONAL
                    return false;
                const OgreMatrix4* view = g_Ogre.camGetView(camera);
                const OgreMatrix4* proj = g_Ogre.frustumGetProjRS(camera);
                if (!view || !proj)
                    return false;

                VF::BuildShadowTextureMatrix(proj->m, view->m, outTexVP);
                if (g_Ogre.lightGetDiffuse)
                {
                    if (const OgreColourValue* c = g_Ogre.lightGetDiffuse(light))
                    {
                        float pwr = g_Ogre.lightGetPower ? g_Ogre.lightGetPower(light) : 1.0f;
                        if (!std::isfinite(pwr) || pwr <= 0.0f) pwr = 1.0f;
                        outSunDiff[0] = VF::SrgbChannelToLinear(c->r) * pwr;
                        outSunDiff[1] = VF::SrgbChannelToLinear(c->g) * pwr;
                        outSunDiff[2] = VF::SrgbChannelToLinear(c->b) * pwr;
                        outHasDiff = true;
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void ShadowCaptureListener::shadowTextureCasterPreViewProj(void* light, void* camera, size_t iteration)
        {
            if (!light || !camera || iteration >= VF::kMaxShadowCascades)
                return;
            if (!g_Ogre.lightGetType || !g_Ogre.camGetView || !g_Ogre.frustumGetProjRS)
                return;

            float texVP[16]{};
            float sunDiff[3] = { 1.0f, 0.96f, 0.88f };
            bool hasDiff = false;
            if (!ReadShadowCascadeGuarded(light, camera, texVP, sunDiff, hasDiff))
                return;

            std::lock_guard<std::mutex> lock(g_Mutex);
            std::memcpy(g_Shadow.texVP[iteration], texVP, sizeof(texVP));
            g_Shadow.cascadeValid[iteration] = true;
            if (iteration + 1 > g_Shadow.cascadeCount)
                g_Shadow.cascadeCount = static_cast<uint32_t>(iteration + 1);
            if (hasDiff)
            {
                g_Shadow.sunDiffuse[0] = sunDiff[0];
                g_Shadow.sunDiffuse[1] = sunDiff[1];
                g_Shadow.sunDiffuse[2] = sunDiff[2];
                g_Shadow.hasSunDiffuse = true;
            }
        }

        bool CompileCompute(ID3D11Device* device, const char* entry, ComPtr<ID3D11ComputeShader>& out)
        {
            ComPtr<ID3DBlob> code;
            ComPtr<ID3DBlob> errors;
            const HRESULT hr = CompileHlslCached(
                kShader, std::strlen(kShader), "dx11_volumetric_fog", nullptr,
                entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
            if (FAILED(hr) || !code)
            {
                const char* msg = errors ? static_cast<const char*>(errors->GetBufferPointer()) : "unknown";
                LogShimA(LogLevel::Warn, kComponent, "[VOLFOG] compile %s failed (0x%08lX): %s",
                    entry, static_cast<unsigned long>(hr), msg);
                return false;
            }
            return SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &out));
        }

        bool CreateFroxel3D(ID3D11Device* device,
                            ComPtr<ID3D11Texture3D>& tex,
                            ComPtr<ID3D11ShaderResourceView>& srv,
                            ComPtr<ID3D11UnorderedAccessView>& uav)
        {
            D3D11_TEXTURE3D_DESC td{};
            td.Width = VF::kFroxelWidth;
            td.Height = VF::kFroxelHeight;
            td.Depth = VF::kFroxelDepth;
            td.MipLevels = 1;
            td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            return SUCCEEDED(device->CreateTexture3D(&td, nullptr, &tex)) &&
                   SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv)) &&
                   SUCCEEDED(device->CreateUnorderedAccessView(tex.Get(), nullptr, &uav));
        }

        bool EnsureDevice(ID3D11DeviceContext* ctx)
        {
            ComPtr<ID3D11Device> device;
            ctx->GetDevice(&device);
            if (!device || device->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                return false;
            }
            if (g_Runtime.device.Get() == device.Get() && g_Runtime.context.Get() == ctx)
                return !g_Runtime.failed;

            g_Runtime.Reset();
            g_Runtime.device = device;
            g_Runtime.context = ctx;

            D3D11_BUFFER_DESC cbDesc{};
            cbDesc.ByteWidth = (sizeof(VolFogCb) + 15u) & ~15u;
            cbDesc.Usage = D3D11_USAGE_DEFAULT;
            cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

            D3D11_SAMPLER_DESC cmpSam{};
            cmpSam.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
            cmpSam.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
            cmpSam.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
            cmpSam.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
            cmpSam.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
            cmpSam.BorderColor[0] = cmpSam.BorderColor[1] = cmpSam.BorderColor[2] = cmpSam.BorderColor[3] = 1.0f;
            cmpSam.MaxAnisotropy = 1;
            cmpSam.MaxLOD = D3D11_FLOAT32_MAX;

            D3D11_SAMPLER_DESC linSam{};
            linSam.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            linSam.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            linSam.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            linSam.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            linSam.MaxAnisotropy = 1;
            linSam.MaxLOD = D3D11_FLOAT32_MAX;

            const bool ok =
                CompileCompute(device.Get(), "CSResolveDepthMsaa", g_Runtime.csResolveDepth) &&
                CompileCompute(device.Get(), "CSInjectLights", g_Runtime.csInject) &&
                CompileCompute(device.Get(), "CSTemporalBlend3D", g_Runtime.csTemporal) &&
                CompileCompute(device.Get(), "CSAccumulate3D", g_Runtime.csAccumulate) &&
                SUCCEEDED(device->CreateBuffer(&cbDesc, nullptr, &g_Runtime.constants)) &&
                SUCCEEDED(device->CreateSamplerState(&cmpSam, &g_Runtime.shadowCmpSam)) &&
                SUCCEEDED(device->CreateSamplerState(&linSam, &g_Runtime.linearClampSam)) &&
                CreateFroxel3D(device.Get(), g_Runtime.injectTex, g_Runtime.injectSrv, g_Runtime.injectUav) &&
                CreateFroxel3D(device.Get(), g_Runtime.historyTex[0], g_Runtime.historySrv[0], g_Runtime.historyUav[0]) &&
                CreateFroxel3D(device.Get(), g_Runtime.historyTex[1], g_Runtime.historySrv[1], g_Runtime.historyUav[1]) &&
                CreateFroxel3D(device.Get(), g_Runtime.integratedTex, g_Runtime.integratedSrv, g_Runtime.integratedUav);

            if (!ok)
            {
                g_Runtime.Reset();
                g_Runtime.failed = true;
                LogShimA(LogLevel::Warn, kComponent, "[VOLFOG] failed to initialize D3D11 froxel resources");
                return false;
            }

            D3D11_QUERY_DESC qDis{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
            D3D11_QUERY_DESC qTs{ D3D11_QUERY_TIMESTAMP, 0 };
            for (auto& t : g_Runtime.timing)
            {
                device->CreateQuery(&qDis, &t.disjoint);
                device->CreateQuery(&qTs, &t.start);
                device->CreateQuery(&qTs, &t.end);
            }
            return true;
        }

        DXGI_FORMAT DepthSrvFormat(DXGI_FORMAT texFmt)
        {
            switch (texFmt)
            {
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
                return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT:
                return DXGI_FORMAT_R32_FLOAT;
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
                return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_D16_UNORM:
                return DXGI_FORMAT_R16_UNORM;
            default:
                return DXGI_FORMAT_UNKNOWN;
            }
        }

        DXGI_FORMAT DepthTypelessFormat(DXGI_FORMAT texFmt)
        {
            switch (texFmt)
            {
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
                return DXGI_FORMAT_R24G8_TYPELESS;
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT:
                return DXGI_FORMAT_R32_TYPELESS;
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
                return DXGI_FORMAT_R32G8X24_TYPELESS;
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_D16_UNORM:
                return DXGI_FORMAT_R16_TYPELESS;
            default:
                return DXGI_FORMAT_UNKNOWN;
            }
        }

        bool EnsureDepthCopy(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& srcDesc)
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
            g_Runtime.ReleaseDepth();

            const DXGI_FORMAT typeless = DepthTypelessFormat(srcDesc.Format);
            const DXGI_FORMAT srvFmt = DepthSrvFormat(srcDesc.Format);
            if (typeless == DXGI_FORMAT_UNKNOWN || srvFmt == DXGI_FORMAT_UNKNOWN)
                return false;

            D3D11_TEXTURE2D_DESC cd{};
            cd.Width = srcDesc.Width;
            cd.Height = srcDesc.Height;
            cd.MipLevels = 1;
            cd.ArraySize = 1;
            cd.Format = typeless;
            cd.SampleDesc = srcDesc.SampleDesc;
            cd.Usage = D3D11_USAGE_DEFAULT;
            cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = srvFmt;
            if (srcDesc.SampleDesc.Count > 1)
            {
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
            }
            else
            {
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sd.Texture2D.MipLevels = 1;
            }

            if (FAILED(device->CreateTexture2D(&cd, nullptr, &g_Runtime.depthCopy)) ||
                FAILED(device->CreateShaderResourceView(g_Runtime.depthCopy.Get(), &sd, &g_Runtime.depthCopySrv)))
            {
                g_Runtime.ReleaseDepth();
                return false;
            }

            if (srcDesc.SampleDesc.Count > 1)
            {
                D3D11_TEXTURE2D_DESC rd{};
                rd.Width = srcDesc.Width;
                rd.Height = srcDesc.Height;
                rd.MipLevels = 1;
                rd.ArraySize = 1;
                rd.Format = DXGI_FORMAT_R32_FLOAT;
                rd.SampleDesc.Count = 1;
                rd.Usage = D3D11_USAGE_DEFAULT;
                rd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                if (FAILED(device->CreateTexture2D(&rd, nullptr, &g_Runtime.depthResolved)) ||
                    FAILED(device->CreateShaderResourceView(g_Runtime.depthResolved.Get(), nullptr, &g_Runtime.depthResolvedSrv)) ||
                    FAILED(device->CreateUnorderedAccessView(g_Runtime.depthResolved.Get(), nullptr, &g_Runtime.depthResolvedUav)))
                {
                    g_Runtime.ReleaseDepth();
                    return false;
                }
            }

            g_Runtime.depthDesc = srcDesc;
            return true;
        }

        // Rigid-body inverse of Ogre's row-major view matrix (orthonormal 3x3 + translation).
        void InvertRigidViewMatrix(const float v[16], float outInv[16])
        {
            outInv[0] = v[0];  outInv[1] = v[4];  outInv[2] = v[8];
            outInv[4] = v[1];  outInv[5] = v[5];  outInv[6] = v[9];
            outInv[8] = v[2];  outInv[9] = v[6];  outInv[10] = v[10];
            outInv[3] = -(outInv[0] * v[3] + outInv[1] * v[7] + outInv[2] * v[11]);
            outInv[7] = -(outInv[4] * v[3] + outInv[5] * v[7] + outInv[6] * v[11]);
            outInv[11] = -(outInv[8] * v[3] + outInv[9] * v[7] + outInv[10] * v[11]);
            outInv[12] = 0.0f; outInv[13] = 0.0f; outInv[14] = 0.0f; outInv[15] = 1.0f;
        }

        struct ComputeStateGuard
        {
            explicit ComputeStateGuard(ID3D11DeviceContext* c) : ctx(c)
            {
                ctx->CSGetShader(&cs, csInst, &csInstCount);
                ctx->CSGetShaderResources(0, 6, srvs);
                ctx->CSGetUnorderedAccessViews(0, 2, uavs);
                ctx->CSGetSamplers(0, 2, sams);
                ctx->CSGetConstantBuffers(0, 1, &cb);
            }
            ~ComputeStateGuard()
            {
                ID3D11ShaderResourceView* nullSrvs[6] = {};
                ID3D11UnorderedAccessView* nullUavs[2] = {};
                ctx->CSSetShaderResources(0, 6, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
                ctx->CSSetShader(cs, csInst, csInstCount);
                ctx->CSSetShaderResources(0, 6, srvs);
                ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
                ctx->CSSetSamplers(0, 2, sams);
                ctx->CSSetConstantBuffers(0, 1, &cb);
                if (cs) cs->Release();
                for (UINT i = 0; i < csInstCount; ++i) if (csInst[i]) csInst[i]->Release();
                for (auto* s : srvs) if (s) s->Release();
                for (auto* u : uavs) if (u) u->Release();
                for (auto* s : sams) if (s) s->Release();
                if (cb) cb->Release();
            }
            ID3D11DeviceContext* ctx;
            ID3D11ComputeShader* cs = nullptr;
            ID3D11ClassInstance* csInst[D3D11_SHADER_MAX_INTERFACES] = {};
            UINT csInstCount = D3D11_SHADER_MAX_INTERFACES;
            ID3D11ShaderResourceView* srvs[6] = {};
            ID3D11UnorderedAccessView* uavs[2] = {};
            ID3D11SamplerState* sams[2] = {};
            ID3D11Buffer* cb = nullptr;
        };

        bool ReadWorldFogGuarded(void* sm, VF::FogMedium& out, float* outRawStart = nullptr, float* outRawEnd = nullptr)
        {
            __try
            {
                const int mode = g_Ogre.getFogMode(sm);
                const OgreColourValue* col = g_Ogre.getFogColour(sm);
                if (!col)
                    return false;
                const float start = g_Ogre.getFogStart(sm);
                const float end = g_Ogre.getFogEnd(sm);
                const float density = g_Ogre.getFogDensity(sm);
                if (outRawStart) *outRawStart = start;
                if (outRawEnd) *outRawEnd = end;
                out = VF::ComputeWorldFogMedium(mode, start, end, density, col->r, col->g, col->b);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        uint32_t QueryShadowSrvsGuarded(void* sm, ID3D11ShaderResourceView* outSrvs[VF::kMaxShadowCascades])
        {
            __try
            {
                const size_t total = g_Ogre.getShadowTexCount(sm);
                const uint32_t n = static_cast<uint32_t>((std::min)(total, VF::kMaxShadowCascades));
                uint32_t valid = 0;
                for (uint32_t i = 0; i < n; ++i)
                {
                    const OgreSharedPtr* sp = g_Ogre.getShadowTex(sm, i);
                    if (!sp || !sp->rep)
                        break;
                    ID3D11ShaderResourceView* srv = g_Ogre.getTexSrv(sp->rep);
                    if (!srv)
                        break;
                    outSrvs[valid++] = srv;
                }
                return valid;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        size_t CollectLocalLightsGuarded(void* sm, std::vector<VF::RawLocalLight>& out)
        {
            out.clear();
            if (!g_Ogre.getFrustumLights || !g_Ogre.lightGetType || !g_Ogre.lightGetPos || !g_Ogre.lightGetDiffuse)
                return 0;
            __try
            {
                const RawLightList32* list = g_Ogre.getFrustumLights(sm);
                if (!list || !list->begin || !list->end || list->end < list->begin)
                    return 0;
                const size_t count = static_cast<size_t>(list->end - list->begin);
                if (count == 0 || count > 2048)
                    return 0;
                out.reserve((std::min)(count, size_t(64)));
                for (size_t i = 0; i < count; ++i)
                {
                    void* light = list->begin[i];
                    if (!light)
                        continue;
                    const int type = g_Ogre.lightGetType(light);
                    if (type != 0 && type != 2) // 0 = LT_POINT, 2 = LT_SPOTLIGHT
                        continue;
                    const OgreVector3* pos = g_Ogre.lightGetPos(light, false);
                    const OgreColourValue* diff = g_Ogre.lightGetDiffuse(light);
                    if (!pos || !diff)
                        continue;
                    float power = g_Ogre.lightGetPower ? g_Ogre.lightGetPower(light) : 1.0f;
                    if (!std::isfinite(power) || power <= 0.0f) power = 1.0f;

                    VF::RawLocalLight raw{};
                    raw.kind = (type == 2) ? VF::kLightSpot : VF::kLightPoint;
                    raw.pos[0] = pos->x; raw.pos[1] = pos->y; raw.pos[2] = pos->z;
                    raw.color[0] = diff->r * power;
                    raw.color[1] = diff->g * power;
                    raw.color[2] = diff->b * power;
                    raw.range = g_Ogre.lightGetRange ? g_Ogre.lightGetRange(light) : 30.0f;
                    if (type == 2)
                    {
                        if (g_Ogre.lightGetDir)
                        {
                            if (const OgreVector3* d = g_Ogre.lightGetDir(light))
                            {
                                raw.dir[0] = d->x; raw.dir[1] = d->y; raw.dir[2] = d->z;
                            }
                        }
                        const float innerRad = (g_Ogre.lightGetSpotInner && g_Ogre.lightGetSpotInner(light))
                            ? *g_Ogre.lightGetSpotInner(light) : 0.45f;
                        const float outerRad = (g_Ogre.lightGetSpotOuter && g_Ogre.lightGetSpotOuter(light))
                            ? *g_Ogre.lightGetSpotOuter(light) : 0.70f;
                        raw.cosInner = std::cos(innerRad * 0.5f);
                        raw.cosOuter = std::cos(outerRad * 0.5f);
                    }
                    out.push_back(raw);
                }
                return out.size();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out.clear();
                return 0;
            }
        }

        void HarvestGpuTiming(ID3D11DeviceContext* ctx)
        {
            TimingSlot& slot = g_Runtime.timing[g_Runtime.timingCursor];
            if (!slot.inFlight || !slot.disjoint || !slot.start || !slot.end)
                return;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj{};
            UINT64 t0 = 0, t1 = 0;
            if (ctx->GetData(slot.disjoint.Get(), &disj, sizeof(disj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                ctx->GetData(slot.start.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                ctx->GetData(slot.end.Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK)
            {
                slot.inFlight = false;
                if (!disj.Disjoint && disj.Frequency > 0 && t1 >= t0)
                {
                    const double ms = (static_cast<double>(t1 - t0) * 1000.0) / static_cast<double>(disj.Frequency);
                    g_Runtime.timingSumMs += ms;
                    if (++g_Runtime.timingSamples >= kTimingBatch)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                            "[VOLFOG] gpu avg=%.3f ms over %u frames (160x90x64 froxels)",
                            g_Runtime.timingSumMs / static_cast<double>(g_Runtime.timingSamples),
                            g_Runtime.timingSamples);
                        g_Runtime.timingSumMs = 0.0;
                        g_Runtime.timingSamples = 0;
                    }
                }
            }
        }

        void ReadConfig(bool& outRequested, float& outIntensity, int& outDebugMode)
        {
            outRequested = DiagnosticSwitch::Requested(kEnvSwitch, kIniSection, kIniKey);
            outIntensity = kDefaultIntensity;
            outDebugMode = 0;
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            char buf[64] = {};
            if (GetPrivateProfileStringA(kIniSection, kIniIntensityKey, "", buf, sizeof(buf), iniPath.c_str()) > 0)
            {
                const float v = std::strtof(buf, nullptr);
                if (std::isfinite(v))
                    outIntensity = (std::clamp)(v, 0.0f, 5.0f);
            }
            if (GetEnvironmentVariableA(kEnvIntensitySwitch, buf, sizeof(buf)) > 0)
            {
                const float v = std::strtof(buf, nullptr);
                if (std::isfinite(v))
                    outIntensity = (std::clamp)(v, 0.0f, 5.0f);
            }
            if (GetEnvironmentVariableA(kEnvDebugSwitch, buf, sizeof(buf)) > 0)
                outDebugMode = std::atoi(buf);
        }

        bool AddListenerGuarded(void* sm)
        {
            __try { g_Ogre.addListener(sm, &g_Listener); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void RemoveListenerGuarded(void* sm)
        {
            __try { g_Ogre.removeListener(sm, &g_Listener); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }

    void InitializeDx11VolumetricFog()
    {
        bool req = false;
        float intensity = kDefaultIntensity;
        int debugMode = 0;
        ReadConfig(req, intensity, debugMode);
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Intensity = intensity;
            g_DebugMode = debugMode;
            g_IntensityPositive.store(intensity > 0.0f, std::memory_order_release);
        }
        g_Requested.store(req, std::memory_order_release);
        if (req)
        {
            LogShimA(LogLevel::Info, kComponent,
                "[VOLFOG] VolumetricFog requested (intensity=%.2f debug=%d); waits for DX11 Enhanced + HdrPipeline",
                intensity, debugMode);
        }
    }

    void ReloadDx11VolumetricFogConfig()
    {
        bool req = false;
        float intensity = kDefaultIntensity;
        int debugMode = 0;
        ReadConfig(req, intensity, debugMode);
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Intensity = intensity;
            g_DebugMode = debugMode;
            g_IntensityPositive.store(intensity > 0.0f, std::memory_order_release);
            if (!req)
                g_Runtime.hasPrevCamera = false;
        }
        g_Requested.store(req, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "[VOLFOG] options: VolumetricFog %s (intensity=%.2f debug=%d)",
            req ? "on" : "off", intensity, debugMode);
    }

    void Dx11VolumetricFogRenderFrameTick()
    {
        if (!g_Requested.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || g_ListenerFailed)
            return;
        if (g_RegisteredSceneManager)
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
                return;
            }
        }
        if (!ResolveOgreApi())
            return;
        void* sm = ReadSceneManagerGuarded();
        if (!sm)
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_RegisteredSceneManager || g_ListenerFailed)
            return;
        if (!AddListenerGuarded(sm))
        {
            g_ListenerFailed = true;
            LogShimA(LogLevel::Warn, kComponent, "[VOLFOG] SceneManager::addListener faulted; staying off");
            return;
        }
        g_RegisteredSceneManager = sm;
    }

    bool Dx11VolumetricFogShouldOwnWorldFog()
    {
        if (!g_Requested.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || !ProfileIsEnhanced())
            return false;
        if (!ResolveOgreApi())
            return false;
        void* sm = ReadSceneManagerGuarded();
        if (!sm)
            return false;
        if (!g_IntensityPositive.load(std::memory_order_acquire) || !g_LastRenderOk.load(std::memory_order_acquire))
            return false;
        VF::FogMedium medium{};
        return ReadWorldFogGuarded(sm, medium) && medium.active;
    }

    bool Dx11VolumetricFogRender(ID3D11DeviceContext* ctx,
                                 ID3D11DepthStencilView* mainDsv,
                                 uint32_t fullWidth,
                                 uint32_t fullHeight,
                                 VolumetricFogCompositeBinding& outBinding)
    {
        outBinding = {};
        if (!g_Requested.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || !ProfileIsEnhanced())
            return false;
        if (!ctx || !mainDsv || fullWidth < 64 || fullHeight < 64)
            return false;
        if (!ResolveOgreApi())
            return false;
        void* sm = ReadSceneManagerGuarded();
        if (!sm)
            return false;

        VF::FogMedium medium{};
        float rawFogStart = 20.0f, rawFogEnd = 256.0f;
        if (!ReadWorldFogGuarded(sm, medium, &rawFogStart, &rawFogEnd) || !medium.active)
        {
            if (!g_LoggedAirless)
            {
                g_LoggedAirless = true;
                LogShimA(LogLevel::Info, kComponent, "[VOLFOG] airless/no-fog world detected; volumetric fog idle (0 ms)");
            }
            return false;
        }
        g_LoggedAirless = false;

        // From here on the world has fog to replace: record whether this
        // attempt produced it (see g_LastRenderOk).
        struct RenderOutcome
        {
            bool ok = false;
            ~RenderOutcome() { g_LastRenderOk.store(ok, std::memory_order_release); }
        } outcome;
        if (!g_IntensityPositive.load(std::memory_order_acquire))
            return false;

        FrameBridge::CameraSnapshot camera{};
        if (!FrameBridge::ObserveViewportCamera(camera))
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
        if (!EnsureDepthCopy(g_Runtime.device.Get(), dsvDesc))
            return false;

        // Copy main DSV texture to owned typeless copy (safe while DSV is unbound during HDR resolve).
        ctx->CopyResource(g_Runtime.depthCopy.Get(), dsvTex.Get());

        ID3D11ShaderResourceView* shadowSrvs[VF::kMaxShadowCascades] = {};
        const uint32_t srvCount = QueryShadowSrvsGuarded(sm, shadowSrvs);
        const uint32_t usableCascades = (std::min)(srvCount, g_Shadow.cascadeCount);

        float invView[16]{};
        InvertRigidViewMatrix(camera.view, invView);
        const float camPos[3] = { invView[3], invView[7], invView[11] };
        const float camFwd[3] = { -invView[2], -invView[6], -invView[10] };

        const bool resetHistory = !g_Runtime.hasPrevCamera ||
            VF::ShouldResetTemporalHistory(g_Runtime.prevCamPos, camPos, g_Runtime.prevCamFwd, camFwd);

        float sunDir[3] = {};
        const bool hasSun = TryGetPrimarySunWorldDirection(sunDir);

        static thread_local std::vector<VF::RawLocalLight> s_rawLights;
        CollectLocalLightsGuarded(sm, s_rawLights);

        VolFogCb cb{};
        std::memcpy(cb.invView, invView, sizeof(invView));
        std::memcpy(cb.prevView, g_Runtime.hasPrevCamera ? g_Runtime.prevView : camera.view, sizeof(cb.prevView));
        std::memcpy(cb.prevProj, g_Runtime.hasPrevCamera ? g_Runtime.prevProj : camera.projection, sizeof(cb.prevProj));
        for (uint32_t c = 0; c < usableCascades; ++c)
            std::memcpy(cb.shadowTexVP[c], g_Shadow.texVP[c], sizeof(cb.shadowTexVP[c]));

        cb.projParams[0] = camera.projection[0];  // P00
        cb.projParams[1] = camera.projection[5];  // P11
        cb.projParams[2] = camera.projection[10]; // P22
        cb.projParams[3] = camera.projection[11]; // P23
        cb.projParams2[0] = camera.projection[14]; // P32
        cb.projParams2[1] = g_Runtime.hasPrevCamera ? g_Runtime.prevProj[14] : camera.projection[14];
        cb.projParams2[2] = static_cast<float>(fullWidth);
        cb.projParams2[3] = static_cast<float>(fullHeight);

        const float froxelFar = (std::clamp)(rawFogEnd, 180.0f, 512.0f);
        const float fogStartClamped = (std::clamp)(rawFogStart, 4.0f, froxelFar * 0.6f);
        const float fogSpan = (std::max)(froxelFar - fogStartClamped, 40.0f);
        // Target ~96% atmospheric extinction (tau ~ 3.2) by fogEnd so distant ridges
        // blend seamlessly into the skybox horizon.
        const float baseExtinction = (std::clamp)(3.2f / fogSpan, 0.0045f, 0.045f);

        const float invLogRatio = 1.0f / std::log2(froxelFar / VF::kFroxelNear);
        cb.froxelParams[0] = VF::kFroxelNear;
        cb.froxelParams[1] = froxelFar;
        cb.froxelParams[2] = 1.0f / VF::kFroxelNear;
        cb.froxelParams[3] = invLogRatio;

        cb.sunDirCount[0] = hasSun ? sunDir[0] : 0.0f;
        cb.sunDirCount[1] = hasSun ? sunDir[1] : 0.0f;
        cb.sunDirCount[2] = hasSun ? sunDir[2] : 0.0f;
        cb.sunDirCount[3] = static_cast<float>(usableCascades);

        // Tint sun radiance by the world's atmospheric fog colour.
        const float fogPeak = (std::max)({ medium.linearColor[0], medium.linearColor[1], medium.linearColor[2], 1.0e-4f });
        for (int i = 0; i < 3; ++i)
        {
            const float fogNorm = medium.linearColor[i] / fogPeak;
            cb.sunColorDensity[i] = g_Shadow.sunDiffuse[i] * (0.20f + 0.80f * fogNorm);
            cb.fogColorRange[i] = medium.linearColor[i];
        }
        cb.sunColorDensity[3] = baseExtinction;
        cb.fogColorRange[3] = fogStartClamped;

        cb.fogMeta[0] = camPos[1];
        cb.fogMeta[1] = froxelFar;
        cb.fogMeta[2] = static_cast<float>(g_Runtime.frameIndex & 63u);
        cb.fogMeta[3] = (resetHistory || g_DebugMode == 2) ? 1.0f : 0.0f;

        const double elapsedSec = std::fmod(static_cast<double>(GetTickCount64()) * 0.001, 3600.0);
        cb.animParams[0] = static_cast<float>(elapsedSec);
        cb.animParams[1] = 0.85f;  // windX
        cb.animParams[2] = 0.52f;  // windZ
        cb.animParams[3] = 0.85f;  // cloud shadow strength on atmospheric worlds

        const size_t packedCount = VF::PackLocalLights(
            s_rawLights.data(), s_rawLights.size(), camPos, camFwd, cb.localLights, VF::kMaxLocalLights);
        cb.lightCounts[0] = static_cast<uint32_t>(packedCount);
        cb.lightCounts[1] = fullWidth;
        cb.lightCounts[2] = fullHeight;
        cb.lightCounts[3] = static_cast<uint32_t>(g_DebugMode);

        ctx->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, &cb, 0, 0);

        HarvestGpuTiming(ctx);
        TimingSlot& tSlot = g_Runtime.timing[g_Runtime.timingCursor];
        const bool doTime = !tSlot.inFlight && tSlot.disjoint && tSlot.start && tSlot.end;
        if (doTime)
        {
            ctx->Begin(tSlot.disjoint.Get());
            ctx->End(tSlot.start.Get());
        }

        {
            ComputeStateGuard guard(ctx);
            ID3D11Buffer* cbuf = g_Runtime.constants.Get();
            ID3D11SamplerState* sams[2] = { g_Runtime.shadowCmpSam.Get(), g_Runtime.linearClampSam.Get() };
            ctx->CSSetConstantBuffers(0, 1, &cbuf);
            ctx->CSSetSamplers(0, 2, sams);

            ID3D11ShaderResourceView* nullSrvs[6] = {};
            ID3D11UnorderedAccessView* nullUavs[2] = {};

            // Pass 0: resolve MSAA depth sample 0 if needed.
            if (dsvDesc.SampleDesc.Count > 1)
            {
                ID3D11ShaderResourceView* depthSrv = g_Runtime.depthCopySrv.Get();
                ID3D11UnorderedAccessView* depthUav = g_Runtime.depthResolvedUav.Get();
                ctx->CSSetShader(g_Runtime.csResolveDepth.Get(), nullptr, 0);
                ctx->CSSetShaderResources(5, 1, &depthSrv);
                ctx->CSSetUnorderedAccessViews(1, 1, &depthUav, nullptr);
                ctx->Dispatch((fullWidth + 7u) / 8u, (fullHeight + 7u) / 8u, 1);
                ctx->CSSetShaderResources(0, 6, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }

            // Pass 1: CSInjectLights -> injectTex.
            {
                ID3D11ShaderResourceView* srvs[3] = { shadowSrvs[0], shadowSrvs[1], shadowSrvs[2] };
                ID3D11UnorderedAccessView* uav = g_Runtime.injectUav.Get();
                ctx->CSSetShader(g_Runtime.csInject.Get(), nullptr, 0);
                ctx->CSSetShaderResources(0, 3, srvs);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                ctx->Dispatch((VF::kFroxelWidth + 7u) / 8u, (VF::kFroxelHeight + 7u) / 8u, VF::kFroxelDepth);
                ctx->CSSetShaderResources(0, 6, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }

            // Pass 2: CSTemporalBlend3D -> historyTex[currIdx].
            const uint32_t prevIdx = g_Runtime.historyIndex;
            const uint32_t currIdx = 1u - prevIdx;
            {
                ID3D11ShaderResourceView* srvs[2] = { g_Runtime.injectSrv.Get(), g_Runtime.historySrv[prevIdx].Get() };
                ID3D11UnorderedAccessView* uav = g_Runtime.historyUav[currIdx].Get();
                ctx->CSSetShader(g_Runtime.csTemporal.Get(), nullptr, 0);
                ctx->CSSetShaderResources(3, 2, srvs);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                ctx->Dispatch((VF::kFroxelWidth + 7u) / 8u, (VF::kFroxelHeight + 7u) / 8u, VF::kFroxelDepth);
                ctx->CSSetShaderResources(0, 6, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }

            // Pass 3: CSAccumulate3D -> integratedTex.
            {
                ID3D11ShaderResourceView* srv = g_Runtime.historySrv[currIdx].Get();
                ID3D11UnorderedAccessView* uav = g_Runtime.integratedUav.Get();
                ctx->CSSetShader(g_Runtime.csAccumulate.Get(), nullptr, 0);
                ctx->CSSetShaderResources(4, 1, &srv);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                ctx->Dispatch((VF::kFroxelWidth + 7u) / 8u, (VF::kFroxelHeight + 7u) / 8u, 1);
                ctx->CSSetShaderResources(0, 6, nullSrvs);
                ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            }

            g_Runtime.historyIndex = currIdx;
        }

        if (doTime)
        {
            ctx->End(tSlot.end.Get());
            ctx->End(tSlot.disjoint.Get());
            tSlot.inFlight = true;
            g_Runtime.timingCursor = (g_Runtime.timingCursor + 1u) % kTimingRing;
        }

        std::memcpy(g_Runtime.prevView, camera.view, sizeof(g_Runtime.prevView));
        std::memcpy(g_Runtime.prevProj, camera.projection, sizeof(g_Runtime.prevProj));
        std::memcpy(g_Runtime.prevCamPos, camPos, sizeof(camPos));
        std::memcpy(g_Runtime.prevCamFwd, camFwd, sizeof(camFwd));
        g_Runtime.hasPrevCamera = true;
        ++g_Runtime.frameIndex;

        outBinding.froxelSrv = g_Runtime.integratedSrv.Get();
        outBinding.depthSrv = (dsvDesc.SampleDesc.Count > 1) ? g_Runtime.depthResolvedSrv.Get() : g_Runtime.depthCopySrv.Get();
        outBinding.projParams[0] = camera.projection[10]; // P22
        outBinding.projParams[1] = camera.projection[11]; // P23
        outBinding.projParams[2] = camera.projection[14]; // P32
        outBinding.projParams[3] = 1.0f;                  // clear depth (standard D3D11 far=1.0)
        outBinding.froxelParams[0] = VF::kFroxelNear;
        outBinding.froxelParams[1] = 1.0f / VF::kFroxelNear;
        outBinding.froxelParams[2] = invLogRatio;
        outBinding.froxelParams[3] = (g_DebugMode != 0) ? -g_Intensity : g_Intensity;

        if (!g_LoggedActive)
        {
            g_LoggedActive = true;
            unsigned spots = 0, points = 0;
            for (size_t i = 0; i < packedCount; ++i)
            {
                if (cb.localLights[i].colorKind[3] > 0.5f) ++spots; else ++points;
            }
            LogShimA(LogLevel::Info, kComponent,
                "[VOLFOG] active: 160x90x64 froxels, cascades=%u, sun=(%.2f,%.2f,%.2f), localLights=%u (spot=%u point=%u), baseDensity=%.4f, maxRange=%.1f, debug=%d",
                usableCascades,
                cb.sunDirCount[0], cb.sunDirCount[1], cb.sunDirCount[2],
                static_cast<unsigned>(packedCount), spots, points,
                medium.baseDensity, medium.maxRange, g_DebugMode);
        }
        outcome.ok = true;
        return true;
    }

    void ShutdownDx11VolumetricFog()
    {
        g_Requested.store(false, std::memory_order_release);
        g_Shutdown.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_RegisteredSceneManager && g_Ogre.removeListener && GetModuleHandleW(L"OgreMain.dll") &&
            ReadSceneManagerGuarded() == g_RegisteredSceneManager)
        {
            RemoveListenerGuarded(g_RegisteredSceneManager);
        }
        g_RegisteredSceneManager = nullptr;
        g_Runtime.Reset();
    }
}
