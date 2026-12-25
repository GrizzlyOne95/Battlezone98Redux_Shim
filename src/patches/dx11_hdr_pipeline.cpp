// dx11_hdr_pipeline.cpp
//
// Opt-in FP16 HDR world render target + 4-mip Dual-Kawase linear bloom +
// unified ACES Filmic tonemap & IGN dither for DX11 Enhanced
// ([DX11Enhanced] HdrPipeline = 1 / OPENSHIM_DX11_HDR=1).
//
// Architecture:
//   - At preRenderQueues of the main-camera scene pass (Enhanced profile only):
//       1. Captures the bound LDR RTV + DSV.
//       2. Creates/reuses an R16G16B16A16_FLOAT HDR render target matching the
//          exact dimensions and MSAA SampleDesc of the bound target/DSV.
//       3. Clears the HDR target and binds it alongside the original DSV.
//       4. Binds a 1x1 R32_FLOAT magic flag (8193.5) to PS slot t30 so Enhanced
//          SM4 shaders skip per-shader linear_to_srgb() and output linear HDR.
//   - At the world/HUD seam (first renderQueueStarted group >= 60, or
//     postRenderQueues if no HUD group runs):
//       1. Unbinds t30.
//       2. Resolves MSAA HDR color (if SampleDesc.Count > 1).
//       3. Runs a 4-mip Dual-Kawase bloom pyramid (R11G11B10_FLOAT) starting
//          with a Karis-averaged soft-knee bright-pass downsample (firefly-free).
//       4. Composites linear HDR scene + multi-mip bloom, applies ACES Filmic
//          tonemapping with shadow-preserving toe, encodes linear -> sRGB once,
//          adds +/-0.5/255 IGN dithering, and writes back to the original RTV.
//       5. Restores all D3D11 state and leaves original RTV + DSV bound for HUD.
//
// Strictly gated to DX11 + Enhanced profile. Retro, Redux/Default, DX9, and
// OpenGL are completely untouched. Fails closed on any error.
#include "dx11_hdr_pipeline.h"
#include "dx11_hdr_output.h"
#include "dx11_shared_depth.h"
#include "dx11_volumetric_fog.h"
#include "dx11_ssr.h"
#include "anti_aliasing_policy.h"
#include "bzr_options_ui.h"
#include "d3d_compile_cache.h"

#include "diagnostic_switch.h"
#include "engine_globals.h"
#include "frame_bridge_camera.h"
#include "frame_bridge_camera_observer.h"
#include "hook_engine.h"
#include "ogre_runtime.h"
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

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr char kComponent[] = "dx11-hdr";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "HdrPipeline";
        constexpr char kIniBloomKey[] = "HdrBloomStrength";
        constexpr char kIniExposureKey[] = "HdrExposure";
        constexpr char kIniSunKey[] = "HdrSun";
        constexpr char kIniShaftsKey[] = "HdrLightShafts";
        constexpr char kIniHeatKey[] = "HdrHeatHaze";
        constexpr char kIniAutoExposureKey[] = "HdrAutoExposure";
        constexpr char kIniTaaKey[] = "TemporalAA";
        // SkyHorizonHaze: blend sky pixels toward the distance-fog result near
        // and below the horizon, so fully fogged terrain at the VisibilityRange
        // cull edge no longer shows as a flat cut-out against an unfogged sky.
        constexpr char kIniSkyHazeKey[] = "SkyHorizonHaze";
        constexpr char kIniSkyHazeHeightKey[] = "SkyHorizonHazeHeight";
        constexpr float kDefaultSkyHazeHeightDeg = 12.0f;
        // TerrainCullFade: rescale the map's own fog curve so it reaches full
        // fog just inside the VisibilityRange cell cull. Enhanced fog is
        // exponential and stops near 93% at fog end, so the cull otherwise cuts
        // partly fogged hills off in visible steps.
        constexpr char kIniCullFadeKey[] = "TerrainCullFade";
        constexpr char kEnvCullFadeSwitch[] = "OPENSHIM_DX11_TERRAIN_CULL_FADE";
        constexpr float kCullFadeMargin = 15.0f; // full fog this far inside the range
        constexpr char kEnvSwitch[] = "OPENSHIM_DX11_HDR";
        constexpr char kEnvAutoExposureSwitch[] = "OPENSHIM_DX11_AUTO_EXPOSURE";
        constexpr char kEnvTaaSwitch[] = "OPENSHIM_DX11_TAA";
        constexpr char kEnvSkyHazeSwitch[] = "OPENSHIM_DX11_SKY_HAZE";
        constexpr unsigned kFirstHdrWorldGroup = 10;    // RENDER_QUEUE_1 (after RENDER_QUEUE_SKIES_EARLY = 5)
        constexpr unsigned kFirstScreenSpaceGroup = 60;
        constexpr UINT kHdrFlagSrvSlot = 30;
        // Last frame's auto exposure, unbound (0) while there is none: for a
        // picture that must keep its own colours (osh_film_dash.hlsl).
        constexpr UINT kExposureSrvSlot = 29;
        constexpr float kHdrLinearMagic = 8193.5f;
        constexpr float kHdrVolFogMagic = 8195.5f;
        // The jitter averages several sub-pixel positions, so materials can
        // sample half a mip sharper without shimmer while TAA is running.
        constexpr float kTaaMipBias = -0.5f;
        constexpr unsigned kBloomMips = 4;
        constexpr unsigned kMaxPassDepth = 8;

        constexpr float kDefaultBloomStrength = 0.35f;
        constexpr float kDefaultExposure = 1.00f;
        constexpr float kBloomThreshold = 1.00f;
        constexpr float kBloomKnee = 0.25f;
        // HdrSun: near-white sky pixels within kSunRadius (screen heights) of
        // the projected sun direction are seeded up to 1 + kSunBoost times
        // the bloom threshold, so the sun disc blooms and rolls off in the
        // tonemap. Anything drawn over it later covers it, so only the
        // visible part of the disc blooms.
        constexpr float kSunBoost = 8.0f;
        constexpr float kSunRadius = 0.06f;
        // HdrLightShafts: the bright-pass around the sun is blurred radially
        // toward the sun into bloom mip 1, so whatever covers part of the
        // sun casts dark streaks through the glow. kShaftIntensity is the
        // final strength, independent of HdrBloomStrength (except at 0).
        constexpr float kShaftIntensity = 0.6f;
        // HdrHeatHaze: the scene is snapshotted when the sprite group starts;
        // at the resolve, warm light the sprites added (fire, explosions,
        // exhaust) becomes a half-res heat mask that wobbles the scene by up
        // to kHeatPixels pixels in a plume that fades out above the source.
        constexpr std::uint8_t kSpriteGroup = 50;
        constexpr float kHeatPixels = 6.0f;

        constexpr char kShader[] = R"(
Texture2D<float4> inputTex : register(t0);
Texture2D<float4> bloomTex : register(t1);
Texture3D<float4> volFroxelTex : register(t2);
Texture2D<float> volDepthTex : register(t3);
Texture2D<float4> ssrTex : register(t4);
Texture2D<float> exposureTex : register(t5);
Texture2D<float> heatTex : register(t6);
SamplerState linearClamp : register(s0);

cbuffer HdrParams : register(b0)
{
    float4 texelSize;       // 1/srcW, 1/srcH, srcW, srcH
    float4 bloomParams;     // threshold, knee, bloomStrength, exposure
    float4 sunParams;       // sun uv.xy, radius (screen heights), boost (0 = off)
    float4 heatParams;      // heat strength in uv (0 = off), seconds, 0, 0
    float4 volProjParams;   // P22, P23, P32, clearDepth
    float4 volFroxelParams; // nearZ, invNearZ, invLogRatio, intensity (0 = off)
    float4 extraParams;     // x = ssrStrength, y = autoExposure (0/1), z = dtSec, w = resetExposure
    float4 hazeParams;      // SkyHorizonHaze: sin(low), sin(high), strength (0 = off), 0
    float4 hazeColour;      // linear distance-fog colour (used when volumetric fog is inactive)
    float4 hazeRay;         // 1/P00, 1/P11, P02, P12
    float4 hazeUp;          // world up in view space
    float4 cullParams;      // TerrainCullFade: fog start, fog end, enabled, full-fog distance (horizontal metres)
};

cbuffer TaaParams : register(b1)
{
    row_major float4x4 taaCurrToPrevClip;
    float4 taaProj0;        // P00, P11, P22, P23
    float4 taaProj1;        // P32, invW, invH, resetHistory
    float4 taaSettings;     // sharpenStrength, baseAlpha, clearDepth, cockpit matrix valid
    row_major float4x4 taaCockpitToPrevClip;
};

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float KarisWeight(float3 c)
{
    return 1.0 / (1.0 + max(dot(c, kLuma), 0.0));
}

float3 SoftThreshold(float3 c, float threshold, float knee)
{
    float br = max(c.r, max(c.g, c.b));
    float soft = clamp(br - threshold + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / max(4.0 * knee, 1.0e-5);
    float contrib = max(soft, br - threshold) / max(br, 1.0e-5);
    return c * max(contrib, 0.0);
}

// Negative or NaN input must not reach the pyramid: max(NaN, 0) is 0.
float3 BloomTap(float2 uv)
{
    return max(inputTex.SampleLevel(linearClamp, uv, 0).rgb, 0.0);
}

// Pass 1: 13-tap Karis-averaged bright-pass downsample (kills specular fireflies).
float4 PSPrefilterDownsample(VSOut i) : SV_Target
{
    float2 t = texelSize.xy;
    float3 a = BloomTap(i.uv + t * float2(-2.0, -2.0));
    float3 b = BloomTap(i.uv + t * float2( 0.0, -2.0));
    float3 c = BloomTap(i.uv + t * float2( 2.0, -2.0));
    float3 d = BloomTap(i.uv + t * float2(-1.0, -1.0));
    float3 e = BloomTap(i.uv + t * float2( 1.0, -1.0));
    float3 f = BloomTap(i.uv + t * float2(-2.0,  0.0));
    float3 g = BloomTap(i.uv);
    float3 h = BloomTap(i.uv + t * float2( 2.0,  0.0));
    float3 j = BloomTap(i.uv + t * float2(-1.0,  1.0));
    float3 k = BloomTap(i.uv + t * float2( 1.0,  1.0));
    float3 l = BloomTap(i.uv + t * float2(-2.0,  2.0));
    float3 m = BloomTap(i.uv + t * float2( 0.0,  2.0));
    float3 n = BloomTap(i.uv + t * float2( 2.0,  2.0));

    float3 g0 = (d + e + j + k) * 0.25;
    float3 g1 = (a + b + f + g) * 0.25;
    float3 g2 = (b + c + g + h) * 0.25;
    float3 g3 = (f + g + l + m) * 0.25;
    float3 g4 = (g + h + m + n) * 0.25;

    float w0 = KarisWeight(g0) * 0.5;
    float w1 = KarisWeight(g1) * 0.125;
    float w2 = KarisWeight(g2) * 0.125;
    float w3 = KarisWeight(g3) * 0.125;
    float w4 = KarisWeight(g4) * 0.125;

    float3 avg = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / max(w0 + w1 + w2 + w3 + w4, 1.0e-5);
    float3 bright = SoftThreshold(max(avg, 0.0), bloomParams.x, bloomParams.y);
    return float4(min(bright, 64.0), 1.0);
}

// Light shafts (half-res bright-pass -> bloom mip 1, additive): march 48
// taps toward the sun; only taps near the sun emit, with exponential decay.
float4 PSLightShafts(VSOut i) : SV_Target
{
    const int kTaps = 48;
    float2 aspect = float2(texelSize.z / max(texelSize.w, 1.0), 1.0);
    float2 step = (i.uv - sunParams.xy) * (0.95 / kTaps);
    float2 uv = i.uv;
    float decay = 1.0;
    float3 sum = 0.0;
    [loop]
    for (int s = 0; s < kTaps; ++s)
    {
        uv -= step;
        float near = 1.0 - smoothstep(0.04, 0.10, length((uv - sunParams.xy) * aspect));
        sum += inputTex.SampleLevel(linearClamp, uv, 0).rgb * (near * decay);
        decay *= 0.97;
    }
    return float4(sum * (sunParams.z / kTaps), 1.0);
}

// Pass 2..4: 5-tap Dual-Kawase downsample.
float4 PSDownsample(VSOut i) : SV_Target
{
    float2 h = texelSize.xy * 0.5;
    float3 sum = inputTex.SampleLevel(linearClamp, i.uv, 0).rgb * 4.0;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2(-h.x, -h.y), 0).rgb;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( h.x, -h.y), 0).rgb;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2(-h.x,  h.y), 0).rgb;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( h.x,  h.y), 0).rgb;
    return float4(sum * 0.125, 1.0);
}

// Upsample: 9-tap tent Dual-Kawase (additively blended into the target mip).
float4 PSUpsample(VSOut i) : SV_Target
{
    float2 t = texelSize.xy;
    float3 sum = inputTex.SampleLevel(linearClamp, i.uv, 0).rgb * 4.0;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2(-t.x,  0.0), 0).rgb * 2.0;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( t.x,  0.0), 0).rgb * 2.0;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( 0.0, -t.y), 0).rgb * 2.0;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( 0.0,  t.y), 0).rgb * 2.0;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2(-t.x, -t.y), 0).rgb;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( t.x, -t.y), 0).rgb;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2(-t.x,  t.y), 0).rgb;
    sum += inputTex.SampleLevel(linearClamp, i.uv + float2( t.x,  t.y), 0).rgb;
    return float4(sum * (1.0 / 16.0), 1.0);
}

float3 AcesFilmic(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

float3 LinearToSrgb(float3 c)
{
    c = max(c, 0.0);
    float3 low = c * 12.92;
    float3 high = 1.055 * pow(max(c, 1.0e-8), 1.0 / 2.4) - 0.055;
    return lerp(low, high, step(0.0031308, c));
}

float3 SrgbToLinear(float3 s)
{
    s = saturate(s);
    float3 low = s / 12.92;
    float3 high = pow(max((s + 0.055) / 1.055, 1.0e-8), 2.4);
    return lerp(low, high, step(0.04045, s));
}

// Analytical inverse of Narkowicz ACES + shadow toe so the UNORM skybox
// (rendered in RENDER_QUEUE_SKIES_EARLY) round-trips faithfully through
// PSTonemapComposite without double-gamma washout or negative FP16 clouds.
float3 InverseAcesWithToe(float3 y)
{
    y = clamp(y, 0.0, 0.88);
    float3 a = max(2.51 - 2.43 * y, 1.0e-4);
    float3 b = 0.03 - 0.59 * y;
    float3 c = -0.14 * y;
    float3 disc = max(b * b - 4.0 * a * c, 0.0);
    float3 inv = (-b + sqrt(disc)) / (2.0 * a);
    float3 toe = 1.0 - saturate(y / 0.14);
    return lerp(inv, y, 0.45 * toe * toe);
}

// Seeds the FP16 HDR target from the already-rendered sRGB skybox.
float4 PSSeedSkyFromSrgb(VSOut i) : SV_Target
{
    float3 srgb = saturate(inputTex.SampleLevel(linearClamp, i.uv, 0).rgb);
    float3 lin = SrgbToLinear(srgb);
    float3 hdr = min(InverseAcesWithToe(lin) / max(bloomParams.w, 0.01), bloomParams.x);
    if (sunParams.w > 0.0)
    {
        float2 d = (i.uv - sunParams.xy) * float2(texelSize.z / max(texelSize.w, 1.0), 1.0);
        float window = 1.0 - smoothstep(0.5, 1.0, length(d) / sunParams.z);
        float white = smoothstep(0.80, 0.97, min(srgb.r, min(srgb.g, srgb.b)));
        hdr *= 1.0 + sunParams.w * window * white;
    }
    return float4(hdr, 1.0);
}

// Heat mask (half res): warm light the sprites added since the snapshot.
// inputTex = scene after sprites, bloomTex = scene before sprites.
)"
        // Split: MSVC caps a single string literal at 16 KB.
        R"(
float4 PSHeatMask(VSOut i) : SV_Target
{
    float3 d = max(inputTex.SampleLevel(linearClamp, i.uv, 0).rgb - bloomTex.SampleLevel(linearClamp, i.uv, 0).rgb, 0.0);
    return float4(saturate((d.r * 0.7 + d.g * 0.3 - d.b * 0.8) * 1.5), 0.0, 0.0, 1.0);
}

// 1x1 eye-adaptation pass: 16x9 center-weighted geometric mean log-luminance
// from the resolved FP16 HDR scene, smoothed against previous 1x1 exposure.
float PSAdaptExposure(VSOut i) : SV_Target
{
    float logSum = 0.0;
    float wSum = 0.0;
    [loop]
    for (int y = 0; y < 9; ++y)
    {
        float v = (float(y) + 0.5) / 9.0;
        float dy = v - 0.5;
        [loop]
        for (int x = 0; x < 16; ++x)
        {
            float u = (float(x) + 0.5) / 16.0;
            float dx = u - 0.5;
            float w = exp(-(dx * dx + dy * dy) * 3.5);
            float3 c = max(inputTex.SampleLevel(linearClamp, float2(u, v), 0).rgb, 0.0);
            float luma = clamp(dot(c, kLuma), 0.015, 16.0);
            logSum += log(luma) * w;
            wSum += w;
        }
    }
    float avgLuma = exp(logSum / max(wSum, 1.0e-4));
    float targetExp = clamp(0.18 / max(avgLuma, 0.04), 0.65, 1.75);
    if (extraParams.w > 0.5)
        return targetExp;
    float prevExp = clamp(bloomTex.Load(int3(0, 0, 0)).r, 0.5, 2.5);
    float tau = (targetExp < prevExp) ? 0.65 : 1.50;
    float alpha = 1.0 - exp(-clamp(extraParams.z, 0.001, 0.25) / tau);
    return lerp(prevExp, targetExp, alpha);
}

// SkyHorizonHaze weight for a sky pixel: 1 at and below the horizon, fading
// to 0 at hazeParams.y (sine of the band height), scaled by the strength.
float SkyHazeWeight(float2 uv)
{
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 ray = normalize(float3((ndc.x + hazeRay.z) * hazeRay.x, (ndc.y + hazeRay.w) * hazeRay.y, -1.0));
    float s = dot(ray, hazeUp.xyz);
    return (1.0 - smoothstep(hazeParams.x, hazeParams.y, s)) * hazeParams.z;
}

// Enhanced terrain fog (compute_distance_optical_depth, density scale 1).
float EnhancedFogAt(float dist)
{
    float n = max(dist - cullParams.x, 0.0) / max(cullParams.y - cullParams.x, 1.0e-3);
    float t = min(n * 1.65, 4.0);
    return 1.0 - exp(-min(t * t, 12.0));
}

// TerrainCullFade: extra fog that turns the map's curve f into f / f(full),
// so it reaches the fog colour at the full-fog distance. Measured
// horizontally (the stock cull is a cylinder) from the depth-rebuilt position.
float CullFadeWeight(float2 uv, float d)
{
    float denom = d * volProjParams.z - volProjParams.x;
    if (cullParams.z <= 0.0 || abs(denom) < 1.0e-8)
        return 0.0;
    float w = volProjParams.z * (volProjParams.y / denom);
    if (!(w > 0.0))
        return 0.0;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 v = float3((ndc.x + hazeRay.z) * hazeRay.x * w, (ndc.y + hazeRay.w) * hazeRay.y * w, -w);
    float up = dot(v, hazeUp.xyz);
    float horiz = sqrt(max(dot(v, v) - up * up, 0.0));
    if (horiz >= cullParams.w)
        return 1.0;
    float fNow = EnhancedFogAt(horiz);
    float target = saturate(fNow / max(EnhancedFogAt(cullParams.w), 1.0e-3));
    return saturate((target - fNow) / max(1.0 - fNow, 1.0e-3));
}

// Final composite: linear HDR scene + SSR + volumetric fog + multi-mip bloom -> ACES + shadow toe -> sRGB + IGN dither.
float4 ComposeTonemap(VSOut i, out float3 hdrOut, out float3 mappedOut)
{
    float2 sceneUv = i.uv;
    if (heatParams.x > 0.0)
    {
        // Heat rises: take the strongest source below this pixel, fading over
        // about 7% of the screen height, so the shimmer bends the background
        // above a fire and not only the flame sprites themselves.
        float heat = 0.0;
        [unroll] for (int k = 1; k <= 6; ++k)
            heat = max(heat, heatTex.SampleLevel(linearClamp, i.uv + float2(0.0, 0.012 * k), 0) * (1.0 - (k - 1) / 6.0));
        float t = heatParams.y;
        float2 wobble = float2(sin(i.uv.y * 173.0 + t * 7.1) + sin(i.uv.y * 91.0 - t * 5.3),
                               sin(i.uv.x * 149.0 + t * 6.2) + sin(i.uv.x * 83.0 + t * 4.7)) * 0.5;
        sceneUv += wobble * heat * heatParams.x * texelSize.xy;
        // A fog-corrected sprite pixel only holds for the depth behind that
        // pixel, so the fog below follows the shift, in whole pixels.
        if (abs(volFroxelParams.w) > 0.0)
            sceneUv = (clamp(floor(sceneUv * texelSize.zw), 0.0, texelSize.zw - 1.0) + 0.5) * texelSize.xy;
    }
    float4 scene = inputTex.SampleLevel(linearClamp, sceneUv, 0);
    float3 bloom = bloomTex.SampleLevel(linearClamp, i.uv, 0).rgb;
    // Can be negative: a fog-corrected alpha-blended sprite takes the terrain's
    // haze back out here (dx11_soft_particles_policy.h, #1754). Clamped after the fog.
    float3 hdr = scene.rgb;
    if (extraParams.x > 0.0 && volFroxelParams.w >= 0.0)
    {
        float4 ssr = ssrTex.SampleLevel(linearClamp, i.uv, 0);
        float reflWeight = saturate(ssr.a * extraParams.x);
        hdr = lerp(hdr, max(ssr.rgb, 0.0), reflWeight);
    }
    if (abs(volFroxelParams.w) > 0.0)
    {
        int2 fogPixel = int2(sceneUv * texelSize.zw);
        float d = volDepthTex.Load(int3(fogPixel, 0));
        bool isSky = (abs(d - volProjParams.w) <= 1.0e-7);
        float slice = 1.0;
        float w = 0.0;
        if (!isSky)
        {
            w = volProjParams.z * (volProjParams.y / (d * volProjParams.z - volProjParams.x));
            if (w > 0.0)
                slice = saturate(log2(max(w, volFroxelParams.x) * volFroxelParams.y) * volFroxelParams.z);
        }
        float4 volSample = volFroxelTex.SampleLevel(linearClamp, float3(i.uv, slice), 0);
        float3 volScatter = max(volSample.rgb, 0.0);
        if (volFroxelParams.w < 0.0)
        {
            // Debug isolation view (OPENSHIM_VOLFOG_DEBUG=1/2): show volumetric buffer alone.
            hdr = volScatter * abs(volFroxelParams.w);
        }
        else if (!isSky)
        {
            // Full Beer-Lambert volumetric fog replacement on world geometry:
            // transmittance (volSample.a) attenuates un-fogged HDR surfaces while
            // volScatter adds ambient fog + PSSM-shadowed sunbeams + headlights + explosions.
            float trans = saturate(volSample.a);
            float3 fogged = hdr * trans + volScatter * volFroxelParams.w;
            if (!isSky && any(fogged < 0.0))
            {
                // Edge of a near object over fog-corrected smoke: the resolved
                // colour is partly the smoke's, the depth is the object's.
                // Fog it like the farthest neighbour, or it goes black.
                float farW = w;
                [unroll]
                for (int n = 0; n < 4; ++n)
                {
                    int2 no = (n == 0) ? int2(1, 0) : (n == 1) ? int2(-1, 0) : (n == 2) ? int2(0, 1) : int2(0, -1);
                    float dn = volDepthTex.Load(int3(clamp(fogPixel + no, int2(0, 0), int2(texelSize.zw) - 1), 0));
                    if (abs(dn - volProjParams.w) > 1.0e-7)
                        farW = max(farW, volProjParams.z * (volProjParams.y / (dn * volProjParams.z - volProjParams.x)));
                }
                float farSlice = saturate(log2(max(farW, volFroxelParams.x) * volFroxelParams.y) * volFroxelParams.z);
                float4 farFogSample = volFroxelTex.SampleLevel(linearClamp, float3(i.uv, farSlice), 0);
                fogged = hdr * saturate(farFogSample.a) + max(farFogSample.rgb, 0.0) * volFroxelParams.w;
            }
            hdr = fogged;
            if (cullParams.z > 0.0)
            {
                // Same far-slice colour the sky haze blends to.
                float4 farSample = volFroxelTex.SampleLevel(linearClamp, float3(i.uv, 1.0), 0);
                hdr = lerp(hdr, max(farSample.rgb, 0.0) * volFroxelParams.w, CullFadeWeight(i.uv, d));
            }
        }
        else
        {
            // An anti-aliased silhouette pixel can resolve to sky depth while its
            // colour still holds unfogged terrain (#1706: 1px dark outline on
            // ridges). Fog it like its nearest geometry neighbour instead.
            float edgeW = 0.0;
            uint depthW, depthH;
            volDepthTex.GetDimensions(depthW, depthH);
            [unroll]
            for (int k = 0; k < 4; ++k)
            {
                int2 o = (k == 0) ? int2(1, 0) : (k == 1) ? int2(-1, 0) : (k == 2) ? int2(0, 1) : int2(0, -1);
                float dn = volDepthTex.Load(int3(clamp(fogPixel + o, int2(0, 0), int2(depthW, depthH) - 1), 0));
                if (abs(dn - volProjParams.w) > 1.0e-7)
                {
                    float wn = volProjParams.z * (volProjParams.y / (dn * volProjParams.z - volProjParams.x));
                    edgeW = max(edgeW, wn);
                }
            }
            if (edgeW > 0.0)
            {
                float edgeSlice = saturate(log2(max(edgeW, volFroxelParams.x) * volFroxelParams.y) * volFroxelParams.z);
                float4 edgeSample = volFroxelTex.SampleLevel(linearClamp, float3(i.uv, edgeSlice), 0);
                volSample = edgeSample;
                volScatter = max(edgeSample.rgb, 0.0);
                hdr = hdr * saturate(edgeSample.a) + volScatter * volFroxelParams.w;
            }
            else
            {
            // Skybox already represents the distant sky; add only subtle horizon shaft glow.
            float3 skyHdr = hdr + volScatter * (0.14 * volFroxelParams.w);
            if (hazeParams.z > 0.0)
            {
                // Near the horizon, treat the sky like geometry at the far
                // froxel slice, which is what the fogged terrain resolves to.
                float3 farFog = hdr * saturate(volSample.a) + volScatter * volFroxelParams.w;
                skyHdr = lerp(skyHdr, farFog, SkyHazeWeight(i.uv));
            }
            hdr = skyHdr;
            }
        }
    }
    else if (hazeParams.z > 0.0 || cullParams.z > 0.0)
    {
        float d = volDepthTex.Load(int3(int2(i.pos.xy), 0));
        if (abs(d - volProjParams.w) <= 1.0e-7)
            hdr = lerp(hdr, hazeColour.rgb, SkyHazeWeight(i.uv));
        else
            hdr = lerp(hdr, hazeColour.rgb, CullFadeWeight(i.uv, d));
    }
    hdr = max(hdr, 0.0);
    if (volFroxelParams.w >= 0.0)
        hdr += max(bloom, 0.0) * bloomParams.z;
    float expScale = bloomParams.w;
    if (extraParams.y > 0.5 && volFroxelParams.w >= 0.0)
        expScale *= clamp(exposureTex.Load(int3(0, 0, 0)), 0.5, 2.5);
    hdr *= expScale;

    float3 mapped = AcesFilmic(hdr);
    // Gentle shadow toe so dark Moon/space shadows retain detail rather than crushing.
    float3 toe = 1.0 - saturate(hdr / 0.14);
    mapped = lerp(mapped, saturate(hdr), 0.45 * toe * toe);

    hdrOut = hdr;
    mappedOut = mapped;
    float3 srgb = LinearToSrgb(mapped);
    float ign = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))));
    srgb = saturate(srgb + (ign - 0.5) / 255.0);
    return float4(srgb, scene.a);
}

)"
        // Split: MSVC caps a single string literal at 16 KB (C2026).
        R"(
float4 PSTonemapComposite(VSOut i) : SV_Target
{
    float3 hdr, mapped;
    return ComposeTonemap(i, hdr, mapped);
}

// [Graphics] HdrOutput (#1481): the same composite, plus the HDR10 highlight
// map as a second target, built from the final composed scene (fog, SSR,
// auto-exposure, heat haze) rather than from scene + bloom alone.
// Out 1: x = highlight weight, y = the tonemapped scene's linear luminance.
struct TonemapHdrMapOut
{
    float4 color : SV_Target0;
    float4 map : SV_Target1;
};

TonemapHdrMapOut PSTonemapCompositeHdrMap(VSOut i)
{
    TonemapHdrMapOut o;
    float3 hdr, mapped;
    o.color = ComposeTonemap(i, hdr, mapped);
    float excess = max(dot(hdr, kLuma) - 1.0, 0.0);
    float e2 = excess * excess;
    float weight = e2 / (e2 + 3.0 * 3.0);
    o.map = float4(weight, dot(mapped, kLuma), 0.0, 1.0);
    return o;
}

float3 RgbToYCoCg(float3 c)
{
    return float3(
         0.25 * c.r + 0.50 * c.g + 0.25 * c.b,
         0.50 * c.r              - 0.50 * c.b,
        -0.25 * c.r + 0.50 * c.g - 0.25 * c.b);
}

float3 YCoCgToRgb(float3 ycc)
{
    float tmp = ycc.x - ycc.z;
    return float3(tmp + ycc.y, ycc.x + ycc.z, tmp - ycc.y);
}

// Catmull-Rom history fetch in 5 bilinear taps (corners dropped, weights
// renormalized). Bilinear would blur the history a little more on every moving
// frame. The variance clamp after it removes the filter's ringing.
float3 SampleHistoryCatmullRom(float2 uv, float2 invSz)
{
    float2 pos = uv / invSz;
    float2 centre = floor(pos - 0.5) + 0.5;
    float2 f = pos - centre;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 uv0 = (centre - 1.0) * invSz;
    float2 uv3 = (centre + 2.0) * invSz;
    float2 uv12 = (centre + w2 / w12) * invSz;
    float4 sum = float4(bloomTex.SampleLevel(linearClamp, uv12, 0).rgb, 1.0) * (w12.x * w12.y);
    sum += float4(bloomTex.SampleLevel(linearClamp, float2(uv12.x, uv0.y), 0).rgb, 1.0) * (w12.x * w0.y);
    sum += float4(bloomTex.SampleLevel(linearClamp, float2(uv0.x, uv12.y), 0).rgb, 1.0) * (w0.x * w12.y);
    sum += float4(bloomTex.SampleLevel(linearClamp, float2(uv3.x, uv12.y), 0).rgb, 1.0) * (w3.x * w12.y);
    sum += float4(bloomTex.SampleLevel(linearClamp, float2(uv12.x, uv3.y), 0).rgb, 1.0) * (w12.x * w3.y);
    return saturate(sum.rgb / sum.a);
}

// Camera-reprojected TAA resolve with a 3x3 YCoCg variance clamp, into the FP16
// history. PSTaaSharpen then draws that history to the display.
float4 PSTaaResolve(VSOut i) : SV_Target
{
    int2 px = int2(i.pos.xy);
    float2 invSz = taaProj1.yz;
    float4 curr4 = inputTex.SampleLevel(linearClamp, i.uv, 0);
    float3 curr = curr4.rgb;

    // 3x3 neighborhood statistics in YCoCg + closest depth for foreground edge dilation.
    float3 m1 = 0.0;
    float3 m2 = 0.0;
    float bestD = volDepthTex.Load(int3(px, 0));
    int2 bestOff = int2(0, 0);

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            float3 s = inputTex.SampleLevel(linearClamp, i.uv + float2(dx, dy) * invSz, 0).rgb;
            float3 ycc = RgbToYCoCg(s);
            m1 += ycc;
            m2 += ycc * ycc;

            float sd = volDepthTex.Load(int3(px + int2(dx, dy), 0));
            if (sd < bestD)
            {
                bestD = sd;
                bestOff = int2(dx, dy);
            }
        }
    }
    m1 /= 9.0;
    m2 /= 9.0;
    float3 sigma = sqrt(max(m2 - m1 * m1, 0.0));
    float3 yccMin = m1 - 1.15 * sigma;
    float3 yccMax = m1 + 1.15 * sigma;

    float3 resolved = curr;
    if (taaProj1.w < 0.5)
    {
        float2 dUv = i.uv + float2(bestOff) * invSz;
        bool isSky = (abs(bestD - taaSettings.z) <= 1.0e-7);
        float w = isSky ? 5000.0 : (taaProj1.x * (taaProj0.w / (bestD * taaProj1.x - taaProj0.z)));
        if (w > 0.05)
        {
            float2 ndc = float2(dUv.x * 2.0 - 1.0, 1.0 - dUv.y * 2.0);
            float3 viewPos = float3(ndc.x * w / taaProj0.x, ndc.y * w / taaProj0.y, w / taaProj1.x);
            // The cockpit moves with the craft: reprojecting it as world geometry
            // smears it while driving. Same 2.5 m cutoff as the SSR exclusion.
            float4 prevClip = (taaSettings.w > 0.5 && w < 2.5)
                ? mul(taaCockpitToPrevClip, float4(viewPos, 1.0))
                : mul(taaCurrToPrevClip, float4(viewPos, 1.0));
            if (prevClip.w > 1.0e-4)
            {
                float2 prevUvN = float2(0.5 + 0.5 * (prevClip.x / prevClip.w), 0.5 - 0.5 * (prevClip.y / prevClip.w));
                // Closest-depth dilation: use the neighbour's motion, applied at this pixel.
                float2 prevUv = i.uv + (prevUvN - dUv);
                if (all(prevUv >= 0.0) && all(prevUv <= 1.0))
                {
                    float3 hist = SampleHistoryCatmullRom(prevUv, invSz);
                    float3 histYcc = clamp(RgbToYCoCg(hist), yccMin, yccMax);
                    float3 clampedHist = saturate(YCoCgToRgb(histYcc));
                    float motionPx = length((prevUv - i.uv) / max(invSz, 1.0e-5));
                    float alpha = lerp(taaSettings.y, 0.30, saturate(motionPx * 0.08));
                    resolved = lerp(clampedHist, curr, alpha);
                }
            }
        }
    }

    return float4(resolved, curr4.a);
}

// Contrast-adaptive sharpen of the resolved image, never of the jittered
// current frame: mixing that in would put the jitter back on still edges.
// The history is not sharpened, so the effect never compounds.
float4 PSTaaSharpen(VSOut i) : SV_Target
{
    int2 px = int2(i.pos.xy);
    int2 last = int2(1.0 / taaProj1.yz + 0.5) - 1;
    float4 c = bloomTex.Load(int3(px, 0));
    float3 n = bloomTex.Load(int3(px.x, max(px.y - 1, 0), 0)).rgb;
    float3 s = bloomTex.Load(int3(px.x, min(px.y + 1, last.y), 0)).rgb;
    float3 w = bloomTex.Load(int3(max(px.x - 1, 0), px.y, 0)).rgb;
    float3 e = bloomTex.Load(int3(min(px.x + 1, last.x), px.y, 0)).rgb;
    float3 mn = min(c.rgb, min(min(n, s), min(w, e)));
    float3 mx = max(c.rgb, max(max(n, s), max(w, e)));
    float3 amount = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1.0e-4))) * taaSettings.x;
    float3 sharp = c.rgb + (c.rgb - (n + s + w + e) * 0.25) * amount;
    // FP16 to 8-bit: dither like the tonemap does.
    float ign = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))));
    return float4(saturate(sharp + (ign - 0.5) / 255.0), c.a);
}
)";

        struct HdrConstants
        {
            float texelSize[4];
            float bloomParams[4];
            float sunParams[4];
            float heatParams[4];
            float volProjParams[4];
            float volFroxelParams[4];
            float extraParams[4];
            float hazeParams[4];
            float hazeColour[4];
            float hazeRay[4];
            float hazeUp[4];
            float cullParams[4];
        };
        static_assert(sizeof(HdrConstants) == 192, "constant buffer layout");

        // SkyHorizonHaze inputs for the tonemap composite. depthSrv is the
        // volumetric fog's depth when that pass ran, else the shared copy.
        struct SkyHazeBinding
        {
            ID3D11ShaderResourceView* depthSrv = nullptr;
            float params[4] = {};
            float colour[4] = {};
            float ray[4] = {};
            float up[4] = {};
            float cull[4] = {};
            float proj[3] = {}; // P22, P23, P32 for depth -> view distance
        };

        struct TaaConstants
        {
            float currToPrevClip[16];
            float proj0[4];
            float proj1[4];
            float settings[4];
            float cockpitToPrevClip[16];
        };
        static_assert(sizeof(TaaConstants) == 176, "TAA constant buffer layout");

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemViewport = void*(__thiscall*)(void*);
        using FnViewportCamera = void*(__thiscall*)(void*);
        using FnRootFrameNumber = unsigned long(__thiscall*)(void*);
        using FnFrustumReflected = bool(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);
        using FnRenderQueueListener = void(__thiscall*)(void*, void*);

        struct OgreApi
        {
            FnRootSingleton root = nullptr;
            FnRootRenderSystem renderSystem = nullptr;
            FnRenderSystemViewport currentViewport = nullptr;
            FnViewportCamera viewportCamera = nullptr;
            FnRootFrameNumber nextFrameNumber = nullptr;
            FnFrustumReflected isReflected = nullptr;
            FnRenderSystemGetDevice getDevice = nullptr;
            FnDeviceGetImmediateContext getContext = nullptr;
            FnRenderQueueListener addListener = nullptr;
            FnRenderQueueListener removeListener = nullptr;
            // Optional (TAA jitter only): Frustum::setFrustumOffset(Real, Real)
            // and Frustum::getFocalLength. Missing exports leave TAA unjittered.
            void(__thiscall* setFrustumOffset)(void*, float, float) = nullptr;
            float(__thiscall* getFocalLength)(void*) = nullptr;
            // Optional (TAA cockpit motion): Node::_getFullTransform.
            const float*(__thiscall* getFullTransform)(void*) = nullptr;
            // Optional (SkyHorizonHaze without volumetric fog): SceneManager::getFogColour.
            const float*(__thiscall* getFogColour)(const void*) = nullptr;
            float(__thiscall* getFogStart)(const void*) = nullptr;
            float(__thiscall* getFogEnd)(const void*) = nullptr;
        };

        struct BloomLevel
        {
            UINT width = 0, height = 0;
            ComPtr<ID3D11Texture2D> tex;
            ComPtr<ID3D11ShaderResourceView> srv;
            ComPtr<ID3D11RenderTargetView> rtv;

            void Reset()
            {
                width = height = 0;
                rtv.Reset();
                srv.Reset();
                tex.Reset();
            }
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11VertexShader> vs;
            ComPtr<ID3D11PixelShader> psSeedSky, psPrefilter, psDownsample, psUpsample, psTonemap;
            ComPtr<ID3D11PixelShader> psTonemapHdrMap; // optional: HdrOutput map in the tonemap draw
            ComPtr<ID3D11PixelShader> psLightShafts, psHeatMask, psAdaptExposure, psTaaResolve, psTaaSharpen;
            // Heat haze: the scene before the sprite group, and the mask.
            ComPtr<ID3D11Texture2D> preSprite, heatTex;
            ComPtr<ID3D11ShaderResourceView> preSpriteSrv, heatSrv;
            ComPtr<ID3D11RenderTargetView> heatRtv;
            ComPtr<ID3D11Buffer> taaConstants;
            ComPtr<ID3D11Texture2D> exposureTex[2];
            ComPtr<ID3D11RenderTargetView> exposureRtv[2];
            ComPtr<ID3D11ShaderResourceView> exposureSrv[2];
            uint32_t exposureIdx = 0;
            bool exposureValid = false;
            ULONGLONG lastAdaptTickMs = 0;
            uint64_t frameToken = 0;

            UINT taaWidth = 0, taaHeight = 0;
            DXGI_FORMAT taaFormat = DXGI_FORMAT_UNKNOWN;
            ComPtr<ID3D11Texture2D> taaCurr, taaHist[2];
            ComPtr<ID3D11RenderTargetView> taaCurrRtv, taaHistRtv[2];
            ComPtr<ID3D11ShaderResourceView> taaCurrSrv, taaHistSrv[2];
            uint32_t taaHistIdx = 0;
            bool taaValid = false;
            bool hasPrevViewProj = false;
            float prevViewProj[16]{};
            void* prevCockpitNode = nullptr; // compared only, never dereferenced
            float prevCockpitView[16]{};     // cockpit-to-view, last resolved frame
            ComPtr<ID3D11SamplerState> linearClamp;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11RasterizerState> rasterizer;
            ComPtr<ID3D11DepthStencilState> depthOff;
            ComPtr<ID3D11BlendState> blendOpaque, blendAdditive;
            ComPtr<ID3D11Texture2D> flagTexture, flagVolFogTexture;
            ComPtr<ID3D11ShaderResourceView> flagSrv, flagVolFogSrv;
            float flagMipBias = 0.0f; // what both flag textures hold in texel 1
            float flagExposure = 0.0f; // and in texel 2

            UINT width = 0, height = 0, sampleCount = 0, sampleQuality = 0;
            DXGI_FORMAT skyFormat = DXGI_FORMAT_UNKNOWN;
            ComPtr<ID3D11Texture2D> hdrColor, hdrResolved, skyCopy;
            ComPtr<ID3D11RenderTargetView> hdrRtv;
            ComPtr<ID3D11ShaderResourceView> hdrSrv, skyCopySrv;
            BloomLevel bloom[kBloomMips];
            bool failed = false;
            bool sizedFailed = false;

            void ReleaseTaa()
            {
                taaWidth = taaHeight = 0;
                taaFormat = DXGI_FORMAT_UNKNOWN;
                taaCurrSrv.Reset(); taaCurrRtv.Reset(); taaCurr.Reset();
                for (int i = 0; i < 2; ++i)
                {
                    taaHistSrv[i].Reset(); taaHistRtv[i].Reset(); taaHist[i].Reset();
                }
                taaValid = false;
                hasPrevViewProj = false;
            }

            void ReleaseSized()
            {
                width = height = sampleCount = sampleQuality = 0;
                skyFormat = DXGI_FORMAT_UNKNOWN;
                skyCopySrv.Reset();
                skyCopy.Reset();
                hdrSrv.Reset();
                hdrRtv.Reset();
                hdrResolved.Reset();
                heatRtv.Reset();
                heatSrv.Reset();
                heatTex.Reset();
                preSpriteSrv.Reset();
                preSprite.Reset();
                hdrColor.Reset();
                for (BloomLevel& b : bloom)
                    b.Reset();
                ReleaseTaa();
                sizedFailed = false;
            }

            void Reset()
            {
                ReleaseSized();
                flagVolFogSrv.Reset();
                flagVolFogTexture.Reset();
                flagSrv.Reset();
                flagTexture.Reset();
                blendAdditive.Reset();
                blendOpaque.Reset();
                depthOff.Reset();
                rasterizer.Reset();
                constants.Reset();
                linearClamp.Reset();
                psTaaResolve.Reset();
                psTaaSharpen.Reset();
                taaConstants.Reset();
                psAdaptExposure.Reset();
                for (int i = 0; i < 2; ++i)
                {
                    exposureRtv[i].Reset(); exposureSrv[i].Reset(); exposureTex[i].Reset();
                }
                exposureValid = false;
                psTonemap.Reset();
                psTonemapHdrMap.Reset();
                psLightShafts.Reset();
                psHeatMask.Reset();
                psUpsample.Reset();
                psDownsample.Reset();
                psPrefilter.Reset();
                psSeedSky.Reset();
                vs.Reset();
                context.Reset();
                device.Reset();
                failed = false;
            }
        };

        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_Shutdown{ false };
        float g_BloomStrength = kDefaultBloomStrength;
        float g_Exposure = kDefaultExposure;
        bool g_SunEnabled = false;
        bool g_ShaftsEnabled = false;
        bool g_HeatEnabled = false;
        bool g_HeatSnapshotThisFrame = false;
        float g_HeatParams[4] = {};
        bool g_AutoExposureEnabled = false;
        bool g_TaaEnabled = false;
        bool g_LoggedTaa = false;
        bool g_SkyHazeEnabled = false;
        bool g_CullFadeEnabled = false;
        uint32_t g_VisibilityRangeVa = 0;
        bool g_VisibilityRangeBound = false;
        bool g_LoggedCullFade = false;
        float g_SkyHazeSinHigh = 0.0f;
        bool g_LoggedSkyHaze = false;
        // The sun's uv in g_SunParams[0..1] is valid for this frame.
        bool g_SunOnScreen = false;
        // Set before the sky seed each frame; zero (off) for every other draw.
        float g_SunParams[4] = {};
        bool g_LoggedSun = false;
        std::mutex g_Mutex;
        OgreApi g_Ogre;
        // TAA sub-pixel jitter: the camera whose frustum offset we last set
        // (0 = none), and the Halton phase. The offset is applied after each
        // resolve, so it takes effect on the next frame's scene render.
        uintptr_t g_TaaJitterCamera = 0;
        uint32_t g_TaaJitterPhase = 0;
        // Next frame's offset, computed at the resolve and applied when the
        // next main HDR scene pass begins (after the early sky, before world
        // geometry). The resolve clears the live offset again, so draws after
        // it (queues 60-100: late world draws, the 3D HUD) and the next
        // frame's culling and shadow fitting see the unjittered camera.
        uintptr_t g_TaaJitterPendingCamera = 0;
        float g_TaaJitterPendingX = 0.0f, g_TaaJitterPendingY = 0.0f;

        // Plain locals only in the SEH scope. The camera pointer was read from
        // the live viewport this frame.
        bool SetCameraFrustumOffset(uintptr_t camera, float x, float y)
        {
            if (!camera || !g_Ogre.setFrustumOffset) return false;
            __try
            {
                g_Ogre.setFrustumOffset(reinterpret_cast<void*>(camera), x, y);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        float CameraFocalLength(uintptr_t camera)
        {
            if (!camera || !g_Ogre.getFocalLength) return 0.0f;
            __try { return g_Ogre.getFocalLength(reinterpret_cast<void*>(camera)); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
        }

        float Halton(uint32_t index, uint32_t base)
        {
            float f = 1.0f, r = 0.0f;
            while (index > 0) { f /= static_cast<float>(base); r += f * static_cast<float>(index % base); index /= base; }
            return r;
        }

        // Clears the jitter on |currentCamera| if it is the one we offset. A
        // different (or no) viewport camera means ours is gone or inactive, so
        // only the bookkeeping is dropped: never call into a camera pointer that
        // was not read from the viewport this frame.
        void ClearTaaJitter(uintptr_t currentCamera)
        {
            if (g_TaaJitterCamera && g_TaaJitterCamera == currentCamera)
                SetCameraFrustumOffset(currentCamera, 0.0f, 0.0f);
            g_TaaJitterCamera = 0;
        }
        uintptr_t g_RenderGlobalsSlot = 0;
        void* g_RegisteredSceneManager = nullptr;
        bool g_ListenerFailed = false;
        bool g_LoggedActive = false;
        Runtime g_Runtime;

        HMODULE g_CompilerModule = nullptr;
        decltype(&D3DCompile) g_Compile = nullptr;
        bool g_CompilerTried = false;

        // Per-pass active redirection state.
        bool g_PassStack[kMaxPassDepth] = {};
        unsigned g_PassDepth = 0;
        bool g_MainSceneActive = false;
        bool g_HdrEnteredThisFrame = false;
        bool g_InHdrPass = false;
        std::atomic<bool> g_InHdrPassAtomic{ false };
        bool g_ResolvedThisFrame = false;
        unsigned long g_SceneFrame = ~0ul;
        ComPtr<ID3D11RenderTargetView> g_OrigRtv;
        ComPtr<ID3D11DepthStencilView> g_OrigDsv;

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
            g_Ogre.addListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.setFrustumOffset = reinterpret_cast<void(__thiscall*)(void*, float, float)>(
                GetProcAddress(ogre, "?setFrustumOffset@Frustum@Ogre@@UAEXMM@Z"));
            g_Ogre.getFullTransform = reinterpret_cast<const float*(__thiscall*)(void*)>(
                GetProcAddress(ogre, "?_getFullTransform@Node@Ogre@@UBEABVMatrix4@2@XZ"));
            g_Ogre.getFocalLength = reinterpret_cast<float(__thiscall*)(void*)>(
                GetProcAddress(ogre, "?getFocalLength@Frustum@Ogre@@UBEMXZ"));
            g_Ogre.getFogColour = reinterpret_cast<const float*(__thiscall*)(const void*)>(
                GetProcAddress(ogre, "?getFogColour@SceneManager@Ogre@@UBEABVColourValue@2@XZ"));
            g_Ogre.getFogStart = reinterpret_cast<float(__thiscall*)(const void*)>(
                GetProcAddress(ogre, "?getFogStart@SceneManager@Ogre@@UBEMXZ"));
            g_Ogre.getFogEnd = reinterpret_cast<float(__thiscall*)(const void*)>(
                GetProcAddress(ogre, "?getFogEnd@SceneManager@Ogre@@UBEMXZ"));
            g_Ogre.removeListener = reinterpret_cast<FnRenderQueueListener>(
                GetProcAddress(ogre, "?removeRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.getDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_Ogre.getContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            return g_Ogre.root && g_Ogre.renderSystem && g_Ogre.currentViewport && g_Ogre.viewportCamera &&
                   g_Ogre.nextFrameNumber && g_Ogre.isReflected && g_Ogre.addListener && g_Ogre.removeListener &&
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

        bool ReadFogColourGuarded(float out[3])
        {
            if (!g_Ogre.getFogColour)
                return false;
            void* sm = ReadSceneManagerGuarded();
            if (!sm)
                return false;
            __try
            {
                const float* c = g_Ogre.getFogColour(sm);
                if (!c)
                    return false;
                for (int k = 0; k < 3; ++k)
                    out[k] = c[k];
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadFogRangeGuarded(float& start, float& end)
        {
            if (!g_Ogre.getFogStart || !g_Ogre.getFogEnd)
                return false;
            void* sm = ReadSceneManagerGuarded();
            if (!sm)
                return false;
            __try
            {
                start = g_Ogre.getFogStart(sm);
                end = g_Ogre.getFogEnd(sm);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return std::isfinite(start) && std::isfinite(end) && end > start + 1.0f;
        }

        // Live terrain VisibilityRange (patches.json TerrainVisibilityRange).
        bool ReadVisibilityRange(float& out)
        {
            if (!g_VisibilityRangeBound)
            {
                g_VisibilityRangeBound = true;
                const HookEngine::EngineRow rows[] = { {"TerrainVisibilityRange", &g_VisibilityRangeVa} };
                if (!HookEngine::BindEngineRows("Terrain cull fade", rows))
                    g_VisibilityRangeVa = 0;
            }
            if (!g_VisibilityRangeVa)
                return false;
            __try
            {
                out = *reinterpret_cast<const float*>(static_cast<uintptr_t>(g_VisibilityRangeVa));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return std::isfinite(out) && out >= 10.0f && out <= 20000.0f;
        }

        // Fills the SkyHorizonHaze inputs for this frame's tonemap composite.
        // Returns false (haze off this frame) when the camera or depth is not
        // available, or when neither volumetric fog nor the Ogre fog colour
        // can supply the colour to blend toward.
        bool BuildSkyHaze(ID3D11DeviceContext* ctx, uint64_t frameToken,
                          const VolumetricFogCompositeBinding* vol, SkyHazeBinding& out)
        {
            if (!g_SkyHazeEnabled && !g_CullFadeEnabled)
                return false;
            FrameBridge::CameraSnapshot cam{};
            if (!FrameBridge::ObserveViewportCamera(cam))
                return false;
            const float p00 = cam.projection[0];
            const float p11 = cam.projection[5];
            if (!std::isfinite(p00) || !std::isfinite(p11) || std::fabs(p00) < 1.0e-4f || std::fabs(p11) < 1.0e-4f)
                return false;
            // World +Y in view space: the second column of the view rotation.
            float up[3] = { cam.view[1], cam.view[5], cam.view[9] };
            const float len = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
            if (!std::isfinite(len) || len < 1.0e-4f)
                return false;
            const bool volActive = vol && vol->froxelSrv && vol->depthSrv;
            if (volActive)
            {
                out.depthSrv = vol->depthSrv;
            }
            else
            {
                if (!ReadFogColourGuarded(out.colour))
                    return false;
                SharedDepthView depth{};
                if (!AcquireSharedSceneDepth(ctx, g_OrigDsv.Get(), frameToken, depth) || !depth.singleSampleSrv ||
                    depth.width != g_Runtime.width || depth.height != g_Runtime.height)
                    return false;
                out.depthSrv = depth.singleSampleSrv;
            }
            out.params[0] = 0.0f;
            out.params[1] = g_SkyHazeSinHigh;
            out.params[2] = g_SkyHazeEnabled ? 1.0f : 0.0f;
            out.proj[0] = cam.projection[10];
            out.proj[1] = cam.projection[11];
            out.proj[2] = cam.projection[14];
            float range = 0.0f, fogStart = 0.0f, fogEnd = 0.0f;
            if (g_CullFadeEnabled && ReadVisibilityRange(range) && ReadFogRangeGuarded(fogStart, fogEnd))
            {
                out.cull[0] = (std::max)(fogStart, 0.0f);
                out.cull[1] = fogEnd;
                out.cull[2] = 1.0f;
                out.cull[3] = (std::max)(range - kCullFadeMargin, out.cull[0] + 1.0f);
                if (!g_LoggedCullFade)
                {
                    g_LoggedCullFade = true;
                    LogShimA(LogLevel::Info, kComponent,
                        "[HDR] TerrainCullFade active (VisibilityRange=%.1f fog %.1f..%.1f full fog at %.1f m)",
                        range, fogStart, fogEnd, out.cull[3]);
                }
            }
            out.ray[0] = 1.0f / p00;
            out.ray[1] = 1.0f / p11;
            out.ray[2] = cam.projection[2];
            out.ray[3] = cam.projection[6];
            for (int k = 0; k < 3; ++k)
                out.up[k] = up[k] / len;
            if (!g_LoggedSkyHaze)
            {
                g_LoggedSkyHaze = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[HDR] SkyHorizonHaze active (band sin=%.3f source=%s)",
                    g_SkyHazeSinHigh, volActive ? "volumetric" : "fogColour");
            }
            return true;
        }

        bool IsMainScenePassGuarded(unsigned long& outFrame)
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                void* root = g_Ogre.root();
                if (!record || !root)
                    return false;
                outFrame = g_Ogre.nextFrameNumber(root);
                void* mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
                void* renderSystem = g_Ogre.renderSystem(root);
                void* current = renderSystem ? g_Ogre.currentViewport(renderSystem) : nullptr;
                if (!mainViewport || !current)
                    return false;
                void* mainCamera = g_Ogre.viewportCamera(mainViewport);
                void* camera = g_Ogre.viewportCamera(current);
                return mainCamera && camera == mainCamera && !g_Ogre.isReflected(camera);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ProfileIsEnhanced()
        {
            return RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced;
        }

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
            return g_Compile != nullptr;
        }

        bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& bytecode)
        {
            ComPtr<ID3DBlob> errors;
            const HRESULT hr = CompileHlslCached(kShader, std::strlen(kShader), "dx11_hdr_pipeline", nullptr,
                entry, target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, &errors);
            if (FAILED(hr))
            {
                const bool hasText = errors && errors->GetBufferPointer() && errors->GetBufferSize();
                LogShimA(LogLevel::Error, kComponent, "[HDR] %s compile failed hr=0x%08X: %.*s", entry,
                    static_cast<unsigned>(hr),
                    hasText ? static_cast<int>((std::min)(static_cast<SIZE_T>(2048), errors->GetBufferSize())) : 0,
                    hasText ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                return false;
            }
            return true;
        }

        bool CreatePS(const char* entry, ComPtr<ID3D11PixelShader>& out)
        {
            ComPtr<ID3DBlob> blob;
            return Compile(entry, "ps_5_0", blob) &&
                   SUCCEEDED(g_Runtime.device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &out));
        }

        bool EnsureDevice(ID3D11DeviceContext* context)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            if (!device || device->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                return false;
            }
            if (g_Runtime.device.Get() == device.Get() && g_Runtime.context.Get() == context)
                return !g_Runtime.failed;

            g_Runtime.Reset();
            g_Runtime.device = device;
            g_Runtime.context = context;

            bool ok = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0;
            if (ok)
            {
                ComPtr<ID3DBlob> vsBlob;
                ok = Compile("VSMain", "vs_5_0", vsBlob) &&
                     SUCCEEDED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &g_Runtime.vs));
            }
            ok = ok && CreatePS("PSSeedSkyFromSrgb", g_Runtime.psSeedSky) &&
                 CreatePS("PSPrefilterDownsample", g_Runtime.psPrefilter) &&
                 CreatePS("PSDownsample", g_Runtime.psDownsample) &&
                 CreatePS("PSUpsample", g_Runtime.psUpsample) &&
                 CreatePS("PSTonemapComposite", g_Runtime.psTonemap) &&
                 CreatePS("PSLightShafts", g_Runtime.psLightShafts) &&
                 CreatePS("PSHeatMask", g_Runtime.psHeatMask) &&
                 CreatePS("PSAdaptExposure", g_Runtime.psAdaptExposure);
            // Optional: without it TemporalAA stays off and the rest of HDR runs.
            if (ok && (!CreatePS("PSTaaResolve", g_Runtime.psTaaResolve) ||
                       !CreatePS("PSTaaSharpen", g_Runtime.psTaaSharpen)))
            {
                g_Runtime.psTaaResolve.Reset();
                g_Runtime.psTaaSharpen.Reset();
            }
            // Optional: without it HdrOutput falls back to its own map pass.
            if (ok && !CreatePS("PSTonemapCompositeHdrMap", g_Runtime.psTonemapHdrMap))
                g_Runtime.psTonemapHdrMap.Reset();

            if (ok)
            {
                D3D11_SAMPLER_DESC sam{};
                sam.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                sam.AddressU = sam.AddressV = sam.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                sam.MaxAnisotropy = 1;
                sam.ComparisonFunc = D3D11_COMPARISON_NEVER;
                sam.MaxLOD = D3D11_FLOAT32_MAX;
                ok = SUCCEEDED(device->CreateSamplerState(&sam, &g_Runtime.linearClamp));
            }
            if (ok)
            {
                D3D11_BUFFER_DESC cb{};
                cb.ByteWidth = sizeof(HdrConstants);
                cb.Usage = D3D11_USAGE_DEFAULT;
                cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                D3D11_BUFFER_DESC taaCb{};
                taaCb.ByteWidth = sizeof(TaaConstants);
                taaCb.Usage = D3D11_USAGE_DEFAULT;
                taaCb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                ok = SUCCEEDED(device->CreateBuffer(&cb, nullptr, &g_Runtime.constants)) &&
                     SUCCEEDED(device->CreateBuffer(&taaCb, nullptr, &g_Runtime.taaConstants));
            }
            if (ok)
            {
                D3D11_RASTERIZER_DESC rs{};
                rs.FillMode = D3D11_FILL_SOLID;
                rs.CullMode = D3D11_CULL_NONE;
                rs.DepthClipEnable = TRUE;
                ok = SUCCEEDED(device->CreateRasterizerState(&rs, &g_Runtime.rasterizer));
            }
            if (ok)
            {
                D3D11_DEPTH_STENCIL_DESC ds{};
                ds.DepthEnable = FALSE;
                ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
                ok = SUCCEEDED(device->CreateDepthStencilState(&ds, &g_Runtime.depthOff));
            }
            if (ok)
            {
                D3D11_BLEND_DESC opaque{};
                opaque.RenderTarget[0].BlendEnable = FALSE;
                opaque.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                D3D11_BLEND_DESC add = opaque;
                add.RenderTarget[0].BlendEnable = TRUE;
                add.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
                add.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
                add.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
                add.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
                add.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
                add.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
                ok = SUCCEEDED(device->CreateBlendState(&opaque, &g_Runtime.blendOpaque)) &&
                     SUCCEEDED(device->CreateBlendState(&add, &g_Runtime.blendAdditive));
            }
            if (ok)
            {
                D3D11_TEXTURE2D_DESC flag{};
                // Texel 0: the HDR flag. Texel 1: the material mip bias.
                // Texel 2: the fixed exposure (HdrExposure).
                flag.Width = 3;
                flag.Height = 1;
                flag.MipLevels = 1;
                flag.ArraySize = 1;
                flag.Format = DXGI_FORMAT_R32_FLOAT;
                flag.SampleDesc.Count = 1;
                flag.Usage = D3D11_USAGE_DEFAULT;
                flag.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                const float magic[3] = { kHdrLinearMagic, 0.0f, g_Exposure };
                D3D11_SUBRESOURCE_DATA init{ magic, sizeof(magic), 0 };
                const float volMagic[3] = { kHdrVolFogMagic, 0.0f, g_Exposure };
                D3D11_SUBRESOURCE_DATA initVol{ volMagic, sizeof(volMagic), 0 };
                ok = SUCCEEDED(device->CreateTexture2D(&flag, &init, &g_Runtime.flagTexture)) &&
                     SUCCEEDED(device->CreateShaderResourceView(g_Runtime.flagTexture.Get(), nullptr, &g_Runtime.flagSrv)) &&
                     SUCCEEDED(device->CreateTexture2D(&flag, &initVol, &g_Runtime.flagVolFogTexture)) &&
                     SUCCEEDED(device->CreateShaderResourceView(g_Runtime.flagVolFogTexture.Get(), nullptr, &g_Runtime.flagVolFogSrv));
                g_Runtime.flagMipBias = 0.0f;
                g_Runtime.flagExposure = magic[2];
                D3D11_TEXTURE2D_DESC expDesc{};
                expDesc.Width = 1; expDesc.Height = 1; expDesc.MipLevels = 1; expDesc.ArraySize = 1;
                expDesc.Format = DXGI_FORMAT_R32_FLOAT; expDesc.SampleDesc.Count = 1;
                expDesc.Usage = D3D11_USAGE_DEFAULT;
                expDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                for (int i = 0; i < 2 && ok; ++i)
                {
                    ok = SUCCEEDED(device->CreateTexture2D(&expDesc, nullptr, &g_Runtime.exposureTex[i])) &&
                         SUCCEEDED(device->CreateRenderTargetView(g_Runtime.exposureTex[i].Get(), nullptr, &g_Runtime.exposureRtv[i])) &&
                         SUCCEEDED(device->CreateShaderResourceView(g_Runtime.exposureTex[i].Get(), nullptr, &g_Runtime.exposureSrv[i]));
                }
            }
            if (!ok)
            {
                g_Runtime.Reset();
                g_Runtime.failed = true;
                LogShimA(LogLevel::Warn, kComponent, "[HDR] device resource init failed; staying on LDR pipeline");
            }
            return ok;
        }

        bool EnsureSized(UINT width, UINT height, UINT sampleCount, UINT sampleQuality, DXGI_FORMAT skyFormat)
        {
            if (g_Runtime.hdrColor && g_Runtime.width == width && g_Runtime.height == height &&
                g_Runtime.sampleCount == sampleCount && g_Runtime.sampleQuality == sampleQuality &&
                g_Runtime.skyFormat == skyFormat)
                return true;
            if (g_Runtime.sizedFailed && g_Runtime.width == width && g_Runtime.height == height &&
                g_Runtime.sampleCount == sampleCount && g_Runtime.skyFormat == skyFormat)
                return false;

            g_Runtime.ReleaseSized();
            ID3D11Device* device = g_Runtime.device.Get();

            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.SampleDesc.Count = sampleCount;
            desc.SampleDesc.Quality = sampleQuality;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET | (sampleCount == 1 ? D3D11_BIND_SHADER_RESOURCE : 0);

            HRESULT hr = device->CreateTexture2D(&desc, nullptr, &g_Runtime.hdrColor);
            if (SUCCEEDED(hr))
                hr = device->CreateRenderTargetView(g_Runtime.hdrColor.Get(), nullptr, &g_Runtime.hdrRtv);

            if (SUCCEEDED(hr))
            {
                if (sampleCount > 1)
                {
                    D3D11_TEXTURE2D_DESC res = desc;
                    res.SampleDesc.Count = 1;
                    res.SampleDesc.Quality = 0;
                    res.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    hr = device->CreateTexture2D(&res, nullptr, &g_Runtime.hdrResolved);
                    if (SUCCEEDED(hr))
                        hr = device->CreateShaderResourceView(g_Runtime.hdrResolved.Get(), nullptr, &g_Runtime.hdrSrv);
                }
                else
                {
                    hr = device->CreateShaderResourceView(g_Runtime.hdrColor.Get(), nullptr, &g_Runtime.hdrSrv);
                }
            }

            if (SUCCEEDED(hr))
            {
                D3D11_TEXTURE2D_DESC sky{};
                sky.Width = width;
                sky.Height = height;
                sky.MipLevels = 1;
                sky.ArraySize = 1;
                sky.Format = skyFormat;
                sky.SampleDesc.Count = 1;
                sky.Usage = D3D11_USAGE_DEFAULT;
                sky.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                hr = device->CreateTexture2D(&sky, nullptr, &g_Runtime.skyCopy);
                if (SUCCEEDED(hr))
                    hr = device->CreateShaderResourceView(g_Runtime.skyCopy.Get(), nullptr, &g_Runtime.skyCopySrv);
            }


            UINT bw = (std::max)(width / 2, 1u);
            UINT bh = (std::max)(height / 2, 1u);
            for (unsigned m = 0; SUCCEEDED(hr) && m < kBloomMips; ++m)
            {
                D3D11_TEXTURE2D_DESC bd{};
                bd.Width = bw;
                bd.Height = bh;
                bd.MipLevels = 1;
                bd.ArraySize = 1;
                bd.Format = DXGI_FORMAT_R11G11B10_FLOAT;
                bd.SampleDesc.Count = 1;
                bd.Usage = D3D11_USAGE_DEFAULT;
                bd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                BloomLevel& lvl = g_Runtime.bloom[m];
                lvl.width = bw;
                lvl.height = bh;
                hr = device->CreateTexture2D(&bd, nullptr, &lvl.tex);
                if (SUCCEEDED(hr))
                    hr = device->CreateShaderResourceView(lvl.tex.Get(), nullptr, &lvl.srv);
                if (SUCCEEDED(hr))
                    hr = device->CreateRenderTargetView(lvl.tex.Get(), nullptr, &lvl.rtv);
                bw = (std::max)(bw / 2, 1u);
                bh = (std::max)(bh / 2, 1u);
            }

            if (FAILED(hr))
            {
                g_Runtime.ReleaseSized();
                g_Runtime.width = width;
                g_Runtime.height = height;
                g_Runtime.sampleCount = sampleCount;
                // ReleaseSized resets skyFormat; restore it or the failure
                // cache key above never matches and every frame retries (#1435).
                g_Runtime.skyFormat = skyFormat;
                g_Runtime.sizedFailed = true;
                LogShimA(LogLevel::Warn, kComponent, "[HDR] sized resource alloc failed %ux%u samples=%u hr=0x%08X",
                    width, height, sampleCount, static_cast<unsigned>(hr));
                return false;
            }
            g_Runtime.width = width;
            g_Runtime.height = height;
            g_Runtime.sampleCount = sampleCount;
            g_Runtime.sampleQuality = sampleQuality;
            g_Runtime.skyFormat = skyFormat;
            LogShimA(LogLevel::Info, kComponent,
                "[HDR] FP16 target ready %ux%u samples=%u R16G16B16A16F + %u-mip Dual-Kawase bloom R11G11B10F",
                width, height, sampleCount, kBloomMips);
            return true;
        }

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

        // Cockpit-to-view transform of the local player's 3D cockpit, in cockpit
        // view only. Combined in double: world coordinates are large next to a
        // cockpit half a metre away. False leaves the cockpit on world motion.
        bool ReadCockpitToView(uint32_t viewModeAddress, const float view[16], void*& outNode, float out[16])
        {
            constexpr int kCockpitViewMode = 1;
            constexpr uintptr_t kGameObjectRenderOwner = 0xF0;
            constexpr uintptr_t kRenderOwnerCockpitNode = 0xC8; // UpdateCockpitNode, GOG 0x00681610
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            outNode = nullptr;
            if (!slot || !viewModeAddress || !g_Ogre.getFullTransform) return false;
            float world[16]{};
            __try
            {
                if (*reinterpret_cast<const int*>(static_cast<uintptr_t>(viewModeAddress)) != kCockpitViewMode) return false;
                const uintptr_t user = *reinterpret_cast<const uintptr_t*>(slot);
                if (!user) return false;
                const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(user + kGameObjectRenderOwner);
                if (!owner) return false;
                void* node = *reinterpret_cast<void* const*>(owner + kRenderOwnerCockpitNode);
                if (!node || !OgreRuntime::ContainsAddress(*reinterpret_cast<void* const*>(node))) return false;
                const float* m = g_Ogre.getFullTransform(node);
                if (!m) return false;
                std::memcpy(world, m, sizeof(world));
                outNode = node;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { outNode = nullptr; return false; }
            for (int row = 0; row < 4; ++row)
                for (int col = 0; col < 4; ++col)
                {
                    double sum = 0.0;
                    for (int k = 0; k < 4; ++k)
                        sum += static_cast<double>(view[row * 4 + k]) * world[k * 4 + col];
                    out[row * 4 + col] = static_cast<float>(sum);
                    if (!std::isfinite(out[row * 4 + col])) return false;
                }
            // InvertRigidView needs a pure rotation + translation.
            for (int col = 0; col < 3; ++col)
            {
                const float len = out[col] * out[col] + out[4 + col] * out[4 + col] + out[8 + col] * out[8 + col];
                if (std::fabs(len - 1.0f) > 0.01f) return false;
            }
            return true;
        }

        bool EnsureTaaSized(UINT width, UINT height, DXGI_FORMAT fmt)
        {
            if (fmt == DXGI_FORMAT_B8G8R8X8_UNORM)
                fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
            if (g_Runtime.taaCurr && g_Runtime.taaWidth == width &&
                g_Runtime.taaHeight == height && g_Runtime.taaFormat == fmt)
                return true;

            g_Runtime.ReleaseTaa();
            ID3D11Device* device = g_Runtime.device.Get();
            if (!device)
                return false;

            D3D11_TEXTURE2D_DESC td{};
            td.Width = width;
            td.Height = height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = fmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

            HRESULT hr = device->CreateTexture2D(&td, nullptr, &g_Runtime.taaCurr);
            if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(g_Runtime.taaCurr.Get(), nullptr, &g_Runtime.taaCurrRtv);
            if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.taaCurr.Get(), nullptr, &g_Runtime.taaCurrSrv);
            // FP16: at a 10% blend an 8-bit history cannot move by its last few
            // levels, which leaves faint ghosts and bands.
            td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            for (int i = 0; i < 2 && SUCCEEDED(hr); ++i)
            {
                hr = device->CreateTexture2D(&td, nullptr, &g_Runtime.taaHist[i]);
                if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(g_Runtime.taaHist[i].Get(), nullptr, &g_Runtime.taaHistRtv[i]);
                if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_Runtime.taaHist[i].Get(), nullptr, &g_Runtime.taaHistSrv[i]);
            }
            if (FAILED(hr))
            {
                g_Runtime.ReleaseTaa();
                return false;
            }
            g_Runtime.taaWidth = width;
            g_Runtime.taaHeight = height;
            g_Runtime.taaFormat = fmt;
            return true;
        }

        // Captures and restores D3D11 graphics state around the bloom/tonemap passes.
        struct DrawStateGuard
        {
            explicit DrawStateGuard(ID3D11DeviceContext* c) : ctx(c)
            {
                ctx->VSGetShader(&vs, vsInst, &vsInstCount);
                ctx->PSGetShader(&ps, psInst, &psInstCount);
                ctx->GSGetShader(&gs, gsInst, &gsInstCount);
                ctx->HSGetShader(&hs, hsInst, &hsInstCount);
                ctx->DSGetShader(&ds, dsInst, &dsInstCount);
                ctx->PSGetShaderResources(0, 7, psSrvs);
                ctx->PSGetSamplers(0, 1, &psSam);
                ctx->PSGetConstantBuffers(0, 2, psCbs);
                ctx->RSGetState(&rs);
                ctx->RSGetViewports(&numVps, vps);
                ctx->OMGetDepthStencilState(&dss, &stencilRef);
                ctx->OMGetBlendState(&bs, blendFactor, &sampleMask);
                ctx->IAGetInputLayout(&il);
                ctx->IAGetPrimitiveTopology(&topo);
            }
            ~DrawStateGuard()
            {
                ID3D11ShaderResourceView* nullSrvs[7] = {};
                ctx->PSSetShaderResources(0, 7, nullSrvs);
                ctx->VSSetShader(vs, vsInst, vsInstCount);
                ctx->PSSetShader(ps, psInst, psInstCount);
                ctx->GSSetShader(gs, gsInst, gsInstCount);
                ctx->HSSetShader(hs, hsInst, hsInstCount);
                ctx->DSSetShader(ds, dsInst, dsInstCount);
                ctx->PSSetShaderResources(0, 7, psSrvs);
                ctx->PSSetSamplers(0, 1, &psSam);
                ctx->PSSetConstantBuffers(0, 2, psCbs);
                ctx->RSSetState(rs);
                ctx->RSSetViewports(numVps, vps);
                ctx->OMSetDepthStencilState(dss, stencilRef);
                ctx->OMSetBlendState(bs, blendFactor, sampleMask);
                ctx->IASetInputLayout(il);
                ctx->IASetPrimitiveTopology(topo);
                if (vs) vs->Release();
                if (ps) ps->Release();
                if (gs) gs->Release();
                if (hs) hs->Release();
                if (ds) ds->Release();
                for (auto* s : psSrvs) if (s) s->Release();
                if (psSam) psSam->Release();
                for (auto* b : psCbs) if (b) b->Release();
                if (rs) rs->Release();
                if (dss) dss->Release();
                if (bs) bs->Release();
                if (il) il->Release();
                for (UINT i = 0; i < vsInstCount; ++i) if (vsInst[i]) vsInst[i]->Release();
                for (UINT i = 0; i < psInstCount; ++i) if (psInst[i]) psInst[i]->Release();
                for (UINT i = 0; i < gsInstCount; ++i) if (gsInst[i]) gsInst[i]->Release();
                for (UINT i = 0; i < hsInstCount; ++i) if (hsInst[i]) hsInst[i]->Release();
                for (UINT i = 0; i < dsInstCount; ++i) if (dsInst[i]) dsInst[i]->Release();
            }
            ID3D11DeviceContext* ctx;
            ID3D11VertexShader* vs = nullptr;
            ID3D11PixelShader* ps = nullptr;
            ID3D11GeometryShader* gs = nullptr;
            ID3D11HullShader* hs = nullptr;
            ID3D11DomainShader* ds = nullptr;
            ID3D11ClassInstance* vsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* psInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* gsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* hsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* dsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            UINT vsInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT psInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT gsInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT hsInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT dsInstCount = D3D11_SHADER_MAX_INTERFACES;
            ID3D11ShaderResourceView* psSrvs[7] = {};
            ID3D11SamplerState* psSam = nullptr;
            ID3D11Buffer* psCbs[2] = {};
            ID3D11RasterizerState* rs = nullptr;
            D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
            UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            ID3D11DepthStencilState* dss = nullptr;
            UINT stencilRef = 0;
            ID3D11BlendState* bs = nullptr;
            FLOAT blendFactor[4] = {};
            UINT sampleMask = 0xFFFFFFFFu;
            ID3D11InputLayout* il = nullptr;
            D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        };

        void DrawFullscreen(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps,
                            ID3D11RenderTargetView* target, UINT vpW, UINT vpH,
                            ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                            UINT srcW, UINT srcH, bool additive,
                            const VolumetricFogCompositeBinding* vol = nullptr,
                            const SsrCompositeBinding* ssr = nullptr,
                            ID3D11ShaderResourceView* exposureSrv = nullptr,
                            float dtSec = 0.016f,
                            bool resetExposure = false,
                            ID3D11ShaderResourceView* srv2 = nullptr,
                            ID3D11RenderTargetView* target2 = nullptr,
                            const SkyHazeBinding* haze = nullptr)
        {
            ID3D11ShaderResourceView* nullSrvs[7] = {};
            ctx->PSSetShaderResources(0, 7, nullSrvs);
            ID3D11RenderTargetView* targets[2] = { target, target2 };
            ctx->OMSetRenderTargets(target2 ? 2 : 1, targets, nullptr);

            D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(vpW), static_cast<float>(vpH), 0.0f, 1.0f };
            ctx->RSSetViewports(1, &vp);
            ctx->RSSetState(g_Runtime.rasterizer.Get());
            ctx->OMSetDepthStencilState(g_Runtime.depthOff.Get(), 0);
            const FLOAT bf[4] = { 0, 0, 0, 0 };
            ctx->OMSetBlendState(additive ? g_Runtime.blendAdditive.Get() : g_Runtime.blendOpaque.Get(), bf, 0xFFFFFFFFu);

            HdrConstants cb{};
            cb.texelSize[0] = 1.0f / static_cast<float>((std::max)(srcW, 1u));
            cb.texelSize[1] = 1.0f / static_cast<float>((std::max)(srcH, 1u));
            cb.texelSize[2] = static_cast<float>(srcW);
            cb.texelSize[3] = static_cast<float>(srcH);
            cb.bloomParams[0] = kBloomThreshold;
            cb.bloomParams[1] = kBloomKnee;
            cb.bloomParams[2] = g_BloomStrength;
            cb.bloomParams[3] = g_Exposure;
            std::memcpy(cb.sunParams, g_SunParams, sizeof(cb.sunParams));
            std::memcpy(cb.heatParams, g_HeatParams, sizeof(cb.heatParams));
            if (vol && vol->froxelSrv && vol->depthSrv)
            {
                std::memcpy(cb.volProjParams, vol->projParams, sizeof(cb.volProjParams));
                std::memcpy(cb.volFroxelParams, vol->froxelParams, sizeof(cb.volFroxelParams));
            }
            cb.extraParams[0] = (ssr && ssr->ssrSrv) ? ssr->strength : 0.0f;
            cb.extraParams[1] = exposureSrv ? 1.0f : 0.0f;
            cb.extraParams[2] = dtSec;
            cb.extraParams[3] = resetExposure ? 1.0f : 0.0f;
            ID3D11ShaderResourceView* depthSrv = vol ? vol->depthSrv : nullptr;
            if (haze && haze->depthSrv)
            {
                std::memcpy(cb.hazeParams, haze->params, sizeof(cb.hazeParams));
                std::memcpy(cb.hazeColour, haze->colour, sizeof(cb.hazeColour));
                std::memcpy(cb.hazeRay, haze->ray, sizeof(cb.hazeRay));
                std::memcpy(cb.hazeUp, haze->up, sizeof(cb.hazeUp));
                std::memcpy(cb.cullParams, haze->cull, sizeof(cb.cullParams));
                if (!(vol && vol->froxelSrv && vol->depthSrv))
                {
                    cb.volProjParams[0] = haze->proj[0];
                    cb.volProjParams[1] = haze->proj[1];
                    cb.volProjParams[2] = haze->proj[2];
                    cb.volProjParams[3] = 1.0f; // clear depth (standard D3D11 far = 1.0)
                    depthSrv = haze->depthSrv;
                }
            }
            ctx->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, &cb, 0, 0);

            ID3D11Buffer* cbuf = g_Runtime.constants.Get();
            ID3D11SamplerState* sam = g_Runtime.linearClamp.Get();
            ID3D11ShaderResourceView* srvs[7] = {
                srv0,
                srv1,
                vol ? vol->froxelSrv : nullptr,
                depthSrv,
                ssr ? ssr->ssrSrv : nullptr,
                exposureSrv,
                srv2,
            };
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(g_Runtime.vs.Get(), nullptr, 0);
            ctx->PSSetShader(ps, nullptr, 0);
            // A tessellated terrain draw leaves HS/DS (and possibly GS) bound;
            // a TRIANGLELIST draw with them live is invalid D3D11 (#1435).
            ctx->GSSetShader(nullptr, nullptr, 0);
            ctx->HSSetShader(nullptr, nullptr, 0);
            ctx->DSSetShader(nullptr, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &cbuf);
            ctx->PSSetSamplers(0, 1, &sam);
            ctx->PSSetShaderResources(0, 7, srvs);
            ctx->Draw(3, 0);
        }

        // Projects the direction to the sun with the main camera into
        // g_SunParams; off when the sun is behind the camera or far off screen.
        void UpdateSunParams()
        {
            g_SunParams[3] = 0.0f;
            g_SunOnScreen = false;
            if (!g_SunEnabled && !g_ShaftsEnabled)
                return;
            float toSun[3] = {};
            FrameBridge::CameraSnapshot camera{};
            if (!TryGetPrimarySunWorldDirection(toSun) || !FrameBridge::ObserveViewportCamera(camera))
                return;
            const float* v = camera.view;
            const float vx = v[0] * toSun[0] + v[1] * toSun[1] + v[2] * toSun[2];
            const float vy = v[4] * toSun[0] + v[5] * toSun[1] + v[6] * toSun[2];
            const float vz = v[8] * toSun[0] + v[9] * toSun[1] + v[10] * toSun[2];
            const float* p = camera.projection;
            const float cx = p[0] * vx + p[1] * vy + p[2] * vz;
            const float cy = p[4] * vx + p[5] * vy + p[6] * vz;
            const float cw = p[12] * vx + p[13] * vy + p[14] * vz;
            if (!(cw > 1.0e-4f) || !std::isfinite(cx) || !std::isfinite(cy))
                return;
            const float u = 0.5f + 0.5f * (cx / cw);
            const float w = 0.5f - 0.5f * (cy / cw);
            if (u < -0.5f || u > 1.5f || w < -0.5f || w > 1.5f)
                return;
            g_SunParams[0] = u;
            g_SunParams[1] = w;
            g_SunParams[2] = kSunRadius;
            g_SunParams[3] = kSunBoost;
            g_SunOnScreen = true;
            if (!g_LoggedSun && u >= 0.0f && u <= 1.0f && w >= 0.0f && w <= 1.0f)
            {
                g_LoggedSun = true;
                LogShimA(LogLevel::Info, kComponent, "[HDR] sun on screen at uv=(%.3f, %.3f); near-white sky boosted up to x%.1f within %.2f screen heights",
                    u, w, 1.0f + kSunBoost, kSunRadius);
            }
        }

        // Snapshot of the scene before the sprite group, for the heat mask.
        // Heat targets are made on first use, so HdrHeatHaze = 0 costs no
        // memory (the snapshot is full-res FP16), and a failure here only
        // turns the haze off, never the HDR pipeline.
        bool EnsureHeatTargets()
        {
            if (g_Runtime.preSprite)
                return true;
            ID3D11Device* device = g_Runtime.device.Get();
            if (!device || !g_Runtime.hdrColor)
                return false;
            D3D11_TEXTURE2D_DESC pre{};
            g_Runtime.hdrColor->GetDesc(&pre);
            pre.SampleDesc.Count = 1;
            pre.SampleDesc.Quality = 0;
            pre.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            pre.MiscFlags = 0;
            D3D11_TEXTURE2D_DESC heat{};
            heat.Width = (std::max)(g_Runtime.width / 2, 1u);
            heat.Height = (std::max)(g_Runtime.height / 2, 1u);
            heat.MipLevels = 1;
            heat.ArraySize = 1;
            heat.Format = DXGI_FORMAT_R8_UNORM;
            heat.SampleDesc.Count = 1;
            heat.Usage = D3D11_USAGE_DEFAULT;
            heat.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            const bool ok =
                SUCCEEDED(device->CreateTexture2D(&pre, nullptr, &g_Runtime.preSprite)) &&
                SUCCEEDED(device->CreateShaderResourceView(g_Runtime.preSprite.Get(), nullptr, &g_Runtime.preSpriteSrv)) &&
                SUCCEEDED(device->CreateTexture2D(&heat, nullptr, &g_Runtime.heatTex)) &&
                SUCCEEDED(device->CreateShaderResourceView(g_Runtime.heatTex.Get(), nullptr, &g_Runtime.heatSrv)) &&
                SUCCEEDED(device->CreateRenderTargetView(g_Runtime.heatTex.Get(), nullptr, &g_Runtime.heatRtv));
            if (!ok)
            {
                g_Runtime.heatRtv.Reset();
                g_Runtime.heatSrv.Reset();
                g_Runtime.heatTex.Reset();
                g_Runtime.preSpriteSrv.Reset();
                g_Runtime.preSprite.Reset();
                g_HeatEnabled = false;
                LogShimA(LogLevel::Warn, kComponent, "[HDR] heat haze targets could not be created; HdrHeatHaze off for this session");
            }
            return ok;
        }

        void SnapshotBeforeSprites()
        {
            if (!g_HeatEnabled || g_HeatSnapshotThisFrame || !EnsureHeatTargets())
                return;
            ID3D11DeviceContext* ctx = QueryContextGuarded();
            if (!ctx)
                return;
            if (g_Runtime.sampleCount > 1)
                ctx->ResolveSubresource(g_Runtime.preSprite.Get(), 0, g_Runtime.hdrColor.Get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
            else
                ctx->CopyResource(g_Runtime.preSprite.Get(), g_Runtime.hdrColor.Get());
            g_HeatSnapshotThisFrame = true;
        }

        void BeginHdrScenePass()
        {
            // Taken here so any early return below drops it.
            const uintptr_t jitterCamera = g_TaaJitterPendingCamera;
            g_TaaJitterPendingCamera = 0;
            if (!g_Requested.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || !ProfileIsEnhanced())
                return;
            ID3D11DeviceContext* ctx = QueryContextGuarded();
            if (!ctx || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
                return;
            if (!EnsureDevice(ctx))
                return;

            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11DepthStencilView> dsv;
            ctx->OMGetRenderTargets(1, &rtv, &dsv);
            if (!rtv || !dsv)
                return;
            ComPtr<ID3D11Resource> res;
            rtv->GetResource(&res);
            ComPtr<ID3D11Texture2D> tex;
            if (!res || FAILED(res.As(&tex)))
                return;
            D3D11_TEXTURE2D_DESC desc{};
            tex->GetDesc(&desc);
            if (desc.ArraySize != 1 || desc.Width < 64 || desc.Height < 64)
                return;
            // Only redirect ordinary 8-bit UNORM targets; do not double-wrap float targets.
            if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
                desc.Format != DXGI_FORMAT_B8G8R8X8_UNORM)
                return;
            if (!EnsureSized(desc.Width, desc.Height, desc.SampleDesc.Count, desc.SampleDesc.Quality, desc.Format))
                return;

            g_OrigRtv = rtv;
            g_OrigDsv = dsv;

            // TAA jitter for this frame's world geometry, on the main camera only.
            if (jitterCamera && g_TaaEnabled)
            {
                FrameBridge::CameraSnapshot cam{};
                if (FrameBridge::ObserveViewportCamera(cam) && cam.cameraIdentity == jitterCamera &&
                    SetCameraFrustumOffset(jitterCamera, g_TaaJitterPendingX, g_TaaJitterPendingY))
                {
                    g_TaaJitterCamera = jitterCamera;
                    static bool s_loggedJitter = false;
                    if (!s_loggedJitter)
                    {
                        s_loggedJitter = true;
                        LogShimA(LogLevel::Info, kComponent,
                                 "[HDR] TemporalAA jitter applied to camera '%s' (Halton 2,3 x8, +-0.5 px)", cam.name);
                    }
                }
            }

            // Seed hdrRtv from the already-rendered UNORM skybox (RENDER_QUEUE_SKIES_EARLY)
            // so sky shaders keep stock UNORM clamping and sRGB colors without double-gamma.
            if (desc.SampleDesc.Count > 1)
            {
                ctx->ResolveSubresource(g_Runtime.skyCopy.Get(), 0, tex.Get(), 0, desc.Format);
            }
            else
            {
                ctx->CopyResource(g_Runtime.skyCopy.Get(), tex.Get());
            }
            {
                DrawStateGuard guard(ctx);
                UpdateSunParams();
                DrawFullscreen(ctx, g_Runtime.psSeedSky.Get(), g_Runtime.hdrRtv.Get(),
                    g_Runtime.width, g_Runtime.height,
                    g_Runtime.skyCopySrv.Get(), nullptr,
                    g_Runtime.width, g_Runtime.height, false);
                g_SunParams[3] = 0.0f;
            }

            ID3D11RenderTargetView* hdrRtv = g_Runtime.hdrRtv.Get();
            ctx->OMSetRenderTargets(1, &hdrRtv, g_OrigDsv.Get());
            ID3D11ShaderResourceView* flagSrv = Dx11VolumetricFogShouldOwnWorldFog()
                ? g_Runtime.flagVolFogSrv.Get()
                : g_Runtime.flagSrv.Get();
            // Only while this frame is jittered: without the averaging, a sharper
            // mip would just shimmer.
            const float mipBias = g_TaaJitterCamera ? kTaaMipBias : 0.0f;
            const float exposure = g_Exposure;
            if (mipBias != g_Runtime.flagMipBias || exposure != g_Runtime.flagExposure)
            {
                const float flag[3] = { kHdrLinearMagic, mipBias, exposure };
                const float volFlag[3] = { kHdrVolFogMagic, mipBias, exposure };
                ctx->UpdateSubresource(g_Runtime.flagTexture.Get(), 0, nullptr, flag, sizeof(flag), 0);
                ctx->UpdateSubresource(g_Runtime.flagVolFogTexture.Get(), 0, nullptr, volFlag, sizeof(volFlag), 0);
                g_Runtime.flagMipBias = mipBias;
                g_Runtime.flagExposure = exposure;
            }
            ctx->PSSetShaderResources(kHdrFlagSrvSlot, 1, &flagSrv);
            ID3D11ShaderResourceView* const exposureSrv = g_AutoExposureEnabled && g_Runtime.exposureValid
                ? g_Runtime.exposureSrv[g_Runtime.exposureIdx].Get() : nullptr;
            ctx->PSSetShaderResources(kExposureSrvSlot, 1, &exposureSrv);
            g_InHdrPass = true;
            g_InHdrPassAtomic.store(true, std::memory_order_release);
            g_ResolvedThisFrame = false;
            g_HeatSnapshotThisFrame = false;
            if (!g_LoggedActive)
            {
                g_LoggedActive = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[HDR] active on DX11 Enhanced: FP16 scene target + Dual-Kawase bloom (strength=%.2f exposure=%.2f)",
                    g_BloomStrength, g_Exposure);
            }
        }

        void ResolveAndTonemapHdr()
        {
            bool hdrMapWritten = false;
            if (!g_InHdrPass || g_ResolvedThisFrame)
                return;
            g_ResolvedThisFrame = true;
            g_InHdrPass = false;
            g_InHdrPassAtomic.store(false, std::memory_order_release);

            ID3D11DeviceContext* ctx = QueryContextGuarded();
            if (!ctx || !g_OrigRtv)
            {
                g_OrigRtv.Reset();
                g_OrigDsv.Reset();
                return;
            }

            // Unbind linear HDR flag before HUD/UI draws.
            ID3D11ShaderResourceView* nullFlag = nullptr;
            ctx->PSSetShaderResources(kHdrFlagSrvSlot, 1, &nullFlag);
            ctx->PSSetShaderResources(kExposureSrvSlot, 1, &nullFlag); // written below

            if (g_Runtime.sampleCount > 1 && g_Runtime.hdrResolved)
            {
                ctx->ResolveSubresource(g_Runtime.hdrResolved.Get(), 0,
                    g_Runtime.hdrColor.Get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
            }

            // Unbind hdrRtv and g_OrigDsv before compute passes read hdrSrv / copy depth
            // (prevents D3D11 RTV/SRV hazard when sampleCount == 1 and hdrSrv aliases hdrColor).
            ID3D11RenderTargetView* nullRtv = nullptr;
            ctx->OMSetRenderTargets(1, &nullRtv, nullptr);

            const uint64_t frameToken = ++g_Runtime.frameToken;

            VolumetricFogCompositeBinding volBinding{};
            const bool volActive = Dx11VolumetricFogRender(
                ctx, g_OrigDsv.Get(), g_Runtime.width, g_Runtime.height, frameToken, volBinding);

            SsrCompositeBinding ssrBinding{};
            const bool ssrActive = Dx11SsrRender(
                ctx, g_Runtime.hdrSrv.Get(), g_OrigDsv.Get(), g_Runtime.width, g_Runtime.height, frameToken, ssrBinding);

            SkyHazeBinding hazeBinding{};
            const bool hazeActive = BuildSkyHaze(ctx, frameToken, volActive ? &volBinding : nullptr, hazeBinding);

            SharedDepthView taaDepth{};
            FrameBridge::CameraSnapshot taaCam{};
            const bool taaActive = g_TaaEnabled && g_Runtime.sampleCount == 1 && g_Runtime.psTaaResolve && g_Runtime.taaConstants &&
                                   EnsureTaaSized(g_Runtime.width, g_Runtime.height, g_Runtime.skyFormat) &&
                                   AcquireSharedSceneDepth(ctx, g_OrigDsv.Get(), frameToken, taaDepth) &&
                                   taaDepth.singleSampleSrv &&
                                   FrameBridge::ObserveViewportCamera(taaCam);
            if (!taaActive)
            {
                g_Runtime.taaValid = false;
                g_Runtime.hasPrevViewProj = false;
                if (g_TaaJitterCamera)
                {
                    FrameBridge::CameraSnapshot cam{};
                    ClearTaaJitter(FrameBridge::ObserveViewportCamera(cam) ? cam.cameraIdentity : 0);
                }
            }
            else
            {
                // A camera switch leaves the old camera's offset in place (it
                // may already be destroyed); the new one starts unjittered.
                if (g_TaaJitterCamera && g_TaaJitterCamera != taaCam.cameraIdentity)
                    g_TaaJitterCamera = 0;
                // Reproject with the unjittered projection: drop the frustum
                // offset terms (row-major m02, m12) so history lines up with
                // the pixel grid and the jitter averages into anti-aliasing.
                taaCam.projection[2] = 0.0f;
                taaCam.projection[6] = 0.0f;
            }

            {
                DrawStateGuard guard(ctx);

                // Optional: 1x1 eye-adaptation pass from resolved HDR scene.
                ID3D11ShaderResourceView* activeExposureSrv = nullptr;
                if (g_AutoExposureEnabled && g_Runtime.psAdaptExposure && g_Runtime.exposureRtv[0])
                {
                    const ULONGLONG nowMs = GetTickCount64();
                    float dtSec = 0.016f;
                    if (g_Runtime.lastAdaptTickMs > 0 && nowMs >= g_Runtime.lastAdaptTickMs)
                        dtSec = (std::clamp)(static_cast<float>(nowMs - g_Runtime.lastAdaptTickMs) * 0.001f, 0.001f, 0.25f);
                    g_Runtime.lastAdaptTickMs = nowMs;
                    const uint32_t prevE = g_Runtime.exposureIdx;
                    const uint32_t currE = 1u - prevE;
                    DrawFullscreen(ctx, g_Runtime.psAdaptExposure.Get(), g_Runtime.exposureRtv[currE].Get(),
                        1, 1, g_Runtime.hdrSrv.Get(), g_Runtime.exposureSrv[prevE].Get(),
                        g_Runtime.width, g_Runtime.height, false,
                        nullptr, nullptr, nullptr, dtSec, !g_Runtime.exposureValid);
                    g_Runtime.exposureIdx = currE;
                    g_Runtime.exposureValid = true;
                    activeExposureSrv = g_Runtime.exposureSrv[currE].Get();
                }

                // 1. Karis-averaged bright-pass downsample into bloom[0].
                DrawFullscreen(ctx, g_Runtime.psPrefilter.Get(), g_Runtime.bloom[0].rtv.Get(),
                    g_Runtime.bloom[0].width, g_Runtime.bloom[0].height,
                    g_Runtime.hdrSrv.Get(), nullptr,
                    g_Runtime.width, g_Runtime.height, false);

                // 2. Dual-Kawase downsample chain 0 -> 1 -> 2 -> 3.
                for (unsigned m = 1; m < kBloomMips; ++m)
                {
                    DrawFullscreen(ctx, g_Runtime.psDownsample.Get(), g_Runtime.bloom[m].rtv.Get(),
                        g_Runtime.bloom[m].width, g_Runtime.bloom[m].height,
                        g_Runtime.bloom[m - 1].srv.Get(), nullptr,
                        g_Runtime.bloom[m - 1].width, g_Runtime.bloom[m - 1].height, false);
                }

                // Optional: screen-space light shafts from the half-res bright-pass into mip 1;
                // skipped when 3D froxel volumetric fog is active so shafts don't double up.
                if (g_ShaftsEnabled && g_SunOnScreen && !volActive)
                {
                    g_SunParams[2] = kShaftIntensity / (std::max)(g_BloomStrength, 0.05f);
                    DrawFullscreen(ctx, g_Runtime.psLightShafts.Get(), g_Runtime.bloom[1].rtv.Get(),
                        g_Runtime.bloom[1].width, g_Runtime.bloom[1].height,
                        g_Runtime.bloom[0].srv.Get(), nullptr,
                        g_Runtime.bloom[0].width, g_Runtime.bloom[0].height, true);
                    g_SunParams[2] = kSunRadius;
                }

                // 3. Dual-Kawase additive upsample chain 3 -> 2 -> 1 -> 0.
                for (int m = static_cast<int>(kBloomMips) - 1; m > 0; --m)
                {
                    DrawFullscreen(ctx, g_Runtime.psUpsample.Get(), g_Runtime.bloom[m - 1].rtv.Get(),
                        g_Runtime.bloom[m - 1].width, g_Runtime.bloom[m - 1].height,
                        g_Runtime.bloom[m].srv.Get(), nullptr,
                        g_Runtime.bloom[m].width, g_Runtime.bloom[m].height, true);
                }

                // Optional: heat mask from what the sprites added.
                ID3D11ShaderResourceView* heat = nullptr;
                g_HeatParams[0] = 0.0f;
                if (g_HeatEnabled && g_HeatSnapshotThisFrame)
                {
                    DrawFullscreen(ctx, g_Runtime.psHeatMask.Get(), g_Runtime.heatRtv.Get(),
                        g_Runtime.bloom[0].width, g_Runtime.bloom[0].height,
                        g_Runtime.hdrSrv.Get(), g_Runtime.preSpriteSrv.Get(),
                        g_Runtime.width, g_Runtime.height, false);
                    heat = g_Runtime.heatSrv.Get();
                    g_HeatParams[0] = kHeatPixels;
                    g_HeatParams[1] = static_cast<float>(std::fmod(static_cast<double>(GetTickCount64()) / 1000.0, 1000.0));
                }

                // 4. Unified ACES tonemap + SSR + volumetric fog + bloom + auto-exposure into origRtv
                // (or the TAA input when TemporalAA is on). With HDR10 output live, the same draw
                // also writes its highlight map.
                ID3D11RenderTargetView* tonemapTarget = taaActive ? g_Runtime.taaCurrRtv.Get() : g_OrigRtv.Get();
                ID3D11RenderTargetView* hdrMapRtv = g_Runtime.psTonemapHdrMap
                    ? Dx11HdrOutputAcquireMapTarget(ctx, g_OrigRtv.Get(), g_Runtime.width, g_Runtime.height)
                    : nullptr;
                DrawFullscreen(ctx, hdrMapRtv ? g_Runtime.psTonemapHdrMap.Get() : g_Runtime.psTonemap.Get(), tonemapTarget,
                    g_Runtime.width, g_Runtime.height,
                    g_Runtime.hdrSrv.Get(), g_Runtime.bloom[0].srv.Get(),
                    g_Runtime.width, g_Runtime.height, false,
                    volActive ? &volBinding : nullptr,
                    ssrActive ? &ssrBinding : nullptr,
                    activeExposureSrv, 0.016f, false, heat, hdrMapRtv,
                    hazeActive ? &hazeBinding : nullptr);
                g_HeatParams[0] = 0.0f;
                if (hdrMapRtv)
                {
                    Dx11HdrOutputCommitMap(g_OrigRtv.Get(), hdrMapRtv);
                    hdrMapRtv->Release();
                    hdrMapWritten = true;
                }

                // 5. Optional camera-reprojected TAA resolve into FP16 history, then a CAS sharpen to the display.
                if (taaActive)
                {
                    float currVP[16]{}, invView[16]{}, currToPrev[16]{};
                    MultiplyMat4(taaCam.projection, taaCam.view, currVP);
                    InvertRigidView(taaCam.view, invView);
                    if (g_Runtime.hasPrevViewProj)
                        MultiplyMat4(g_Runtime.prevViewProj, invView, currToPrev);
                    else
                        std::memcpy(currToPrev, taaCam.projection, sizeof(currToPrev));

                    TaaConstants tcb{};
                    std::memcpy(tcb.currToPrevClip, currToPrev, sizeof(tcb.currToPrevClip));
                    tcb.proj0[0] = taaCam.projection[0];
                    tcb.proj0[1] = taaCam.projection[5];
                    tcb.proj0[2] = taaCam.projection[10];
                    tcb.proj0[3] = taaCam.projection[11];
                    tcb.proj1[0] = taaCam.projection[14];
                    tcb.proj1[1] = 1.0f / static_cast<float>((std::max)(g_Runtime.width, 1u));
                    tcb.proj1[2] = 1.0f / static_cast<float>((std::max)(g_Runtime.height, 1u));
                    tcb.proj1[3] = (g_Runtime.taaValid && g_Runtime.hasPrevViewProj) ? 0.0f : 1.0f;
                    tcb.settings[0] = 0.22f; // CAS sharpen strength
                    tcb.settings[1] = 0.10f; // base temporal blend alpha (8-phase jitter)
                    tcb.settings[2] = 1.0f;  // clear depth
                    void* cockpitNode = nullptr;
                    float cockpitView[16]{};
                    static const uint32_t s_viewMode = HookEngine::EngineAddress("CurrentViewMode");
                    if (ReadCockpitToView(s_viewMode, taaCam.view, cockpitNode, cockpitView))
                    {
                        if (g_Runtime.taaValid && g_Runtime.prevCockpitNode == cockpitNode)
                        {
                            float invCockpit[16]{};
                            InvertRigidView(cockpitView, invCockpit);
                            MultiplyMat4(g_Runtime.prevCockpitView, invCockpit, tcb.cockpitToPrevClip);
                            MultiplyMat4(taaCam.projection, tcb.cockpitToPrevClip, tcb.cockpitToPrevClip);
                            tcb.settings[3] = 1.0f;
                            static bool s_loggedCockpit = false;
                            if (!s_loggedCockpit)
                            {
                                s_loggedCockpit = true;
                                LogShimA(LogLevel::Info, kComponent, "[HDR] TemporalAA follows the cockpit node");
                            }
                        }
                        std::memcpy(g_Runtime.prevCockpitView, cockpitView, sizeof(cockpitView));
                        g_Runtime.prevCockpitNode = cockpitNode;
                    }
                    else
                        g_Runtime.prevCockpitNode = nullptr;
                    ctx->UpdateSubresource(g_Runtime.taaConstants.Get(), 0, nullptr, &tcb, 0, 0);

                    const uint32_t prevTaa = g_Runtime.taaHistIdx;
                    const uint32_t currTaa = 1u - prevTaa;

                    ID3D11ShaderResourceView* nullSrvs[6] = {};
                    ctx->PSSetShaderResources(0, 6, nullSrvs);
                    ID3D11RenderTargetView* histRtv = g_Runtime.taaHistRtv[currTaa].Get();
                    ctx->OMSetRenderTargets(1, &histRtv, nullptr);

                    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(g_Runtime.width), static_cast<float>(g_Runtime.height), 0.0f, 1.0f };
                    ctx->RSSetViewports(1, &vp);
                    ctx->RSSetState(g_Runtime.rasterizer.Get());
                    ctx->OMSetDepthStencilState(g_Runtime.depthOff.Get(), 0);
                    const FLOAT bf[4] = { 0, 0, 0, 0 };
                    ctx->OMSetBlendState(g_Runtime.blendOpaque.Get(), bf, 0xFFFFFFFFu);

                    ID3D11Buffer* cbufs[2] = { g_Runtime.constants.Get(), g_Runtime.taaConstants.Get() };
                    ID3D11SamplerState* sam = g_Runtime.linearClamp.Get();
                    ID3D11ShaderResourceView* srvs[6] = {
                        g_Runtime.taaCurrSrv.Get(),
                        g_Runtime.taaHistSrv[prevTaa].Get(),
                        nullptr,
                        taaDepth.singleSampleSrv,
                        nullptr,
                        nullptr,
                    };
                    ctx->IASetInputLayout(nullptr);
                    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    ctx->VSSetShader(g_Runtime.vs.Get(), nullptr, 0);
                    ctx->PSSetShader(g_Runtime.psTaaResolve.Get(), nullptr, 0);
                    ctx->GSSetShader(nullptr, nullptr, 0);
                    ctx->HSSetShader(nullptr, nullptr, 0);
                    ctx->DSSetShader(nullptr, nullptr, 0);
                    ctx->PSSetConstantBuffers(0, 2, cbufs);
                    ctx->PSSetSamplers(0, 1, &sam);
                    ctx->PSSetShaderResources(0, 6, srvs);
                    ctx->Draw(3, 0);

                    // Sharpen the new history onto the display target.
                    ctx->PSSetShaderResources(0, 6, nullSrvs);
                    ID3D11RenderTargetView* displayRtv = g_OrigRtv.Get();
                    ctx->OMSetRenderTargets(1, &displayRtv, nullptr);
                    ID3D11ShaderResourceView* resolvedSrv = g_Runtime.taaHistSrv[currTaa].Get();
                    ctx->PSSetShaderResources(1, 1, &resolvedSrv);
                    ctx->PSSetShader(g_Runtime.psTaaSharpen.Get(), nullptr, 0);
                    ctx->Draw(3, 0);

                    ctx->PSSetShaderResources(0, 6, nullSrvs);
                    ctx->OMSetRenderTargets(0, nullptr, nullptr);

                    std::memcpy(g_Runtime.prevViewProj, currVP, sizeof(currVP));
                    g_Runtime.hasPrevViewProj = true;
                    g_Runtime.taaHistIdx = currTaa;
                    g_Runtime.taaValid = true;

                    // This frame's offset ends here: later draws are not resolved.
                    if (g_TaaJitterCamera == taaCam.cameraIdentity)
                        SetCameraFrustumOffset(taaCam.cameraIdentity, 0.0f, 0.0f);
                    g_TaaJitterCamera = 0;
                    // Next frame's sub-pixel jitter: Halton(2,3), 8 phases, +-0.5 px.
                    // Ogre shifts NDC by offset * P00 / focalLength.
                    const float focal = CameraFocalLength(taaCam.cameraIdentity);
                    if (focal > 0.0f && taaCam.projection[0] != 0.0f && taaCam.projection[5] != 0.0f)
                    {
                        g_TaaJitterPhase = (g_TaaJitterPhase % 8u) + 1u;
                        const float jx = Halton(g_TaaJitterPhase, 2) - 0.5f;
                        const float jy = Halton(g_TaaJitterPhase, 3) - 0.5f;
                        const float ndcX = 2.0f * jx / static_cast<float>(g_Runtime.width);
                        const float ndcY = 2.0f * jy / static_cast<float>(g_Runtime.height);
                        g_TaaJitterPendingX = ndcX * focal / taaCam.projection[0];
                        g_TaaJitterPendingY = ndcY * focal / taaCam.projection[5];
                        g_TaaJitterPendingCamera = taaCam.cameraIdentity;
                    }

                    if (!g_LoggedTaa)
                    {
                        g_LoggedTaa = true;
                        LogShimA(LogLevel::Info, kComponent,
                            "[HDR] TemporalAA active %ux%u (camera-reprojected, FP16 Catmull-Rom history, YCoCg clamp, CAS sharpen 0.22, mip bias -0.5)",
                            g_Runtime.width, g_Runtime.height);
                    }
                }
            }

            // [Graphics] HdrOutput (#1481): hand the linear inputs of the tonemap
            // to the display-output pass, unless the tonemap draw already wrote
            // the map. Returns at once unless HDR10 is live; saves and restores
            // the state it touches.
            if (!hdrMapWritten)
                Dx11HdrOutputSubmitScene(ctx, g_OrigRtv.Get(), g_Runtime.hdrSrv.Get(), g_Runtime.bloom[0].srv.Get(),
                g_Runtime.width, g_Runtime.height, g_BloomStrength, g_Exposure);

            // Restore original RTV + DSV so Ogre renders HUD/overlays cleanly on top.
            ID3D11RenderTargetView* origRtv = g_OrigRtv.Get();
            ctx->OMSetRenderTargets(1, &origRtv, g_OrigDsv.Get());
            g_OrigRtv.Reset();
            g_OrigDsv.Reset();
        }

        class HdrQueueListener
        {
        public:
            virtual ~HdrQueueListener() = default;
            virtual void preRenderQueues()
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                if (g_PassDepth < kMaxPassDepth)
                    g_PassStack[g_PassDepth] = g_InHdrPass;
                ++g_PassDepth;
                if (g_PassDepth == 1)
                {
                    g_MainSceneActive = false;
                    g_HdrEnteredThisFrame = false;
                    unsigned long frame = 0;
                    if (IsMainScenePassGuarded(frame) && frame != g_SceneFrame)
                    {
                        g_SceneFrame = frame;
                        g_MainSceneActive = true;
                    }
                }
            }
            virtual void postRenderQueues()
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                if (g_PassDepth == 1)
                {
                    if (g_InHdrPass)
                        ResolveAndTonemapHdr();
                    g_MainSceneActive = false;
                }
                if (g_PassDepth > 0)
                    --g_PassDepth;
            }
            virtual void renderQueueStarted(std::uint8_t queueGroupId, const std::string&, bool&)
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                if (g_PassDepth == 1 && g_MainSceneActive && !g_HdrEnteredThisFrame &&
                    queueGroupId >= kFirstHdrWorldGroup && queueGroupId < kFirstScreenSpaceGroup)
                {
                    g_HdrEnteredThisFrame = true;
                    BeginHdrScenePass();
                }
                else if (g_PassDepth == 1 && g_InHdrPass && queueGroupId >= kFirstScreenSpaceGroup)
                {
                    ResolveAndTonemapHdr();
                }
                else if (g_PassDepth == 1 && g_InHdrPass && queueGroupId >= kSpriteGroup)
                {
                    SnapshotBeforeSprites();
                }
            }
            virtual void renderQueueEnded(std::uint8_t, const std::string&, bool&) {}
        };

        HdrQueueListener g_Listener;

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
        void ReadHdrSun(bool& outSun, bool& outShafts, bool& outAutoExposure, bool& outHeat, bool& outTaa)
        {
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            outSun = DiagnosticSwitch::IniBool(kIniSection, kIniSunKey, false, iniPath.c_str());
            outShafts = DiagnosticSwitch::IniBool(kIniSection, kIniShaftsKey, false, iniPath.c_str());
            outHeat = DiagnosticSwitch::IniBool(kIniSection, kIniHeatKey, false, iniPath.c_str());
            outAutoExposure = DiagnosticSwitch::Requested(kEnvAutoExposureSwitch, kIniSection, kIniAutoExposureKey);
            // [Graphics] AntiAliasing, when set, decides TAA; Auto keeps the key.
            std::string aaMode;
            const AntiAliasing::Mode aa = TryGetUserConfigString("Graphics", "AntiAliasing", aaMode)
                ? AntiAliasing::ParseMode(aaMode) : AntiAliasing::Mode::Auto;
            outTaa = AntiAliasing::TaaEnabled(aa, DiagnosticSwitch::Requested(kEnvTaaSwitch, kIniSection, kIniTaaKey));
        }

        bool ReadCullFade()
        {
            return DiagnosticSwitch::Requested(kEnvCullFadeSwitch, kIniSection, kIniCullFadeKey);
        }

        void ReadSkyHaze(bool& outEnabled, float& outSinHigh)
        {
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            outEnabled = DiagnosticSwitch::Requested(kEnvSkyHazeSwitch, kIniSection, kIniSkyHazeKey);
            float deg = kDefaultSkyHazeHeightDeg;
            char buf[64] = {};
            if (GetPrivateProfileStringA(kIniSection, kIniSkyHazeHeightKey, "", buf, sizeof(buf), iniPath.c_str()) > 0)
            {
                const float v = std::strtof(buf, nullptr);
                if (std::isfinite(v))
                    deg = (std::clamp)(v, 2.0f, 45.0f);
            }
            outSinHigh = std::sin(deg * 3.14159265f / 180.0f);
        }

        void ReadHdrConfig(bool& outRequested, float& outBloom, float& outExposure)
        {
            outRequested = DiagnosticSwitch::Requested(kEnvSwitch, kIniSection, kIniKey);
            outBloom = kDefaultBloomStrength;
            outExposure = kDefaultExposure;
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            char buf[64] = {};
            if (GetPrivateProfileStringA(kIniSection, kIniBloomKey, "", buf, sizeof(buf), iniPath.c_str()) > 0)
            {
                const float v = std::strtof(buf, nullptr);
                if (std::isfinite(v))
                    outBloom = (std::clamp)(v, 0.0f, 2.0f);
            }
            buf[0] = 0;
            if (GetPrivateProfileStringA(kIniSection, kIniExposureKey, "", buf, sizeof(buf), iniPath.c_str()) > 0)
            {
                const float v = std::strtof(buf, nullptr);
                if (std::isfinite(v))
                    outExposure = (std::clamp)(v, 0.25f, 4.0f);
            }
        }
    }

    void InitializeDx11HdrPipeline()
    {
        bool requested = false;
        float bloom = kDefaultBloomStrength;
        float exposure = kDefaultExposure;
        ReadHdrConfig(requested, bloom, exposure);
        bool sun = false, shafts = false, autoExp = false, heat = false, taa = false;
        ReadHdrSun(sun, shafts, autoExp, heat, taa);
        bool skyHaze = false;
        float skyHazeSin = 0.0f;
        ReadSkyHaze(skyHaze, skyHazeSin);
        const bool cullFade = ReadCullFade();
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_BloomStrength = bloom;
            g_Exposure = exposure;
            g_SunEnabled = sun;
            g_ShaftsEnabled = shafts;
            g_HeatEnabled = heat;
            g_AutoExposureEnabled = autoExp;
            g_TaaEnabled = taa;
            g_SkyHazeEnabled = skyHaze;
            g_SkyHazeSinHigh = skyHazeSin;
            g_CullFadeEnabled = cullFade;
        }
        g_Requested.store(requested, std::memory_order_release);
        if (requested)
        {
            LogShimA(LogLevel::Info, kComponent,
                "[HDR] HdrPipeline requested (bloom=%.2f exposure=%.2f autoExp=%d taa=%d sun=%d lightShafts=%d heatHaze=%d); waits for DX11 Enhanced",
                bloom, exposure, autoExp ? 1 : 0, taa ? 1 : 0, sun ? 1 : 0, shafts ? 1 : 0, heat ? 1 : 0);
        }
    }

    namespace
    {
        // Issue #1697: the sniper scope screen samples SniperTex (sRGB, filled
        // by its own camera outside the HDR pass) through the stock unlit
        // simple_one_texF, so the HDR composite encoded it a second time and
        // the picture came out pale. Rebind those passes to an HDR-aware twin
        // that decodes to linear while t30 carries the HDR flag and is a plain
        // passthrough otherwise (so it never needs undoing).
        namespace ScopeHdrDecode
        {
            struct Shared { void* rep = nullptr; void* info = nullptr; };
            static_assert(sizeof(Shared) == 8, "released Ogre SharedPtr ABI");
            using GetManager = void*(__cdecl*)();
            using GetMaterial = Shared*(__thiscall*)(void*, Shared*, const std::string&, const std::string&);
            using GetCount = unsigned short(__thiscall*)(const void*);
            using GetIndexed = void*(__thiscall*)(void*, unsigned short);
            using GetName = const std::string&(__thiscall*)(const void*);
            using SetProgram = void(__thiscall*)(void*, const std::string&, bool);
            using Exists = bool(__thiscall*)(void*, const std::string&);
            using InfoDtor = void(__thiscall*)(void*, unsigned);
            using Free = void(__cdecl*)(void*);

            constexpr char kProgram[] = "OSE_HdrDecode_SimpleOneTex_fragment";
            // Material, and the stock fragment program it must still carry.
            constexpr const char* kTargets[][2] = {
                { "scope", "simple_one_texF" },
            };

            struct Api
            {
                GetManager materialManager = nullptr, programManager = nullptr;
                GetMaterial getByName = nullptr;
                Exists exists = nullptr;
                GetCount numTechniques = nullptr, numPasses = nullptr;
                GetIndexed technique = nullptr, pass = nullptr;
                GetName fragment = nullptr;
                SetProgram setFragment = nullptr;
                Free free = nullptr;
            } g_api;
            enum class State { Unbound, Ready, Unavailable } g_state = State::Unbound;

            template<class T> T Export(const char* name) { return reinterpret_cast<T>(OgreRuntime::ResolveExport(name)); }

            bool Bind()
            {
                if (g_state != State::Unbound)
                    return g_state == State::Ready;
                if (!OgreRuntime::IsLoaded())
                    return false;
                g_state = State::Unavailable;
                g_api.materialManager = Export<GetManager>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
                g_api.programManager = Export<GetManager>("?getSingletonPtr@HighLevelGpuProgramManager@Ogre@@SAPAV12@XZ");
                g_api.getByName = Export<GetMaterial>("?getByName@MaterialManager@Ogre@@QAE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
                g_api.exists = Export<Exists>("?resourceExists@ResourceManager@Ogre@@UAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                g_api.numTechniques = Export<GetCount>("?getNumTechniques@Material@Ogre@@QBEGXZ");
                g_api.numPasses = Export<GetCount>("?getNumPasses@Technique@Ogre@@QBEGXZ");
                g_api.technique = Export<GetIndexed>("?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z");
                g_api.pass = Export<GetIndexed>("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z");
                g_api.fragment = Export<GetName>("?getFragmentProgramName@Pass@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                g_api.setFragment = Export<SetProgram>("?setFragmentProgram@Pass@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z");
                g_api.free = Export<Free>("?deallocateBytes@StdAllocPolicy@Ogre@@SAXPAX@Z");
                if (!g_api.materialManager || !g_api.programManager || !g_api.getByName || !g_api.exists ||
                    !g_api.numTechniques || !g_api.numPasses || !g_api.technique || !g_api.pass ||
                    !g_api.fragment || !g_api.setFragment || !g_api.free)
                {
                    LogShimA(LogLevel::Warn, kComponent, "[HDR] scope decode: Ogre API unavailable; scope stays stock");
                    return false;
                }
                g_state = State::Ready;
                return true;
            }

            // Same release as menu_theme.cpp: use count at SharedPtrInfo+0x14.
            void Release(Shared& p)
            {
                if (p.rep && p.info)
                {
                    volatile LONG* count = reinterpret_cast<volatile LONG*>(static_cast<uint8_t*>(p.info) + 0x14);
                    if (InterlockedDecrement(count) == 0)
                    {
                        reinterpret_cast<InfoDtor>((*static_cast<void***>(p.info))[0])(p.info, 0);
                        g_api.free(p.info);
                    }
                }
                p = {};
            }

            // Returns passes rebound. Material::getByName finds declared
            // materials whether or not they are loaded; a missing one is null.
            int Apply(const char* materialName, const char* stockFragment)
            {
                static const std::string group("Autodetect");
                int rebound = 0;
                Shared material;
                try
                {
                    void* manager = g_api.materialManager();
                    if (manager)
                        g_api.getByName(manager, &material, std::string(materialName), group);
                    if (material.rep)
                    {
                        const unsigned short techniques = g_api.numTechniques(material.rep);
                        for (unsigned short t = 0; t < techniques && t < 8; ++t)
                        {
                            void* technique = g_api.technique(material.rep, t);
                            const unsigned short passes = technique ? g_api.numPasses(technique) : 0;
                            for (unsigned short p = 0; p < passes && p < 8; ++p)
                            {
                                void* pass = g_api.pass(technique, p);
                                if (pass && g_api.fragment(pass) == stockFragment)
                                {
                                    g_api.setFragment(pass, kProgram, true);
                                    ++rebound;
                                }
                            }
                        }
                    }
                }
                catch (...)
                {
                    rebound = -1;
                }
                Release(material);
                return rebound;
            }

            bool ApplyGuarded(const char* materialName, const char* stockFragment, int& rebound) noexcept
            {
                __try { rebound = Apply(materialName, stockFragment); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool ProgramExists()
            {
                void* manager = g_api.programManager();
                return manager && g_api.exists(manager, std::string(kProgram));
            }

            // The std::string lives in ProgramExists: __try cannot share a
            // frame with objects that need unwinding (C2712).
            bool ProgramPresent() noexcept
            {
                __try { return ProgramExists(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }
        }
    }

    // Runs after Ogre's initialiseResourceGroup returns (ogre_render_profile.cpp),
    // when material scripts have just been parsed: the first call after the
    // Enhanced programs load, and any reparse that put the stock program
    // back, both get the rebind. Idempotent: only a pass still on the stock
    // program is touched. CR's CR_scope decodes in its own shader. Not gated
    // on HdrPipeline: the twin decodes only while t30 carries the HDR flag, so
    // it is a passthrough with HDR off and an Options toggle needs no reparse.
    void Dx11HdrScopeDecodeAfterResourceGroup(const std::string& group)
    {
        using namespace ScopeHdrDecode;
        if (g_Shutdown.load(std::memory_order_acquire) || !ProfileIsEnhanced())
            return;
        if (!Bind())
            return;
        if (!ProgramPresent())
        {
            // Groups parsed before Modable come before the Enhanced programs
            // load (EnsureEnhancedResourceGroup), so only Modable proves absence.
            static bool s_loggedAbsent = false;
            if (!s_loggedAbsent && group == "Modable")
            {
                s_loggedAbsent = true;
                LogShimA(LogLevel::Warn, kComponent, "[HDR] scope decode: %s not loaded (stale renderer resources?); scope stays stock", kProgram);
            }
            return;
        }
        constexpr size_t kTargetCount = sizeof(kTargets) / sizeof(kTargets[0]);
        static bool s_failLogged[kTargetCount] = {};
        for (size_t i = 0; i < kTargetCount; ++i)
        {
            const auto& target = kTargets[i];
            int rebound = 0;
            if (!ApplyGuarded(target[0], target[1], rebound))
                rebound = -1;
            if (rebound > 0)
                LogShimA(LogLevel::Info, kComponent, "[HDR] scope decode: material '%s' rebound (%d pass(es)) -> %s",
                    target[0], rebound, kProgram);
            else if (rebound < 0 && !s_failLogged[i])
            {
                // Logged once per material; the 60-frame recheck keeps retrying quietly.
                s_failLogged[i] = true;
                LogShimA(LogLevel::Warn, kComponent, "[HDR] scope decode: material '%s' rebind failed; scope stays stock",
                    target[0]);
            }
        }
    }

    void ReloadDx11HdrPipelineConfig()
    {
        bool requested = false;
        float bloom = kDefaultBloomStrength;
        float exposure = kDefaultExposure;
        ReadHdrConfig(requested, bloom, exposure);
        bool sun = false, shafts = false, autoExp = false, heat = false, taa = false;
        ReadHdrSun(sun, shafts, autoExp, heat, taa);
        bool skyHaze = false;
        float skyHazeSin = 0.0f;
        ReadSkyHaze(skyHaze, skyHazeSin);
        const bool cullFade = ReadCullFade();
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_BloomStrength = bloom;
            g_Exposure = exposure;
            g_SunEnabled = sun;
            g_ShaftsEnabled = shafts;
            g_HeatEnabled = heat;
            g_AutoExposureEnabled = autoExp;
            g_TaaEnabled = taa;
            g_SkyHazeEnabled = skyHaze;
            g_SkyHazeSinHigh = skyHazeSin;
            g_CullFadeEnabled = cullFade;
            if (!autoExp)
                g_Runtime.exposureValid = false;
            if (!taa)
            {
                g_Runtime.taaValid = false;
                g_Runtime.hasPrevViewProj = false;
            }
        }
        g_Requested.store(requested, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent,
            "[HDR] options: HdrPipeline %s (bloom=%.2f exposure=%.2f autoExp=%d taa=%d sun=%d lightShafts=%d heatHaze=%d)",
            requested ? "on" : "off", bloom, exposure, autoExp ? 1 : 0, taa ? 1 : 0, sun ? 1 : 0, shafts ? 1 : 0, heat ? 1 : 0);
    }

    void Dx11HdrPipelineRenderFrameTick()
    {
        if (!g_Requested.load(std::memory_order_acquire) || g_Shutdown.load(std::memory_order_acquire) || g_ListenerFailed)
            return;
        if (g_RegisteredSceneManager)
            return;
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
            LogShimA(LogLevel::Warn, kComponent, "[HDR] addRenderQueueListener faulted; staying on LDR");
            return;
        }
        g_RegisteredSceneManager = sm;
    }

    void ResolveDx11HdrPipelineAtSceneBoundary()
    {
        if (!g_InHdrPassAtomic.load(std::memory_order_acquire))
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_PassDepth == 1 && g_InHdrPass && !g_ResolvedThisFrame)
            ResolveAndTonemapHdr();
    }

    void ShutdownDx11HdrPipeline()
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
        g_OrigRtv.Reset();
        g_OrigDsv.Reset();
        g_InHdrPass = false;
        g_InHdrPassAtomic.store(false, std::memory_order_release);
        g_Runtime.Reset();
        g_Compile = nullptr;
        if (g_CompilerModule)
        {
            FreeLibrary(g_CompilerModule);
            g_CompilerModule = nullptr;
        }
    }
}
