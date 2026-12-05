// dx11_enhanced_refraction_mesh_assets.h
//
// SPDX-License-Identifier: MIT
//
// The mesh method of the DX11 Enhanced special refraction
// (Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md, "Mesh method"): the Ogre
// material script and SM4 shader written into the chunk cache root next to
// the LaserSight assets (dx11_enhanced_refraction_mesh.cpp). Header-only so
// the tests check the same text the shim writes.
//
// Two materials, each with:
//   - a default-scheme technique: vs_4_0/ps_4_0, alpha-blended, depth tested,
//     no depth write, sampling texture unit "sceneCopy" (the scene copy the
//     runtime binds with TextureUnitState::setTexture);
//   - a `scheme glow` technique that writes no colour, so the unit adds
//     nothing to the Glow mask (render_scene 10..90 covers the mesh group).
// The vertex program has no includes_skeletal_animation: Ogre blends a
// skinned Entity on the CPU, which is how every stock craft material is
// drawn (none of them carries a skinned program).
// The pixel shaders discard unless the scene copy matches the viewport, so
// the sniper/target views and a frame before the copy exists draw nothing.
#pragma once

#include "dx11_enhanced_refraction_policy.h"

#include <string>
#include <string_view>

namespace BZROpenShim::RefractionMeshAssets
{
    inline constexpr const char* kMaterialPrefix = "OpenShim/Refraction/";
    inline constexpr const char* kCloakMaterial = "OpenShim/Refraction/Cloak";
    inline constexpr const char* kRedFieldMaterial = "OpenShim/Refraction/RedField";
    inline constexpr const char* kSceneTextureUnit = "sceneCopy";
    inline constexpr const char* kMaterialFile = "openshim_refraction_mesh.material";
    inline constexpr const char* kShaderFile = "openshim_refraction_mesh-sm4.hlsl";
    // First line of every generated asset; only marked files are rewritten.
    inline constexpr const char* kAssetMarker = "// OpenShim refraction mesh generated asset";

    inline bool IsRefractionMaterialName(std::string_view name)
    {
        const std::string_view prefix(kMaterialPrefix);
        return name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0;
    }

    inline bool IsGeneratedText(const std::string& text)
    {
        return text.rfind(kAssetMarker, 0) == 0;
    }

    // Matrix convention as openshim_lasersight-sm4.hlsl: mul(matrix, vector).
    inline std::string ShaderSource()
    {
        using namespace RefractionPolicy;
        const std::string maxDistance = std::to_string(kMaxDistance);
        const std::string fadeStart = std::to_string(kMaxDistance * kFadeStartFraction);
        return std::string(kAssetMarker) + " v1: refraction mesh, SM4 (generated; do not edit).\n"
            "// unitParams (Renderable custom parameter): x inflate along the normal\n"
            "// (mesh units), y strength 0..1, z seed 0..1.\n"
            "void refract_mesh_vertex(\n"
            "    in float4 iPosition : POSITION,\n"
            "    in float3 iNormal : NORMAL,\n"
            "    uniform float4x4 wvpMat,\n"
            "    uniform float4x4 worldViewMat,\n"
            "    uniform float4 unitParams,\n"
            "    out float3 vNormal : TEXCOORD0,\n"
            "    out float3 vViewPos : TEXCOORD1,\n"
            "    out float4 oPosition : SV_POSITION)\n"
            "{\n"
            "    float3 n = iNormal * rsqrt(max(dot(iNormal, iNormal), 1e-8));\n"
            "    float4 p = float4(iPosition.xyz + n * unitParams.x, 1.0);\n"
            "    oPosition = mul(wvpMat, p);\n"
            "    vViewPos = mul(worldViewMat, p).xyz;\n"
            "    vNormal = mul((float3x3)worldViewMat, n);\n"
            "}\n"
            "\n"
            "float Hash21(float2 p)\n"
            "{\n"
            "    p = frac(p * float2(123.34, 456.21));\n"
            "    p += dot(p, p + 45.32);\n"
            "    return frac(p.x * p.y);\n"
            "}\n"
            "\n"
            "float ValueNoise(float2 p)\n"
            "{\n"
            "    float2 cell = floor(p);\n"
            "    float2 f = frac(p);\n"
            "    float a = Hash21(cell);\n"
            "    float b = Hash21(cell + float2(1.0, 0.0));\n"
            "    float c = Hash21(cell + float2(0.0, 1.0));\n"
            "    float d = Hash21(cell + float2(1.0, 1.0));\n"
            "    float2 u = f * f * (3.0 - 2.0 * f);\n"
            "    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);\n"
            "}\n"
            "\n"
            "float2 Flow(float2 p, float t)\n"
            "{\n"
            "    float n1 = ValueNoise(p + float2(t * 0.7, t * 0.3));\n"
            "    float n2 = ValueNoise(p * 1.7 + float2(-t * 0.4, t * 0.9) + 17.0);\n"
            "    return float2(n1, n2) * 2.0 - 1.0;\n"
            "}\n"
            "\n"
            "// Shared front half of both pixel shaders. False: draw nothing (the\n"
            "// copy is missing or belongs to another viewport, or faded out).\n"
            "bool Prepare(Texture2D sceneMap, float4 viewportSize, float4 unitParams, float3 vNormal,\n"
            "             float3 vViewPos, out float2 texel, out float3 n, out float rim, out float ndv,\n"
            "             out float strength)\n"
            "{\n"
            "    uint w = 0, h = 0;\n"
            "    sceneMap.GetDimensions(w, h);\n"
            "    texel = float2(1.0, 1.0) / max(float2(w, h), float2(1.0, 1.0));\n"
            "    n = normalize(vNormal);\n"
            "    float3 v = normalize(-vViewPos);\n"
            "    ndv = saturate(abs(dot(n, v)));\n"
            "    rim = pow(1.0 - ndv, 2.5);\n"
            "    float dist = length(vViewPos);\n"
            "    float fade = saturate((" + maxDistance + " - dist) / (" + maxDistance + " - " + fadeStart + "));\n"
            "    strength = saturate(unitParams.y) * fade;\n"
            "    return w > 0 && abs(float(w) - viewportSize.x) < 0.5 && abs(float(h) - viewportSize.y) < 0.5 &&\n"
            "           strength > 0.0;\n"
            "}\n"
            "\n"
            "// Phantom VIR: untinted, strongest at the rim, almost clean in the middle.\n"
            "void refract_cloak_fragment(\n"
            "    uniform Texture2D sceneMap : register(t0),\n"
            "    uniform SamplerState sceneSam : register(s0),\n"
            "    uniform float4 viewportSize,\n"
            "    uniform float timeValue,\n"
            "    uniform float4 unitParams,\n"
            "    in float3 vNormal : TEXCOORD0,\n"
            "    in float3 vViewPos : TEXCOORD1,\n"
            "    in float4 iPosition : SV_POSITION,\n"
            "    out float4 oColor : SV_TARGET)\n"
            "{\n"
            "    float2 texel; float3 n; float rim; float ndv; float strength;\n"
            "    if (!Prepare(sceneMap, viewportSize, unitParams, vNormal, vViewPos, texel, n, rim, ndv, strength))\n"
            "        discard;\n"
            "    float2 pixel = iPosition.xy;\n"
            "    float t = timeValue;\n"
            "    float2 flow = Flow(pixel / 24.0 + unitParams.z * 31.0, t * 0.8);\n"
            "    float2 bend = n.xy * float2(1.0, -1.0) * rim * 6.0;\n"
            "    float2 offsetPx = (bend + flow * (1.0 + 3.0 * rim)) * strength;\n"
            "    float3 colour = sceneMap.SampleLevel(sceneSam, (pixel + offsetPx) * texel, 0).rgb;\n"
            "    oColor = float4(colour, saturate(0.2 + rim * 1.2) * strength);\n"
            "}\n"
            "\n"
            "// RED Field shell: heat haze, warm red rim, a ripple and the occasional\n"
            "// scanline tear, as the ellipse bubble.\n"
            "void refract_red_fragment(\n"
            "    uniform Texture2D sceneMap : register(t0),\n"
            "    uniform SamplerState sceneSam : register(s0),\n"
            "    uniform float4 viewportSize,\n"
            "    uniform float timeValue,\n"
            "    uniform float4 unitParams,\n"
            "    in float3 vNormal : TEXCOORD0,\n"
            "    in float3 vViewPos : TEXCOORD1,\n"
            "    in float4 iPosition : SV_POSITION,\n"
            "    out float4 oColor : SV_TARGET)\n"
            "{\n"
            "    float2 texel; float3 n; float rim; float ndv; float strength;\n"
            "    if (!Prepare(sceneMap, viewportSize, unitParams, vNormal, vViewPos, texel, n, rim, ndv, strength))\n"
            "        discard;\n"
            "    float2 pixel = iPosition.xy;\n"
            "    float t = timeValue;\n"
            "    float seed = unitParams.z;\n"
            "    // 0 facing the camera, 1 at the silhouette: the ellipse's radius.\n"
            "    float r = sqrt(saturate(1.0 - ndv * ndv));\n"
            "    float2 haze = Flow(pixel / 32.0 + float2(0.0, t * 1.2) + seed * 17.0, t * 1.3);\n"
            "    float ringRadius = frac(t * 0.45 + seed);\n"
            "    float ringOffset = (r - ringRadius) / 0.08;\n"
            "    float ring = exp(-ringOffset * ringOffset) * (1.0 - ringRadius);\n"
            "    float lenXY = length(n.xy);\n"
            "    float2 outward = lenXY > 1e-3 ? n.xy / lenXY * float2(1.0, -1.0) : float2(0.0, 0.0);\n"
            "    float2 offsetPx = (haze * 3.0 + outward * ring * 5.0) * strength;\n"
            "    float slot = floor(t * 10.0);\n"
            "    float glitch = step(0.94, Hash21(float2(slot, seed * 13.0)));\n"
            "    offsetPx.x += glitch * (Hash21(float2(floor(pixel.y / 3.0), slot)) - 0.5) * 12.0 * strength;\n"
            "    float3 colour = sceneMap.SampleLevel(sceneSam, (pixel + offsetPx) * texel, 0).rgb;\n"
            "    float3 tint = float3(1.0, 0.18, 0.1);\n"
            "    colour = lerp(colour, colour * 0.6 + tint * 0.4, saturate(rim * 0.6 + ring * 0.25) * strength);\n"
            "    float scan = glitch * (0.5 + 0.5 * sin(pixel.y * 3.14159));\n"
            "    colour *= 1.0 - 0.25 * scan * strength;\n"
            "    oColor = float4(colour, saturate(0.35 + rim * 0.65) * strength);\n"
            "}\n";
    }

    inline std::string MaterialScript()
    {
        const std::string custom = std::to_string(RefractionPolicy::kMeshCustomParameter);
        const auto fragmentProgram = [&](const char* name, const char* entry) {
            return std::string("fragment_program ") + name + " hlsl\n"
                "{\n"
                "    source " + kShaderFile + "\n"
                "    target ps_4_0\n"
                "    entry_point " + entry + "\n"
                "    default_params\n"
                "    {\n"
                "        param_named_auto viewportSize viewport_size\n"
                "        param_named_auto timeValue time_0_x 3600\n"
                "        param_named_auto unitParams custom " + custom + "\n"
                "    }\n"
                "}\n"
                "\n";
        };
        const auto material = [&](const char* name, const char* fragment) {
            const std::string programs = std::string(
                "            vertex_program_ref OpenShim/Refraction/MeshVP\n"
                "            {\n"
                "            }\n"
                "            fragment_program_ref ") + fragment + "\n"
                "            {\n"
                "            }\n";
            return std::string("material ") + name + "\n"
                "{\n"
                "    receive_shadows off\n"
                "    technique\n"
                "    {\n"
                "        pass\n"
                "        {\n"
                "            lighting off\n"
                "            scene_blend alpha_blend\n"
                "            depth_write off\n"
                "            depth_check on\n" + programs +
                "            texture_unit " + kSceneTextureUnit + "\n"
                "            {\n"
                "                tex_address_mode clamp\n"
                "                filtering linear linear none\n"
                "            }\n"
                "        }\n"
                "    }\n"
                "    // Glow mask (render_scene 10..90): nothing.\n"
                "    technique\n"
                "    {\n"
                "        scheme glow\n"
                "        pass\n"
                "        {\n"
                "            lighting off\n"
                "            colour_write off\n"
                "            depth_write off\n"
                "            depth_check on\n" + programs +
                "        }\n"
                "    }\n"
                "}\n"
                "\n";
        };
        return std::string(kAssetMarker) + " v1: refraction mesh materials (generated; do not edit).\n"
            "vertex_program OpenShim/Refraction/MeshVP hlsl\n"
            "{\n"
            "    source " + kShaderFile + "\n"
            "    target vs_4_0\n"
            "    entry_point refract_mesh_vertex\n"
            "    default_params\n"
            "    {\n"
            "        param_named_auto wvpMat worldviewproj_matrix\n"
            "        param_named_auto worldViewMat worldview_matrix\n"
            "        param_named_auto unitParams custom " + custom + "\n"
            "    }\n"
            "}\n"
            "\n" +
            fragmentProgram("OpenShim/Refraction/CloakFP", "refract_cloak_fragment") +
            fragmentProgram("OpenShim/Refraction/RedFieldFP", "refract_red_fragment") +
            material(kCloakMaterial, "OpenShim/Refraction/CloakFP") +
            material(kRedFieldMaterial, "OpenShim/Refraction/RedFieldFP");
    }
}
