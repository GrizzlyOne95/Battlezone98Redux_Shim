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
        return std::string(kAssetMarker) + " v3: refraction mesh, SM4 (generated; do not edit).\n" +
R"HLSL(// unitParams (Renderable custom parameter): x inflate along the normal
// (mesh units), y strength 0..1, z seed 0..1, w bounding radius (mesh units).
void refract_mesh_vertex(
    in float4 iPosition : POSITION,
    in float3 iNormal : NORMAL,
    uniform float4x4 wvpMat,
    uniform float4x4 worldViewMat,
    uniform float4 unitParams,
    out float3 vNormal : TEXCOORD0,
    out float3 vViewPos : TEXCOORD1,
    out float3 vObjPos : TEXCOORD2,
    out float3 vObjNormal : TEXCOORD3,
    out float4 oPosition : SV_POSITION)
{
    float3 n = iNormal * rsqrt(max(dot(iNormal, iNormal), 1e-8));
    float4 p = float4(iPosition.xyz + n * unitParams.x, 1.0);
    oPosition = mul(wvpMat, p);
    vViewPos = mul(worldViewMat, p).xyz;
    vNormal = mul((float3x3)worldViewMat, n);
    vObjPos = p.xyz;
    vObjNormal = n;
}

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p)
{
    float2 cell = floor(p);
    float2 f = frac(p);
    float a = Hash21(cell);
    float b = Hash21(cell + float2(1.0, 0.0));
    float c = Hash21(cell + float2(0.0, 1.0));
    float d = Hash21(cell + float2(1.0, 1.0));
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float2 Flow(float2 p, float t)
{
    float n1 = ValueNoise(p + float2(t * 0.7, t * 0.3));
    float n2 = ValueNoise(p * 1.7 + float2(-t * 0.4, t * 0.9) + 17.0);
    return float2(n1, n2) * 2.0 - 1.0;
}

// Hexagon grid: x distance to the cell centre (0.5 on the edge), yz cell id.
float3 Hex(float2 p)
{
    const float2 s = float2(1.0, 1.7320508);
    float4 c = floor(float4(p, p - float2(0.5, 1.0)) / s.xyxy) + 0.5;
    float4 h = float4(p - c.xy * s, p - (c.zw + 0.5) * s);
    bool first = dot(h.xy, h.xy) < dot(h.zw, h.zw);
    float2 q = abs(first ? h.xy : h.zw);
    float2 id = first ? c.xy : c.zw + 0.5;
    return float3(max(dot(q, s * 0.5), q.x), id);
}

// Hull-fixed 2D coordinates: the object position projected on the plane
// facing the dominant axis of the object normal.
float2 HullPlane(float3 objPos, float3 objNormal)
{
    float3 a = abs(objNormal);
    if (a.x >= a.y && a.x >= a.z)
        return objPos.zy;
    if (a.y >= a.z)
        return objPos.xz;
    return objPos.xy;
}

// Shared front half of both pixel shaders. False: draw nothing (the
// copy is missing or belongs to another viewport, or faded out).
bool Prepare(Texture2D sceneMap, float4 viewportSize, float4 unitParams, float3 vNormal,
             float3 vViewPos, out float2 texel, out float3 n, out float rim, out float ndv,
             out float strength)
{
    uint w = 0, h = 0;
    sceneMap.GetDimensions(w, h);
    texel = float2(1.0, 1.0) / max(float2(w, h), float2(1.0, 1.0));
    n = normalize(vNormal);
    float3 v = normalize(-vViewPos);
    ndv = saturate(abs(dot(n, v)));
    rim = pow(1.0 - ndv, 2.0);
    float dist = length(vViewPos);
)HLSL"
            "    float fade = saturate((" + maxDistance + " - dist) / (" + maxDistance + " - " + fadeStart + "));\n" +
R"HLSL(    strength = saturate(unitParams.y) * fade;
    return w > 0 && abs(float(w) - viewportSize.x) < 0.5 && abs(float(h) - viewportSize.y) < 0.5 &&
           strength > 0.0;
}

// Phantom VIR ghost: the scene behind refracted through the hull with a
// red/blue fringe, a pale cool fill, a flickering bright rim and scan bands
// climbing the hull. The whole ghost wavers in and out.
void refract_cloak_fragment(
    uniform Texture2D sceneMap : register(t0),
    uniform SamplerState sceneSam : register(s0),
    uniform float4 viewportSize,
    uniform float timeValue,
    uniform float4 unitParams,
    in float3 vNormal : TEXCOORD0,
    in float3 vViewPos : TEXCOORD1,
    in float3 vObjPos : TEXCOORD2,
    in float3 vObjNormal : TEXCOORD3,
    in float4 iPosition : SV_POSITION,
    out float4 oColor : SV_TARGET)
{
    float2 texel; float3 n; float rim; float ndv; float strength;
    if (!Prepare(sceneMap, viewportSize, unitParams, vNormal, vViewPos, texel, n, rim, ndv, strength))
        discard;
    float2 pixel = iPosition.xy;
    float t = timeValue;
    float seed = unitParams.z;
    float2 hull = HullPlane(vObjPos, vObjNormal) * (8.0 / max(unitParams.w, 0.5));
    float2 flow = Flow(hull * 0.6 + seed * 31.0, t * 1.1);
    float2 bend = n.xy * float2(1.0, -1.0) * (4.0 + 8.0 * rim);
    float2 offsetPx = (bend + flow * (3.0 + 4.0 * rim)) * strength;
    float2 split = normalize(offsetPx + float2(1e-3, 0.0)) * (1.5 + 2.5 * rim) * strength;
    float3 colour;
    colour.r = sceneMap.SampleLevel(sceneSam, (pixel + offsetPx + split) * texel, 0).r;
    colour.g = sceneMap.SampleLevel(sceneSam, (pixel + offsetPx) * texel, 0).g;
    colour.b = sceneMap.SampleLevel(sceneSam, (pixel + offsetPx - split) * texel, 0).b;

    // Waver: the ghost breathes, and now and then drops out for a beat.
    float waver = 0.75 + 0.25 * sin(t * 3.1 + seed * 6.28) * sin(t * 1.7 + seed * 2.0);
    float slot = floor(t * 8.0);
    waver *= 1.0 - 0.6 * step(0.9, Hash21(float2(slot, seed * 7.0)));

    // Scan bands climbing the hull.
    float band = frac(vObjPos.y * (3.0 / max(unitParams.w, 0.5)) - t * 0.9 + seed);
    band = smoothstep(0.0, 0.08, band) * (1.0 - smoothstep(0.08, 0.3, band));
    float fine = 0.5 + 0.5 * sin(pixel.y * 1.6 + t * 20.0);

    float3 ghost = float3(0.62, 0.82, 1.0);
    float luma = dot(colour, float3(0.299, 0.587, 0.114));
    colour = lerp(colour, ghost * (0.35 + 0.8 * luma), 0.35);
    float flicker = 0.7 + 0.3 * ValueNoise(float2(t * 9.0, seed * 50.0));
    colour += ghost * (rim * 0.9 * flicker + band * 0.35 + fine * 0.05) * waver;
    float alpha = (0.32 + rim * 0.6 + band * 0.25) * waver;
    oColor = float4(saturate(colour), saturate(alpha) * strength);
}

// RED Field shield: a red energy shell around the hull. Refracted, tinted
// body, hexagon lattice with cells that light up, a hot Fresnel rim, a slow
// pulse and a bright band sweeping up. Jamming tears it into scanlines.
void refract_red_fragment(
    uniform Texture2D sceneMap : register(t0),
    uniform SamplerState sceneSam : register(s0),
    uniform float4 viewportSize,
    uniform float timeValue,
    uniform float4 unitParams,
    in float3 vNormal : TEXCOORD0,
    in float3 vViewPos : TEXCOORD1,
    in float3 vObjPos : TEXCOORD2,
    in float3 vObjNormal : TEXCOORD3,
    in float4 iPosition : SV_POSITION,
    out float4 oColor : SV_TARGET)
{
    float2 texel; float3 n; float rim; float ndv; float strength;
    if (!Prepare(sceneMap, viewportSize, unitParams, vNormal, vViewPos, texel, n, rim, ndv, strength))
        discard;
    float2 pixel = iPosition.xy;
    float t = timeValue;
    float seed = unitParams.z;
    float2 hull = HullPlane(vObjPos, vObjNormal) * (8.0 / max(unitParams.w, 0.5));

    float2 haze = Flow(hull * 0.4 + float2(0.0, -t * 1.2) + seed * 17.0, t * 1.3);
    float2 offsetPx = (haze * 2.0 + n.xy * float2(1.0, -1.0) * rim * 4.0) * strength;
    float slot = floor(t * 10.0);
    float glitch = step(0.94, Hash21(float2(slot, seed * 13.0)));
    offsetPx.x += glitch * (Hash21(float2(floor(pixel.y / 3.0), slot)) - 0.5) * 12.0 * strength;
    float3 scene = sceneMap.SampleLevel(sceneSam, (pixel + offsetPx) * texel, 0).rgb;

    float pulse = 0.8 + 0.2 * sin(t * 2.6 + seed * 6.28);
    float3 hex = Hex(hull);
    float lattice = smoothstep(0.40, 0.48, hex.x);
    float cell = step(0.82, Hash21(hex.yz + floor(t * 2.0 + seed * 5.0)));
    float sweep = frac(vObjPos.y * (1.0 / max(unitParams.w, 0.5)) - t * 0.5 + seed);
    sweep = exp(-pow((sweep - 0.5) / 0.06, 2.0));

    float3 deep = float3(0.85, 0.08, 0.04);
    float3 hot = float3(1.0, 0.45, 0.15);
    float3 colour = lerp(scene, scene * 0.45 + deep * 0.55, 0.55 * pulse);
    colour += hot * (lattice * (0.25 + 0.5 * rim) + cell * 0.18 + sweep * 0.35) * pulse;
    colour += hot * rim * 1.1 * pulse;
    float scan = glitch * (0.5 + 0.5 * sin(pixel.y * 3.14159));
    colour *= 1.0 - 0.3 * scan;
    float alpha = 0.38 + rim * 0.55 + lattice * 0.15 + sweep * 0.1;
    oColor = float4(saturate(colour), saturate(alpha) * strength);
}
)HLSL";
    }

    // Ogre's microcode cache is keyed by program name, and its fingerprint
    // covers only the mod's shader files, not these generated ones: a program
    // that keeps its name keeps its old bytecode after a shader edit. The
    // names therefore carry a hash of the shader text.
    inline std::string ProgramTag()
    {
        std::uint32_t hash = 2166136261u;
        for (const unsigned char c : ShaderSource())
            hash = (hash ^ c) * 16777619u;
        static const char kHex[] = "0123456789abcdef";
        char text[8] = {};
        for (int i = 7; i >= 0; --i, hash >>= 4)
            text[i] = kHex[hash & 0xFu];
        return std::string(text, 8);
    }

    inline std::string MaterialScript()
    {
        const std::string custom = std::to_string(RefractionPolicy::kMeshCustomParameter);
        const std::string tag = ProgramTag();
        const std::string vertexName = "OpenShim/Refraction/MeshVP_" + tag;
        const std::string cloakName = "OpenShim/Refraction/CloakFP_" + tag;
        const std::string redName = "OpenShim/Refraction/RedFieldFP_" + tag;
        const auto fragmentProgram = [&](const std::string& name, const char* entry) {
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
        const auto material = [&](const char* name, const std::string& fragment) {
            const std::string programs = "            vertex_program_ref " + vertexName + "\n"
                "            {\n"
                "            }\n"
                "            fragment_program_ref " + fragment + "\n"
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
        return std::string(kAssetMarker) + " v3: refraction mesh materials (generated; do not edit).\n"
            "vertex_program " + vertexName + " hlsl\n"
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
            fragmentProgram(cloakName, "refract_cloak_fragment") +
            fragmentProgram(redName, "refract_red_fragment") +
            material(kCloakMaterial, cloakName) +
            material(kRedFieldMaterial, redName);
    }
}
