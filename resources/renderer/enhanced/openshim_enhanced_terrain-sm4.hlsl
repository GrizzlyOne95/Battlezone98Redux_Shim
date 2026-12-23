#include "openshim_surface_reactions.hlsl"

// World position for the mod-driven surface layers (shape mask, snow, dust,
// wash, rain, ice). The mod sends the camera position in simulation space
// (surfaceCamera: x right, y up, z north), and its shape-mask and wash data
// are simulation space too. Redux's Ogre world is recentred per map and
// mirrors Z, so take the camera-relative offset (w = 0, no view translation),
// mirror Z and add the camera. With no camera sent, keep the render-space
// position. ose_surface_z gives the matching Z sign for directions.
float3 ose_surface_world(float4x4 invView, float3 viewPos, float3 simCamera)
{
    if (any(simCamera != 0.0))
    {
        float3 r = mul(invView, float4(viewPos, 0.0)).xyz;
        return float3(r.x, r.y, -r.z) + simCamera;
    }
    return mul(invView, float4(viewPos, 1.0)).xyz;
}
float ose_surface_z(float3 simCamera) { return any(simCamera != 0.0) ? -1.0 : 1.0; }
// DX11 SM4 terrain shader path for the OpenShim canonical Enhanced renderer.
// Enhanced mode uses the experimental legacy-compatible GGX direct-lighting model.
// IBL_ENABLED layers static split-sum image-based lighting onto that DX11 path.
// Keep shared PBR helpers synchronized with openshim_enhanced_base-sm4.hlsl.

// Force OG retro mode to ignore modern map contributions even if a program
// variant accidentally leaves those feature defines enabled.

// Compile-time atmosphere diagnostics. Runtime builds leave this disabled.
// 0 = normal rendering, 1 = total fog, 2 = height contribution,
// 3 = sun scattering, 4 = resolved atmosphere colour.
#ifndef OSE_ATMOS_DEBUG_MODE
#define OSE_ATMOS_DEBUG_MODE 0
#endif

// -----------------------------------------------------------------------------
// Stage A linear-light experiment (DX11 Enhanced only)
// -----------------------------------------------------------------------------
// Keep this block synchronized with openshim_enhanced_base-sm4.hlsl.
//
// 0 = unchanged baseline. This is the default and the compatibility path.
// 1 = experimental. Artist-authored COLOR textures are decoded sRGB -> linear at
//     the sample, the existing Enhanced lighting/GGX/IBL/emissive/atmosphere
//     maths run on those linear values, and the final RGB is encoded
//     linear -> sRGB exactly once before it reaches the ordinary UNORM target.
//
// The runtime DX11 capture recorded an R8G8B8A8_UNORM swapchain/backbuffer, no
// _SRGB resource/SRV/RTV anywhere in the pipeline, and Ogre reporting
// "sRGB Gamma Conversion = No". Nothing in the hardware path performs either
// conversion for us, so Stage A does both explicitly in the shader.
//
// Terrain detail is deliberately excluded from the decode list; see the detail
// sampling site below. See Docs/DX11_COLOR_SPACE_AUDIT.md.
#ifndef OSE_LINEAR_LIGHT
#define OSE_LINEAR_LIGHT 0
#endif

// Stage A is scoped to the Enhanced per-pixel path only. The decode and the
// single final encode must bracket exactly the same region, otherwise a variant
// could linearize its albedo and then never re-encode it. Vertex-lighting
// delegates, Retro, Default and the DX9/GL paths therefore never see a transfer
// function.
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING) \
 && !defined(OG_RETRO_MODE) && !defined(RETRO_UNLIT_MODE) \
 && (OSE_LINEAR_LIGHT != 0)
#define OSE_LINEAR_LIGHT_ACTIVE 1
#else
#define OSE_LINEAR_LIGHT_ACTIVE 0
#endif

// -----------------------------------------------------------------------------
// Terrain-normal diagnostics (DX11 SM4 test permutations only)
// -----------------------------------------------------------------------------
// Production defaults preserve BZR's full-RGB tangent normal convention.
// Override these from a temporary .program preprocessor_defines entry while
// diagnosing a map, then restore all four to zero for normal play.
//
// OSE_TERRAIN_NORMAL_UNPACK_MODE:
//   0 = RGB -> XYZ (stock BZR/CR convention)
//   1 = RG  -> XY, reconstruct +Z (BC5-style diagnostic)
//   2 = AG  -> XY, reconstruct +Z (DXT5nm-style diagnostic)
// OSE_TERRAIN_NORMAL_FLIP_GREEN:
//   0 = preserve Y; 1 = negate tangent-space Y
// OSE_TERRAIN_NORMAL_BASIS_MODE:
//   0 = stock derivative/vertex TBN
//   1 = normalize each TBN axis independently
//   2 = orthonormalize derivative TBN while preserving handedness
//   3 = geometry normal only (sample still occurs; bypass map and TBN result)
//   4 = treat tangent normal as a view-space normal (bypass TBN only)
// OSE_TERRAIN_NORMAL_DEBUG_MODE:
//   0 = normal rendering
//   1 = raw sampled RGB
//   2 = raw sampled alpha (grayscale)
//   3 = unpacked tangent-space normal, remapped to [0,1]
//   4 = final post-TBN lighting-space normal, remapped to [0,1]
//   5 = first-light NdotL (grayscale)
//   6 = geometry normal, remapped to [0,1]
//   7 = normalized TBN tangent axis, remapped to [0,1]
//   8 = normalized TBN bitangent axis, remapped to [0,1]
//   9 = TBN pairwise orthogonality error (RGB; black is ideal)
//  10 = T length, B length, normalized-basis determinant (RGB; white is ideal)
//  11 = mapped-normal deviation from geometry normal (grayscale)
#ifndef OSE_TERRAIN_NORMAL_UNPACK_MODE
#define OSE_TERRAIN_NORMAL_UNPACK_MODE 0
#endif
#ifndef OSE_TERRAIN_NORMAL_FLIP_GREEN
#define OSE_TERRAIN_NORMAL_FLIP_GREEN 0
#endif
#ifndef OSE_TERRAIN_NORMAL_BASIS_MODE
#define OSE_TERRAIN_NORMAL_BASIS_MODE 0
#endif
#ifndef OSE_TERRAIN_NORMAL_DEBUG_MODE
#define OSE_TERRAIN_NORMAL_DEBUG_MODE 0
#endif

// -----------------------------------------------------------------------------
// Radial smooth fog (DX11 Enhanced only)
// -----------------------------------------------------------------------------
// Keep this block synchronized with openshim_enhanced_base-sm4.hlsl.
//
// 0 = unchanged baseline: the exponential optical-depth model.
// 1 = the fog factor is derived from true radial view-space distance with a
//     Hermite (smoothstep) falloff between the authored fog start and end.
//
// This changes only how the fog *factor* is computed. The authored fog start,
// end and colour keep their existing meanings, the height and horizon density
// modulation still applies, and every other part of the Phase 3 atmosphere -
// sun scattering, aerial desaturation, emissive transmission - is untouched.
//
// Two things are wrong with the baseline curve. It reaches only ~0.93 at the
// authored fog end and then keeps thickening past it, so "end" is not actually
// where fog becomes opaque; and because opticalDepth grows quadratically the
// approach to full fog is slow and the far field stays milky rather than
// resolving. Smoothstep pins the curve to 0 at fogStart and exactly 1 at
// fogEnd, with zero first derivative at both, which is the same shape BZCC
// uses and is what removes the visible banding at the fog onset.
#ifndef OSE_RADIAL_FOG
#define OSE_RADIAL_FOG 0
#endif

// DX11 Enhanced PSSM v2. Keep this block synchronized with openshim_enhanced_base-sm4.hlsl.
#ifndef OSE_ENHANCED_PSSM_V2
#define OSE_ENHANCED_PSSM_V2 0
#endif

#if defined(ENHANCED_MODE) && defined(SHADOWRECEIVER) \
 && defined(PSSM_ENABLED) && (OSE_ENHANCED_PSSM_V2 != 0)
#define OSE_ENHANCED_PSSM_V2_ACTIVE 1
#else
#define OSE_ENHANCED_PSSM_V2_ACTIVE 0
#endif

#define OSE_PSSM_CASCADE_BLEND_HALF_WIDTH 1.0
#define OSE_PSSM_FAR_FADE_WIDTH 24.0
#define OSE_PSSM_NORMAL_OFFSET_BASE 0.04
#define OSE_PSSM_NORMAL_OFFSET_PER_DEPTH 0.0002
#define OSE_PSSM_NORMAL_OFFSET_MAX 0.10

// Scoped exactly like Stage A: the Enhanced per-pixel path only. The legacy
// fog in the #else branch of the fragment shaders is depth-based and stays
// that way, so Default, Retro, vertex-lighting delegates and the DX9/GL paths
// cannot acquire radial fog.
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING) \
 && !defined(OG_RETRO_MODE) && !defined(RETRO_UNLIT_MODE) \
 && (OSE_RADIAL_FOG != 0)
#define OSE_RADIAL_FOG_ACTIVE 1
#else
#define OSE_RADIAL_FOG_ACTIVE 0
#endif

#if defined(OG_RETRO_MODE)
#undef NORMALMAP_ENABLED
#undef SPECULARMAP_ENABLED
#undef SPECULAR_ENABLED
#undef EMISSIVEMAP_ENABLED
#undef IBL_ENABLED
#endif

// IBL is intentionally an Enhanced DX11 extension, never a standalone mode.
#if defined(IBL_ENABLED) && !defined(ENHANCED_MODE)
#undef IBL_ENABLED
#endif

#if defined(SHADOWRECEIVER)
// -----------------------------------------------------------------------------
// Shadow depth bias
// -----------------------------------------------------------------------------
// The caster writes raw post-projection depth and this receiver compared it raw,
// with no constant bias, no slope-scaled term and no normal offset. A surface
// then shadows itself wherever its own interpolated depth quantises to just
// behind the depth stored in the map.
//
// The error scales with how far the receiver's depth travels across one shadow
// texel, which is proportional to tan(angle between the surface normal and the
// light). Hence a constant floor plus a slope-scaled term. tan grows without
// bound at grazing incidence, so the slope is clamped -- unclamped it produces
// the opposite artefact, shadows visibly detaching from their casters.
//
// These are in post-projection depth units, where the whole cascade spans
// 0..1, so they are deliberately small. NOT VALIDATED IN GAME: this profile
// runs the 'high-noshadow' viewport scheme, so PCF_Filter never executes and
// there was no acne to photograph. Treat the defaults as a starting point --
// raise OSE_SHADOW_CONSTANT_BIAS if acne survives, lower it if shadows detach
// from their casters near contact points.
static const float OSE_SHADOW_CONSTANT_BIAS = 0.0015;
static const float OSE_SHADOW_SLOPE_BIAS    = 0.0035;
static const float OSE_SHADOW_MAX_SLOPE     = 4.0;

// NdotL is the geometric surface-to-light cosine, not the normal-mapped one:
// biasing by a perturbed normal would make the bias vary with texture detail
// and reintroduce acne along normal-map edges.
float shadow_depth_bias(float NdotL)
{
    float cosine = max(NdotL, 0.05);
    float slope  = sqrt(saturate(1.0 - cosine * cosine)) / cosine;
    return OSE_SHADOW_CONSTANT_BIAS
         + OSE_SHADOW_SLOPE_BIAS * min(slope, OSE_SHADOW_MAX_SLOPE);
}

#if OSE_ENHANCED_PSSM_V2_ACTIVE
// Hardware comparison sampler (s15) + magic flag (t31) bound by OpenShim
// (dx11_enhanced_shadow_pcf.cpp) during the DX11 Enhanced scene pass.
// Unbound t31 reads 0, failing closed to the manual 9-tap PCF kernel below.
#define OSE_SHADOW_CMP_MAGIC 4097.5
Texture2D<float> oseShadowCmpFlag : register(t31);
SamplerComparisonState oseShadowCmpSam : register(s15);

float PCF_VogelDiskCmp(
    in Texture2D map,
    in float2 uv,
    in float ref,
    in float2 invMapSize,
    in float2 screenPos)
{
    float angle = 6.2831853 * frac(52.9829189 * frac(dot(screenPos, float2(0.06711056, 0.00583715))));
    float sum = 0.0;
    [unroll] for (int i = 0; i < 8; ++i)
    {
        float r = sqrt((float(i) + 0.5) * 0.125) * 1.85;
        float theta = float(i) * 2.39996323 + angle;
        float2 offset = float2(cos(theta), sin(theta)) * (r * invMapSize);
        sum += map.SampleCmpLevelZero(oseShadowCmpSam, uv + offset, ref);
    }
    return sum * 0.125;
}

// One bilinear-weighted depth comparison, done by hand: the four texels around
// uv are compared (lit when ref <= stored, as in the legacy filter) and the
// results are blended. Used as the fail-closed fallback when s15/t31 are not bound.
float PCF_CompareBilinear(
    in Texture2D map,
    in SamplerState sam,
    in float2 uv,
    in float ref,
    in float2 invMapSize)
{
    float2 p = uv / invMapSize - 0.5;
    float2 c = floor(p);
    float2 f = p - c;
    float2 t = (c + 0.5) * invMapSize;
    float s00 = step(ref, map.SampleLevel(sam, t, 0).x);
    float s10 = step(ref, map.SampleLevel(sam, t + float2(invMapSize.x, 0.0), 0).x);
    float s01 = step(ref, map.SampleLevel(sam, t + float2(0.0, invMapSize.y), 0).x);
    float s11 = step(ref, map.SampleLevel(sam, t + invMapSize, 0).x);
    return lerp(lerp(s00, s10, f.x), lerp(s01, s11, f.x), f.y);
}

float PCF_Filter(
    in Texture2D map,
    in SamplerState sam,
    in float4 uv,
    in float2 invMapSize,
    in float depthBias,
    in float2 screenPos)
{
    if (abs(uv.w) <= 1e-6)
        return 1.0;

    uv.xyz *= rcp(uv.w);
    // Bias after the perspective divide, so it is applied in the same
    // normalised depth space the shadow map stores.
    uv.z = min(uv.z - depthBias, 1.0);
    invMapSize = max(invMapSize, float2(1e-8, 1e-8));

#if defined(PCF_SIZE) && PCF_SIZE == 1
    return step(uv.z, map.SampleLevel(sam, uv.xy, 0).x);
#else
    [branch] if (abs(oseShadowCmpFlag.Load(int3(0, 0, 0)) - OSE_SHADOW_CMP_MAGIC) <= 0.01)
    {
        return PCF_VogelDiskCmp(map, uv.xy, uv.z, invMapSize, screenPos);
    }
#if defined(PCF_SIZE) && PCF_SIZE < 4
    // At PCF_SIZE=3, these nine depths are shared by the four bilinear taps.
    // Loading the union once preserves their weighting without duplicate reads.
    float2 pixel = uv.xy / invMapSize - float2(float(PCF_SIZE - 1) * 0.5, float(PCF_SIZE - 1) * 0.5);
    float2 c = floor(pixel);
    float2 f = frac(pixel);

    float kernel[PCF_SIZE * PCF_SIZE];
    {
        [unroll] for (int y = 0; y < PCF_SIZE; ++y)
        {
            [unroll] for (int x = 0; x < PCF_SIZE; ++x)
            {
                int i = y * PCF_SIZE + x;
                float2 sampleUv = (c + float2(x, y) + 0.5) * invMapSize;
                kernel[i] = step(uv.z, map.SampleLevel(sam, sampleUv, 0).x);
            }
        }
    }

    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    {
        [unroll] for (int y = 0; y < PCF_SIZE - 1; ++y)
        {
            [unroll] for (int x = 0; x < PCF_SIZE - 1; ++x)
            {
                int i = y * PCF_SIZE + x;
                sum += float4(kernel[i], kernel[i + 1], kernel[i + PCF_SIZE], kernel[i + PCF_SIZE + 1]);
            }
        }
    }

    return lerp(lerp(sum.x, sum.y, f.x), lerp(sum.z, sum.w, f.x), f.y)
        / float((PCF_SIZE - 1) * (PCF_SIZE - 1));
#else
    float2 halfTexel = invMapSize * 0.5;
    float result = 0.0;
    result += PCF_CompareBilinear(map, sam, uv.xy + float2(-halfTexel.x, -halfTexel.y), uv.z, invMapSize);
    result += PCF_CompareBilinear(map, sam, uv.xy + float2( halfTexel.x, -halfTexel.y), uv.z, invMapSize);
    result += PCF_CompareBilinear(map, sam, uv.xy + float2(-halfTexel.x,  halfTexel.y), uv.z, invMapSize);
    result += PCF_CompareBilinear(map, sam, uv.xy + float2( halfTexel.x,  halfTexel.y), uv.z, invMapSize);
    return result * 0.25;
#endif
#endif
}
#else
float PCF_Filter(
    in Texture2D map,
    in SamplerState sam,
    in float4 uv,
    in float2 invMapSize,
    in float depthBias)
{
    if (abs(uv.w) <= 1e-6)
        return 1.0;

    uv.xyz *= rcp(uv.w);
    uv.w = 1.0;
    uv.z = min(uv.z - depthBias, 1.0);
    invMapSize = max(invMapSize, float2(1e-8, 1e-8));

#if PCF_SIZE > 1
    float2 pixel = uv.xy / invMapSize - float2(float(PCF_SIZE - 1) * 0.5, float(PCF_SIZE - 1) * 0.5);
    float2 c = floor(pixel);
    float2 f = frac(pixel);

    float kernel[PCF_SIZE * PCF_SIZE];
    {
        [unroll] for (int y = 0; y < PCF_SIZE; ++y)
        {
            [unroll] for (int x = 0; x < PCF_SIZE; ++x)
            {
                int i = y * PCF_SIZE + x;
                kernel[i] = step(uv.z, map.SampleLevel(sam, (c + float2(x, y)) * invMapSize, 0).x);
            }
        }
    }

    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    {
        [unroll] for (int y = 0; y < PCF_SIZE - 1; ++y)
        {
            [unroll] for (int x = 0; x < PCF_SIZE - 1; ++x)
            {
                int i = y * PCF_SIZE + x;
                sum += float4(kernel[i], kernel[i + 1], kernel[i + PCF_SIZE], kernel[i + PCF_SIZE + 1]);
            }
        }
    }

    return lerp(lerp(sum.x, sum.y, f.x), lerp(sum.z, sum.w, f.x), f.y)
        / float((PCF_SIZE - 1) * (PCF_SIZE - 1));
#else
    return step(uv.z, map.SampleLevel(sam, uv.xy, 0).x);
#endif
}
#endif
#endif

#if defined(NORMALMAP_ENABLED) && !defined(VERTEX_TANGENTS)
float3x3 cotangent_frame(float3 N, float3 p, float2 uv)
{
    float3 dp1 = ddx(p);
    float3 dp2 = ddy(p);
    float2 duv1 = ddx(uv);
    float2 duv2 = ddy(uv);

    float3 dp2perp = cross(N, dp2);
    float3 dp1perp = cross(dp1, N);
    float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 B = dp2perp * duv1.y + dp1perp * duv2.y;

    float invmax = rsqrt(max(max(dot(T, T), dot(B, B)), 1e-20));
    T *= invmax;
    B *= invmax;

#if OSE_TERRAIN_NORMAL_BASIS_MODE == 1
    // The stock cotangent frame applies one common scale. This diagnostic
    // removes only the resulting T/B length imbalance without changing their
    // directions or handedness.
    T *= rsqrt(max(dot(T, T), 1e-20));
    B *= rsqrt(max(dot(B, B), 1e-20));
    N *= rsqrt(max(dot(N, N), 1e-20));
#elif OSE_TERRAIN_NORMAL_BASIS_MODE == 2
    // Gram-Schmidt the derivative tangent against the geometry normal, then
    // rebuild B while preserving the orientation of the original derivative B.
    // This is diagnostic-only until a live A/B proves the stock frame is bad.
    float3 sourceB = B;
    N *= rsqrt(max(dot(N, N), 1e-20));
    T -= N * dot(T, N);
    T *= rsqrt(max(dot(T, T), 1e-20));
    float3 orthogonalB = cross(T, N);
    float handedness = (dot(orthogonalB, sourceB) < 0.0) ? -1.0 : 1.0;
    B = orthogonalB * handedness;
    B *= rsqrt(max(dot(B, B), 1e-20));
#endif
    return float3x3(T, B, N);
}
#endif

float3 safe_normalize(float3 v)
{
    float lenSq = dot(v, v);
    return (lenSq > 1e-8) ? v * rsqrt(lenSq) : float3(0.0, 0.0, 0.0);
}

float luminance_legacy(float3 c)
{
    return dot(c, float3(0.299, 0.587, 0.114));
}

#if defined(OG_RETRO_MODE)
// Retro reproduces Battlezone 1.5's D3D terrain lighting, read from the 1.5.2
// decompile (ComputeNormal, BuildShadows, PrecomputeIllumination): a grey luma
// of max(N.L, 0) with cast shadows set to zero, then floored at inShadow
// (56/255). There is no ambient term, no detail texture and no colour. 1.5's
// light totals 1.0, which Redux splits into ambient + sun from the same TRN
// values, so that sum scales N.L and stock maps match exactly. The floor stays
// absolute, as it was in 1.5, so a darkened scene bottoms out at 56/255.
static const float OG15_LUMA_FLOOR = 56.0 / 255.0;

float3 og15_terrain_light(float3 ambient, float3 sun, float ndl, float castShadow)
{
    float total = min(luminance_legacy(ambient) + luminance_legacy(sun), 1.0);
    return saturate(max(total * max(ndl, 0.0) * castShadow, OG15_LUMA_FLOOR)).xxx;
}

// BZ 1.5 InitFogTable piecewise-linear FogBreak curve (0.5 = linear).
float og15_fog_factor(float linearFog, float fogBreak)
{
    float t = saturate(linearFog);
    float b = clamp(fogBreak, 0.01, 0.99);
    float k = b / (1.0 - b);
    return (t < b) ? (t / k) : ((t - (1.0 - 1.0 / k)) * k);
}
#endif

// -----------------------------------------------------------------------------
// Detail normals
// -----------------------------------------------------------------------------
// The terrain normal atlas is sampled at 1x UV across an entire map. A few
// metres from the ground it is magnified enormously and contributes no relief at
// all, which is why the near field reads smeared and flat while the mid-range --
// where the atlas still has texel density -- reads well. The detail map is
// already tiled at 8x and 32x for brightness, so deriving a normal from its
// luminance gradient puts high-frequency relief exactly where the atlas has
// none. Every shipped *_detail.dds is 2048x2048 DXT1, so one texel constant
// covers all of them and no new asset or material edit is needed.
//
// Luminance is a height PROXY, not a height map: on a photographic regolith scan
// that holds up at this scale, but a dark patch is not necessarily a pit, so the
// strengths are deliberately conservative. A negative strength inverts the
// relief (bumps become pits) if the interpretation reads backwards.
//
// No distance fade. Mip-mapping already collapses the gradient toward zero as
// the sampling footprint grows, which is the correct LOD behaviour and needs no
// help. A hand-rolled depth fade here would be a camera term on a surface
// normal, which is exactly what made the shading swim over static ground before.
static const float OSE_TERRAIN_DETAIL_TEXEL = 1.0 / 2048.0;
static const float OSE_TERRAIN_DETAIL_NORMAL_STRENGTH = 2.2;
// The 32x layer resolves finer features, so the same luminance delta implies a
// steeper slope; it is scaled back so the near field gains texture without the
// ground turning to gravel.
static const float OSE_TERRAIN_DETAIL_NORMAL_NEAR_SCALE = 0.55;
static const float OSE_TERRAIN_DETAIL_NEAR_FADE_START = 55.0;
static const float OSE_TERRAIN_DETAIL_NEAR_MAX_DEPTH = 90.0;
static const float OSE_TERRAIN_DETAIL_MID_FADE_START = 140.0;
static const float OSE_TERRAIN_DETAIL_MID_MAX_DEPTH = 220.0;

float2 detail_gradient_from_luminance(Texture2D tex, SamplerState sam,
                                      float2 uv, float2 uvDx, float2 uvDy,
                                      float strength)
{
    float2 e = float2(OSE_TERRAIN_DETAIL_TEXEL, 0.0);
    float hl = luminance_legacy(tex.SampleGrad(sam, uv - e.xy, uvDx, uvDy).xyz);
    float hr = luminance_legacy(tex.SampleGrad(sam, uv + e.xy, uvDx, uvDy).xyz);
    float hd = luminance_legacy(tex.SampleGrad(sam, uv - e.yx, uvDx, uvDy).xyz);
    float hu = luminance_legacy(tex.SampleGrad(sam, uv + e.yx, uvDx, uvDy).xyz);
    return float2((hl - hr) * strength, (hd - hu) * strength);
}

// Whiteout blending adds slopes (xy / z), so accumulate detail gradients and
// normalize only once instead of normalizing each detail layer and blend.
float3 blend_detail_gradients(float3 base, float2 gradient)
{
    return safe_normalize(float3(base.xy + gradient * base.z, base.z));
}

#if OSE_LINEAR_LIGHT_ACTIVE
// When [DX11Enhanced] HdrPipeline is active, OpenShim redirects the world pass
// to an FP16 HDR target and binds 8193.5 at t30 so shaders stay in linear HDR
// for Dual-Kawase bloom + unified ACES tonemapping at the world/HUD seam.
#define OSE_HDR_LINEAR_MAGIC 8193.5
#define OSE_HDR_VOLFOG_MAGIC 8195.5
Texture2D<float> oseHdrLinearFlag : register(t30);
// Texel 1 is a mip bias for every material .Sample() below: negative while TAA
// averages jittered frames, else 0 (an unbound t30 also reads 0), which is a
// plain Sample. A macro rather than edited calls, because the HD and painted
// terrain rewriters find those calls by their exact text.
#define Sample(s, uv) SampleBias(s, uv, oseHdrLinearFlag.Load(int3(1, 0, 0)))

// Piecewise IEC 61966-2-1 sRGB transfer functions. Keep identical to
// openshim_enhanced_base-sm4.hlsl. These are deliberately the real piecewise curves, not
// pow(x, 2.2) / pow(x, 1/2.2) approximations, so the A/B experiment measures a
// correct decode rather than an approximation error.
//
// RGB only. Alpha is coverage/mask data, is never display-encoded, and must
// never be passed through either function.
//
// Inputs are clamped to >= 0 before any fractional pow(). lerp() evaluates both
// segments, so an unclamped negative or denormal texel would otherwise be able
// to produce a NaN in the unselected branch and still poison the result.
float3 srgb_to_linear(float3 c)
{
    c = max(c, 0.0);
    float3 low = c / 12.92;
    float3 high = pow((c + 0.055) / 1.055, 2.4);
    return lerp(low, high, step(0.04045, c));
}

float3 linear_to_srgb(float3 c)
{
    c = max(c, 0.0);
    float3 low = c * 12.92;
    float3 high = 1.055 * pow(max(c, 1e-8), 1.0 / 2.4) - 0.055;
    return lerp(low, high, step(0.0031308, c));
}
#endif

float3 unpack_terrain_normal(float4 packedNormal)
{
#if OSE_TERRAIN_NORMAL_UNPACK_MODE == 1
    float2 xy = packedNormal.rg * 2.0 - 1.0;
    float3 normal = float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
#elif OSE_TERRAIN_NORMAL_UNPACK_MODE == 2
    float2 xy = packedNormal.ag * 2.0 - 1.0;
    float3 normal = float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
#else
    float3 normal = packedNormal.rgb * 2.0 - 1.0;
#endif

#if OSE_TERRAIN_NORMAL_FLIP_GREEN != 0
    normal.y = -normal.y;
#endif
    return normal;
}

// -----------------------------------------------------------------------------
// Detail-map modulation range
// -----------------------------------------------------------------------------
// The detail map is modulation, not colour: the "* 2.0" makes a stored 0.5 the
// neutral 1.0 multiplier. But mn_detail.dds is a photographic regolith scan
// whose dark tail runs all the way to 0.0, and 0.0 * 2.0 is a multiplier of
// EXACTLY ZERO -- the terrain colour is annihilated, not darkened. Measured on
// the shipped 2048x2048 map: 3.83% of texels darken by more than half, 0.40% by
// more than three quarters, and 0.007% force pure black.
//
// Tiled at 8x it is magnified hard in the near field, so that tail stops being
// per-texel grain and becomes contiguous black pools several hundred pixels
// across -- the "black water" on the ground in front of the cockpit. It is
// backend-independent (DX9 shows it identically) and predates the sharpening
// work; sharpening only raised surrounding contrast so it read louder.
//
// Compressing the modulation toward neutral keeps the grain and removes the
// annihilation: at 0.55 the worst texel darkens to 0.45x instead of 0.0x, and
// the bright tail is pulled in from 2.0x to 1.55x by the same amount. Raise
// toward 1.0 to restore the original (broken) range.
static const float OSE_TERRAIN_DETAIL_CONTRAST = 0.55;

// Takes the raw sampled detail texel; returns the brightness multiplier.
float3 detail_modulation(float3 rawDetail)
{
    return 1.0 + (rawDetail * 2.0 - 1.0) * OSE_TERRAIN_DETAIL_CONTRAST;
}

#if defined(ENHANCED_MODE)
// -----------------------------------------------------------------------------
// Legacy-PBR calibration. Keep synchronized with openshim_enhanced_base-sm4.hlsl.
// -----------------------------------------------------------------------------
static const float OSE_PI = 3.14159265359;
static const float OSE_PBR_MIN_ROUGHNESS = 0.12;
static const float OSE_PBR_MAX_ROUGHNESS = 0.92;
static const float OSE_PBR_SHININESS_SCALE = 1.00;
static const float OSE_PBR_SPECULAR_ROUGHNESS_INFLUENCE = 0.10;
static const float OSE_PBR_NORMAL_VARIANCE_SCALE = 0.30;
static const float OSE_PBR_MAX_VARIANCE_ROUGHNESS = 0.35;
// -----------------------------------------------------------------------------
// Enhanced LOD tier
// -----------------------------------------------------------------------------
// Enhanced shading used to end at the first LOD boundary rather than simplify
// across it: every EN tier below High resolved to the legacy program, so
// crossing 250 units swapped Cook-Torrance for Blinn-Phong in one step. The
// lower tiers run this shader now, and this define is the only thing that
// distinguishes them from High besides MAX_LIGHTS, PCF_SIZE and the absent
// normal map.
//
// 0 = High, 1 = Medium, 2 = Low. Lowest is deliberately absent: it is bound to
// a VERTEX_LIGHTING program, so there is no per-pixel lighting there to make
// physically based.
#if !defined(OSE_ENHANCED_LOD_TIER)
#define OSE_ENHANCED_LOD_TIER 0
#endif

#if OSE_ENHANCED_LOD_TIER > 0
// The tiers below High are bound to vertex programs declared without
// NORMALMAP_ENABLED, so no tangent frame reaches the fragment stage and
// filter_roughness_from_normal_variance() -- the specular antialiasing on the
// High path -- has nothing to measure: ddx/ddy of a smoothly interpolated
// geometric normal is near zero. A low-roughness surface therefore keeps a
// hard highlight with none of the high-frequency normal detail that justified
// it, and that highlight crawls as the object moves.
//
// This floor replaces the variance filter with the same correction applied
// open-loop. The values are stated against OSE_PBR_MAX_VARIANCE_ROUGHNESS
// (0.35), which is the most the filter is ever allowed to add on the High
// path: Low sits just under that ceiling, Medium about half way to it. They
// are a starting calibration and want a visual pass at the 250 and 300
// boundaries, not a proof.
#if OSE_ENHANCED_LOD_TIER >= 2
static const float OSE_LOD_MIN_ROUGHNESS = 0.30;
#else
static const float OSE_LOD_MIN_ROUGHNESS = 0.18;
#endif
#endif

static const float OSE_PBR_DEFAULT_F0 = 0.04;
static const float OSE_PBR_MAX_LEGACY_F0 = 0.45;
// Legacy light intensities were authored for non-normalized Lambert, so the
// diffuse lobe is scaled by pi (diffuse weight (1-F), as in BZCC) while still
// applying Fresnel energy sharing. Keep this equal in the base and terrain shaders.
static const float OSE_PBR_DIFFUSE_COMPENSATION = OSE_PI;
static const float OSE_PBR_SPECULAR_COMPENSATION = 1.00;

// Static IBL calibration. Keep synchronized with openshim_enhanced_base-sm4.hlsl, including the
// OSE_LINEAR_LIGHT_ACTIVE split: the intensities are transfer-function dependent
// and are not interchangeable between the two paths.
#if OSE_LINEAR_LIGHT_ACTIVE
static const float OSE_IBL_DIFFUSE_INTENSITY = 0.20;
static const float OSE_IBL_SPECULAR_INTENSITY = 0.25;
#else
static const float OSE_IBL_DIFFUSE_INTENSITY = 0.62;
static const float OSE_IBL_SPECULAR_INTENSITY = 0.82;
#endif
static const float OSE_IBL_LEGACY_AMBIENT_RETAIN = 0.20;
static const float OSE_IBL_SCENE_TINT_STRENGTH = 0.18;
static const float OSE_IBL_MAX_SPECULAR_MIP = 7.0;
// A 160-unit fog transition is the reference for a fully atmosphere-supported
// terrain diffuse floor. Airless/long-range environments retain a small floor
// for legibility without filling every lunar valley with neutral light.
static const float OSE_TERRAIN_IBL_REFERENCE_FOG_RANGE = 160.0;
static const float OSE_TERRAIN_IBL_AIRLESS_FLOOR = 0.15;

// -----------------------------------------------------------------------------
// DX11 Enhanced Atmospheric Calibration
// -----------------------------------------------------------------------------
// Ogre fog_params are consumed as density/start/end/inverse-range. Enhanced
// atmosphere deliberately preserves start/end/range as the authored mission
// control instead of replacing them with one global density.
static const float OSE_ATMOS_DISTANCE_DENSITY_SCALE = 1.65;
static const float OSE_ATMOS_HEIGHT_FALLOFF = 0.0035;
static const float OSE_ATMOS_HEIGHT_STRENGTH = 0.22;
static const float OSE_ATMOS_HORIZON_STRENGTH = 0.18;
static const float OSE_ATMOS_HORIZON_POWER = 3.0;
static const float OSE_ATMOS_SUN_SCATTER_POWER = 7.0;
static const float OSE_ATMOS_SUN_SCATTER_STRENGTH = 0.28;
static const float OSE_ATMOS_AMBIENT_TINT_STRENGTH = 0.16;
static const float OSE_ATMOS_SUN_TINT_STRENGTH = 0.28;
static const float OSE_ATMOS_AERIAL_DESATURATION = 0.08;
static const float OSE_ATMOS_EMISSIVE_TRANSMISSION = 0.38;
static const float OSE_ATMOS_MAX_OPTICAL_DEPTH = 12.0;

float compute_distance_optical_depth(float viewDistance, float4 fogParams)
{
    float fogStart = max(fogParams.y, 0.0);
    float fogEnd = max(fogParams.z, fogStart);
    float authoredRange = max(fogEnd - fogStart, 1e-3);
    float suppliedInvRange = abs(fogParams.w);
    float invRange = (suppliedInvRange > 1e-8) ? suppliedInvRange : rcp(authoredRange);
    invRange = min(invRange, 1e3);

    // A zero inverse range is how the legacy path effectively disables fog.
    // Keep that as the atmosphere master-strength signal for airless/light-fog maps.
    float configured = (fogEnd > fogStart + 1e-3 && suppliedInvRange > 1e-8) ? 1.0 : 0.0;
    float normalizedTravel = max(viewDistance - fogStart, 0.0) * invRange;
    float scaledTravel = min(normalizedTravel * OSE_ATMOS_DISTANCE_DENSITY_SCALE, 4.0);
    return min(scaledTravel * scaledTravel, OSE_ATMOS_MAX_OPTICAL_DEPTH) * configured;
}

// Radial view-space fog factor. Shared verbatim with openshim_enhanced_base-sm4.hlsl.
//
// The legacy fog in the non-Enhanced branch uses vDepth, which is clip-space z
// and therefore measures distance along the view axis only. Fog computed that
// way changes as the camera yaws, because a fragment at a fixed distance from
// the eye moves closer to or further from the view plane as it swings across
// the screen. viewPosition is the camera-space position of the fragment, so
// its length is the true eye-to-fragment distance and the fog shell is
// spherical rather than planar. That is the "radial" part.
//
// densityScale carries the height and horizon modulation the Phase 3
// atmosphere already computed. It scales normalized travel rather than an
// optical depth, which keeps its meaning: a denser atmosphere reaches full fog
// nearer the camera, a thinner one further away.
float compute_radial_fog_factor(float viewDistance, float4 fogParams, float densityScale)
{
    float fogStart = max(fogParams.y, 0.0);
    float fogEnd = max(fogParams.z, fogStart);
    float authoredRange = max(fogEnd - fogStart, 1e-3);
    float suppliedInvRange = abs(fogParams.w);
    float invRange = (suppliedInvRange > 1e-8) ? suppliedInvRange : rcp(authoredRange);
    invRange = min(invRange, 1e3);

    // Identical "is fog configured at all" signal to the optical-depth path: a
    // collapsed range or a zero inverse range is how the legacy path disables
    // fog, and airless maps depend on that staying true under Enhanced.
    float configured = (fogEnd > fogStart + 1e-3 && suppliedInvRange > 1e-8) ? 1.0 : 0.0;

    float normalizedTravel = saturate(max(viewDistance - fogStart, 0.0) * invRange);
    float t = saturate(normalizedTravel * densityScale);

    // Hermite smoothstep. Value and first derivative are both zero at fogStart
    // and the value reaches exactly 1 at fogEnd, so the authored end distance
    // is real full-fog opacity instead of an exponential asymptote, and the
    // onset has no derivative discontinuity to band against.
    return (t * t * (3.0 - 2.0 * t)) * configured;
}

float compute_height_density(float cameraRelativeWorldHeight)
{
    // Full Enhanced High uses a camera-relative world-space height delta. This
    // avoids subtracting huge absolute coordinates on Battlezone's large maps.
    float exponent = clamp(-cameraRelativeWorldHeight * OSE_ATMOS_HEIGHT_FALLOFF, -1.5, 1.5);
    return exp(exponent);
}

float compute_horizon_factor(float3 worldViewRay)
{
    float horizon = saturate(1.0 - abs(worldViewRay.y));
    return pow(horizon, OSE_ATMOS_HORIZON_POWER);
}

void compute_sun_scattering(
    float3 viewRay,
    float4 primaryLightPosition,
    float3 primaryLightDiffuse,
    float lightCount,
    float horizonFactor,
    out float sunScatter,
    out float3 sunTint)
{
    sunScatter = 0.0;
    sunTint = float3(1.0, 1.0, 1.0);

    // The existing lighting convention uses lightPosition.xyz directly when
    // w == 0, so only that established directional-light form may drive haze.
    if (lightCount <= 0.0 || abs(primaryLightPosition.w) >= 0.5)
        return;

    float3 sunDirection = safe_normalize(primaryLightPosition.xyz);
    if (dot(sunDirection, sunDirection) <= 1e-8)
        return;

    float forward = pow(saturate(dot(viewRay, sunDirection)), OSE_ATMOS_SUN_SCATTER_POWER);
    float peak = max(primaryLightDiffuse.r, max(primaryLightDiffuse.g, primaryLightDiffuse.b));
    if (peak > 1e-4)
        sunTint = saturate(primaryLightDiffuse / peak);

    sunScatter = forward * (0.60 + 0.40 * horizonFactor);
}

void compute_enhanced_atmosphere(
    float3 viewPosition,
    float4 fogParams,
    float3 fogColour,
    float3 sceneAmbient,
    float4 primaryLightPosition,
    float3 primaryLightDiffuse,
    float lightCount,
    float cameraRelativeWorldHeight,
    float horizonFactor,
    out float fogFactor,
    out float heightContribution,
    out float sunScatter,
    out float3 atmosphereColour,
    out float surfaceTransmission,
    out float emissiveTransmission)
{
    // Radial: length() of the camera-space position, not clip-space depth.
    // This is already what the Enhanced path used, and it is what the radial
    // fog factor consumes.
    float viewDistance = max(length(viewPosition), 0.0);
    // Declared here, in its original position, so that the OSE_RADIAL_FOG=0
    // token stream is an exact match for the pre-radial-fog baseline. Moving it
    // into the #else below is semantically identical but perturbs fxc's
    // instruction scheduling on the register-heavy IBL permutations, which
    // would cost the bit-identical A/B guarantee for no benefit.
#if !OSE_RADIAL_FOG_ACTIVE
    float distanceOpticalDepth = compute_distance_optical_depth(viewDistance, fogParams);
#endif

    float heightDensity = compute_height_density(cameraRelativeWorldHeight);
    float heightScale = lerp(1.0, heightDensity, OSE_ATMOS_HEIGHT_STRENGTH);
    heightContribution = saturate(abs(heightScale - 1.0) * 2.0);

    float densityScale = max(heightScale + horizonFactor * OSE_ATMOS_HORIZON_STRENGTH, 0.25);
#if OSE_RADIAL_FOG_ACTIVE
    fogFactor = compute_radial_fog_factor(viewDistance, fogParams, densityScale);
    // Keep the composite below an exact lerp between surface and atmosphere.
    // Everything downstream - aerial desaturation, emissive transmission, the
    // debug modes - reads these two, so defining transmission as the exact
    // complement is what keeps the rest of the model unchanged.
    surfaceTransmission = 1.0 - fogFactor;
#else
    float opticalDepth = min(distanceOpticalDepth * densityScale, OSE_ATMOS_MAX_OPTICAL_DEPTH);
    surfaceTransmission = exp(-opticalDepth);
    fogFactor = saturate(1.0 - surfaceTransmission);
#endif

    float3 viewRay = safe_normalize(viewPosition);
    float3 sunTint;
    compute_sun_scattering(
        viewRay,
        primaryLightPosition,
        primaryLightDiffuse,
        lightCount,
        horizonFactor,
        sunScatter,
        sunTint);
    sunScatter *= fogFactor;

    float3 authoredFog = saturate(fogColour);
#if OSE_LINEAR_LIGHT_ACTIVE
    // Ogre supplies the mission-authored fog colour in display-referred RGB.
    // Enhanced lighting composites in linear space and encodes once at output.
    authoredFog = srgb_to_linear(authoredFog);
#endif
    float3 ambientTarget = saturate(authoredFog + sceneAmbient * 0.35);
    atmosphereColour = lerp(authoredFog, ambientTarget, OSE_ATMOS_AMBIENT_TINT_STRENGTH);
    float sunBlend = saturate(sunScatter * OSE_ATMOS_SUN_SCATTER_STRENGTH);
    float3 sunwardAtmosphere = saturate(atmosphereColour + sunTint * OSE_ATMOS_SUN_TINT_STRENGTH);
    atmosphereColour = lerp(atmosphereColour, sunwardAtmosphere, sunBlend);

    // Emission still extinguishes with distance, but less aggressively than
    // reflected surface light so engines/panels remain legible through haze.
    float softenedTransmission = sqrt(saturate(surfaceTransmission));
    emissiveTransmission = lerp(
        surfaceTransmission,
        softenedTransmission,
        OSE_ATMOS_EMISSIVE_TRANSMISSION);
}

// ---------------------------------------------------------------------------
// Interactive fog wakes: in-shader ground mist (spike; keep identical in
// openshim_enhanced_terrain-sm4.hlsl and openshim_enhanced_base-sm4.hlsl).
// src/patches/fog_wake_shader.cpp binds both textures directly at t32/t33
// once per camera, only while [Experimental] InteractiveFogWakes is on under
// DX11. Unbound slots read zero, so the magic check keeps the term off.
//   params texel 0: magic, density per metre, soft top (m), top ripple (m)
//   params texel 1: camera in bank space (x, y above height min, z), fill depth (m)
//   params texel 2: bank size x, size z (m), height range (m), edge fade (m)
//   params texel 3: cells x, cells z, near fade (m), far distance (m)
//   params texel 4: debug flag, lit-colour mix, noise drift x, noise drift z
//   bank: R = clearance (0 fog, 1 cleared), G = pool surface height / range
// The pool surface is built on the CPU when the bank is placed: a smoothed
// local minimum of the terrain plus a fill depth. Mist exists only below it,
// so it fills hollows and flats as a flat-topped layer and leaves slopes and
// ridges clear. Bank space is sim world: x right, y up, z = -render z.
// ---------------------------------------------------------------------------
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
#define OSE_FOG_WAKES_DECLARED 1
#define OSE_FOG_WAKE_MAGIC 4096.25
#define OSE_FOG_WAKE_NOISE_PERIOD 256.0
Texture2D<float4> oseFogWakeParams : register(t32);
Texture2D<float4> oseFogWakeBank : register(t33);

float2 ose_fog_wake_bank(float2 cellCoord, float2 cells)
{
    float2 c = cellCoord - 0.5;
    float2 base = floor(c);
    float2 f = c - base;
    int2 maxCell = int2(cells) - 1;
    int2 i0 = clamp(int2(base), int2(0, 0), maxCell);
    int2 i1 = clamp(int2(base) + 1, int2(0, 0), maxCell);
    float2 a = oseFogWakeBank.Load(int3(i0.x, i0.y, 0)).rg;
    float2 b = oseFogWakeBank.Load(int3(i1.x, i0.y, 0)).rg;
    float2 d = oseFogWakeBank.Load(int3(i0.x, i1.y, 0)).rg;
    float2 e = oseFogWakeBank.Load(int3(i1.x, i1.y, 0)).rg;
    return lerp(lerp(a, b, f.x), lerp(d, e, f.x), f.y);
}

float ose_fog_wake_hash(float2 p)
{
    return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
}

float2 ose_fog_wake_wrap(float2 i)
{
    return i - OSE_FOG_WAKE_NOISE_PERIOD * floor(i / OSE_FOG_WAKE_NOISE_PERIOD);
}

// Value noise that repeats every OSE_FOG_WAKE_NOISE_PERIOD lattice cells. The
// CPU wraps the drift offset by the same period, so the wrap never jumps.
float ose_fog_wake_noise(float2 p)
{
    float2 i = floor(p);
    float2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    float2 i0 = ose_fog_wake_wrap(i);
    float2 i1 = ose_fog_wake_wrap(i + 1.0);
    float a = ose_fog_wake_hash(i0);
    float b = ose_fog_wake_hash(float2(i1.x, i0.y));
    float c = ose_fog_wake_hash(float2(i0.x, i1.y));
    float d = ose_fog_wake_hash(i1);
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

// Transmittance of the pooled mist in front of this pixel. No ray march: the
// pool surface is read once at the pixel, and the path through the layer is
// the depth below that surface over the sine of the view angle. The wake is
// read once at the pixel's own ground point, so a trail keeps its width and
// place whatever the pool depth; a small noise offset only roughens its edge.
// Debug 2 shows the wake field alone, without the pools.
float ose_fog_wake_transmittance(float3 viewPos, float4x4 invView)
{
    float4 p0 = oseFogWakeParams.Load(int3(0, 0, 0));
    if (abs(p0.x - OSE_FOG_WAKE_MAGIC) > 0.01 || p0.y <= 0.0)
        return 1.0;
    float4 p1 = oseFogWakeParams.Load(int3(1, 0, 0));
    float4 p2 = oseFogWakeParams.Load(int3(2, 0, 0));
    float4 p3 = oseFogWakeParams.Load(int3(3, 0, 0));
    float4 p4 = oseFogWakeParams.Load(int3(4, 0, 0));

    float3 ray = mul(invView, float4(viewPos, 0.0)).xyz;
    ray.z = -ray.z;
    float rayLength = length(ray);
    if (rayLength < 1.0e-3 || rayLength >= p3.w)
        return 1.0;

    // The pixel in bank space.
    float3 p = p1.xyz + ray;
    float edge = smoothstep(0.0, 1.0, min(min(p.x, p2.x - p.x), min(p.z, p2.y - p.z)) / max(p2.w, 1.0));
    if (edge <= 0.0)
        return 1.0;

    float2 cellScale = p3.xy / p2.xy;
    if (p4.x > 1.5)
    {
        float wake = ose_fog_wake_bank(p.xz * cellScale, p3.xy).x;
        return 1.0 - 0.85 * wake * edge;
    }
    float swirl = ose_fog_wake_noise(p.xz * 0.06 + p4.zw);
    float surface = ose_fog_wake_bank(p.xz * cellScale, p3.xy).y * p2.z
        + (swirl - 0.5) * 2.0 * p0.w;
    float below = surface - p.y;
    if (below <= 0.0)
        return 1.0;

    // Path through the layer, capped so grazing views do not white out and
    // never longer than the camera-to-pixel distance.
    float down = max(abs(ray.y) / rayLength, 0.12);
    float path = min(below / down, rayLength);
    float swirl2 = ose_fog_wake_noise(p.xz * 0.11 + p4.zw + 37.0);
    float2 curl = (float2(swirl, swirl2) - 0.5) * 1.0;
    float clearance = ose_fog_wake_bank((p.xz + curl) * cellScale, p3.xy).x;
    // The wake removes the whole column, not just the noise.
    float open = 1.0 - saturate(clearance * 1.25);

    float profile = saturate(below / max(p0.z, 0.05));
    profile *= 0.7 + 0.3 * saturate(below / max(p1.w, 0.1));
    float nearFade = saturate(rayLength / max(p3.z, 0.1));
    float farFade = saturate((p3.w - rayLength) / (0.35 * p3.w));
    float body = 0.55 + 0.45 * swirl2;
    float density = p0.y * profile * open * body * edge * nearFade * farFade;
    return exp(-density * path);
}

// Mist colour: lit by ambient and sun so it still reads on dark-sky maps where
// the atmosphere colour is near black. Texel 4: x = debug (paint magenta),
// y = how much of the lit grey to mix in over the atmosphere colour.
float3 ose_fog_wake_colour(float3 atmosphereColour, float3 ambient, float3 sun)
{
    float4 p4 = oseFogWakeParams.Load(int3(4, 0, 0));
    if (p4.x > 0.5)
        return float3(1.0, 0.0, 1.0);
    // A map with its own fog colour gets mist of that colour, lifted a little
    // so a pool still reads against ground the distance fog has tinted. Only a
    // near-black fog (moon, Io) has no usable colour; it takes the lit colour.
    // These are linear values: a dark but clearly coloured fog (92 44 26) has
    // a luma of only 0.05, so the near-black test has to sit well below that.
    float3 lit = saturate(ambient + sun * 0.45) * 0.85;
    const float3 lumaWeights = float3(0.30, 0.59, 0.11);
    float fogLuma = dot(atmosphereColour, lumaWeights);
    float litLuma = dot(lit, lumaWeights);
    float fogHasColour = smoothstep(0.004, 0.02, fogLuma);
    float3 hue = lerp(lit / max(litLuma, 1.0e-3), atmosphereColour / max(fogLuma, 1.0e-3), fogHasColour);
    float target = lerp(litLuma, min(litLuma, fogLuma * 1.6), fogHasColour);
    float3 lifted = saturate(hue * max(target, fogLuma));
    return lerp(atmosphereColour, lifted, saturate(p4.y));
}
#endif

// OSE_SSAO_BLOCK_BEGIN (kept identical in the base and terrain SM4 shaders;
// tests/dx11_ssao_tests.cpp checks both copies against the native side)
// ---------------------------------------------------------------------------
// Last-frame screen-space AO ([DX11Enhanced] ScreenSpaceAO, dx11_ssao.cpp).
// DX11 Enhanced only. At the world/HUD seam the shim turns the main scene
// depth into a half-resolution AO texture and binds it here for the NEXT
// frame:
//   Texture2D oseSsaoTexture : register(t34)  R16G16F, r = AO, g = clip w
//   Texture2D oseSsaoParams  : register(t35)  7x1 RGBA32F
//     texel 0 = (magic, strength, debug, depth tolerance)
//     texels 1-4 = rows of current view space -> previous clip space
//     texel 5 = (AO width, AO height, full width, full height)
//     texel 6 = (direct fraction, 0, 0, 0)
// Each pixel reprojects its view position into last frame and keeps the AO
// texels whose stored clip w matches its own within the relative tolerance,
// so disoccluded, moving or off-screen pixels get no AO instead of a ghost.
// Ogre binds pixel shader resources only from slot 0 up to the pass's texture
// count; an unbound slot reads zero, so without the magic the AO is exactly 1.
// Returns x = AO for indirect light (strength applied), y = debug mode,
// z = raw AO, w = 1 when the history matched.
// ---------------------------------------------------------------------------
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
#define OSE_SSAO_DECLARED 1
#define OSE_SSAO_MAGIC 2048.5
Texture2D<float4> oseSsaoTexture : register(t34);
Texture2D<float4> oseSsaoParams : register(t35);
Texture2D<float> oseContactShadowTexture : register(t36);

float3 ose_ssao_decode_oct(float2 e)
{
    float3 v = float3(e.xy, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0)
    {
        float2 s = float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
        v.xy = (1.0 - abs(v.yx)) * s;
    }
    return safe_normalize(v);
}

float4 ose_ssao(float3 viewPos, out float3 bentViewNormal, out float contactShadow)
{
    bentViewNormal = float3(0.0, 0.0, 0.0);
    contactShadow = 1.0;
    float4 p0 = oseSsaoParams.Load(int3(0, 0, 0));
    if (abs(p0.x - OSE_SSAO_MAGIC) > 0.01)
        return float4(1.0, 0.0, 1.0, 0.0);
    float4 position = float4(viewPos, 1.0);
    float4 clip = float4(dot(oseSsaoParams.Load(int3(1, 0, 0)), position),
                         dot(oseSsaoParams.Load(int3(2, 0, 0)), position),
                         dot(oseSsaoParams.Load(int3(3, 0, 0)), position),
                         dot(oseSsaoParams.Load(int3(4, 0, 0)), position));
    float4 size = oseSsaoParams.Load(int3(5, 0, 0));
    if (clip.w <= 1.0e-4)
        return float4(1.0, p0.z, 1.0, 0.0);
    float2 ndc = clip.xy / clip.w;
    if (abs(ndc.x) >= 1.0 || abs(ndc.y) >= 1.0)
        return float4(1.0, p0.z, 1.0, 0.0);
    // AO texel i holds full-resolution pixel 2i, centred at 2i + 0.5.
    float2 texel = (float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * size.zw - 0.5) * 0.5;
    float2 base = floor(texel);
    float2 f = texel - base;
    int2 maxTexel = int2(size.xy) - 1;
    float sum = 0.0;
    float sumContact = 0.0;
    float3 sumBent = float3(0.0, 0.0, 0.0);
    float weight = 0.0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        float2 offset = float2(i & 1, i >> 1);
        int2 at = clamp(int2(base + offset), int2(0, 0), maxTexel);
        float4 history = oseSsaoTexture.Load(int3(at, 0));
        float2 axis = lerp(1.0 - f, f, offset);
        float match = (history.y > 0.0 && abs(history.y - clip.w) <= p0.w * clip.w) ? 1.0 : 0.0;
        float w = (axis.x * axis.y + 1.0e-3) * match;
        sum += history.x * w;
        sumContact += oseContactShadowTexture.Load(int3(at, 0)) * w;
        sumBent += ose_ssao_decode_oct(history.zw) * w;
        weight += w;
    }
    if (weight <= 0.0)
        return float4(1.0, p0.z, 1.0, 0.0);
    float raw = saturate(sum / weight);
    float rawContact = saturate(sumContact / weight);
    contactShadow = saturate(lerp(1.0, rawContact, saturate(p0.y)));
    bentViewNormal = safe_normalize(sumBent);
    return float4(saturate(lerp(1.0, raw, p0.y)), p0.z, raw, 1.0);
}

// Factor for the sun's direct diffuse ([DX11Enhanced] ScreenSpaceAODirect):
// lerp(1, AO, fraction). Unbound or rejected AO is 1, so this is 1 too.
float ose_ssao_direct(float4 ssao)
{
    return lerp(1.0, ssao.x, saturate(oseSsaoParams.Load(int3(6, 0, 0)).x));
}

// Debug view (OPENSHIM_SSAO_DEBUG=1): raw AO in grey; pixels whose history
// was rejected (disocclusion, off screen, no AO yet) in pale blue.
float3 ose_ssao_debug(float4 ssao)
{
    return ssao.w > 0.5 ? ssao.zzz : float3(0.55, 0.75, 1.0);
}
#endif
// OSE_SSAO_BLOCK_END

// Terrain-specific legacy calibration. Vehicle/building materials keep the
// broader object ranges in openshim_enhanced_base-sm4.hlsl; terrain is predominantly dusty
// rock/soil and should remain a rough dielectric rather than reading as wet.
static const float OSE_TERRAIN_PBR_MIN_ROUGHNESS = 0.70;
static const float OSE_TERRAIN_PBR_MAX_F0 = 0.04;
static const float OSE_TERRAIN_IBL_SPECULAR_SCALE = 0.72;

// -----------------------------------------------------------------------------
// Terrain normal sharpening
// -----------------------------------------------------------------------------
// The gain divides Z instead of multiplying XY. Multiplying XY needs a slope
// ceiling to stay on the unit sphere, and that ceiling plateaus: every input
// past ~30 degrees lands on one output angle, flattening the crater rims that
// carry the relief into a single tone. Dividing Z gives exactly
// tan(out) = gain * tan(in) - monotonic over the whole range, asymptotic at 90
// degrees, no clamp needed, and scale-invariant, so the non-unit RGB that BC1
// quantization produces sharpens identically to a unit normal.
//
// The gain is a CONSTANT, deliberately. An earlier version faded it by view
// distance, by N.V and by texel footprint. Every one of those is a function of
// the camera, so the gain on a patch of ground changed as the camera
// approached it and the shading crawled over static ground. A surface normal
// must depend on the surface, not on where it is viewed from. Minification is
// handled where it belongs: the normal atlas is mip-mapped, so distant samples
// are already averaged toward flat, and filter_roughness_from_normal_variance()
// widens roughness where the shaded normal varies fast in screen space.
// Measured two ways, and the second overruled the first.
//
// OFFLINE, against the shipped MOON_ATLAS_N.dds (median texel tilt 2.2 deg, p90
// 19.3 deg) swept over sun elevations 10-30 deg on flat ground, the gain looked
// expensive: 2.10 manufactured shadow -- texels pushed past N.L <= 0 that were
// lit at gain 1.0 -- across 4.14% of the ground, against 2.51% at 1.60, for 11%
// more relief. On that basis this constant was dropped to 1.60.
//
// IN GAME, on play01 with the camera at rest and the same frame captured under
// each variant (8 frames per run, cross-run camera agreement tighter than the
// frame-to-frame noise floor), the drop from 2.10 to 1.60 turned out to be
// close to a wash:
//
//     dark speckle (% of ground below half its local mean)   -2%
//     relative contrast on the lit surface                   -1.3%
//     high-frequency surface detail (RMS vs a 9px blur)      -4.1%
//
// Against that, repairing the N.V gate in evaluate_legacy_pbr removed 28% of
// the speckle on its own. The gate was doing essentially all the damage; the
// gain was never the problem, so it is back at 2.10 where the mid- and
// long-range relief reads best.
//
// Caveat on scope: that capture is a third-person view of open ground at one
// sun angle. The offline sweep says the gain matters considerably more when the
// sun is low, where 2.10 manufactures shadow over 4.9% of flat ground against
// 2.8% at 1.60. If a low-sun map shows hard dark patches on flat ground again,
// lower this first -- the table above is the map, and nothing else depends on
// the value.
//
// A tilt-dependent roll-off was also tested as an alternative shaping function
// and beat a flat gain by only 3-6% at matched cost, which does not justify a
// second tunable.
static const float OSE_TERRAIN_NORMAL_SHARPEN_GAIN = 2.10;

// Scale-invariant and view-independent: depends only on the sampled texel.
float3 sharpen_terrain_normal(float3 normalTex)
{
    return safe_normalize(float3(normalTex.xy,
                                 normalTex.z / OSE_TERRAIN_NORMAL_SHARPEN_GAIN));
}


// Same mapping as the object shader: Blinn-Phong exponent n maps to GGX
// alpha = sqrt(2 / (n + 2)) (Walter et al.; BZCC uses exactly this), returned as
// perceptual roughness sqrt(alpha) because distribution_ggx squares it. Stock and
// CR terrain shininess (31-127) lands below OSE_TERRAIN_PBR_MIN_ROUGHNESS either
// way, so terrain shading today is set by that floor, not by this curve.
float legacy_shininess_to_roughness(float shininess)
{
    float scaledShininess = max(shininess * OSE_PBR_SHININESS_SCALE, 0.0);
    float alpha = sqrt(2.0 / (scaledShininess + 2.0));
    return clamp(sqrt(alpha), OSE_PBR_MIN_ROUGHNESS, OSE_PBR_MAX_ROUGHNESS);
}

float3 legacy_specular_to_f0(float3 specularTex)
{
    specularTex = saturate(specularTex);
    float peak = max(max(specularTex.r, specularTex.g), specularTex.b);
    float3 tint = (peak > 1e-4) ? specularTex / peak : float3(1.0, 1.0, 1.0);
    float strength = lerp(OSE_PBR_DEFAULT_F0, OSE_PBR_MAX_LEGACY_F0, pow(peak, 1.35));
    return saturate(lerp(float3(OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0),
                         tint * strength,
                         saturate(peak * 0.90)));
}

float derive_legacy_roughness(float materialShininess, float specularMask)
{
    float roughness = legacy_shininess_to_roughness(materialShininess);
    float smoothnessBias = (specularMask - 0.5) * 2.0;
    roughness *= 1.0 - smoothnessBias * OSE_PBR_SPECULAR_ROUGHNESS_INFLUENCE;
    return clamp(roughness, OSE_PBR_MIN_ROUGHNESS, OSE_PBR_MAX_ROUGHNESS);
}

float filter_roughness_from_normal_variance(float3 N, float roughness)
{
    float3 dNdx = ddx(N);
    float3 dNdy = ddy(N);
    float variance = max(dot(dNdx, dNdx), dot(dNdy, dNdy));
    variance = min(variance * OSE_PBR_NORMAL_VARIANCE_SCALE, OSE_PBR_MAX_VARIANCE_ROUGHNESS);
    float filtered = sqrt(max(roughness * roughness + variance, 0.0));
    return clamp(filtered, OSE_PBR_MIN_ROUGHNESS, OSE_PBR_MAX_ROUGHNESS);
}

float distribution_ggx(float NdotH, float roughness)
{
    float a = max(roughness * roughness, 1e-4);
    float a2 = a * a;
    float n2 = NdotH * NdotH;
    float denom = n2 * (a2 - 1.0) + 1.0;
    return a2 / max(OSE_PI * denom * denom, 1e-6);
}

float geometry_schlick_ggx(float NdotX, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) * 0.125;
    return NdotX / max(NdotX * (1.0 - k) + k, 1e-6);
}

float geometry_smith(float NdotV, float NdotL, float roughness)
{
    return geometry_schlick_ggx(NdotV, roughness)
         * geometry_schlick_ggx(NdotL, roughness);
}

float3 fresnel_schlick(float cosTheta, float3 F0)
{
    float m = saturate(1.0 - cosTheta);
    float m2 = m * m;
    float m5 = m2 * m2 * m;
    return F0 + (1.0 - F0) * m5;
}

float3 fresnel_schlick_roughness(float cosTheta, float3 F0, float roughness)
{
    float m = saturate(1.0 - cosTheta);
    float m2 = m * m;
    float m5 = m2 * m2 * m;
    float3 grazing = max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0);
    return F0 + (grazing - F0) * m5;
}

float3 ibl_scene_tint(float3 sceneAmbient, float3 fogColour)
{
    float3 sceneTint = saturate(sceneAmbient + fogColour * 0.35);
    return lerp(float3(1.0, 1.0, 1.0), sceneTint, OSE_IBL_SCENE_TINT_STRENGTH);
}

float terrain_ibl_diffuse_strength(float4 fogParams)
{
    float validFogRange = (fogParams.z > fogParams.y && abs(fogParams.w) > 1e-8) ? 1.0 : 0.0;
    float atmosphereSupport = saturate(abs(fogParams.w) * OSE_TERRAIN_IBL_REFERENCE_FOG_RANGE) * validFogRange;
    return lerp(OSE_TERRAIN_IBL_AIRLESS_FLOOR, 1.0, atmosphereSupport);
}

void evaluate_legacy_pbr(
    float3 N,
    float3 V,
    float3 L,
    float3 F0,
    float roughness,
    out float3 diffuseWeight,
    out float3 specularBRDF,
    out float NdotL)
{
    NdotL = saturate(dot(N, L));
    float NdotV = saturate(dot(N, V));
    diffuseWeight = float3(0.0, 0.0, 0.0);
    specularBRDF = float3(0.0, 0.0, 0.0);

    // Lambertian diffuse has no view term: it is albedo/PI * N.L, and nothing
    // in it depends on where the surface is being looked at from. The N.V test
    // below belongs to the SPECULAR branch only -- the microfacet denominator
    // divides by N.V, so that term genuinely has to bail. Testing both outputs
    // against it meant any texel whose normal tipped even slightly away from
    // the camera lost ALL of its direct light in one step and dropped to the
    // ambient floor.
    //
    // On terrain that is severe. Ground seen from a cockpit is viewed at a
    // grazing angle, so N.V hovers near zero across the whole near field, and
    // normal-map detail -- especially once sharpened -- pushes large patches of
    // it past the threshold. The result was hard-edged pools of near-black with
    // flat interiors (the interior is the ambient floor, which is spatially
    // constant) that slid across static ground as the camera moved, because
    // N.V is a function of the camera. Two earlier diagnoses missed this: a
    // Lambert terminator cannot explain motion, and removing the view-dependent
    // weighting from the normal sharpening did not help because the view
    // dependence was never in the sharpening -- it was here.
    //
    // It bites hardest on airless maps, where terrain_ibl_diffuse_strength()
    // floors the IBL contribution at OSE_TERRAIN_IBL_AIRLESS_FLOOR and only
    // OSE_IBL_LEGACY_AMBIENT_RETAIN of the scene ambient survives, so "no direct
    // light" is a much deeper hole than it is under an atmosphere.
    if (NdotL <= 0.0)
        return;

    float3 H = safe_normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    // VdotH is well defined whatever N.V does, so the diffuse/specular energy
    // split stays valid here.
    float3 F = fresnel_schlick(VdotH, F0);
    // Burley / Disney diffuse micro-roughness response: adds grazing
    // retro-reflection on regolith, rock, and dust while staying finite at N.V = 0.
    float Fd90 = 0.5 + 2.0 * VdotH * VdotH * roughness;
    float fL = 1.0 - NdotL;
    float fL2 = fL * fL;
    float fV = 1.0 - NdotV;
    float fV2 = fV * fV;
    float burley = (1.0 + (Fd90 - 1.0) * (fL2 * fL2 * fL))
                 * (1.0 + (Fd90 - 1.0) * (fV2 * fV2 * fV));
    float diffuseResponse = lerp(1.0, burley, 0.65);
    diffuseWeight = (1.0 - F) * diffuseResponse * (OSE_PBR_DIFFUSE_COMPENSATION / OSE_PI);

    if (NdotV <= 0.0)
        return;

    float D = distribution_ggx(NdotH, roughness);
    float G = geometry_smith(NdotV, NdotL, roughness);
    specularBRDF = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-5);
}
#endif

void ComputeSpotlightTerms(
    float3 pixelToLight,
    float3 lightDir,
    float4 spotParams,
    out float diffuseSpotAttenuation,
    out float specularSpotAttenuation)
{
    diffuseSpotAttenuation = 1.0;
    specularSpotAttenuation = 1.0;
    [branch] if (spotParams.z > 1e-4)
    {
        float spotRange = max(spotParams.x - spotParams.y, 1e-6);
        float cone = dot(pixelToLight, safe_normalize(-lightDir));
        float spotMask = saturate((cone - spotParams.y) / spotRange);
        float spotPower = max(spotParams.z, 1.0);
        diffuseSpotAttenuation = pow(max(spotMask, 1e-4), spotPower);
        specularSpotAttenuation = pow(max(spotMask, 1e-4), max(spotPower * 1.5, 1.0));
    }
}

// BZ 1.5 terrain waves ([NormalView] Wave=N). Weight per terrain grid corner
// (20 world units apart), bound by OpenShim (legacy_terrain_wave_mask.cpp).
// Read by world position, so the copies of a corner that neighbouring cells
// own all get the same offset and the terrain never splits.
Texture2D<float> ogWaveMask : register(t40);

float WaveMaskWeight(float2 worldXZ, float4 waveMap)
{
    uint width, height;
    ogWaveMask.GetDimensions(width, height);
    if (width < 2 || height < 2)
        return 0.0;
    float2 last = float2(width - 1, height - 1);
    float2 g = clamp(worldXZ * waveMap.xz + waveMap.yw, 0.0, last);
    int2 i0 = int2(floor(g));
    int2 i1 = min(i0 + 1, int2(last));
    float2 f = g - float2(i0);
    float a = ogWaveMask.Load(int3(i0.x, i0.y, 0));
    float b = ogWaveMask.Load(int3(i1.x, i0.y, 0));
    float c = ogWaveMask.Load(int3(i0.x, i1.y, 0));
    float d = ogWaveMask.Load(int3(i1.x, i1.y, 0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

void terrain_vertex(
    uniform float4x4 wvpMat,
    uniform float4x4 worldViewMat,
    uniform float4x4 worldMat,
    uniform float4 ogWaveConfig,
    uniform float4 ogWaveMap,
    uniform float ogWaveTime,

#if defined(SHADOWRECEIVER)
    uniform float4x4 texWorldViewProj1,
#if defined(PSSM_ENABLED)
    uniform float4x4 texWorldViewProj2,
    uniform float4x4 texWorldViewProj3,
#endif
#endif

#if defined(VERTEX_LIGHTING)
    uniform float4 lightPosition[MAX_LIGHTS],
    uniform float4 lightDiffuse[MAX_LIGHTS],
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    uniform float4 lightSpecular[MAX_LIGHTS],
    uniform float materialShininess,
#endif
#endif

    in float4 iPosition : POSITION0,
    in uint4 iBlendIndices : BLENDINDICES,
#if !defined(VERTEX_LIGHTING) && defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    in float3 iTangent : TANGENT0,
#endif
    in float4 iColor : COLOR0,
    in float heightOffset : TEXCOORD1,

    out float4 vColor : COLOR0,
#if defined(VERTEX_LIGHTING)
    out float3 vLightResult : COLOR1,
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    out float3 vSpecularResult : COLOR2,
#endif
#endif

    out float2 vTexCoord : TEXCOORD0,
#if !defined(VERTEX_LIGHTING)
    out float3 vViewNormal : TEXCOORD2,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    out float3 vViewTangent : TEXCOORD3,
#endif
    out float3 vViewPosition : TEXCOORD4,
#endif
    out float vDepth : TEXCOORD5,
#if defined(SHADOWRECEIVER)
    out float4 vLightSpacePos1 : TEXCOORD6,
#if defined(PSSM_ENABLED)
    out float4 vLightSpacePos2 : TEXCOORD7,
    out float4 vLightSpacePos3 : TEXCOORD8,
#endif
#endif

    out float4 oPosition : SV_POSITION
)
{
    iPosition.y = heightOffset;
    float2 nNormal = (float2(iBlendIndices.zw) - float2(127.0, 127.0)) / float2(127.0, 127.0);
    float3 iNormal = float3(nNormal.x, sqrt(saturate(1.0 - dot(nNormal, nNormal))), nNormal.y);

    vTexCoord = (float2(iBlendIndices.xy) + 0.5) / 160.0;
    if (ogWaveConfig.x > 0.5)
    {
        // 1.5 WaveTable: sin(column * pi/2 + step * 2pi/128), a column every
        // 10 units and a step every 50 ms.
        float2 worldXZ = mul(worldMat, float4(iPosition.xyz, 1.0)).xz;
        float weight = WaveMaskWeight(worldXZ, ogWaveMap) * ogWaveConfig.y;
        float phase = worldXZ.x * 0.15707963 + ogWaveTime * 0.9817477;
        iPosition.y += sin(phase) * weight;
        // Tilt the normal with the wave slope (dy/dx) so lighting follows it.
        float slope = cos(phase) * 0.15707963 * weight;
        iNormal = normalize(iNormal - float3(slope * iNormal.y, 0.0, 0.0));
    }
    oPosition = mul(wvpMat, iPosition);

#if defined(VERTEX_LIGHTING)
    float3 vViewPosition, vViewNormal;
#endif
    vViewPosition = mul(worldViewMat, float4(iPosition.xyz, 1.0)).xyz;
    vViewNormal = mul(worldViewMat, float4(iNormal.xyz, 0.0)).xyz;
#if !defined(VERTEX_LIGHTING) && defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    vViewTangent = mul(worldViewMat, float4(iTangent.xyz, 0.0)).xyz;
#endif

    vDepth = oPosition.z;
    vColor = iColor.bgra;

#if defined(SHADOWRECEIVER)
    float4 shadowPosition = iPosition;
#if OSE_ENHANCED_PSSM_V2_ACTIVE
    float normalLengthSq = dot(iNormal, iNormal);
    if (normalLengthSq > 1e-8)
    {
        float receiverOffset = min(
            OSE_PSSM_NORMAL_OFFSET_BASE
                + OSE_PSSM_NORMAL_OFFSET_PER_DEPTH * max(vDepth, 0.0),
            OSE_PSSM_NORMAL_OFFSET_MAX);
        shadowPosition.xyz += iNormal * rsqrt(normalLengthSq) * receiverOffset;
    }
#endif
    vLightSpacePos1 = mul(texWorldViewProj1, shadowPosition);
#if defined(PSSM_ENABLED)
    vLightSpacePos2 = mul(texWorldViewProj2, shadowPosition);
    vLightSpacePos3 = mul(texWorldViewProj3, shadowPosition);
#endif
#endif

#if defined(VERTEX_LIGHTING)
    float3 vertexNormal = safe_normalize(vViewNormal);
    float3 pixelToLight = safe_normalize(lightPosition[0].xyz - (vViewPosition * lightPosition[0].w));

    float attenuation = max(dot(vertexNormal, pixelToLight.xyz), 0.0);
    vLightResult = lightDiffuse[0].xyz * attenuation;

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float3 viewReflect = reflect(safe_normalize(vViewPosition), vertexNormal);
    attenuation *= pow(max(dot(viewReflect, pixelToLight), 0.0), materialShininess);
    vSpecularResult = lightSpecular[0].xyz * attenuation;
#endif
#endif
}

void terrain_fragment(
    uniform Texture2D diffuseMap : register(t0),
    uniform SamplerState diffuseSam : register(s0),
#if defined(DETAILMAP_ENABLED)
    uniform Texture2D detailMap : register(t1),
    uniform SamplerState detailSam : register(s1),
#endif
#if defined(NORMALMAP_ENABLED)
    uniform Texture2D normalMap : register(t2),
    uniform SamplerState normalSam : register(s2),
#endif
#if defined(SPECULARMAP_ENABLED)
    uniform Texture2D specularMap : register(t3),
    uniform SamplerState specularSam : register(s3),
#endif
#if defined(EMISSIVEMAP_ENABLED)
    uniform Texture2D emissiveMap : register(t4),
    uniform SamplerState emissiveSam : register(s4),
#endif
#if defined(SHADOWRECEIVER)
#if defined(OG_RETRO_MODE)
    // The og- terrain passes carry only a diffuse map, so their shadow maps sit
    // in texture units 1-3 (as inverse_texture_size 1-3 and the GLSL units say).
    uniform Texture2D shadowMap1 : register(t1),
    uniform SamplerState shadowSam1 : register(s1),
#if defined(PSSM_ENABLED)
    uniform Texture2D shadowMap2 : register(t2),
    uniform SamplerState shadowSam2 : register(s2),
    uniform Texture2D shadowMap3 : register(t3),
    uniform SamplerState shadowSam3 : register(s3),
#endif
#else
    uniform Texture2D shadowMap1 : register(t5),
    uniform SamplerState shadowSam1 : register(s5),
#if defined(PSSM_ENABLED)
    uniform Texture2D shadowMap2 : register(t6),
    uniform SamplerState shadowSam2 : register(s6),
    uniform Texture2D shadowMap3 : register(t7),
    uniform SamplerState shadowSam3 : register(s7),
#endif
#endif

    uniform float4 invShadowMapSize1,
#if defined(PSSM_ENABLED)
    uniform float4 invShadowMapSize2,
    uniform float4 invShadowMapSize3,
    uniform float4 pssmSplitPoints,
#endif
#endif

#if defined(IBL_ENABLED)
#if defined(PSSM_ENABLED)
    uniform TextureCube irradianceMap : register(t8),
    uniform SamplerState irradianceSam : register(s8),
    uniform TextureCube prefilteredEnvMap : register(t9),
    uniform SamplerState prefilteredEnvSam : register(s9),
    uniform Texture2D brdfLut : register(t10),
    uniform SamplerState brdfLutSam : register(s10),
#elif defined(SHADOWRECEIVER)
    uniform TextureCube irradianceMap : register(t6),
    uniform SamplerState irradianceSam : register(s6),
    uniform TextureCube prefilteredEnvMap : register(t7),
    uniform SamplerState prefilteredEnvSam : register(s7),
    uniform Texture2D brdfLut : register(t8),
    uniform SamplerState brdfLutSam : register(s8),
#else
    uniform TextureCube irradianceMap : register(t5),
    uniform SamplerState irradianceSam : register(s5),
    uniform TextureCube prefilteredEnvMap : register(t6),
    uniform SamplerState prefilteredEnvSam : register(s6),
    uniform Texture2D brdfLut : register(t7),
    uniform SamplerState brdfLutSam : register(s7),
#endif
#if defined(TERRAIN_SHAPE_ENABLED)
    // Hollows (r) and ridges (g) baked from the map's heightfield, read by
    // world XZ: uv = xz * surfaceTerrain.xy + surfaceTerrain.zw; x = 0 is off.
#if defined(PSSM_ENABLED)
    uniform Texture2D terrainShapeMap : register(t11),
    uniform SamplerState terrainShapeSam : register(s11),
#elif defined(SHADOWRECEIVER)
    uniform Texture2D terrainShapeMap : register(t9),
    uniform SamplerState terrainShapeSam : register(s9),
#else
    uniform Texture2D terrainShapeMap : register(t8),
    uniform SamplerState terrainShapeSam : register(s8),
#endif
    uniform float4 surfaceTerrain,
    // The camera's world position: inverseViewMatrix is camera-relative.
    uniform float4 surfaceCamera,
    // Thruster wash: world x, z, radius, strength per hovering craft; w = 0 is off.
    uniform float4 surfaceWash0,
    uniform float4 surfaceWash1,
    uniform float4 surfaceWash2,
    uniform float4 surfaceWash3,
    uniform float4 surfaceWash4,
    uniform float4 surfaceWash5,
#endif
    uniform float4x4 inverseViewMatrix,
#elif defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // World-up and world position for the snow layer.
    uniform float4x4 inverseViewMatrix,
#endif
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // See openshim_surface_reactions.hlsl. Zero leaves the terrain untouched.
    uniform float4 surfaceSnow,
    uniform float4 surfaceDust,
    // x = rain wetness 0..1 (shared with objects); surfaceRainTime wraps at 4000 s.
    uniform float4 surfaceState,
    uniform float surfaceRainTime,
#endif

    uniform float4 sceneAmbient,

#if defined(OG_RETRO_MODE)
    uniform float4 ogRetroParams,
    uniform float4 ogGroundFog,
#if !defined(VERTEX_LIGHTING)
    uniform float4x4 inverseViewMatrix,
#endif
#if defined(VERTEX_LIGHTING)
    // Recovers N.L from the vertex result; bound by the OG Lowest programs.
    uniform float4 lightDiffuse[MAX_LIGHTS],
#endif
#endif

#if !defined(VERTEX_LIGHTING)
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    uniform float materialShininess,
#endif
    uniform float4 lightDiffuse[MAX_LIGHTS],
    uniform float4 lightPosition[MAX_LIGHTS],
    uniform float4 lightSpecular[MAX_LIGHTS],
    uniform float4 lightAttenuation[MAX_LIGHTS],
    uniform float4 spotLightParams[MAX_LIGHTS],
    uniform float4 lightDirection[MAX_LIGHTS],
    uniform float lightCount,
#endif

    uniform float4 fogColour,
    uniform float4 fogParams,

    in float4 vColor : COLOR0,
#if defined(VERTEX_LIGHTING)
    in float3 vLightResult : COLOR1,
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    in float3 vSpecularResult : COLOR2,
#endif
#endif
    in float2 vTexCoord : TEXCOORD0,
#if !defined(VERTEX_LIGHTING)
    in float3 vViewNormal : TEXCOORD2,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    in float3 vViewTangent : TEXCOORD3,
#endif
    in float3 vViewPosition : TEXCOORD4,
#endif
    in float vDepth : TEXCOORD5,
#if defined(SHADOWRECEIVER)
    in float4 vLightSpacePos1 : TEXCOORD6,
#if defined(PSSM_ENABLED)
    in float4 vLightSpacePos2 : TEXCOORD7,
    in float4 vLightSpacePos3 : TEXCOORD8,
#endif
#endif

#if OSE_ENHANCED_PSSM_V2_ACTIVE
    in float4 vScreenPos : SV_POSITION,
#endif
    out float4 oColor : SV_TARGET
#if defined(LOGDEPTH_ENABLE)
    , out float oDepth : SV_DEPTH
#endif
)
{
#if defined(SHADOWRECEIVER)
    // Geometric cosine for the slope term. VERTEX_LIGHTING permutations carry
    // no interpolated normal, so they fall back to the constant floor.
    float rawShadowNdotL = 1.0;
    float shadowNdotL = 1.0;
    bool skipBackfaceShadow = false;
#if !defined(VERTEX_LIGHTING)
    if (lightCount > 0.0)
    {
        float3 shadowToLight = lightPosition[0].xyz
                             - (vViewPosition.xyz * lightPosition[0].w);
        rawShadowNdotL = dot(safe_normalize(vViewNormal),
                             safe_normalize(shadowToLight));
        shadowNdotL = saturate(rawShadowNdotL);
#if defined(ENHANCED_MODE)
        // Steep slopes facing well away from the directional sun (>110 deg)
        // cannot receive sun illumination even after normal-map perturbation.
        skipBackfaceShadow = (abs(lightPosition[0].w) < 0.5) && (rawShadowNdotL <= -0.35);
#endif
    }
#endif
    float shadowBias = shadow_depth_bias(shadowNdotL);

    float shadow;
    [branch] if (skipBackfaceShadow)
    {
        shadow = 0.0;
    }
    else
    {
#if defined(PSSM_ENABLED)
#if OSE_ENHANCED_PSSM_V2_ACTIVE
    float split1 = pssmSplitPoints.y;
    float split2 = pssmSplitPoints.z;
    float splitEnd = pssmSplitPoints.w;
    float blendWidth = OSE_PSSM_CASCADE_BLEND_HALF_WIDTH;

    [branch] if (vDepth < split1 - blendWidth)
    {
        shadow = PCF_Filter(shadowMap1, shadowSam1, vLightSpacePos1, invShadowMapSize1.xy, shadowBias, vScreenPos.xy);
    }
    else if (vDepth <= split1 + blendWidth)
    {
        float shadow1 = PCF_Filter(shadowMap1, shadowSam1, vLightSpacePos1, invShadowMapSize1.xy, shadowBias, vScreenPos.xy);
        float shadow2 = PCF_Filter(shadowMap2, shadowSam2, vLightSpacePos2, invShadowMapSize2.xy, shadowBias, vScreenPos.xy);
        float blend = smoothstep(split1 - blendWidth, split1 + blendWidth, vDepth);
        shadow = lerp(shadow1, shadow2, blend);
    }
    else if (vDepth < split2 - blendWidth)
    {
        shadow = PCF_Filter(shadowMap2, shadowSam2, vLightSpacePos2, invShadowMapSize2.xy, shadowBias, vScreenPos.xy);
    }
    else if (vDepth <= split2 + blendWidth)
    {
        float shadow2 = PCF_Filter(shadowMap2, shadowSam2, vLightSpacePos2, invShadowMapSize2.xy, shadowBias, vScreenPos.xy);
        float shadow3 = PCF_Filter(shadowMap3, shadowSam3, vLightSpacePos3, invShadowMapSize3.xy, shadowBias, vScreenPos.xy);
        float blend = smoothstep(split2 - blendWidth, split2 + blendWidth, vDepth);
        shadow = lerp(shadow2, shadow3, blend);
    }
    else if (vDepth <= splitEnd)
    {
        shadow = PCF_Filter(shadowMap3, shadowSam3, vLightSpacePos3, invShadowMapSize3.xy, shadowBias, vScreenPos.xy);
        float fadeStart = max(split2 + blendWidth, splitEnd - OSE_PSSM_FAR_FADE_WIDTH);
        float farFade = smoothstep(fadeStart, splitEnd, vDepth);
        shadow = lerp(shadow, 1.0, farFade);
    }
    else
    {
        shadow = 1.0;
    }
#else
    if (vDepth <= pssmSplitPoints.y)
    {
        shadow = PCF_Filter(shadowMap1, shadowSam1, vLightSpacePos1, invShadowMapSize1.xy, shadowBias);
    }
    else if (vDepth <= pssmSplitPoints.z)
    {
        shadow = PCF_Filter(shadowMap2, shadowSam2, vLightSpacePos2, invShadowMapSize2.xy, shadowBias);
    }
    else
    {
        shadow = PCF_Filter(shadowMap3, shadowSam3, vLightSpacePos3, invShadowMapSize3.xy, shadowBias);
    }
#endif
#else
    shadow = PCF_Filter(shadowMap1, shadowSam1, vLightSpacePos1, invShadowMapSize1.xy, shadowBias);
#endif
    }
#if defined(OG_RETRO_MODE)
    // 1.5's baked terrain shadows are hard: full sun or none. The raw filtered
    // value is kept; og15_terrain_light applies the floor.
#elif defined(ENHANCED_MODE) && defined(IBL_ENABLED)
    shadow = shadow * 0.94 + 0.06;
#elif defined(ENHANCED_MODE)
    shadow = shadow * 0.78 + 0.22;
#else
    shadow = shadow * 0.7 + 0.3;
#endif
#endif

#if defined(OG_RETRO_MODE)
#if defined(SHADOWRECEIVER)
    float og15CastShadow = shadow;
#else
    float og15CastShadow = 1.0;
#endif
#endif

#if defined(VERTEX_LIGHTING)

#if defined(OG_RETRO_MODE)
    // The shared vertex program wrote sun * max(N.L, 0); divide the sun back out.
    float og15Sun = luminance_legacy(lightDiffuse[0].xyz);
    float og15Ndl = (og15Sun > 1e-4) ? luminance_legacy(vLightResult) / og15Sun : 0.0;
    float3 lightResult = og15_terrain_light(sceneAmbient.xyz, lightDiffuse[0].xyz, og15Ndl, og15CastShadow);
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float3 specularResult = float3(0.0, 0.0, 0.0);
#endif
#elif defined(RETRO_UNLIT_MODE)
    float3 lightResult = vLightResult;
#if defined(SHADOWRECEIVER)
    lightResult *= shadow;
#endif
    lightResult += sceneAmbient.xyz;
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float3 specularResult = float3(0.0, 0.0, 0.0);
#endif
#else
    float3 lightResult = vLightResult;
#if defined(SHADOWRECEIVER)
    lightResult *= shadow;
#endif
    lightResult += sceneAmbient.xyz;
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float3 specularResult = vSpecularResult;
#endif
#endif

#else

    float3 viewPos = vViewPosition;
#if defined(OSE_SSAO_DECLARED)
    // Last-frame screen-space GTAO, bent normal, and sun contact shadow.
    float3 oseBentNormal;
    float oseContactShadow;
    float4 oseSsao = ose_ssao(viewPos, oseBentNormal, oseContactShadow);
    float oseSsaoDirect = ose_ssao_direct(oseSsao);
#else
    float3 oseBentNormal = float3(0.0, 0.0, 0.0);
    float oseContactShadow = 1.0;
    float4 oseSsao = float4(1.0, 0.0, 1.0, 0.0);
    float oseSsaoDirect = 1.0;
#endif
#if defined(ENHANCED_MODE)
    float snowCover = 0.0;
    float iceMask = 0.0;
    // Snow before jet wash: blowing snow aside shows the ground, not ice.
    float iceSnowCover = 0.0;
    float iceGloss = 0.0;
    float dustCover = 0.0;
    float terrainWet = 0.0;
    float terrainPuddle = 0.0;
    float terrainHollow = 0.0;
    float terrainRidge = 0.0;
    float2 iceOffset = float2(0.0, 0.0);
    // Paint ice (iceLayers): world-metre shift of the refracted under-ice sample.
    float2 iceDeepXZ = float2(0.0, 0.0);
    float4 iceLayers = float4(1.0, 1.0, 1.0, 0.0);
    float iceLineae = 0.0;
#endif

#if defined(NORMALMAP_ENABLED)
    float3 geometryNormal = safe_normalize(vViewNormal);
#if defined(VERTEX_TANGENTS)
    float3 baseNormal = geometryNormal;
    float3 baseTangent = safe_normalize(vViewTangent);
    float3 binormal = safe_normalize(cross(baseTangent, baseNormal));
    float3x3 tbn = float3x3(baseTangent, binormal, baseNormal);
#else
    float3x3 tbn = cotangent_frame(geometryNormal, vViewPosition.xyz, vTexCoord);
#endif

    // Mode 0 is BZR's full-RGB DXT1/BC1 convention. Modes 1/2 and the green
    // flip are explicit diagnostics for proving or rejecting alternate packing
    // conventions on the live misn04 terrain before changing production math.
    float4 normalSample = normalMap.Sample(normalSam, vTexCoord);
    float3 normalTex = unpack_terrain_normal(normalSample);

    // normalTex stays the raw unpack so DEBUG_MODE 3 remains a packing
    // diagnostic; the sharpened copy is what the lighting consumes. This runs
    // upstream of the TBN transform, so the extra variance it introduces is
    // picked up by ddx/ddy in filter_roughness_from_normal_variance() below
    // and fed back into roughness rather than aliasing the specular lobe.
    float3 shapedNormalTex = normalTex;
#if defined(ENHANCED_MODE)
    shapedNormalTex = sharpen_terrain_normal(normalTex);
#if defined(DETAILMAP_ENABLED)
    // Detail relief is blended in AFTER sharpening, deliberately. The sharpen
    // gain is calibrated against the atlas's own slope distribution; applying it
    // to the detail gradient as well would steepen normals the calibration never
    // accounted for and re-manufacture the terminator shadow it was tuned to
    // avoid. Derivatives are computed outside the distance branches so SampleGrad
    // stays quad-uniform and distant terrain skips sub-pixel detail fetches.
    float2 detailBaseDx = ddx(vTexCoord);
    float2 detailBaseDy = ddy(vTexCoord);
    float2 detailGradient = float2(0.0, 0.0);
    [branch] if (vDepth < OSE_TERRAIN_DETAIL_MID_MAX_DEPTH)
    {
        float midFade = 1.0 - smoothstep(OSE_TERRAIN_DETAIL_MID_FADE_START,
                                         OSE_TERRAIN_DETAIL_MID_MAX_DEPTH, vDepth);
        detailGradient += detail_gradient_from_luminance(
            detailMap, detailSam, vTexCoord * 8.0,
            detailBaseDx * 8.0, detailBaseDy * 8.0,
            OSE_TERRAIN_DETAIL_NORMAL_STRENGTH * midFade);
        [branch] if (vDepth < OSE_TERRAIN_DETAIL_NEAR_MAX_DEPTH)
        {
            float nearFade = 1.0 - smoothstep(OSE_TERRAIN_DETAIL_NEAR_FADE_START,
                                              OSE_TERRAIN_DETAIL_NEAR_MAX_DEPTH, vDepth);
            detailGradient += detail_gradient_from_luminance(
                detailMap, detailSam, vTexCoord * 32.0,
                detailBaseDx * 32.0, detailBaseDy * 32.0,
                OSE_TERRAIN_DETAIL_NORMAL_STRENGTH * OSE_TERRAIN_DETAIL_NORMAL_NEAR_SCALE * nearFade);
        }
        shapedNormalTex = blend_detail_gradients(shapedNormalTex, detailGradient);
    }
#endif
#endif

    float3 mappedViewNormal = safe_normalize(mul(shapedNormalTex, tbn));
#if OSE_TERRAIN_NORMAL_BASIS_MODE == 3
    float3 viewNormal = geometryNormal;
#elif OSE_TERRAIN_NORMAL_BASIS_MODE == 4
    float3 viewNormal = safe_normalize(normalTex);
#else
    float3 viewNormal = mappedViewNormal;
#endif
#else
    float3 viewNormal = safe_normalize(vViewNormal);
#endif

#if defined(ENHANCED_MODE)
    float3 worldOrigin = 0.0;
#if defined(TERRAIN_SHAPE_ENABLED)
    worldOrigin = surfaceCamera.xyz;
    if (surfaceTerrain.x != 0.0)
    {
        float3 shapeWorld = ose_surface_world(inverseViewMatrix, viewPos, worldOrigin);
        float2 shape = terrainShapeMap.Sample(terrainShapeSam,
            shapeWorld.xz * surfaceTerrain.xy + surfaceTerrain.zw).rg;
        terrainHollow = shape.x;
        terrainRidge = shape.y;
    }
    // Craft blow snow and dust away beneath them; the edge is ragged.
    float terrainWash = 0.0;
    if (surfaceWash0.w > 0.0)
    {
        float2 washXZ = ose_surface_world(inverseViewMatrix, viewPos, worldOrigin).xz;
        float washEdge = ose_snow_noise(washXZ * 0.6) * 0.35;
        terrainWash = max(max(ose_wash(surfaceWash0, washXZ, washEdge), ose_wash(surfaceWash1, washXZ, washEdge)),
            max(max(ose_wash(surfaceWash2, washXZ, washEdge), ose_wash(surfaceWash3, washXZ, washEdge)),
                max(ose_wash(surfaceWash4, washXZ, washEdge), ose_wash(surfaceWash5, washXZ, washEdge))));
    }
#endif
    // Uniform-only branch. Noise runs on world XZ so drifts stay put on the
    // ground; the geometric normal decides cover so ridgelines stay bare.
    if (surfaceSnow.x > 0.002)
    {
        float3 snowGeometric = safe_normalize(vViewNormal);
        float snowUp = mul(inverseViewMatrix, float4(lerp(snowGeometric, viewNormal, 0.5), 0.0)).y;
        float3 snowWorld = ose_surface_world(inverseViewMatrix, viewPos, worldOrigin);
        float snowNoise = ose_snow_noise(snowWorld.xz * 0.11);
        snowCover = ose_snow_cover(snowUp, snowNoise, surfaceSnow.x);
        // Wind piles snow into hollows and scours it off ridges.
        snowCover = lerp(snowCover, 1.0, terrainHollow * 0.75 * smoothstep(0.2, 0.7, snowUp + snowNoise * 0.2));
        snowCover *= 1.0 - 0.8 * terrainRidge;
        iceSnowCover = snowCover;
#if defined(TERRAIN_SHAPE_ENABLED)
        snowCover *= 1.0 - 0.9 * terrainWash;
#endif
        viewNormal = safe_normalize(lerp(viewNormal, snowGeometric, snowCover * 0.25));
    }
#if !defined(VERTEX_LIGHTING)
    // Rain: uniform-only early out. Wet ground darkens and sheens (lit stages
    // below); flat hollows hold puddles whose normal goes flat and ripples.
    if (surfaceState.x > 0.002)
    {
        terrainWet = saturate(surfaceState.x) * (1.0 - snowCover);
        float3 rainGeometric = safe_normalize(vViewNormal);
        float rainUp = mul(inverseViewMatrix, float4(rainGeometric, 0.0)).y;
        float3 rainWorld = ose_surface_world(inverseViewMatrix, viewPos, worldOrigin);
        float rainNoise = ose_snow_noise(rainWorld.xz * 0.35);
        float rainFlat = smoothstep(0.9, 0.98, rainUp);
        float rainPool = 0.0;
#if defined(TERRAIN_SHAPE_ENABLED)
        if (surfaceTerrain.x != 0.0)
        {
            float rainThreshold = lerp(0.65, 0.25, terrainWet);
            rainPool = smoothstep(rainThreshold, rainThreshold + 0.12,
                terrainHollow + rainNoise * 0.5 - terrainRidge * 0.5);
        }
        else
#endif
        {
            // No shape map: sparse noise-only pools.
            rainPool = smoothstep(0.78 - 0.08 * terrainWet, 0.9 - 0.08 * terrainWet, rainNoise + 0.5);
        }
        terrainPuddle = terrainWet * rainFlat * rainPool;
#if defined(TERRAIN_SHAPE_ENABLED)
        terrainPuddle *= 1.0 - terrainWash;
#endif
        if (terrainPuddle > 0.0)
        {
            viewNormal = safe_normalize(lerp(viewNormal, rainGeometric, terrainPuddle));
            float rainNear = 1.0 - smoothstep(12.0, 20.0, length(viewPos));
            if (rainNear > 0.0)
            {
                float2 ring = ose_rain_ring_layer(rainWorld.xz, surfaceRainTime, 0.8, 3200.0, 0.0)
                            + ose_rain_ring_layer(rainWorld.xz + 0.37, surfaceRainTime, 0.625, 2500.0, 17.0);
                // The ring gradient is in the surface frame; back to render space.
                float3 ringWorld = float3(-ring.x, 0.0, -ring.y * ose_surface_z(worldOrigin));
                viewNormal = safe_normalize(viewNormal
                    + mul(ringWorld, (float3x3)inverseViewMatrix) * (terrainPuddle * rainNear));
            }
        }
    }
#endif
    // Dust drifts into the same hollows; the open ground keeps its own colour.
    if (surfaceDust.w > 0.002 && terrainHollow > 0.0)
    {
        float3 dustWorld = ose_surface_world(inverseViewMatrix, viewPos, worldOrigin);
        float dustNoise = ose_snow_noise(dustWorld.xz * 0.15);
        dustCover = saturate(terrainHollow * 1.3 - terrainRidge) * (0.55 + dustNoise * 0.45)
            * min(1.0, surfaceDust.w * 3.0) * 0.6 * (1.0 - snowCover);
#if defined(TERRAIN_SHAPE_ENABLED)
        dustCover *= 1.0 - terrainWash;
#endif
        dustCover *= 1.0 - 0.8 * terrainWet;
    }
#if !defined(VERTEX_LIGHTING)
    // Ice under the snow line gets a refracted sub-surface layer (albedo stage).
    if (surfaceSnow.w > 0.002)
    {
        float3 iceGeometric = safe_normalize(vViewNormal);
#if defined(OPENSHIM_TERRAIN_HD)
        // HD terrain retypes diffuseMap to the paint/tile array, sampled by
        // world XZ, so the stock-UV probe and resample do not exist there:
        // the albedo stage takes the mask from the final HD colour, and the
        // gloss lift (needed before lighting) is skipped.
#if defined(OPENSHIM_PAINT_ICE) && OPENSHIM_PAINT_ICE
        // The paint pack names its ice layers: only those take the reaction.
        iceMask = OpenShimPaintIceShare(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO) * (1.0 - iceSnowCover);
#else
        iceMask = 1.0 - iceSnowCover;
#endif
#else
        iceOffset = ose_ice_parallax_uv(iceGeometric, viewPos, vTexCoord, surfaceSnow.w);
        float3 iceProbe = diffuseMap.SampleGrad(diffuseSam, vTexCoord, ddx(vTexCoord), ddy(vTexCoord)).xyz;
        iceMask = ose_ice_mask(iceProbe) * (1.0 - iceSnowCover);
        iceGloss = iceMask;
#endif
        // Derivatives outside the iceMask branch: it diverges at ice edges.
        float3 iceWorld = ose_surface_world(inverseViewMatrix, viewPos, worldOrigin);
        float footprint = length(fwidth(iceWorld.xz));
        if (iceMask > 0.0)
        {
            float3 iceV = mul(inverseViewMatrix, float4(normalize(-viewPos), 0.0)).xyz;
            float3 iceN = safe_normalize(mul(inverseViewMatrix, float4(iceGeometric, 0.0)).xyz);
            // The layers run in iceWorld's frame: mirror the directions with it.
            float iceZ = ose_surface_z(worldOrigin);
            float3 iceVs = float3(iceV.x, iceV.y, iceV.z * iceZ);
            float3 iceNs = float3(iceN.x, iceN.y, iceN.z * iceZ);
            iceLayers = ose_ice_depth_layers(iceWorld, iceVs, iceNs, surfaceSnow.w, footprint);
            iceLineae = ose_ice_lineae(iceWorld.xz, iceNs, footprint);
#if defined(OPENSHIM_PAINT_ICE) && OPENSHIM_PAINT_ICE
            // Refract into the ice (n = 1.31) and sample the ice layers one
            // depth down along that ray: the floor slides against the surface.
            float3 iceR = refract(-iceV, iceN, 1.0 / 1.31);
            float iceCos = max(dot(-iceR, iceN), 0.35);
            iceDeepXZ = iceR.xz * (surfaceSnow.w / iceCos);
#endif
        }
    }
#endif
#endif

#if defined(NORMALMAP_ENABLED) && (OSE_TERRAIN_NORMAL_DEBUG_MODE != 0)
    float3 terrainNormalDebug;
#if OSE_TERRAIN_NORMAL_DEBUG_MODE == 1
    terrainNormalDebug = normalSample.rgb;
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 2
    terrainNormalDebug = normalSample.aaa;
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 3
    terrainNormalDebug = saturate(normalTex * 0.5 + 0.5);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 4
    terrainNormalDebug = saturate(viewNormal * 0.5 + 0.5);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 5
    float3 debugPixelToLight = safe_normalize(lightPosition[0].xyz - (viewPos * lightPosition[0].w));
    float debugNdotL = (lightCount > 0.0) ? saturate(dot(viewNormal, debugPixelToLight)) : 0.0;
    terrainNormalDebug = float3(debugNdotL, debugNdotL, debugNdotL);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 6
    terrainNormalDebug = saturate(geometryNormal * 0.5 + 0.5);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 7
    terrainNormalDebug = saturate(safe_normalize(tbn[0]) * 0.5 + 0.5);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 8
    terrainNormalDebug = saturate(safe_normalize(tbn[1]) * 0.5 + 0.5);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 9
    float3 debugTangent = safe_normalize(tbn[0]);
    float3 debugBitangent = safe_normalize(tbn[1]);
    float3 debugBasisNormal = safe_normalize(tbn[2]);
    terrainNormalDebug = saturate(abs(float3(
        dot(debugTangent, debugBasisNormal),
        dot(debugBitangent, debugBasisNormal),
        dot(debugTangent, debugBitangent))) * 8.0);
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 10
    float3 debugTangent = safe_normalize(tbn[0]);
    float3 debugBitangent = safe_normalize(tbn[1]);
    float3 debugBasisNormal = safe_normalize(tbn[2]);
    float debugDeterminant = abs(dot(cross(debugTangent, debugBitangent), debugBasisNormal));
    terrainNormalDebug = saturate(float3(length(tbn[0]), length(tbn[1]), debugDeterminant));
#elif OSE_TERRAIN_NORMAL_DEBUG_MODE == 11
    float normalDeviation = 1.0 - saturate(dot(mappedViewNormal, geometryNormal));
    terrainNormalDebug = float3(normalDeviation, normalDeviation, normalDeviation);
#else
    terrainNormalDebug = float3(1.0, 0.0, 1.0);
#endif
    oColor = float4(terrainNormalDebug, 1.0);
#if defined(LOGDEPTH_ENABLE)
    const float debugLogDepthC = 0.1;
    const float debugLogDepthFar = 1e+09;
    const float debugLogDepthOffset = 1.0;
    oDepth = log(debugLogDepthC * vDepth + debugLogDepthOffset)
           / log(debugLogDepthC * debugLogDepthFar + debugLogDepthOffset);
#endif
    return;
#endif

#if defined(SPECULARMAP_ENABLED)
    float3 specularTex = specularMap.Sample(specularSam, vTexCoord).xyz;
    float specularMask = saturate(luminance_legacy(specularTex));
#if defined(ENHANCED_MODE)
    float3 surfaceF0 = min(
        legacy_specular_to_f0(specularTex),
        float3(OSE_TERRAIN_PBR_MAX_F0, OSE_TERRAIN_PBR_MAX_F0, OSE_TERRAIN_PBR_MAX_F0));
#else
    float3 specularTint = lerp(float3(0.04, 0.04, 0.04), specularTex, specularMask);
#endif
#elif defined(ENHANCED_MODE)
    float specularMask = 0.5;
    float3 surfaceF0 = float3(OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0);
#endif

#if defined(ENHANCED_MODE)
    surfaceF0 = lerp(surfaceF0, float3(0.02, 0.02, 0.02), max(max(snowCover, dustCover), terrainPuddle));
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float surfaceRoughness = max(
        lerp(lerp(lerp(derive_legacy_roughness(materialShininess, specularMask), 0.28, iceGloss * 0.8),
             0.9, dustCover), 0.75, snowCover),
        OSE_TERRAIN_PBR_MIN_ROUGHNESS);
#if OSE_ENHANCED_LOD_TIER > 0
    surfaceRoughness = max(surfaceRoughness, OSE_LOD_MIN_ROUGHNESS);
#endif
    surfaceRoughness = max(surfaceRoughness, OSE_TERRAIN_PBR_MIN_ROUGHNESS);
    // Wet sheen, then geometric specular AA (tames distant sparkle on wet/faceted slopes),
    // then standing water (puddle normals are flat, so no variance filter needed).
    surfaceRoughness = lerp(surfaceRoughness, min(surfaceRoughness, 0.25), terrainWet * 0.7);
    surfaceRoughness = filter_roughness_from_normal_variance(viewNormal, surfaceRoughness);
    surfaceRoughness = lerp(surfaceRoughness, 0.05, terrainPuddle);
#endif
#endif

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED) || defined(ENHANCED_MODE)
    float3 eyeDir = safe_normalize(-viewPos);
#endif

#if defined(OG_RETRO_MODE)
    float og15Ndl = 0.0;
    float3 og15SunColour = float3(0.0, 0.0, 0.0);
    if (lightCount > 0.0)
    {
        float3 toSun = safe_normalize(lightPosition[0].xyz - (viewPos * lightPosition[0].w));
        og15Ndl = dot(safe_normalize(vViewNormal), toSun);
        og15SunColour = lightDiffuse[0].xyz;
    }
    float3 lightResult = og15_terrain_light(sceneAmbient.xyz, og15SunColour, og15Ndl, og15CastShadow);
#elif defined(IBL_ENABLED)
    float3 lightResult = sceneAmbient.xyz * OSE_IBL_LEGACY_AMBIENT_RETAIN * oseSsao.x;
#else
    float3 lightResult = sceneAmbient.xyz * oseSsao.x;
#endif
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float3 specularResult = float3(0.0, 0.0, 0.0);
#endif

#if defined(OG_RETRO_MODE)
    // Fully lit above.
#elif defined(RETRO_UNLIT_MODE)
    if (lightCount > 0.0)
    {
        const int i = 0;
        float3 pixelToLight = lightPosition[i].xyz - (viewPos * lightPosition[i].w);
        float d = max(length(pixelToLight), 1e-6);
        pixelToLight *= rcp(d);

#if defined(SHADOWRECEIVER)
        float attenuation = shadow;
#else
        float attenuation = 1.0;
#endif

        float diffuseTerm = max(dot(viewNormal, pixelToLight), 0.0);
        lightResult.xyz += lightDiffuse[i].xyz * (attenuation * diffuseTerm);
    }
#else

#if defined(OPENSHIM_TERRAIN_HD) && defined(OPENSHIM_PAINT_SELF_SHADOW) && OPENSHIM_PAINT_SELF_SHADOW
    // HD paint sun self-shadow ([Terrain] TerrainPaintSelfShadow): the paint's
    // fine relief shades light 0 when it is directional (the sun), near range only.
    float paintSunShadow = 1.0;
    if (lightCount > 0.0 && lightPosition[0].w == 0.0)
        paintSunShadow = OpenShimPaintSunShadow(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO,
            safe_normalize(mul(inverseViewMatrix, float4(lightPosition[0].xyz, 0.0)).xyz));
#endif

#if MAX_LIGHTS > 1
    for (int i = 0; i < MAX_LIGHTS; ++i)
    {
        if (i >= int(lightCount))
            break;
#else
    {
        const int i = 0;
#endif
        float3 pixelToLight = lightPosition[i].xyz - (viewPos * lightPosition[i].w);
        float d = max(length(pixelToLight), 1e-6);
        pixelToLight *= rcp(d);

        float attenuationDenom = lightAttenuation[i].y
                               + d * (lightAttenuation[i].z + d * lightAttenuation[i].w);
        float distanceAttenuation = saturate(rcp(max(attenuationDenom, 1e-6)));

        float diffuseSpotAttenuation = 1.0;
        float specularSpotAttenuation = 1.0;
        ComputeSpotlightTerms(
            pixelToLight,
            lightDirection[i].xyz,
            spotLightParams[i],
            diffuseSpotAttenuation,
            specularSpotAttenuation);

        float attenuation = distanceAttenuation * diffuseSpotAttenuation;
        float specularAttenuation = distanceAttenuation * specularSpotAttenuation;

#if defined(SHADOWRECEIVER)
        attenuation *= shadow;
        specularAttenuation *= shadow;
#endif
#if defined(OSE_SSAO_DECLARED)
        if (i == 0 && lightPosition[i].w == 0.0)
        {
            attenuation *= oseContactShadow;
            specularAttenuation *= oseContactShadow;
        }
#endif
#if defined(OPENSHIM_TERRAIN_HD) && defined(OPENSHIM_PAINT_SELF_SHADOW) && OPENSHIM_PAINT_SELF_SHADOW
        if (i == 0)
        {
            attenuation *= paintSunShadow;
            specularAttenuation *= paintSunShadow;
        }
#endif

#if defined(ENHANCED_MODE) && (defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED))
        float3 diffuseWeight;
        float3 specularBRDF;
        float NdotL;
        evaluate_legacy_pbr(
            viewNormal,
            eyeDir,
            pixelToLight,
            surfaceF0,
            surfaceRoughness,
            diffuseWeight,
            specularBRDF,
            NdotL);

        // Light 0 when directional is the sun: ScreenSpaceAODirect darkens its diffuse only.
        lightResult.xyz += lightDiffuse[i].xyz * attenuation * NdotL * diffuseWeight
                         * (i == 0 && lightPosition[i].w == 0.0 ? oseSsaoDirect : 1.0);
        specularResult.xyz += lightSpecular[i].xyz
                            * specularAttenuation
                            * NdotL
                            * specularBRDF
                            * OSE_PBR_SPECULAR_COMPENSATION;
#elif defined(ENHANCED_MODE)
        float NdotL = saturate(dot(viewNormal, pixelToLight));
        lightResult.xyz += lightDiffuse[i].xyz
                         * attenuation
                         * NdotL
                         * (OSE_PBR_DIFFUSE_COMPENSATION / OSE_PI)
                         * (i == 0 && lightPosition[i].w == 0.0 ? oseSsaoDirect : 1.0);
#else
        float diffuseTerm = max(dot(viewNormal, pixelToLight), 0.0);
        attenuation *= diffuseTerm;
        lightResult.xyz += lightDiffuse[i].xyz * attenuation;

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
        if (diffuseTerm > 0.0)
        {
            float3 halfVector = safe_normalize(pixelToLight + eyeDir);
            float ndotv = max(dot(viewNormal, eyeDir), 0.0);
            float ndoth = max(dot(viewNormal, halfVector), 0.0);
#if defined(SPECULARMAP_ENABLED)
            float specularPower = lerp(
                max(materialShininess * 0.9 + 6.0, 8.0),
                max(materialShininess * 2.25 + 24.0, 24.0),
                specularMask);
            float3 specularColor = lerp(specularTint * 0.65, specularTint, pow(1.0 - ndotv, 5.0));
#else
            float specularPower = max(materialShininess * 1.5 + 12.0, 16.0);
            float3 specularColor = lerp(float3(0.025, 0.025, 0.025), float3(0.04, 0.04, 0.04), pow(1.0 - ndotv, 5.0));
#endif
            float specularLobe = pow(ndoth, specularPower);
            specularResult.xyz += lightSpecular[i].xyz
                                * specularAttenuation
                                * diffuseTerm
                                * specularLobe
                                * specularColor;
        }
#endif
#endif

#if defined(SHADOWRECEIVER)
        shadow = 1.0;
#endif
    }

#endif

#if defined(IBL_ENABLED) && (defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED))
    float NdotVForIBL = saturate(dot(viewNormal, eyeDir));
    float3 worldNormal = safe_normalize(mul(inverseViewMatrix, float4(viewNormal, 0.0)).xyz);
    float3 viewReflection = reflect(-eyeDir, viewNormal);
    float3 worldReflection = safe_normalize(mul(inverseViewMatrix, float4(viewReflection, 0.0)).xyz);
    float smoothness = saturate(1.0 - surfaceRoughness);
    float dominantFactor = smoothness * (sqrt(smoothness) + surfaceRoughness);
    float3 dominantReflection = safe_normalize(lerp(worldNormal, worldReflection, dominantFactor));

    float2 environmentBRDF = brdfLut.Sample(
        brdfLutSam,
        float2(NdotVForIBL, saturate(surfaceRoughness))).rg;
    float3 FssEss = surfaceF0 * environmentBRDF.x + environmentBRDF.y;
    float Ess = environmentBRDF.x + environmentBRDF.y;
    float Ems = saturate(1.0 - Ess);
    float3 Favg = surfaceF0 + (1.0 - surfaceF0) / 21.0;
    float3 Fms = FssEss * Favg / max(1.0 - Ems * Favg, 1e-4);
    float3 multiScatterSpec = FssEss + Fms * Ems;
    float3 diffuseEnergy = saturate(1.0 - multiScatterSpec);

    float3 environmentTint = ibl_scene_tint(sceneAmbient.xyz, fogColour.xyz);
    float3 irradianceNormal = worldNormal;
#if defined(OSE_SSAO_DECLARED)
    if (dot(oseBentNormal, oseBentNormal) > 0.25)
    {
        float3 worldBentNormal = safe_normalize(mul(inverseViewMatrix, float4(oseBentNormal, 0.0)).xyz);
        irradianceNormal = safe_normalize(lerp(worldNormal, worldBentNormal, 0.65 * (1.0 - oseSsao.x)));
    }
#endif
    float3 irradiance = irradianceMap.Sample(irradianceSam, irradianceNormal).xyz * environmentTint;
    float terrainDiffuseIblStrength = terrain_ibl_diffuse_strength(fogParams);
    lightResult.xyz += irradiance * diffuseEnergy * OSE_IBL_DIFFUSE_INTENSITY * terrainDiffuseIblStrength * oseSsao.x;

    float specularMip = saturate(surfaceRoughness) * OSE_IBL_MAX_SPECULAR_MIP;
    float3 prefilteredEnvironment = prefilteredEnvMap.SampleLevel(
        prefilteredEnvSam,
        dominantReflection,
        specularMip).xyz * environmentTint;

    // Lagarde specular occlusion + geometric horizon fade from the screen-space AO.
    float specularAO = saturate(pow(max(NdotVForIBL + oseSsao.x, 1e-4), exp2(-16.0 * surfaceRoughness - 1.0)) - 1.0 + oseSsao.x);
    float3 worldGeoNormal = safe_normalize(mul(inverseViewMatrix, float4(safe_normalize(vViewNormal), 0.0)).xyz);
    float horizonVis = saturate(1.0 + dot(worldReflection, worldGeoNormal));
    horizonVis *= horizonVis;
    specularResult.xyz += prefilteredEnvironment
                        * multiScatterSpec
                        * OSE_IBL_SPECULAR_INTENSITY
                        * OSE_TERRAIN_IBL_SPECULAR_SCALE
                        * specularAO * horizonVis;
#elif defined(ENHANCED_MODE)
    float NdotVForFill = saturate(dot(viewNormal, eyeDir));
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    float3 grazingFresnel = fresnel_schlick(NdotVForFill, surfaceF0);
    lightResult.xyz += sceneAmbient.xyz * grazingFresnel * (1.0 - surfaceRoughness) * 0.15 * oseSsao.x;
#else
    lightResult.xyz += sceneAmbient.xyz * pow(1.0 - NdotVForFill, 4.0) * 0.10 * oseSsao.x;
#endif
#endif
#if defined(ENHANCED_MODE) && (defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED))
    // Standing water mirrors the overcast sky; the fog colour is its horizon.
    if (terrainPuddle > 0.0)
    {
        float puddleFresnel = fresnel_schlick(saturate(dot(viewNormal, eyeDir)), float3(0.02, 0.02, 0.02)).x;
        float3 puddleSky = saturate(fogColour.xyz);
#if OSE_LINEAR_LIGHT_ACTIVE
        puddleSky = srgb_to_linear(puddleSky);
#endif
        specularResult.xyz += puddleSky * puddleFresnel * terrainPuddle;
    }
#endif
#endif

    float4 diffuseTex = diffuseMap.Sample(diffuseSam, vTexCoord);
#if OSE_LINEAR_LIGHT_ACTIVE
    // Terrain diffuse (t0) is artist-authored COLOR. Decode RGB only.
    // diffuseTex.a is the detail-blend weight consumed further down and must
    // stay in its numerical space.
    diffuseTex.rgb = srgb_to_linear(diffuseTex.rgb);
#endif

    // Per-vertex terrain tint. It multiplies the decoded albedo directly, so it
    // is authored COLOR and needs the same transfer function - leaving it
    // encoded would multiply a linear albedo by a gamma-space tint. BZCC applies
    // the equivalent decode to every vertex-colour layout it ships, terrain
    // (layout 8) included: pow(COLOR.rgb, 2.2) with alpha passed through
    // untouched. See reverse_engineering/bzcc_bzr_dx11_probe.
    //
    // Stage A is scoped to the per-pixel path, so this happens here rather than
    // in the vertex stage as BZCC does. The tint is therefore interpolated
    // encoded and decoded afterwards; over a single triangle that is a small
    // deviation, and it is what lets Default/Retro keep sharing these vertex
    // programs unmodified.
    //
    // vColor.a is untouched: it is the terrain output alpha, not colour.
    //
    // The vertex colour is 0..1, but MSAA shades edge pixels outside the
    // triangle, where it extrapolates without limit on a grazing crest. The
    // FP16 target keeps that and bloom turns it into a white flash (#1613).
    float3 vertexTint = saturate(vColor.xyz);
#if OSE_LINEAR_LIGHT_ACTIVE
    vertexTint = srgb_to_linear(vertexTint);
#endif

#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // Snow replaces the albedo; the detail multiply below still textures it.
    float3 snowAlbedo = ose_snow_albedo(surfaceSnow);
#if !OSE_LINEAR_LIGHT_ACTIVE
    snowAlbedo = sqrt(snowAlbedo);
#endif
    float3 surfaceAlbedo = vertexTint * diffuseTex.xyz;
    if (surfaceSnow.w > 0.002)
    {
        // The ground seen one depth down, absorbed bluer along the refracted
        // path, with the world-space fracture sheets and bubbles lit inside;
        // the detail multiply below scratches over them.
        float2 iceDx = ddx(vTexCoord);
        float2 iceDy = ddy(vTexCoord);
#if defined(OPENSHIM_TERRAIN_HD) && defined(OPENSHIM_PAINT_ICE) && OPENSHIM_PAINT_ICE
        // The mask already came from the pack's ice layers.
        float3 iceNear = OpenShimPaintIceDeep(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO, iceDeepXZ);
#if OSE_LINEAR_LIGHT_ACTIVE
        iceNear = srgb_to_linear(iceNear);
#endif
#elif defined(OPENSHIM_TERRAIN_HD)
        float3 iceNear = diffuseTex.xyz;
#if OSE_LINEAR_LIGHT_ACTIVE
        iceMask *= ose_ice_mask(sqrt(iceNear));
#else
        iceMask *= ose_ice_mask(iceNear);
#endif
#else
        float3 iceNear = diffuseMap.SampleGrad(diffuseSam, vTexCoord + iceOffset, iceDx, iceDy).xyz;
#if OSE_LINEAR_LIGHT_ACTIVE
        iceNear = srgb_to_linear(iceNear);
#endif
#endif
        float3 iceDeep = iceNear * OSE_ICE_DEEP_TINT * iceLayers.rgb
            + iceLayers.a * float3(0.75, 0.86, 0.95) * (0.6 + 0.4 * iceLayers.rgb);
#if defined(DETAILMAP_ENABLED)
        iceDeep *= lerp(float3(1.0, 1.0, 1.0),
            detail_modulation(detailMap.SampleGrad(detailSam, (vTexCoord + iceOffset * 1.6) * 32.0,
                iceDx * 32.0, iceDy * 32.0).xyz), 0.8);
#endif
        surfaceAlbedo = lerp(surfaceAlbedo, vertexTint * iceDeep, iceMask * 0.55);
        // Red-brown lineae stain the ice surface (over the depth layers, under snow).
        float3 lineaeTint = OSE_LINEAE_TINT;
#if !OSE_LINEAR_LIGHT_ACTIVE
        lineaeTint = sqrt(lineaeTint);
#endif
        surfaceAlbedo *= lerp(float3(1.0, 1.0, 1.0), lineaeTint, iceLineae * iceMask * 0.75);
    }
    if (dustCover > 0.0)
    {
        float3 dustAlbedo = surfaceDust.rgb;
#if !OSE_LINEAR_LIGHT_ACTIVE
        dustAlbedo = sqrt(dustAlbedo);
#endif
        surfaceAlbedo = ose_dust_blend(surfaceAlbedo, dustAlbedo, dustCover);
    }
    if (terrainWet > 0.0)
    {
        // Porous darkening with a touch more saturation, then deep water.
        float wetLuma = dot(surfaceAlbedo, float3(0.299, 0.587, 0.114));
        surfaceAlbedo = max(lerp(float3(wetLuma, wetLuma, wetLuma), surfaceAlbedo, 1.0 + 0.2 * terrainWet), 0.0);
        surfaceAlbedo *= 1.0 - 0.38 * terrainWet;
        surfaceAlbedo *= 1.0 - 0.65 * terrainPuddle;
    }
    oColor.xyz = lightResult.xyz * ose_snow_blend(surfaceAlbedo, snowAlbedo, snowCover);
#else
    oColor.xyz = lightResult.xyz * vertexTint * diffuseTex.xyz;
#endif

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    oColor.xyz += specularResult.xyz;
#endif

    float3 emissiveContribution = float3(0.0, 0.0, 0.0);
#if defined(EMISSIVEMAP_ENABLED)
    float3 emissiveTex = emissiveMap.Sample(emissiveSam, vTexCoord).xyz;
#if OSE_LINEAR_LIGHT_ACTIVE
    // Terrain emissive is artist-authored COLOR. Decode at the sample, ahead of
    // the detail multiplication and the atmospheric transmission below.
    emissiveTex = srgb_to_linear(emissiveTex);
#endif
#if defined(ENHANCED_MODE)
    emissiveContribution = emissiveTex.xyz;
#else
    oColor.xyz += emissiveTex.xyz;
#endif
#endif

#if defined(DETAILMAP_ENABLED)
    // Stage A deliberately does NOT decode the detail map, even under
    // OSE_LINEAR_LIGHT=1. Mathematically this is modulation data, not COLOR: the
    // "* 2.0" below makes a stored 0.5 the neutral 1.0 multiplier. An sRGB
    // decode would turn 0.5 into ~0.214, so the neutral point would become
    // ~0.43 and the whole terrain would darken by more than half. Treat the
    // detail texture as numerical modulation and leave it alone.
    float3 detailTex = detail_modulation(detailMap.Sample(detailSam, vTexCoord * 8.0).xyz);
    float3 fullbrightDetail = float3(1.0, 1.0, 1.0);
#if defined(ENHANCED_MODE)
    float detailDistance = saturate(vDepth * 0.015);
    float3 detailColor = lerp(detailTex, fullbrightDetail, detailDistance);
    float3 detailTexNear = detail_modulation(detailMap.Sample(detailSam, vTexCoord * 32.0).xyz);
    float detailNearFade = saturate(vDepth * 0.08);
    detailColor *= lerp(lerp(detailTexNear, fullbrightDetail, 0.5), fullbrightDetail, detailNearFade);
#else
    float detailDistance = saturate(vDepth * 0.025);
    float3 detailColor = lerp(detailTex, fullbrightDetail, detailDistance);
#endif
#if defined(OG_RETRO_MODE)
    // 1.5 had no terrain detail texture.
    float3 detailMultiplier = float3(1.0, 1.0, 1.0);
#else
    float3 detailMultiplier = lerp(float3(1.0, 1.0, 1.0), detailColor, diffuseTex.a);
#endif
    oColor.xyz *= detailMultiplier;
#if defined(ENHANCED_MODE)
    // Keep pre-atmosphere terrain emissive behavior identical to the old
    // combined-color detail multiply before applying reduced extinction.
    emissiveContribution *= detailMultiplier;
#endif
#endif

#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    float cameraRelativeWorldHeight = 0.0;
    float horizonFactor = 0.0;
#if defined(IBL_ENABLED)
    float3 cameraRelativeWorldPosition = mul(inverseViewMatrix, float4(viewPos, 0.0)).xyz;
    float3 worldViewRay = safe_normalize(mul(inverseViewMatrix, float4(safe_normalize(viewPos), 0.0)).xyz);
    cameraRelativeWorldHeight = cameraRelativeWorldPosition.y;
    horizonFactor = compute_horizon_factor(worldViewRay);
#endif

    float fogValue;
    float heightContribution;
    float sunScatter;
    float3 atmosphereColour;
    float surfaceTransmission;
    float emissiveTransmission;
    compute_enhanced_atmosphere(
        viewPos,
        fogParams,
        fogColour.xyz,
        sceneAmbient.xyz,
        lightPosition[0],
        lightDiffuse[0].xyz,
        lightCount,
        cameraRelativeWorldHeight,
        horizonFactor,
        fogValue,
        heightContribution,
        sunScatter,
        atmosphereColour,
        surfaceTransmission,
        emissiveTransmission);

#if defined(OSE_FOG_WAKES_DECLARED)
    // Interactive fog wakes: ground mist sits inside the existing atmosphere,
    // so distant mist is attenuated by it like any other surface colour.
    float fogWakeTransmittance = ose_fog_wake_transmittance(viewPos, inverseViewMatrix);
    if (fogWakeTransmittance < 1.0)
    {
        float3 fogWakeColour = ose_fog_wake_colour(atmosphereColour, sceneAmbient.xyz, lightDiffuse[0].xyz);
        oColor.xyz = lerp(fogWakeColour, oColor.xyz, fogWakeTransmittance);
        emissiveContribution *= fogWakeTransmittance;
    }
#endif

#if OSE_LINEAR_LIGHT_ACTIVE
    float hdrFlagVal = oseHdrLinearFlag.Load(int3(0, 0, 0));
    bool hdrVolFogOwned = (abs(hdrFlagVal - OSE_HDR_VOLFOG_MAGIC) <= 0.01);
    if (hdrVolFogOwned)
    {
        // VolumetricFog owns 3D atmospheric extinction + shadowed sun shafts +
        // headlights/explosions in post; keep clean linear HDR surfaces here.
        oColor.xyz += emissiveContribution;
    }
    else
#endif
    {
        float surfaceLuminance = luminance_legacy(oColor.xyz);
        float3 aerialSurface = lerp(
            oColor.xyz,
            float3(surfaceLuminance, surfaceLuminance, surfaceLuminance),
            fogValue * OSE_ATMOS_AERIAL_DESATURATION);
        oColor.xyz = aerialSurface * surfaceTransmission
                   + atmosphereColour * fogValue
                   + emissiveContribution * emissiveTransmission;
    }

#if OSE_ATMOS_DEBUG_MODE == 1
    oColor.xyz = float3(fogValue, fogValue, fogValue);
#elif OSE_ATMOS_DEBUG_MODE == 2
    oColor.xyz = float3(heightContribution, heightContribution, heightContribution);
#elif OSE_ATMOS_DEBUG_MODE == 3
    oColor.xyz = float3(sunScatter, sunScatter, sunScatter);
#elif OSE_ATMOS_DEBUG_MODE == 4
    oColor.xyz = atmosphereColour;
#endif
#else
#if defined(ENHANCED_MODE) && defined(EMISSIVEMAP_ENABLED)
    oColor.xyz += emissiveContribution;
#endif
#if defined(OG_RETRO_MODE)
    // BZ 1.5 FogAndLumaLighting: z + |x|/2 distance, GroundFogTop/Bottom height
    // push, and InitFogTable's piecewise-linear FogBreak curve.
#if !defined(VERTEX_LIGHTING)
    float fogDist = vDepth + abs(viewPos.x) * 0.5;
    if (ogGroundFog.w > 0.5 && fogDist > ogGroundFog.z)
    {
        float worldY = mul(inverseViewMatrix, float4(viewPos, 1.0)).y;
        if (worldY < ogGroundFog.x)
        {
            float heightFrac = saturate((ogGroundFog.x - worldY) / max(ogGroundFog.x - ogGroundFog.y, 1e-3));
            float fogSpan = (fogParams.w > 1e-6) ? (1.0 / fogParams.w) : 0.0;
            fogDist += heightFrac * fogSpan;
        }
    }
#else
    float fogDist = vDepth;
#endif
    float fogValue = og15_fog_factor(saturate((fogDist - fogParams.y) * fogParams.w), ogRetroParams.x);
#else
    float fogValue = saturate((vDepth - fogParams.y) * fogParams.w);
#endif
    oColor.xyz = lerp(oColor.xyz, fogColour.xyz, fogValue);
#endif

#if OSE_LINEAR_LIGHT_ACTIVE
    // Stage A single output encode. Everything above - direct lighting, GGX,
    // IBL, emissive, detail modulation, Phase 3 atmosphere and aerial
    // perspective - has run on linearized COLOR input, so encode exactly once
    // here, as late as the opaque pixel pipeline allows, because the bound
    // render target is an ordinary non-sRGB UNORM surface that will not do it
    // for us. Alpha is not a display-encoded quantity and is written untouched.
    float hdrOutFlag = oseHdrLinearFlag.Load(int3(0, 0, 0));
    if (abs(hdrOutFlag - OSE_HDR_LINEAR_MAGIC) > 0.01 &&
        abs(hdrOutFlag - OSE_HDR_VOLFOG_MAGIC) > 0.01)
        oColor.rgb = linear_to_srgb(oColor.rgb);
#endif
#if defined(OSE_SSAO_DECLARED)
    if (oseSsao.y > 0.5)
        oColor.xyz = ose_ssao_debug(oseSsao);
#endif

#if defined(OG_RETRO_MODE)
    // 1.5 drew each terrain tile opaque, so Retro ignores Redux's faded patch
    // edges (as TerrainTileBlend = 0 does) and leaves the tiles unblended.
    oColor.a = 1.0;
#else
    // MSAA evaluates edge pixels outside the triangle, so this can leave 0..1.
    // An 8-bit target clamps it before blending; the FP16 one does not, and the
    // blend then scales the sky behind into a flash of colour.
    oColor.a = saturate(vColor.a);
#endif

#if defined(LOGDEPTH_ENABLE)
    const float C = 0.1;
    const float far = 1e+09;
    const float offset = 1.0;
    oDepth = log(C * vDepth + offset) / log(C * far + offset);
#endif
}
