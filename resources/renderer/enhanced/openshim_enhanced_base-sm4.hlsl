#include "openshim_surface_reactions.hlsl"
// DX11 SM4 shader path for the OpenShim canonical Enhanced renderer.
// Enhanced mode uses the experimental legacy-compatible GGX direct-lighting model.
// IBL_ENABLED layers static split-sum image-based lighting onto that DX11 path.
// Keep this file synchronized with openshim_enhanced_terrain-sm4.hlsl for shared PBR helpers.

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
// This is deliberately NOT a globally linear renderer: fixed-function blending,
// MSAA resolve, UI/overlays and engine-supplied RGB constants are all out of
// scope. See Docs/DX11_COLOR_SPACE_AUDIT.md.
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
// Radial smooth fog (DX11 Enhanced only)
// -----------------------------------------------------------------------------
// Keep this block synchronized with openshim_enhanced_terrain-sm4.hlsl.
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

// DX11 Enhanced PSSM v2. The program/material pair enables this only for the
// en-high-pssm scheme; Classic, DX9 and non-PSSM variants retain the original
// receiver path. Values are named here so visual tuning cannot become a set of
// unrelated literals spread through the shader.
#ifndef OSE_ENHANCED_PSSM_V2
#define OSE_ENHANCED_PSSM_V2 0
#endif

#if defined(ENHANCED_MODE) && defined(SHADOWRECEIVER) \
 && defined(PSSM_ENABLED) && (OSE_ENHANCED_PSSM_V2 != 0)
#define OSE_ENHANCED_PSSM_V2_ACTIVE 1
#else
#define OSE_ENHANCED_PSSM_V2_ACTIVE 0
#endif

// Ogre PSSM expands adjacent split cameras by one world unit on each side.
// Blend across exactly that overlap, so two cascades are sampled only where
// both projections are valid.
#define OSE_PSSM_CASCADE_BLEND_HALF_WIDTH 1.0

// Fade only the last 24 units of the 256-unit PSSM range. The fade is applied
// to shadow contribution, and geometry beyond the range performs no lookup.
#define OSE_PSSM_FAR_FADE_WIDTH 24.0

// Conservative BZR-scale adaptation of BZCC's distance-growing normal offset.
// BZCC ships 0.2 + 0.001 * depth; these smaller, bounded values reduce acne
// without importing its scene-scale assumptions or a large contact offset.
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
// The caster writes raw post-projection depth and this receiver compared it raw:
// no constant bias, no slope-scaled term, no normal offset. A surface then
// shadows itself wherever its own interpolated depth quantises to just behind
// the depth stored in the map.
//
// The error scales with how far the receiver's depth travels across one shadow
// texel, which is proportional to tan(angle between surface normal and light) --
// hence a constant floor plus a slope-scaled term. tan grows without bound at
// grazing incidence, so the slope is clamped; unclamped it produces the opposite
// artefact, shadows visibly detaching from their casters.
//
// Units are post-projection depth, where a cascade spans 0..1, so these are
// deliberately small. NOT VALIDATED IN GAME: this profile runs the
// 'high-noshadow' viewport scheme, so PCF_Filter never executes and there was no
// acne to photograph. Treat the defaults as a starting point -- raise
// OSE_SHADOW_CONSTANT_BIAS if acne survives, lower it if shadows detach from
// their casters at contact points.
static const float OSE_SHADOW_CONSTANT_BIAS = 0.0015;
static const float OSE_SHADOW_SLOPE_BIAS    = 0.0035;
static const float OSE_SHADOW_MAX_SLOPE     = 4.0;

// Takes the GEOMETRIC surface-to-light cosine, not a normal-mapped one: biasing
// by a perturbed normal would make the bias swing with texture detail and
// reintroduce acne along normal-map edges.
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
    // Four bilinear comparison taps provide a compact 3x3-equivalent tent
    // footprint, as BZCC's four-tap hardware PCF does; symmetric half-texel
    // offsets fit Ogre's projected-coordinate convention.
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
    // Invalid projected coordinates can otherwise create INF/NaN values on DX11.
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
// Compute a cotangent frame from derivatives for meshes without authored tangents.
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
// Retro reproduces Battlezone 1.5's D3D object lighting, read from the 1.5.2
// decompile (ReadTerrainIni, ComputeRenderQuality, Apply_Simple_Light_Model):
// a grey per-vertex luma of effAmbient + (1 - effAmbient) * N.L, where
// effAmbient = max(CarAmbient, inShadow 56/255) before (1 - effAmbient) is
// computed, N.L at or below 0.01 counts as unlit, and entities in shadow drop
// to effAmbient (ShadowLuma = CarAmbient on all stock TRNs). The light is white
// with no specular, normal, or emissive maps. Redux feeds unclamped Sun_Ambient
// (default CarAmbient) and Sun_Diffuse (default 1 - CarAmbient), so we cap the
// total at 1.0 and clamp ambient before deriving the sun term.
static const float OG15_LUMA_FLOOR = 56.0 / 255.0;
static const float OG15_NDOTL_CUTOFF = 0.01;

// 1.5 interpolated a per-vertex luma (Gouraud); a renormalised interpolated
// normal matches it closely on BZ's low-poly models.
float og15_ndotl(float3 interpolatedNormal, float3 toLight)
{
    float ndl = dot(interpolatedNormal, toLight);
    return (ndl > OG15_NDOTL_CUTOFF) ? ndl : 0.0;
}

float3 og15_object_light(float3 ambient, float3 sun, float ndl, float castShadow, float shadowLuma)
{
    float rawAmb = luminance_legacy(ambient);
    float rawSun = luminance_legacy(sun);
    float total = min(rawAmb + rawSun, 1.0);
    float effAmb = max(rawAmb, OG15_LUMA_FLOOR);
    float effSun = max(total - effAmb, 0.0);
    float litLuma = effAmb + effSun * ndl;
    float shadowTarget = (shadowLuma > 0.0) ? max(shadowLuma, OG15_LUMA_FLOOR) : effAmb;
    return saturate(lerp(shadowTarget, litLuma, castShadow)).xxx;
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

// Piecewise IEC 61966-2-1 sRGB transfer functions. These are deliberately the
// real piecewise curves, not pow(x, 2.2) / pow(x, 1/2.2) approximations, so the
// A/B experiment measures a correct decode rather than an approximation error.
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

#if defined(ENHANCED_MODE)
// Close-range normal-map boost. The legacy DXT1 normals carry block noise, so
// a strong boost sharpens the artefacts as much as the detail (BZCC applies
// none to its BC5 normals); 1.25 keeps some bite without the speckle.
static const float OSE_NORMAL_SHARPEN = 1.25;

float3 sharpen_normal_map(float3 normalTex)
{
    float2 sharpenedXY = normalTex.xy * OSE_NORMAL_SHARPEN;
    float sharpenedZ = max(normalTex.z, 0.20);
    return safe_normalize(float3(sharpenedXY, sharpenedZ));
}

// -----------------------------------------------------------------------------
// Legacy-PBR calibration
// -----------------------------------------------------------------------------
// BZR assets are legacy diffuse/specular/normal/emissive materials. These
// constants deliberately remap that data conservatively instead of pretending
// that a metallic/roughness texture set exists.
//
// With OSE_LINEAR_LIGHT=0 (default) texture samples are consumed in the space
// Ogre provides and these constants keep their original meaning. With
// OSE_LINEAR_LIGHT=1 the COLOR textures arrive decoded to linear, so none of
// these values are physically meaningful any more - they are held fixed on
// purpose so the first A/B capture shows the raw effect of the transfer
// functions rather than a recalibration.
static const float OSE_PI = 3.14159265359;
static const float OSE_PBR_MIN_ROUGHNESS = 0.12;
static const float OSE_PBR_MAX_ROUGHNESS = 0.92;
// Opt-in ORM PBR materials (#1976) span a wider roughness range than legacy
// shininess remapping so polished metal (0.1) and matte paint/rubber (0.9)
// separate cleanly while staying well clear of GGX singularities.
static const float OSE_PBR_ORM_MIN_ROUGHNESS = 0.045;
static const float OSE_PBR_ORM_MAX_ROUGHNESS = 0.95;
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
// Spec-map peak at which F0 is no longer masked. The Redux Grizzly's spec map has
// p10/p50/p90 0.008/0.16/0.37, so the median panel keeps 80% of its F0.
static const float OSE_PBR_SPEC_MASK_FULL = 0.20;
// Legacy light intensities were authored for non-normalized Lambert, so the
// diffuse lobe is scaled by pi (diffuse weight (1-F), as in BZCC) while still
// applying Fresnel energy sharing. Keep this equal in the base and terrain shaders.
static const float OSE_PBR_DIFFUSE_COMPENSATION = OSE_PI;
static const float OSE_PBR_SPECULAR_COMPENSATION = 1.00;

// -----------------------------------------------------------------------------
// Static IBL calibration
// -----------------------------------------------------------------------------
// The bundled neutral environment is intentionally LDR and conservative. These
// values are isolated so visual calibration does not require touching the BRDF.
//
// The intensities are transfer-function dependent and MUST track OSE_LINEAR_LIGHT.
// The 0.62/0.82 pair was calibrated against gamma-space albedo, before Stage A
// existed. Once COLOR textures arrive decoded to linear, the same pair roughly
// doubles lit-surface luminance and coats the scene in a flat ambient haze
// (measured on misn02b: distant terrain +128%, shadowed slopes +142% over the
// non-linear baseline). Applying the linear pair to the non-linear path fails
// just as badly in the other direction (-67% on the same regions), so the two
// cases are calibrated separately rather than sharing one constant.
#if OSE_LINEAR_LIGHT_ACTIVE
static const float OSE_IBL_DIFFUSE_INTENSITY = 0.20;
static const float OSE_IBL_SPECULAR_INTENSITY = 0.25;
// True PBR metals (metallic=1) have no diffuse term and rely on IBL specular
// for indirect radiance; 0.25 leaves bare steel/brass too dark in shadow (#1976).
static const float OSE_PBR_IBL_SPECULAR_INTENSITY = 0.70;
#else
static const float OSE_IBL_DIFFUSE_INTENSITY = 0.62;
static const float OSE_IBL_SPECULAR_INTENSITY = 0.82;
static const float OSE_PBR_IBL_SPECULAR_INTENSITY = 1.00;
#endif
// Boost for the non-IBL hemisphere fallback (Medium/Low LOD) on PBR materials
// so metallic surfaces match High IBL brightness across the 250/300m LOD switch.
static const float OSE_PBR_HEMI_SPECULAR_BOOST = 1.35;
static const float OSE_IBL_LEGACY_AMBIENT_RETAIN = 0.20;
static const float OSE_IBL_SCENE_TINT_STRENGTH = 0.18;
// openshim_ibl_neutral_prefilter.dds is authored at 128px with mips 0..7.
static const float OSE_IBL_MAX_SPECULAR_MIP = 7.0;

// ACT_MAP_ENABLED (set by a mod's own program wrapper, e.g. Campaign
// Reimagined) binds one more texture after brdfLut: baked AO/curvature/
// thickness. 1 = full baked AO on indirect light, 0 = ignore it.
// TEAM_PAINT_ENABLED binds one more texture: right after actMap when
// ACT_MAP_ENABLED is also set (mod wrappers), else right after brdfLut
// (OpenShim's own en-high programs). RGB = camo pattern (sRGB), A = paint
// weight. OSE_TEAM_MASK_R reads the weight from .r instead (OpenShim's
// single-channel BC4 masks).
// OSE_TEAM_PATTERN binds a tiling 4-channel weight texture (teamPatternMap)
// right after teamMap, plus four palette uniforms (teamPal0..3; pal0.w = UV
// tile scale, pal1.w = brightness gain).
// teamPaint is a plain float4 uniform the program declares (default 0) and
// is set per material clone. It is off unless a > 1.5:
//   1.5 < a < 2.5, rgb > 0 : solid paint in that colour, shaded by albedo lum
//   1.5 < a < 2.5, rgb = 0 : camo from teamMap.rgb, brightness (a - 2)
//   a >= 2.5 (OSE_TEAM_PATTERN) : 4-colour pattern from teamPatternMap * pal0..3
#if defined(TEAM_PAINT_ENABLED)
// Mid-grey hull luminance the camo is normalised to: 0.30 sRGB.
#if OSE_LINEAR_LIGHT_ACTIVE
static const float OSE_TEAM_CAMO_REF = 0.0732;
#else
static const float OSE_TEAM_CAMO_REF = 0.30;
#endif
#if defined(OSE_TEAM_PATTERN)
float3 ose_team_paint(float3 albedo, float4 mask, float4 tint,
                      float4 patWeights, float4 pal0, float4 pal1, float4 pal2, float4 pal3)
#else
float3 ose_team_paint(float3 albedo, float4 mask, float4 tint)
#endif
{
    if (tint.a < 1.5)
        return albedo;
    const float3 lumW = float3(0.2126, 0.7152, 0.0722);
    float lum = dot(albedo, lumW);
    float3 paint;
#if defined(OSE_TEAM_PATTERN)
    // pal0.w is 0 until a pattern is set. Campaign Reimagined's co-op host camo
    // (rgb 0, alpha 2.65) must still take the mask-RGB branch below.
    if (tint.a >= 2.5 && pal0.w > 0.0)
    {
        float gain = pal1.w > 0.001 ? pal1.w : 1.0;
        float3 patCol = (patWeights.r * pal0.rgb + patWeights.g * pal1.rgb +
                         patWeights.b * pal2.rgb + patWeights.a * pal3.rgb) * gain;
#if OSE_LINEAR_LIGHT_ACTIVE
        patCol = srgb_to_linear(patCol);
#endif
        paint = saturate(patCol * lum / OSE_TEAM_CAMO_REF);
    }
    else
#endif
    if (max(tint.r, max(tint.g, tint.b)) < 0.004)
    {
        // Camo RGB (sRGB) scaled by the brightness in alpha, as authored.
        float3 teamCamo = mask.rgb * saturate(tint.a - 2.0);
#if OSE_LINEAR_LIGHT_ACTIVE
        teamCamo = srgb_to_linear(teamCamo);
#endif
        paint = saturate(teamCamo * lum / OSE_TEAM_CAMO_REF);
    }
    else
    {
        float3 teamTint = tint.rgb;
#if OSE_LINEAR_LIGHT_ACTIVE
        teamTint = srgb_to_linear(teamTint);
#endif
        paint = saturate(teamTint * lum / max(dot(teamTint, lumW), 1e-4));
    }
#if defined(OSE_TEAM_MASK_R)
    return lerp(albedo, paint, saturate(mask.r));
#else
    return lerp(albedo, paint, saturate(mask.a));
#endif
}
#endif

#ifndef OSE_ACT_AO_STRENGTH
#define OSE_ACT_AO_STRENGTH 1.0
#endif
// Share of the baked AO also applied to direct (sun/local) light. Not
// physical, but without it crevices on sunlit faces never read.
#ifndef OSE_ACT_DIRECT_AO
#define OSE_ACT_DIRECT_AO 0.4
#endif
// Cavity darkening from the curvature channel (concave texels, g < 0.5)
// on the whole lit surface, specular included.
#ifndef OSE_ACT_CAVITY
#define OSE_ACT_CAVITY 0.35
#endif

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

// Radial view-space fog factor. Shared verbatim with openshim_enhanced_terrain-sm4.hlsl.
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
    // Enhanced lighting composites in linear space and encodes once at output,
    // so decode the constant here just like colour textures. Without this, the
    // final encode brightens Mars' rust fog into a pale cream.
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

// Legacy Blinn-Phong exponent n maps to GGX alpha = sqrt(2 / (n + 2)) (Walter et al.;
// BZCC's object shaders use exactly this). distribution_ggx squares its roughness
// input into alpha, so return perceptual roughness = sqrt(alpha).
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
    // Weakly blend toward the authored tint so old bright specular maps can read
    // as reflective without turning every high value into chrome.
    float3 f0 = saturate(lerp(float3(OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0),
                              tint * strength,
                              saturate(peak * 0.90)));
    // Dark spec texels (grime, seams, cavities) mask the reflection, as in Classic
    // Redux and BZCC, where F0 is matSpec * specTex, instead of keeping the 0.04 floor.
    return f0 * saturate(peak / OSE_PBR_SPEC_MASK_FULL);
}

float derive_legacy_roughness(float materialShininess, float specularMask)
{
    float roughness = legacy_shininess_to_roughness(materialShininess);
    // Legacy artists often used stronger specular for smoother regions, but
    // intensity and roughness are distinct. Keep this influence deliberately weak.
    float smoothnessBias = (specularMask - 0.5) * 2.0;
    roughness *= 1.0 - smoothnessBias * OSE_PBR_SPECULAR_ROUGHNESS_INFLUENCE;
    return clamp(roughness, OSE_PBR_MIN_ROUGHNESS, OSE_PBR_MAX_ROUGHNESS);
}

float filter_roughness_from_normal_variance_range(float3 N, float roughness, float minR, float maxR)
{
    float3 dNdx = ddx(N);
    float3 dNdy = ddy(N);
    float variance = max(dot(dNdx, dNdx), dot(dNdy, dNdy));
    variance = min(variance * OSE_PBR_NORMAL_VARIANCE_SCALE, OSE_PBR_MAX_VARIANCE_ROUGHNESS);

    // Combine in squared perceptual-roughness space. This is conservative, stable,
    // and specifically targets sparkling from high-frequency normal variation.
    float filtered = sqrt(max(roughness * roughness + variance, 0.0));
    return clamp(filtered, minR, maxR);
}

float filter_roughness_from_normal_variance(float3 N, float roughness)
{
    return filter_roughness_from_normal_variance_range(N, roughness, OSE_PBR_MIN_ROUGHNESS, OSE_PBR_MAX_ROUGHNESS);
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

// BZCC's analytic environment BRDF, with its constants unchanged
// (Docs/bzcc_shader_reference/objects.md 5.6). gloss = log2(Blinn-Phong power) / 10.
float3 bzcc_env_brdf(float3 F0, float gloss, float NdotV)
{
    float a = (25.0 / 24.0) * gloss * min(exp2(-9.28 * NdotV), 0.475)
            + (7.0 / 384.0) * gloss - (1.0 / 64.0);
    float b = 0.75 + 0.25 * gloss - a;
    return saturate(F0 * b + a);
}

// Inverse of legacy_shininess_to_roughness: alpha = r^2 and power = 2 / alpha^2 - 2.
float roughness_to_env_gloss(float roughness)
{
    float alpha = max(roughness * roughness, 1e-3);
    float power = max(2.0 / (alpha * alpha) - 2.0, 1.0);
    return saturate(log2(power) * 0.1);
}

// Without an environment map, reflect a sky/ground hemisphere: the linear
// mission fog colour above the horizon, and a dim ground below it. Rough
// surfaces get a wider transition. BZCC also fades downward reflections
// towards its map's average colour, which the ground term stands in for.
static const float OSE_ENV_HEMISPHERE_INTENSITY = 0.5;
// legacy_specular_to_f0 reaches 0.45; BZCC's F0 is matSpec * specTex, which is
// at most 0.2 on the Redux Grizzly. Scale F0 for the environment term only.
static const float OSE_ENV_F0_SCALE = 0.45;

float3 hemisphere_environment(float worldReflectionY, float3 skyLinear, float3 sceneAmbient, float gloss)
{
    float3 ground = skyLinear * 0.15 + sceneAmbient * 0.50;
    float width = lerp(0.60, 0.12, gloss);
    float t = smoothstep(-width, width * 0.5, worldReflectionY);
    return lerp(ground, skyLinear, t) * OSE_ENV_HEMISPHERE_INTENSITY;
}

float3 ibl_scene_tint(float3 sceneAmbient, float3 fogColour)
{
    // Static maps cannot switch a global object material per mission without an
    // engine-side environment selector. A deliberately weak tint lets the same
    // neutral environment inherit some map atmosphere while texture aliases remain
    // available for explicit theme-specific overrides.
    float3 sceneTint = saturate(sceneAmbient + fogColour * 0.35);
    return lerp(float3(1.0, 1.0, 1.0), sceneTint, OSE_IBL_SCENE_TINT_STRENGTH);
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

    // Lambertian diffuse has no view term: it is albedo/PI * N.L, and nothing in
    // it depends on where the surface is being looked at from. The N.V test
    // below belongs to the SPECULAR branch only -- the microfacet denominator
    // divides by N.V, so that term genuinely has to bail. Testing both outputs
    // against it meant any texel whose normal tipped even slightly away from the
    // camera lost ALL of its direct light in one step and dropped to the ambient
    // floor, producing hard-edged near-black patches with flat interiors that
    // slid across the surface as the camera moved.
    //
    // This is the same defect that produced the terrain "black water"; see the
    // longer note in openshim_enhanced_terrain-sm4.hlsl. It shows on models wherever a
    // normal-mapped surface is seen near edge-on -- hull flanks, tracks, and the
    // curved shoulders of buildings.
    if (NdotL <= 0.0)
        return;

    float3 H = safe_normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    // VdotH is well defined whatever N.V does, so the diffuse/specular energy
    // split stays valid here.
    float3 F = fresnel_schlick(VdotH, F0);
    // Burley / Disney diffuse micro-roughness response: adds grazing
    // retro-reflection on rough matte hulls/dust without dropping to zero
    // when N.V approaches zero (preserving the terminator fix above).
    float Fd90 = 0.5 + 2.0 * VdotH * VdotH * roughness;
    float fL = 1.0 - NdotL;
    float fL2 = fL * fL;
    float fV = 1.0 - NdotV;
    float fV2 = fV * fV;
    float burley = (1.0 + (Fd90 - 1.0) * (fL2 * fL2 * fL))
                 * (1.0 + (Fd90 - 1.0) * (fV2 * fV2 * fV));
    float diffuseResponse = lerp(1.0, burley, 0.65);
    // No aggressive metallic inference in this milestone: diffuse remains present
    // and is reduced only by Fresnel energy sharing.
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
    // Directional and point lights carry spotParams.z == 0; skip normalize and
    // both pow() calls instead of paying them on every light in the 24-light loop.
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

void base_vertex(
    uniform float4x4 wvpMat,
    uniform float4x4 worldViewMat,
    // Tread texture scroll (Docs/TRACKED_VEHICLES.md): osTreadUV.x is the
    // U phase. A constant 0 unless OpenShim binds it, at run time and only
    // on passes of an ODF-named tread material, to Renderable custom 1411.
    uniform float4 osTreadUV,
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    uniform float4x4 worldMat,
    uniform float4 surfaceSnow,
#endif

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

    in float4 iPosition : POSITION,
    in float2 iTexCoord : TEXCOORD0,
    in float3 iNormal : NORMAL,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    in float3 iTangent : TANGENT,
#endif

#if defined(VERTEX_LIGHTING)
    out float3 vLightResult : COLOR0,
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    out float3 vSpecularResult : COLOR1,
#endif
#endif

    out float2 vTexCoord : TEXCOORD0,
    out float3 vSurfacePosition : TEXCOORD8,

#if !defined(VERTEX_LIGHTING)
    out float3 vViewNormal : TEXCOORD1,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    out float3 vViewTangent : TEXCOORD2,
#endif
    out float3 vViewPosition : TEXCOORD3,
#endif

    out float vDepth : TEXCOORD4,
#if defined(SHADOWRECEIVER)
    out float4 vLightSpacePos1 : TEXCOORD5,
#if defined(PSSM_ENABLED)
    out float4 vLightSpacePos2 : TEXCOORD6,
    out float4 vLightSpacePos3 : TEXCOORD7,
#endif
#endif

    out float4 oPosition : SV_POSITION
)
{
#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // Snow thickness: faces the fragment stage covers are pushed out along
    // their normal by the same cover term, so drifts stand off the hull.
    if (surfaceSnow.x > 0.002 && dot(iNormal, iNormal) > 1e-8)
    {
        float3 snowNormal = normalize(iNormal);
        float snowUp = normalize(mul(worldMat, float4(snowNormal, 0.0)).xyz).y;
        float cover = ose_snow_cover(snowUp, ose_snow_noise(iPosition.xz * 0.7 + iPosition.y * 0.5), surfaceSnow.x);
        iPosition.xyz += snowNormal * (OSE_SNOW_THICKNESS * cover);
    }
#endif
    oPosition = mul(wvpMat, iPosition);
    vTexCoord = iTexCoord + float2(osTreadUV.x, 0.0);

#if defined(VERTEX_LIGHTING)
    float3 vViewPosition, vViewNormal;
#endif
    vViewPosition = mul(worldViewMat, float4(iPosition.xyz, 1.0)).xyz;
    vSurfacePosition = vViewPosition;
    vViewNormal = mul(worldViewMat, float4(iNormal.xyz, 0.0)).xyz;
#if !defined(VERTEX_LIGHTING) && defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    vViewTangent = mul(worldViewMat, float4(iTangent.xyz, 0.0)).xyz;
#endif

    vDepth = oPosition.z;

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
    // Compatibility path for lowest-quality variants. Enhanced PBR is used by
    // the per-pixel EN high tier; do not perturb legacy vertex-lighting behavior.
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

void base_fragment(
    OSE_SURFACE_UNIFORMS
    uniform Texture2D diffuseMap : register(t0),
    uniform SamplerState diffuseSam : register(s0),
#if defined(NORMALMAP_ENABLED)
    uniform Texture2D normalMap : register(t1),
    uniform SamplerState normalSam : register(s1),
#endif
#if defined(SPECULARMAP_ENABLED)
    uniform Texture2D specularMap : register(t2),
    uniform SamplerState specularSam : register(s2),
#endif
#if defined(EMISSIVEMAP_ENABLED)
    uniform Texture2D emissiveMap : register(t3),
    uniform SamplerState emissiveSam : register(s3),
#if defined(ENHANCED_MODE)
    uniform float4 materialEmissive,
#endif
#endif
#if defined(SHADOWRECEIVER)
#if defined(OG_RETRO_MODE)
    // The og- object passes carry only a diffuse map, so their shadow maps sit
    // in texture units 1-3 (matching inverse_texture_size 1-3 and GLSL).
    uniform Texture2D shadowMap1 : register(t1),
    uniform SamplerState shadowSam1 : register(s1),
#if defined(PSSM_ENABLED)
    uniform Texture2D shadowMap2 : register(t2),
    uniform SamplerState shadowSam2 : register(s2),
    uniform Texture2D shadowMap3 : register(t3),
    uniform SamplerState shadowSam3 : register(s3),
#endif
#else
    uniform Texture2D shadowMap1 : register(t4),
    uniform SamplerState shadowSam1 : register(s4),
#if defined(PSSM_ENABLED)
    uniform Texture2D shadowMap2 : register(t5),
    uniform SamplerState shadowSam2 : register(s5),
    uniform Texture2D shadowMap3 : register(t6),
    uniform SamplerState shadowSam3 : register(s6),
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
    uniform TextureCube irradianceMap : register(t7),
    uniform SamplerState irradianceSam : register(s7),
    uniform TextureCube prefilteredEnvMap : register(t8),
    uniform SamplerState prefilteredEnvSam : register(s8),
    uniform Texture2D brdfLut : register(t9),
    uniform SamplerState brdfLutSam : register(s9),
#if defined(ACT_MAP_ENABLED)
    uniform Texture2D actMap : register(t10),
    uniform SamplerState actSam : register(s10),
#if defined(TEAM_PAINT_ENABLED)
    uniform Texture2D teamMap : register(t11),
    uniform SamplerState teamSam : register(s11),
#if defined(OSE_TEAM_PATTERN)
    uniform Texture2D teamPatternMap : register(t12),
    uniform SamplerState teamPatternSam : register(s12),
#endif
#endif
#elif defined(TEAM_PAINT_ENABLED)
    // No actMap: teamMap takes the unit right after brdfLut.
    uniform Texture2D teamMap : register(t10),
    uniform SamplerState teamSam : register(s10),
#if defined(OSE_TEAM_PATTERN)
    uniform Texture2D teamPatternMap : register(t11),
    uniform SamplerState teamPatternSam : register(s11),
#endif
#endif
#elif defined(SHADOWRECEIVER)
    uniform TextureCube irradianceMap : register(t5),
    uniform SamplerState irradianceSam : register(s5),
    uniform TextureCube prefilteredEnvMap : register(t6),
    uniform SamplerState prefilteredEnvSam : register(s6),
    uniform Texture2D brdfLut : register(t7),
    uniform SamplerState brdfLutSam : register(s7),
#if defined(ACT_MAP_ENABLED)
    uniform Texture2D actMap : register(t8),
    uniform SamplerState actSam : register(s8),
#if defined(TEAM_PAINT_ENABLED)
    uniform Texture2D teamMap : register(t9),
    uniform SamplerState teamSam : register(s9),
#if defined(OSE_TEAM_PATTERN)
    uniform Texture2D teamPatternMap : register(t10),
    uniform SamplerState teamPatternSam : register(s10),
#endif
#endif
#elif defined(TEAM_PAINT_ENABLED)
    // No actMap: teamMap takes the unit right after brdfLut.
    uniform Texture2D teamMap : register(t8),
    uniform SamplerState teamSam : register(s8),
#if defined(OSE_TEAM_PATTERN)
    uniform Texture2D teamPatternMap : register(t9),
    uniform SamplerState teamPatternSam : register(s9),
#endif
#endif
#else
    uniform TextureCube irradianceMap : register(t4),
    uniform SamplerState irradianceSam : register(s4),
    uniform TextureCube prefilteredEnvMap : register(t5),
    uniform SamplerState prefilteredEnvSam : register(s5),
    uniform Texture2D brdfLut : register(t6),
    uniform SamplerState brdfLutSam : register(s6),
#if defined(ACT_MAP_ENABLED)
    uniform Texture2D actMap : register(t7),
    uniform SamplerState actSam : register(s7),
#if defined(TEAM_PAINT_ENABLED)
    uniform Texture2D teamMap : register(t8),
    uniform SamplerState teamSam : register(s8),
#if defined(OSE_TEAM_PATTERN)
    uniform Texture2D teamPatternMap : register(t9),
    uniform SamplerState teamPatternSam : register(s9),
#endif
#endif
#elif defined(TEAM_PAINT_ENABLED)
    // No actMap: teamMap takes the unit right after brdfLut.
    uniform Texture2D teamMap : register(t7),
    uniform SamplerState teamSam : register(s7),
#if defined(OSE_TEAM_PATTERN)
    uniform Texture2D teamPatternMap : register(t8),
    uniform SamplerState teamPatternSam : register(s8),
#endif
#endif
#endif
    uniform float4x4 inverseViewMatrix,
#elif defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // World-up for the hemisphere environment fallback.
    uniform float4x4 inverseViewMatrix,
#endif

#if defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // Opt-in ORM PBR (#1976): ormMap (linear R=AO, G=roughness, B=metallic) and
    // optional pbrAlbedoMap (clean sRGB base colour separate from Classic DiffuseMap).
    // Placed right after every existing texture unit so legacy unit indices stay fixed.
#if defined(IBL_ENABLED)
#if defined(PSSM_ENABLED)
#if defined(ACT_MAP_ENABLED) && defined(TEAM_PAINT_ENABLED) && defined(OSE_TEAM_PATTERN)
    uniform Texture2D ormMap : register(t13),
    uniform SamplerState ormSam : register(s13),
    uniform Texture2D pbrAlbedoMap : register(t14),
    uniform SamplerState pbrAlbedoSam : register(s14),
#elif (defined(ACT_MAP_ENABLED) && defined(TEAM_PAINT_ENABLED)) || (defined(TEAM_PAINT_ENABLED) && defined(OSE_TEAM_PATTERN))
    uniform Texture2D ormMap : register(t12),
    uniform SamplerState ormSam : register(s12),
    uniform Texture2D pbrAlbedoMap : register(t13),
    uniform SamplerState pbrAlbedoSam : register(s13),
#elif defined(ACT_MAP_ENABLED) || defined(TEAM_PAINT_ENABLED)
    uniform Texture2D ormMap : register(t11),
    uniform SamplerState ormSam : register(s11),
    uniform Texture2D pbrAlbedoMap : register(t12),
    uniform SamplerState pbrAlbedoSam : register(s12),
#else
    uniform Texture2D ormMap : register(t10),
    uniform SamplerState ormSam : register(s10),
    uniform Texture2D pbrAlbedoMap : register(t11),
    uniform SamplerState pbrAlbedoSam : register(s11),
#endif
#elif defined(SHADOWRECEIVER)
#if defined(ACT_MAP_ENABLED) && defined(TEAM_PAINT_ENABLED) && defined(OSE_TEAM_PATTERN)
    uniform Texture2D ormMap : register(t11),
    uniform SamplerState ormSam : register(s11),
    uniform Texture2D pbrAlbedoMap : register(t12),
    uniform SamplerState pbrAlbedoSam : register(s12),
#elif (defined(ACT_MAP_ENABLED) && defined(TEAM_PAINT_ENABLED)) || (defined(TEAM_PAINT_ENABLED) && defined(OSE_TEAM_PATTERN))
    uniform Texture2D ormMap : register(t10),
    uniform SamplerState ormSam : register(s10),
    uniform Texture2D pbrAlbedoMap : register(t11),
    uniform SamplerState pbrAlbedoSam : register(s11),
#elif defined(ACT_MAP_ENABLED) || defined(TEAM_PAINT_ENABLED)
    uniform Texture2D ormMap : register(t9),
    uniform SamplerState ormSam : register(s9),
    uniform Texture2D pbrAlbedoMap : register(t10),
    uniform SamplerState pbrAlbedoSam : register(s10),
#else
    uniform Texture2D ormMap : register(t8),
    uniform SamplerState ormSam : register(s8),
    uniform Texture2D pbrAlbedoMap : register(t9),
    uniform SamplerState pbrAlbedoSam : register(s9),
#endif
#else
#if defined(ACT_MAP_ENABLED) && defined(TEAM_PAINT_ENABLED) && defined(OSE_TEAM_PATTERN)
    uniform Texture2D ormMap : register(t10),
    uniform SamplerState ormSam : register(s10),
    uniform Texture2D pbrAlbedoMap : register(t11),
    uniform SamplerState pbrAlbedoSam : register(s11),
#elif (defined(ACT_MAP_ENABLED) && defined(TEAM_PAINT_ENABLED)) || (defined(TEAM_PAINT_ENABLED) && defined(OSE_TEAM_PATTERN))
    uniform Texture2D ormMap : register(t9),
    uniform SamplerState ormSam : register(s9),
    uniform Texture2D pbrAlbedoMap : register(t10),
    uniform SamplerState pbrAlbedoSam : register(s10),
#elif defined(ACT_MAP_ENABLED) || defined(TEAM_PAINT_ENABLED)
    uniform Texture2D ormMap : register(t8),
    uniform SamplerState ormSam : register(s8),
    uniform Texture2D pbrAlbedoMap : register(t9),
    uniform SamplerState pbrAlbedoSam : register(s9),
#else
    uniform Texture2D ormMap : register(t7),
    uniform SamplerState ormSam : register(s7),
    uniform Texture2D pbrAlbedoMap : register(t8),
    uniform SamplerState pbrAlbedoSam : register(s8),
#endif
#endif
#else
#if defined(PSSM_ENABLED)
    uniform Texture2D ormMap : register(t7),
    uniform SamplerState ormSam : register(s7),
    uniform Texture2D pbrAlbedoMap : register(t8),
    uniform SamplerState pbrAlbedoSam : register(s8),
#elif defined(SHADOWRECEIVER)
    uniform Texture2D ormMap : register(t5),
    uniform SamplerState ormSam : register(s5),
    uniform Texture2D pbrAlbedoMap : register(t6),
    uniform SamplerState pbrAlbedoSam : register(s6),
#else
    uniform Texture2D ormMap : register(t4),
    uniform SamplerState ormSam : register(s4),
    uniform Texture2D pbrAlbedoMap : register(t5),
    uniform SamplerState pbrAlbedoSam : register(s5),
#endif
#endif
    // x > 0.5: enable ORM PBR path; y > 0.5: sample pbrAlbedoMap instead of diffuseMap; z/w = 0.
    uniform float4 pbrParams,
#endif

    uniform float4 sceneAmbient,
    uniform float4 diffuseColor,
#if defined(TEAM_PAINT_ENABLED)
    uniform float4 teamPaint,
#if defined(OSE_TEAM_PATTERN)
    uniform float4 teamPal0,
    uniform float4 teamPal1,
    uniform float4 teamPal2,
    uniform float4 teamPal3,
#endif
#endif
#if defined(OG_RETRO_MODE)
    uniform float4 ogRetroParams,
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
    uniform float transparency,
#if defined(ENHANCED_MODE)
    uniform float alphaRejectValue,
#endif

#if defined(OSE_INSTANCED_VIEW_TO_LOCAL) && defined(ENHANCED_MODE)
    // Written first among the outputs by the instanced vertex twin
    // (gpu_skinning_hlsl.cpp kWorldToLocalOutput), so first here too.
    in nointerpolation float4 osGpuInstWorldToLocal0 : TEXCOORD12,
    in nointerpolation float4 osGpuInstWorldToLocal1 : TEXCOORD13,
    in nointerpolation float4 osGpuInstWorldToLocal2 : TEXCOORD14,
#endif
#if defined(VERTEX_LIGHTING)
    in float3 vLightResult : COLOR0,
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    in float3 vSpecularResult : COLOR1,
#endif
#endif
    in float2 vTexCoord : TEXCOORD0,
    in float3 vSurfacePosition : TEXCOORD8,
#if !defined(VERTEX_LIGHTING)
    in float3 vViewNormal : TEXCOORD1,
#if defined(NORMALMAP_ENABLED) && defined(VERTEX_TANGENTS)
    in float3 vViewTangent : TEXCOORD2,
#endif
    in float3 vViewPosition : TEXCOORD3,
#endif
    in float vDepth : TEXCOORD4,
#if defined(SHADOWRECEIVER)
    in float4 vLightSpacePos1 : TEXCOORD5,
#if defined(PSSM_ENABLED)
    in float4 vLightSpacePos2 : TEXCOORD6,
    in float4 vLightSpacePos3 : TEXCOORD7,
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
#if defined(OSE_INSTANCED_VIEW_TO_LOCAL) && defined(ENHANCED_MODE)
    // inverse(view * bone0World) as Ogre's inverse_worldview_matrix gives the
    // non-instanced draw: this instance's world-to-local after inverse view.
    float4x4 surfaceViewToLocal = mul(float4x4(osGpuInstWorldToLocal0, osGpuInstWorldToLocal1,
        osGpuInstWorldToLocal2, float4(0.0, 0.0, 0.0, 1.0)), osSurfaceInverseView);
#endif
    float4 reactiveWater = 0.0;
#if defined(SHADOWRECEIVER)
    // Geometric cosine for the slope term. VERTEX_LIGHTING permutations carry no
    // interpolated normal, so they fall back to the constant floor.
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
#if defined(ENHANCED_MODE) && defined(NORMALMAP_ENABLED)
        // Below -0.1 the geometric terminator in the light loop is strictly 0,
        // so the primary directional sun contributes nothing and PCF can be skipped.
        skipBackfaceShadow = (abs(lightPosition[0].w) < 0.5) && (rawShadowNdotL <= -0.1);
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
    // 1.5 dropped entities standing in terrain/building shadow to ShadowLuma
    // (= CarAmbient). Keep raw filtered shadow so og15_object_light attenuates
    // the sun term down to effAmb.
#elif defined(ENHANCED_MODE) && defined(IBL_ENABLED)
    // With IBL irradiance filling shadowed surfaces, keep only a minimal floor
    // so cast shadows hold crisp contrast without 22% direct sun/specular leak.
    shadow = shadow * 0.94 + 0.06;
#elif defined(ENHANCED_MODE)
    shadow = shadow * 0.78 + 0.22;
#else
    shadow = shadow * 0.7 + 0.3;
#endif
#endif

#if defined(ENHANCED_MODE)
    float snowCover = 0.0;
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
    og15Ndl = (og15Ndl > OG15_NDOTL_CUTOFF) ? og15Ndl : 0.0;
    float3 lightResult = og15_object_light(sceneAmbient.xyz, lightDiffuse[0].xyz, og15Ndl, og15CastShadow, ogRetroParams.y);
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

#if defined(NORMALMAP_ENABLED)
#if defined(VERTEX_TANGENTS)
    float3 baseNormal = safe_normalize(vViewNormal);
    float3 baseTangent = safe_normalize(vViewTangent);
    float3 binormal = safe_normalize(cross(baseTangent, baseNormal));
    float3x3 tbn = float3x3(baseTangent, binormal, baseNormal);
#else
    float3x3 tbn = cotangent_frame(safe_normalize(vViewNormal), vViewPosition.xyz, vTexCoord);
#endif

    float3 normalTex = normalMap.Sample(normalSam, vTexCoord).xyz * 2.0 - 1.0;
#if defined(ENHANCED_MODE)
    normalTex = lerp(sharpen_normal_map(normalTex), normalTex, saturate(vDepth * 0.005));
#endif
    float3 viewNormal = safe_normalize(mul(normalTex.xyz, tbn));
#else
    float3 viewNormal = safe_normalize(vViewNormal);
#endif

#if defined(ACT_MAP_ENABLED) && defined(IBL_ENABLED)
    // Baked mesh maps on UV0: r = ambient occlusion, g = curvature (0.5 flat),
    // b = thickness. Materials without one bind a neutral (1, 0.5, 1) texture.
    // AO fully darkens indirect light and, by OSE_ACT_DIRECT_AO, direct light;
    // curvature adds a cavity term on top.
    float3 actSample = actMap.Sample(actSam, vTexCoord).rgb;
    float bakedAO = lerp(1.0, actSample.r, OSE_ACT_AO_STRENGTH);
    float directAO = lerp(1.0, bakedAO, OSE_ACT_DIRECT_AO);
    float actConcave = saturate((0.5 - actSample.g) * 4.0);
    float actConvex = saturate((actSample.g - 0.5) * 4.0);
    float cavity = 1.0 - OSE_ACT_CAVITY * actConcave;
    // Weather exposure: open faces take full rain/snow, sheltered ones less.
    float actExposure = lerp(0.3, 1.0, smoothstep(0.3, 0.85, actSample.r));
#else
    float bakedAO = 1.0;
    float directAO = 1.0;
    float cavity = 1.0;
    float actConcave = 0.0;
    float actConvex = 0.0;
    float actExposure = 1.0;
#endif
#if defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE)
    bool pbrActive = (pbrParams.x > 0.5);
    float3 ormSample = float3(1.0, 0.5, 0.0);
    [branch] if (pbrActive)
    {
        // Linear data texture: R = AO, G = perceptual roughness, B = metallic.
        ormSample = ormMap.Sample(ormSam, vTexCoord).rgb;
        float ormAO = lerp(1.0, ormSample.r, OSE_ACT_AO_STRENGTH);
        bakedAO = min(bakedAO, ormAO);
        directAO = lerp(1.0, bakedAO, OSE_ACT_DIRECT_AO);
        actExposure = min(actExposure, lerp(0.3, 1.0, smoothstep(0.3, 0.85, ormSample.r)));
    }
#endif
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

#if defined(ENHANCED_MODE) && OSE_ENHANCED_LOD_TIER == 0
    viewNormal = ose_water_normal(viewPos, viewNormal, saturate(surfaceState.x) * actExposure,
                                 surfaceViewToLocal, surfaceRainTime, reactiveWater);
#endif

#if defined(ENHANCED_MODE)
    // Uniform-only branch: zero snow costs nothing and keeps the source.
    if (surfaceSnow.x > 0.002)
    {
        float3 snowGeometric = safe_normalize(vViewNormal);
        float snowUp = mul(inverseViewMatrix, float4(lerp(snowGeometric, viewNormal, 0.35), 0.0)).y;
        float3 snowLocal = mul(surfaceViewToLocal, float4(viewPos, 1.0)).xyz;
        snowCover = ose_snow_cover(snowUp, ose_snow_noise(snowLocal.xz * 0.7 + snowLocal.y * 0.5), surfaceSnow.x);
        // Little reaches under overhangs, and wind strips sharp edges.
        snowCover *= actExposure * (1.0 - 0.5 * actConvex);
        // Snow fills panel lines: flatten the mapped normal under it.
        viewNormal = safe_normalize(lerp(viewNormal, snowGeometric, snowCover * 0.3));
    }
    // Static dust sits in occluded corners and creases (ACT map); a parked
    // unit's tops gather the dynamic coat. Rain washes both off.
    float dustCover = 0.0;
    if (surfaceDust.w > 0.002)
    {
        float dustUp = mul(inverseViewMatrix, float4(safe_normalize(vViewNormal), 0.0)).y;
        float3 dustLocal = mul(surfaceViewToLocal, float4(viewPos, 1.0)).xyz;
        float dustNoise = ose_snow_noise(dustLocal.xz * 1.3 + dustLocal.y * 0.9);
        dustCover = ose_dust_cover(dustUp, dustNoise, 1.0 - actExposure, actConcave, surfaceDust.w, surfaceDustCoat.x);
        dustCover *= 1.0 - saturate(surfaceState.x);
    }
#endif

#if defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE)
    // Sample base colour ahead of F0 setup when ORM PBR is compiled in so
    // metallic F0 = lerp(0.04, baseColor, metallic) uses the final painted base
    // colour. Uniform [branch] ensures legacy materials (pbrParams.x <= 0.5)
    // execute only diffuseMap.Sample and never fetch pbrAlbedoMap or ormMap;
    // alpha clip stays after IBL/mip ops.
    float4 diffuseTex;
    [branch] if (pbrActive && pbrParams.y > 0.5)
    {
        diffuseTex = pbrAlbedoMap.Sample(pbrAlbedoSam, vTexCoord);
    }
    else
    {
        diffuseTex = diffuseMap.Sample(diffuseSam, vTexCoord);
    }
#if OSE_LINEAR_LIGHT_ACTIVE
    diffuseTex.rgb = srgb_to_linear(diffuseTex.rgb);
#endif
    float teamPaintWeight = 0.0;
#if defined(TEAM_PAINT_ENABLED)
    if (teamPaint.a > 1.5)
    {
        float4 teamMask = teamMap.Sample(teamSam, vTexCoord);
#if defined(OSE_TEAM_MASK_R)
        teamPaintWeight = saturate(teamMask.r);
#else
        teamPaintWeight = saturate(teamMask.a);
#endif
#if defined(OSE_TEAM_PATTERN)
        float4 patW = (teamPaint.a >= 2.5 && teamPal0.w > 0.0)
            ? teamPatternMap.Sample(teamPatternSam, vTexCoord * max(teamPal0.w, 0.01))
            : float4(0.0, 0.0, 0.0, 0.0);
        diffuseTex.rgb = ose_team_paint(diffuseTex.rgb, teamMask, teamPaint, patW,
                                        teamPal0, teamPal1, teamPal2, teamPal3);
#else
        diffuseTex.rgb = ose_team_paint(diffuseTex.rgb, teamMask, teamPaint);
#endif
    }
#endif
    float hullMetallic = pbrActive ? saturate(ormSample.b) * (1.0 - teamPaintWeight) : 0.0;
#endif

#if defined(SPECULARMAP_ENABLED)
    float3 specularTex = float3(0.0, 0.0, 0.0);
    float specularMask = 0.5;
#if defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE)
    float3 surfaceF0 = float3(OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0);
    [branch] if (pbrActive)
    {
        float3 pbrBaseColor = saturate(diffuseTex.rgb * diffuseColor.rgb);
        surfaceF0 = lerp(float3(OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0),
                         pbrBaseColor, hullMetallic);
    }
    else
    {
        specularTex = specularMap.Sample(specularSam, vTexCoord).xyz;
        specularMask = saturate(luminance_legacy(specularTex));
        surfaceF0 = legacy_specular_to_f0(specularTex);
    }
#else
    specularTex = specularMap.Sample(specularSam, vTexCoord).xyz;
    specularMask = saturate(luminance_legacy(specularTex));
#if defined(ENHANCED_MODE)
    float3 surfaceF0 = legacy_specular_to_f0(specularTex);
#else
    float3 specularTint = lerp(float3(0.04, 0.04, 0.04), specularTex, specularMask);
#endif
#endif
#elif defined(ENHANCED_MODE)
    float specularMask = 0.5;
    float3 surfaceF0 = float3(OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0, OSE_PBR_DEFAULT_F0);
#if defined(OSE_PBR_ORM_ENABLED)
    if (pbrActive)
    {
        float3 pbrBaseColor = saturate(diffuseTex.rgb * diffuseColor.rgb);
        surfaceF0 = lerp(surfaceF0, pbrBaseColor, hullMetallic);
    }
#endif
#endif

#if defined(ENHANCED_MODE)
    surfaceF0 = lerp(surfaceF0, float3(0.02, 0.02, 0.02), snowCover);
    surfaceF0 = lerp(surfaceF0, float3(0.03, 0.03, 0.03), dustCover);
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
#if defined(OSE_PBR_ORM_ENABLED)
    float surfaceRoughness = pbrActive
        ? clamp(ormSample.g, OSE_PBR_ORM_MIN_ROUGHNESS, OSE_PBR_ORM_MAX_ROUGHNESS)
        : derive_legacy_roughness(materialShininess, specularMask);
    float wetRoughTarget = pbrActive
        ? min(surfaceRoughness, max(0.13, surfaceRoughness * 0.48))
        : max(0.13, surfaceRoughness * 0.48);
    surfaceRoughness = lerp(surfaceRoughness, wetRoughTarget,
                            saturate(surfaceState.x * (actExposure + actConcave)));
    surfaceRoughness = lerp(surfaceRoughness, 0.75, snowCover);
    surfaceRoughness = lerp(surfaceRoughness, 0.9, dustCover);
    surfaceRoughness = pbrActive
        ? filter_roughness_from_normal_variance_range(viewNormal, surfaceRoughness,
                                                      OSE_PBR_ORM_MIN_ROUGHNESS, OSE_PBR_ORM_MAX_ROUGHNESS)
        : filter_roughness_from_normal_variance(viewNormal, surfaceRoughness);
#else
    float surfaceRoughness = derive_legacy_roughness(materialShininess, specularMask);
    surfaceRoughness = lerp(surfaceRoughness, max(0.13, surfaceRoughness * 0.48),
                            saturate(surfaceState.x * (actExposure + actConcave)));
    surfaceRoughness = lerp(surfaceRoughness, 0.75, snowCover);
    surfaceRoughness = lerp(surfaceRoughness, 0.9, dustCover);
    // Apply geometric specular AA to both normal-mapped and vertex-normal surfaces.
    surfaceRoughness = filter_roughness_from_normal_variance(viewNormal, surfaceRoughness);
#endif
#if OSE_ENHANCED_LOD_TIER > 0
    surfaceRoughness = max(surfaceRoughness, OSE_LOD_MIN_ROUGHNESS);
#endif
#endif
#endif

    float3 eyeDir = safe_normalize(-viewPos);

#if defined(OG_RETRO_MODE)
    float og15Ndl = 0.0;
    float3 og15SunColour = float3(0.0, 0.0, 0.0);
    if (lightCount > 0.0)
    {
        float3 toSun = safe_normalize(lightPosition[0].xyz - (viewPos * lightPosition[0].w));
        og15Ndl = og15_ndotl(safe_normalize(vViewNormal), toSun);
        og15SunColour = lightDiffuse[0].xyz;
    }
    float3 lightResult = og15_object_light(sceneAmbient.xyz, og15SunColour, og15Ndl, og15CastShadow, ogRetroParams.y);
#elif defined(IBL_ENABLED)
    // Keep a small amount of the legacy flat ambient as a safety floor while the
    // directional irradiance cubemap becomes the primary ambient source.
    float3 lightResult = sceneAmbient.xyz * OSE_IBL_LEGACY_AMBIENT_RETAIN * bakedAO * oseSsao.x;
#else
    float3 lightResult = sceneAmbient.xyz * bakedAO * oseSsao.x;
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

#if defined(ENHANCED_MODE) && defined(NORMALMAP_ENABLED)
        // BZCC's geometric terminator: a normal-mapped texel cannot be lit
        // through a face whose geometric normal points away from the light.
        float terminator = saturate((dot(safe_normalize(vViewNormal), pixelToLight) + 0.1) * 10.0);
        terminator *= terminator * (3.0 - 2.0 * terminator);
        attenuation *= terminator;
        specularAttenuation *= terminator;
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
        // Materials compiled without any specular feature still receive the same
        // normalized diffuse response so Enhanced does not diverge by variant.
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
        // Preserve the existing convention that the primary/sun light receives
        // the PSSM shadow and subsequent local lights do not.
        shadow = 1.0;
#endif
    }

#endif

    // Ambient and lights so far; the IBL terms below carry their own AO.
    lightResult.xyz *= directAO;
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    specularResult.xyz *= directAO;
#endif

#if defined(IBL_ENABLED) && (defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED))
    // Split-sum static IBL. Direct-light GGX remains unchanged above; this only
    // replaces most of the flat ambient/grazing approximation with directional
    // diffuse irradiance and roughness-aware environment reflection.
    float NdotVForIBL = saturate(dot(viewNormal, eyeDir));
    float3 worldNormal = safe_normalize(mul(inverseViewMatrix, float4(viewNormal, 0.0)).xyz);
    float3 viewReflection = reflect(-eyeDir, viewNormal);
    float3 worldReflection = safe_normalize(mul(inverseViewMatrix, float4(viewReflection, 0.0)).xyz);
    // Frostbite specular dominant direction: shift rough reflections toward N
    // so matte hulls stop pulling bright sky from below the horizon.
    float smoothness = saturate(1.0 - surfaceRoughness);
    float dominantFactor = smoothness * (sqrt(smoothness) + surfaceRoughness);
    float3 dominantReflection = safe_normalize(lerp(worldNormal, worldReflection, dominantFactor));

    float2 environmentBRDF = brdfLut.Sample(
        brdfLutSam,
        float2(NdotVForIBL, saturate(surfaceRoughness))).rg;
    // Fdez-Aguera multi-scattering GGX energy compensation using the existing LUT.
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
    // Planet-bounced hemisphere ambient: downward-facing hull undersides and
    // overhangs pick up warm/tinted bounce from the planet's surface (red dust
    // on Mars, golden-olive on Titan, icy blue on Europa) instead of flat gray.
    float hemiUp = irradianceNormal.y * 0.5 + 0.5;
    float fogLumaHemi = luminance_legacy(fogColour.xyz);
    float3 groundBounce = (fogLumaHemi > 0.01)
        ? lerp(sceneAmbient.xyz * 0.65, fogColour.xyz * 0.85, 0.55)
        : sceneAmbient.xyz * 0.65;
    float3 skyHemi = irradiance * OSE_IBL_DIFFUSE_INTENSITY;
    float3 hemiIrradiance = lerp(groundBounce, skyHemi, smoothstep(0.15, 0.85, hemiUp));
    lightResult.xyz += hemiIrradiance * diffuseEnergy * bakedAO * oseSsao.x;

    float specularMip = saturate(surfaceRoughness) * OSE_IBL_MAX_SPECULAR_MIP;
    float3 prefilteredEnvironment = prefilteredEnvMap.SampleLevel(
        prefilteredEnvSam,
        dominantReflection,
        specularMip).xyz * environmentTint;

    // Lagarde specular occlusion + geometric horizon fade: crevices and
    // normal-mapped bumps pointing below the face stop reflecting open sky.
    float indirectAO = bakedAO * oseSsao.x;
    float specularAO = saturate(pow(max(NdotVForIBL + indirectAO, 1e-4), exp2(-16.0 * surfaceRoughness - 1.0)) - 1.0 + indirectAO);
    float3 worldGeoNormal = safe_normalize(mul(inverseViewMatrix, float4(safe_normalize(vViewNormal), 0.0)).xyz);
    float horizonVis = saturate(1.0 + dot(worldReflection, worldGeoNormal));
    horizonVis *= horizonVis;
    float iblSpecIntensity = OSE_IBL_SPECULAR_INTENSITY;
#if defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE)
    if (pbrActive)
        iblSpecIntensity = OSE_PBR_IBL_SPECULAR_INTENSITY;
#endif
    specularResult.xyz += prefilteredEnvironment
                        * multiScatterSpec
                        * iblSpecIntensity * specularAO * horizonVis;
#if OSE_ENHANCED_LOD_TIER == 0
    if (reactiveWater.w > 0.002)
    {
        // A separate clear wet coat must remain visible over matte paint. Use
        // the existing environment, not emission or an opaque white decal.
        float3 coatReflection = prefilteredEnvMap.SampleLevel(
            prefilteredEnvSam, worldReflection, 0.35).xyz * environmentTint;
        float grazing = pow(1.0 - NdotVForIBL, 3.0);
        float coat = reactiveWater.w * (0.08 + grazing * 0.25 +
                     reactiveWater.y * 0.80 + reactiveWater.z * 0.65);
        specularResult.xyz += coatReflection * coat;
    }
#endif
#elif defined(ENHANCED_MODE)
    // Phase-1 fallback when the IBL resources are not bound (or a compatibility
    // Enhanced delegate is selected). This preserves the previous visual floor.
    float NdotVForFill = saturate(dot(viewNormal, eyeDir));
#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    // BZCC's environment term with a hemisphere standing in for the sky map.
    // As in BZCC, the reflection is not shadowed or multiplied by albedo, and
    // ambient is reduced to ambient * (1 - envBRDF). lightResult started at
    // sceneAmbient, so subtracting sceneAmbient * envBRDF achieves that.
    float envGloss = roughness_to_env_gloss(surfaceRoughness);
    float envF0Scale = OSE_ENV_F0_SCALE;
    float envSpecAO = oseSsao.x;
    float envHemiBoost = 1.0;
#if defined(OSE_PBR_ORM_ENABLED)
    if (pbrActive)
    {
        envF0Scale = 1.0;
        envSpecAO = bakedAO * oseSsao.x;
        envHemiBoost = OSE_PBR_HEMI_SPECULAR_BOOST;
    }
#endif
    float3 envBRDF = bzcc_env_brdf(surfaceF0 * envF0Scale, envGloss, NdotVForFill);
    float3 fillReflection = mul(inverseViewMatrix, float4(reflect(-eyeDir, viewNormal), 0.0)).xyz;
    float3 skyLinear = saturate(fogColour.xyz);
#if OSE_LINEAR_LIGHT_ACTIVE
    skyLinear = srgb_to_linear(skyLinear);
#endif
    lightResult.xyz = max(lightResult.xyz - sceneAmbient.xyz * envBRDF * oseSsao.x, 0.0);
    specularResult.xyz += hemisphere_environment(
        safe_normalize(fillReflection).y, skyLinear, sceneAmbient.xyz, envGloss) * envBRDF * envSpecAO * envHemiBoost;
#if OSE_ENHANCED_LOD_TIER == 0
    specularResult.xyz += sceneAmbient.xyz * reactiveWater.w *
        (0.08 + reactiveWater.y * 0.80 + reactiveWater.z * 0.65);
#endif
#else
    lightResult.xyz += sceneAmbient.xyz * pow(1.0 - NdotVForFill, 4.0) * 0.15 * oseSsao.x;
#endif
#endif
#endif

#if !(defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING))
    float4 diffuseTex = diffuseMap.Sample(diffuseSam, vTexCoord);
#endif
#if defined(ENHANCED_MODE)
    // Ogre's D3D11 render system has no fixed alpha test, so a pass's
    // `alpha_rejection` threshold is applied here. 0 (no rejection) is off.
    if (alphaRejectValue > 0.0)
        clip(diffuseTex.a * diffuseColor.a - alphaRejectValue);
#endif
#if !(defined(OSE_PBR_ORM_ENABLED) && defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING))
#if OSE_LINEAR_LIGHT_ACTIVE
    // Object diffuse/albedo (t0) is artist-authored COLOR. Decode RGB only;
    // diffuseTex.a is coverage and stays in its numerical space.
    diffuseTex.rgb = srgb_to_linear(diffuseTex.rgb);
#endif
#if defined(TEAM_PAINT_ENABLED)
    if (teamPaint.a > 1.5)
    {
        float4 teamMask = teamMap.Sample(teamSam, vTexCoord);
#if defined(OSE_TEAM_PATTERN)
        float4 patW = (teamPaint.a >= 2.5 && teamPal0.w > 0.0)
            ? teamPatternMap.Sample(teamPatternSam, vTexCoord * max(teamPal0.w, 0.01))
            : float4(0.0, 0.0, 0.0, 0.0);
        diffuseTex.rgb = ose_team_paint(diffuseTex.rgb, teamMask, teamPaint, patW,
                                        teamPal0, teamPal1, teamPal2, teamPal3);
#else
        diffuseTex.rgb = ose_team_paint(diffuseTex.rgb, teamMask, teamPaint);
#endif
    }
#endif
#endif
#if defined(ENHANCED_MODE)
    float3 snowAlbedo = ose_snow_albedo(surfaceSnow);
#if !OSE_LINEAR_LIGHT_ACTIVE
    snowAlbedo = sqrt(snowAlbedo);
#endif
    float3 dustAlbedo = surfaceDust.rgb;
#if !OSE_LINEAR_LIGHT_ACTIVE
    dustAlbedo = sqrt(dustAlbedo);
#endif
    float3 baseDiffuseAlbedo = diffuseTex.xyz * diffuseColor.xyz;
#if defined(OSE_PBR_ORM_ENABLED) && !defined(VERTEX_LIGHTING)
    // Metallic surfaces have no diffuse albedo; snow/dust layered on top remain dielectric.
    baseDiffuseAlbedo *= (1.0 - hullMetallic);
#endif
    float3 weathered = ose_dust_blend(baseDiffuseAlbedo, dustAlbedo, dustCover);
    // Standing water darkens the creases it collects in.
    weathered *= 1.0 - 0.2 * saturate(surfaceState.x) * actConcave;
    oColor.xyz = lightResult.xyz * ose_snow_blend(weathered, snowAlbedo, snowCover);
#else
    oColor.xyz = lightResult.xyz * diffuseTex.xyz * diffuseColor.xyz;
#endif

#if defined(SPECULAR_ENABLED) || defined(SPECULARMAP_ENABLED)
    oColor.xyz += specularResult.xyz;
#endif
#if defined(ACT_MAP_ENABLED) && defined(IBL_ENABLED)
    oColor.xyz *= cavity;
#endif

    float3 emissiveContribution = float3(0.0, 0.0, 0.0);
#if defined(ENHANCED_MODE)
    // Reactive surfaces are Enhanced-only; Stock/Retro keep the stock output.
    float3 reactiveGlow;
    oColor.xyz = ose_surface_finish(oColor.xyz, vSurfacePosition, vTexCoord, reactiveGlow, OSE_SURFACE_ARGUMENTS);
    oColor.xyz = ose_local_scorch(oColor.xyz, vSurfacePosition, reactiveGlow, OSE_SCORCH_ARGUMENTS);
    emissiveContribution = reactiveGlow;
#endif
#if defined(EMISSIVEMAP_ENABLED)
    float3 emissiveTex = emissiveMap.Sample(emissiveSam, vTexCoord).xyz;
#if OSE_LINEAR_LIGHT_ACTIVE
    // Object emissive (t3) is artist-authored COLOR. Decode at the sample, ahead
    // of the emissive intensity scaling and the atmospheric transmission below,
    // so emission enters the pipeline as linear scene radiance.
    emissiveTex = srgb_to_linear(emissiveTex);
#endif
#if defined(ENHANCED_MODE)
    // The pass emissive colour is an intensity control, as in the sm3 and
    // GLSL variants: 0 turns the map off (running lights on an empty craft),
    // values in between dim it (the occupied-craft pulse). Ogre's default
    // pass emissive is black, so every pass that binds this program must
    // declare `emissive 1 1 1` to show the map as authored.
    float materialEmissiveIntensity = max(materialEmissive.x, max(materialEmissive.y, materialEmissive.z));
    float emissiveIntensity = saturate(materialEmissiveIntensity);
    emissiveContribution += emissiveTex.xyz * emissiveIntensity * ose_surface_emissive_scale(surfaceState, surfaceMode);
#else
    oColor.xyz += emissiveTex.xyz;
#endif
#endif

#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)
    // Enhanced atmosphere is deliberately post-BRDF/post-IBL. Non-IBL
    // Enhanced delegates use the same exponential/aerial model; IBL High
    // additionally supplies stable camera-relative world height and horizon.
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
    // Safety fallback for any unexpected Enhanced vertex-lighting delegate.
    emissiveContribution = emissiveContribution;
    oColor.xyz += emissiveContribution;
#endif
    float fogValue = saturate((vDepth - fogParams.y) * fogParams.w);
#if defined(OG_RETRO_MODE)
    fogValue = og15_fog_factor(fogValue, ogRetroParams.x);
#endif
    oColor.xyz = lerp(oColor.xyz, fogColour.xyz, fogValue);
#endif

#if OSE_LINEAR_LIGHT_ACTIVE
    // Stage A single output encode. Everything above - direct lighting, GGX,
    // IBL, emissive, Phase 3 atmosphere and aerial perspective - has run on
    // linearized COLOR input, so encode exactly once here, as late as the
    // opaque pixel pipeline allows, because the bound render target is an
    // ordinary non-sRGB UNORM surface that will not do it for us.
    // Alpha is not a display-encoded quantity and is written untouched below.
    float hdrOutFlag = oseHdrLinearFlag.Load(int3(0, 0, 0));
    if (abs(hdrOutFlag - OSE_HDR_LINEAR_MAGIC) > 0.01 &&
        abs(hdrOutFlag - OSE_HDR_VOLFOG_MAGIC) > 0.01)
        oColor.rgb = linear_to_srgb(oColor.rgb);
#endif
#if defined(OSE_SSAO_DECLARED)
    if (oseSsao.y > 0.5)
        oColor.xyz = ose_ssao_debug(oseSsao);
#endif

    oColor.a = saturate(transparency);

#if defined(LOGDEPTH_ENABLE)
    const float C = 0.1;
    const float far = 1e+09;
    const float offset = 1.0;
    oDepth = log(C * vDepth + offset) / log(C * far + offset);
#endif
}
