#pragma once
// Pure policy for DX11 Enhanced soft particles (src/patches/dx11_soft_particles.cpp):
// the slots, the fade distance, and the text patch applied to the stock and
// Campaign Reimagined sprite pixel shaders (effect_fragment in effect-sm4.hlsl
// and CR_effect-sm4.hlsl). Header-only so tests/dx11_soft_particles_policy_tests.cpp
// can check it without D3D or Ogre.
#include <cstddef>
#include <string>

namespace BZROpenShim
{
namespace SoftParticles
{
    // PS t37: the scene depth (sample 0) copied before the sprite group.
    // PS t38: 3x1 RGBA32F, texel 0 = P22, P23, P32, 1 / fade distance (0 =
    // no fade: SoftParticles off); texel 1 = clear depth, kParamsMagic,
    // viewport width, height; texel 2 = the VolumetricFog froxelParams
    // (nearZ, invNearZ, invLogRatio, intensity; intensity 0 = no fog scale).
    // PS t39: the previous frame's VolumetricFog froxel volume. t30-t36
    // belong to the Enhanced shaders (HDR, shadow, fog wakes, SSAO).
    constexpr unsigned kDepthSlot = 37;
    constexpr unsigned kParamsSlot = 38;
    constexpr unsigned kFroxelSlot = 39;
    constexpr unsigned kBoundSlots = 3; // t37..t39
    // PS t40: the params texture again while an alpha-blended pass draws,
    // unbound otherwise (the terrain's t40 is a vertex shader slot).
    constexpr unsigned kAlphaBlendSlot = 40;
    // Ogre::SceneBlendFactor values of `scene_blend alpha_blend`.
    constexpr int kSbfSourceAlpha = 7;
    constexpr int kSbfOneMinusSourceAlpha = 9;
    constexpr int kSbfOne = 0;
    // How the sprite shader treats a pass. None: the pass writes depth (the
    // composite then fogs it at its own depth already) or its blend is not
    // one the corrections hold for (opaque, modulate).
    enum class SpriteBlend
    {
        None,
        Additive,
        Alpha,
    };
    constexpr SpriteBlend ClassifyBlend(int source, int dest, bool writesDepth)
    {
        if (writesDepth)
            return SpriteBlend::None;
        if (source == kSbfSourceAlpha && dest == kSbfOneMinusSourceAlpha)
            return SpriteBlend::Alpha;
        if (dest == kSbfOne || (source == kSbfOne && dest == kSbfOneMinusSourceAlpha))
            return SpriteBlend::Additive;
        return SpriteBlend::None;
    }
    // PS s14: linear clamp for the froxel volume (Ogre binds one sampler per texture unit from s0 up; sprite passes have one or two).
    // Not s15: that is the Enhanced shadow comparison sampler (dx11_enhanced_shadow_pcf.cpp).
    constexpr unsigned kFroxelSamplerSlot = 14;
    constexpr unsigned kParamsTexels = 3;
    constexpr float kParamsMagic = 7.25f;
    // World distance (metres) over which a sprite fades out as it reaches
    // the opaque surface behind it.
    constexpr float kFadeDistance = 2.0f;
    // Render queue groups: world-space sprites and effects draw in 50, the
    // screen-space UI starts at 60 (include/dx11_ssao.h).
    constexpr unsigned kSpriteGroup = 50;
    constexpr unsigned kFirstScreenSpaceGroup = 60;

    constexpr char kMarker[] = "OSE_SOFT_PARTICLES";

    // Prepended to effect_fragment. With t37/t38 unbound (every pass and group
    // but the scene's sprite groups) Load returns 0, the magic does not match
    // and the fade is exactly 1, so the patched shader draws like the stock one.
    constexpr char kHelperBlock[] =
        "// OSE_SOFT_PARTICLES: OpenShim [DX11Enhanced] SoftParticles and VolumetricFog.\n"
        "// Unbound t37-t40 (any pass or group but the scene's sprites): no change.\n"
        "Texture2D<float> oseSoftSceneDepth : register(t37);\n"
        "Texture2D<float4> oseSoftParams : register(t38);\n"
        "float OseSoftClipW(float d, float4 p) { return p.z * (p.y / (d * p.z - p.x)); }\n"
        "float OseSoftParticleFade(float4 position)\n"
        "{\n"
        "\tfloat4 p = oseSoftParams.Load(int3(0, 0, 0));\n"
        "\tfloat4 q = oseSoftParams.Load(int3(1, 0, 0));\n"
        "\tif (q.y != 7.25 || !(p.w > 0.0))\n"
        "\t\treturn 1.0;\n"
        "\tfloat scene = oseSoftSceneDepth.Load(int3(int2(position.xy), 0));\n"
        "\tif (abs(scene - q.x) <= 1.0e-7)\n"
        "\t\treturn 1.0;\n"
        "\tfloat sceneW = OseSoftClipW(scene, p);\n"
        "\tfloat particleW = OseSoftClipW(position.z, p);\n"
        "\tif (!(sceneW > 0.0) || !(particleW > 0.0))\n"
        "\t\treturn 1.0;\n"
        "\tfloat f = saturate((sceneW - particleW) * p.w);\n"
        "\treturn f * f * (3.0 - 2.0 * f);\n"
        "}\n"
        // VolumetricFog fogs the HDR scene once, in the composite, at the
        // opaque depth behind each pixel: pixel * T(behind) + S(behind). So a
        // sprite gets the fog of the terrain behind it: far terrain dims a
        // near geyser or laser (#1707, #1606) and lays its haze over near
        // smoke, which then vanishes (#1754). The composite is linear in the
        // pixel, so the sprite colour can cancel that and carry its own fog:
        //   additive:      c * T(sprite) / T(behind)
        //   alpha-blended: (c * T(sprite) + S(sprite) - S(behind)) / T(behind)
        // The second can be negative; the composite clamps after its fog.
        // Which one applies comes from t40, bound per draw (params again for
        // alpha-blended; unbound = additive). "Behind" follows the composite:
        // sky is not attenuated and gets 0.14 of the far slice, except next to
        // geometry, where the farthest neighbour counts (#1706). The optional
        // TerrainCullFade and SkyHorizonHaze blends are not undone.
        "Texture3D<float4> oseSoftFroxels : register(t39);\n"
        "Texture2D<float4> oseSoftAlphaBlend : register(t40);\n"
        "SamplerState oseSoftFroxelSampler : register(s14);\n"
        "float4 OseSoftFroxel(float w, float4 f, float2 uv)\n"
        "{\n"
        "\tfloat slice = saturate(log2(max(w, f.x) * f.y) * f.z);\n"
        "\tfloat4 v = oseSoftFroxels.SampleLevel(oseSoftFroxelSampler, float3(uv, slice), 0);\n"
        "\treturn float4(max(v.rgb, 0.0) * f.w, saturate(v.a));\n"
        "}\n"
        "float3 OseSoftFog(float3 colour, float4 position)\n"
        "{\n"
        "\tfloat4 p = oseSoftParams.Load(int3(0, 0, 0));\n"
        "\tfloat4 q = oseSoftParams.Load(int3(1, 0, 0));\n"
        "\tfloat4 f = oseSoftParams.Load(int3(2, 0, 0));\n"
        "\tif (q.y != 7.25 || !(f.w > 0.0) || !(q.z > 0.0) || !(q.w > 0.0))\n"
        "\t\treturn colour;\n"
        "\tfloat particleW = OseSoftClipW(position.z, p);\n"
        "\tif (!(particleW > 0.0))\n"
        "\t\treturn colour;\n"
        "\tfloat2 uv = position.xy / q.zw;\n"
        "\tint2 pixel = int2(position.xy);\n"
        "\tfloat scene = oseSoftSceneDepth.Load(int3(pixel, 0));\n"
        "\tfloat sceneW = 0.0;\n"
        "\tif (abs(scene - q.x) > 1.0e-7)\n"
        "\t\tsceneW = OseSoftClipW(scene, p);\n"
        "\telse\n"
        "\t{\n"
        "\t\tint2 last = int2(q.zw) - 1;\n"
        "\t\t[unroll] for (int k = 0; k < 4; ++k)\n"
        "\t\t{\n"
        "\t\t\tint2 o = (k == 0) ? int2(1, 0) : (k == 1) ? int2(-1, 0) : (k == 2) ? int2(0, 1) : int2(0, -1);\n"
        "\t\t\tfloat side = oseSoftSceneDepth.Load(int3(clamp(pixel + o, int2(0, 0), last), 0));\n"
        "\t\t\tif (abs(side - q.x) > 1.0e-7)\n"
        "\t\t\t\tsceneW = max(sceneW, OseSoftClipW(side, p));\n"
        "\t\t}\n"
        "\t}\n"
        "\tfloat4 own = OseSoftFroxel(particleW, f, uv);\n"
        "\tfloat4 behind = OseSoftFroxel(sceneW > 0.0 ? sceneW : 1.0e9, f, uv);\n"
        "\tif (!(sceneW > 0.0))\n"
        "\t\tbehind = float4(behind.rgb * 0.14, 1.0);\n"
        "\tfloat3 fogged = colour * own.a;\n"
        "\tif (oseSoftAlphaBlend.Load(int3(1, 0, 0)).y == 7.25)\n"
        "\t\tfogged += own.rgb - behind.rgb;\n"
        // Haze still to be removed (negative) needs the full 1/T, or smoke stays
        // hidden where the fog behind it is dense. A brighter result keeps the
        // lower limit: bloom runs before the composite's fog and would flare.
        "\treturn fogged / max(behind.a, fogged < 0.0 ? 0.0009765625 : 0.0625);\n"
        "}\n\n";

    constexpr char kFunctionAnchor[] = "void effect_fragment(";
    constexpr char kOutputAnchor[] = "out float4 oColor : SV_TARGET";
    constexpr char kOutputInsert[] = "in float4 oseSoftPosition : SV_POSITION,\n\t";
    constexpr char kColorAnchor[] = "oColor = diffuseTex * vColor;";
    // Fade alpha only: the sprites blend alpha_blend or src_alpha/one
    // (sprites.material), so scaling alpha fades both without darkening.
    constexpr char kColorInsert[] =
        "\n\toColor.a *= OseSoftParticleFade(oseSoftPosition);";
    // The fog goes on the final colour, at the end of the function: CR's
    // shader decodes sRGB to linear there, and the composite's fog is linear.
    constexpr char kFogInsert[] = "\toColor.rgb = OseSoftFog(oColor.rgb, oseSoftPosition);\n";

    // The DX11 material compat layer moves mod sprites (any material whose
    // name lacks "sprite") from Effect_fragment to OSE_Compat_Effect_fragment.
    // That source is ours (openshim_dx11_fixedfunc-sm4.hlsl) and has the
    // calls under this define, so its patch only goes in front of it.
    constexpr char kCompatHook[] = "OSE_COMPAT_SPRITE_HOOKS";

    enum class PatchResult
    {
        Patched,
        AlreadyPatched,
        AnchorMissing,
    };

    inline bool FindOnce(const std::string& text, const char* needle, std::size_t from, std::size_t& at)
    {
        at = text.find(needle, from);
        return at != std::string::npos && text.find(needle, at + 1) == std::string::npos;
    }

    // Each anchor must occur exactly once, the output and colour anchors
    // after the function anchor, and effect_fragment must be the last function
    // (its closing brace is the file's last); anything else leaves the source alone.
    inline PatchResult PatchEffectFragmentSource(const std::string& source, std::string& out)
    {
        if (source.find(kMarker) != std::string::npos)
            return PatchResult::AlreadyPatched;
        std::size_t function = 0, output = 0, color = 0;
        if (!FindOnce(source, kFunctionAnchor, 0, function) ||
            !FindOnce(source, kOutputAnchor, 0, output) || output < function ||
            !FindOnce(source, kColorAnchor, 0, color) || color < output)
            return PatchResult::AnchorMissing;
        const std::size_t colorEnd = color + sizeof(kColorAnchor) - 1;
        const std::size_t close = source.rfind('}');
        if (close == std::string::npos || close < colorEnd || source[close - 1] != '\n' ||
            source.find("\n}", colorEnd) != close - 1)
            return PatchResult::AnchorMissing;
        out.clear();
        out.reserve(source.size() + sizeof(kHelperBlock) + sizeof(kOutputInsert) + sizeof(kColorInsert) +
                    sizeof(kFogInsert));
        out.append(source, 0, function);
        out.append(kHelperBlock);
        out.append(source, function, output - function);
        out.append(kOutputInsert);
        out.append(source, output, colorEnd - output);
        out.append(kColorInsert);
        out.append(source, colorEnd, close - colorEnd);
        out.append(kFogInsert);
        out.append(source, close, std::string::npos);
        return PatchResult::Patched;
    }

    inline PatchResult PatchCompatSource(const std::string& source, std::string& out)
    {
        if (source.find(kMarker) != std::string::npos)
            return PatchResult::AlreadyPatched;
        if (source.find(kCompatHook) == std::string::npos)
            return PatchResult::AnchorMissing; // resource file older than the DLL
        out = std::string("#define ") + kCompatHook + " 1\n" + kHelperBlock + source;
        return PatchResult::Patched;
    }

    // Name passed to GpuProgramManager::removeMicrocodeFromCache for a D3D11
    // HLSL program. Ogre prepends the render system name itself (the cache
    // file stores "Direct3D11 Rendering Subsystem_<name>_<target>"); passing
    // the prefixed key removed nothing, so every reload got the stock
    // microcode back and the patched shader never drew.
    inline std::string MicrocodeCacheKey(const std::string& programName, const char* target)
    {
        return programName + "_" + target;
    }
}
}
