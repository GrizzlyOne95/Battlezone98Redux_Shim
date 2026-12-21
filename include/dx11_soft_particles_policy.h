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
        "// Unbound t37-t39 (any pass or group but the scene's sprites) give a fade\n"
        "// and a fog scale of 1.\n"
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
        // opaque depth behind each pixel, so a sprite gets the fog of the
        // terrain behind it (#1707, #1606): far terrain behind a near geyser
        // or laser dims the sprite, then fog is added over it. The composite
        // multiplies the pixel by T(behind); scaling the sprite colour by
        // T(sprite) / T(behind) leaves it fogged at its own depth. Exact for
        // additive sprites; alpha-blended ones keep the background's
        // in-scatter, as before. Sky behind: the composite does not
        // attenuate, so the scale is T(sprite).
        "Texture3D<float4> oseSoftFroxels : register(t39);\n"
        "SamplerState oseSoftFroxelSampler : register(s14);\n"
        "float OseSoftFroxelT(float w, float4 f, float2 uv)\n"
        "{\n"
        "\tfloat slice = saturate(log2(max(w, f.x) * f.y) * f.z);\n"
        "\treturn saturate(oseSoftFroxels.SampleLevel(oseSoftFroxelSampler, float3(uv, slice), 0).a);\n"
        "}\n"
        "float OseSoftFogScale(float4 position)\n"
        "{\n"
        "\tfloat4 p = oseSoftParams.Load(int3(0, 0, 0));\n"
        "\tfloat4 q = oseSoftParams.Load(int3(1, 0, 0));\n"
        "\tfloat4 f = oseSoftParams.Load(int3(2, 0, 0));\n"
        "\tif (q.y != 7.25 || !(f.w > 0.0) || !(q.z > 0.0) || !(q.w > 0.0))\n"
        "\t\treturn 1.0;\n"
        "\tfloat particleW = OseSoftClipW(position.z, p);\n"
        "\tif (!(particleW > 0.0))\n"
        "\t\treturn 1.0;\n"
        "\tfloat2 uv = position.xy / q.zw;\n"
        "\tfloat scene = oseSoftSceneDepth.Load(int3(int2(position.xy), 0));\n"
        "\tfloat behind = 1.0;\n"
        "\tif (abs(scene - q.x) > 1.0e-7)\n"
        "\t{\n"
        "\t\tfloat sceneW = OseSoftClipW(scene, p);\n"
        "\t\tif (sceneW > 0.0)\n"
        "\t\t\tbehind = OseSoftFroxelT(sceneW, f, uv);\n"
        "\t}\n"
        "\treturn min(OseSoftFroxelT(particleW, f, uv) / max(behind, 0.0625), 16.0);\n"
        "}\n\n";

    constexpr char kFunctionAnchor[] = "void effect_fragment(";
    constexpr char kOutputAnchor[] = "out float4 oColor : SV_TARGET";
    constexpr char kOutputInsert[] = "in float4 oseSoftPosition : SV_POSITION,\n\t";
    constexpr char kColorAnchor[] = "oColor = diffuseTex * vColor;";
    // Fade alpha only: the sprites blend alpha_blend or src_alpha/one
    // (sprites.material), so scaling alpha fades both without darkening.
    // The fog scale goes on the colour.
    constexpr char kColorInsert[] =
        "\n\toColor.a *= OseSoftParticleFade(oseSoftPosition);"
        "\n\toColor.rgb *= OseSoftFogScale(oseSoftPosition);";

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
    // after the function anchor; anything else leaves the source alone.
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
        out.clear();
        out.reserve(source.size() + sizeof(kHelperBlock) + sizeof(kOutputInsert) + sizeof(kColorInsert));
        out.append(source, 0, function);
        out.append(kHelperBlock);
        out.append(source, function, output - function);
        out.append(kOutputInsert);
        out.append(source, output, colorEnd - output);
        out.append(kColorInsert);
        out.append(source, colorEnd, std::string::npos);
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
