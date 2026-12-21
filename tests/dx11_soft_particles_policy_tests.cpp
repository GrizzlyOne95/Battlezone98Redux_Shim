// Tests for include/dx11_soft_particles_policy.h.
#include "dx11_soft_particles_policy.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace BZROpenShim::SoftParticles;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do                                                                           \
    {                                                                            \
        if (!(cond))                                                             \
        {                                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

// The shape of BZ_ASSETS_CORE/pc/programs/dx11/effect-sm4.hlsl (CR's
// CR_effect-sm4.hlsl has the same fragment signature and colour line).
static const char kStock[] =
    "void effect_vertex(out float4 vColor : COLOR0, out float4 oPosition : SV_POSITION) {}\n"
    "void effect_fragment(\n"
    "\tuniform Texture2D diffuseMap : register(t0),\n"
    "\tin float vDepth : TEXCOORD1,\n\n"
    "\tout float4 oColor : SV_TARGET\n"
    "#ifdef LOGDEPTH_ENABLE\n"
    "\t, out float oDepth : SV_DEPTH\n"
    "#endif\n"
    ")\n{\n"
    "\tfloat4 diffuseTex = diffuseMap.Sample(diffuseSam, vTexCoord);\n"
    "\toColor = diffuseTex * vColor;\n\n"
    "\toColor.xyz = lerp(oColor.xyz, fogColour, fogValue);\n"
    "}\n";

int main()
{
    std::string patched;
    CHECK(PatchEffectFragmentSource(kStock, patched) == PatchResult::Patched);
    // The helpers sit before the function, the position input before the
    // colour output (after every stock input), the fade right after the
    // colour line and before the fog.
    const auto helper = patched.find(kMarker);
    const auto function = patched.find("void effect_fragment(");
    const auto vertex = patched.find("void effect_vertex(");
    const auto position = patched.find("in float4 oseSoftPosition : SV_POSITION,\n\tout float4 oColor : SV_TARGET");
    const auto fade = patched.find("oColor = diffuseTex * vColor;\n\toColor.a *= OseSoftParticleFade(oseSoftPosition);\n\toColor.rgb *= OseSoftFogScale(oseSoftPosition);");
    const auto fog = patched.find("oColor.xyz = lerp");
    CHECK(vertex < helper && helper < function);
    CHECK(function < position && position != std::string::npos);
    CHECK(position < fade && fade != std::string::npos && fade < fog);
    // Nothing of the stock text is lost.
    CHECK(patched.size() == sizeof(kStock) - 1 + sizeof(kHelperBlock) - 1 + sizeof(kOutputInsert) - 1 +
                                sizeof(kColorInsert) - 1);
    // The shader's magic test matches the C++ constant.
    CHECK(std::string(kHelperBlock).find("q.y != 7.25") != std::string::npos && kParamsMagic == 7.25f);
    // Shader registers match the C++ slots; the fog texel is texel 2.
    CHECK(std::string(kHelperBlock).find("register(t37)") != std::string::npos && kDepthSlot == 37);
    CHECK(std::string(kHelperBlock).find("register(t38)") != std::string::npos && kParamsSlot == 38);
    CHECK(std::string(kHelperBlock).find("register(t39)") != std::string::npos && kFroxelSlot == 39);
    CHECK(kBoundSlots == kFroxelSlot - kDepthSlot + 1 && kParamsTexels == 3);
    CHECK(std::string(kHelperBlock).find("register(s14)") != std::string::npos && kFroxelSamplerSlot == 14);
    CHECK(std::string(kHelperBlock).find("oseSoftParams.Load(int3(2, 0, 0))") != std::string::npos);

    // Patching twice is a no-op.
    std::string again = "untouched";
    CHECK(PatchEffectFragmentSource(patched, again) == PatchResult::AlreadyPatched);
    CHECK(again == "untouched");

    // A changed shader is left alone: missing or repeated anchors.
    std::string out = "untouched";
    std::string noColor = kStock;
    noColor.replace(noColor.find("oColor = diffuseTex * vColor;"), 29, "oColor = diffuseTex;");
    CHECK(PatchEffectFragmentSource(noColor, out) == PatchResult::AnchorMissing && out == "untouched");
    const std::string twice = std::string(kStock) + kStock;
    CHECK(PatchEffectFragmentSource(twice, out) == PatchResult::AnchorMissing);
    CHECK(PatchEffectFragmentSource("", out) == PatchResult::AnchorMissing);

    CHECK(MicrocodeCacheKey("Effect_fragmentHLSL4", "ps_4_0") ==
          "Effect_fragmentHLSL4_ps_4_0");

    if (g_failures == 0)
        std::printf("dx11_soft_particles_policy_tests: all passed\n");
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
