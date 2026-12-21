#include "terrain_paint.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
using namespace BZROpenShim;
static void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
int main(int argc, char** argv)
{
    try
    {
        TerrainPaint::Config config = {true,"0123456789abcdef",{-320,-640,960,640},{12,16,24,32}};
        config.Validate();
        for (auto invalid : {TerrainPaint::Config{true,"wrong",config.bounds,config.repeatMeters},
            TerrainPaint::Config{true,config.fingerprint,{0,0,0,1},config.repeatMeters},
            TerrainPaint::Config{true,config.fingerprint,config.bounds,{0,16,24,32}},
            TerrainPaint::Config{true,config.fingerprint,{0,0,1,std::numeric_limits<float>::infinity()},config.repeatMeters}})
        {
            bool rejected = false; try { invalid.Validate(); } catch (...) { rejected = true; }
            check(rejected, "invalid paint configuration accepted");
        }
        // Same physical seam point in two translated clusters and no camera input.
        check(TerrainPaint::WorldXZ(320,19,0,-640) == TerrainPaint::WorldXZ(0,19,320,-640), "cluster paint seam differs");
        std::string vertex = "float2 openShimStockUV = nativePackedUV;\n    float2 openShimOrientedUV = orientation;\n"
            "    openShimHdUV = openShimOrientedUV;\n    openShimTileSlice = float(openShimSemantic.x);\n"
            "    vTexCoord = (openShimPackedUV + 0.5) / 160.0;\nuntouched();";
        check(TerrainPaint::Specialize(vertex, false, config), "paint vertex specialization failed");
        check(vertex.find("vTexCoord = openShimStockUV;") != std::string::npos &&
            vertex.find("openShimTileSlice = openShimAtlasRect.x;") != std::string::npos &&
            vertex.find("float2 openShimStockUV = nativePackedUV;") != std::string::npos &&
            vertex.find("untouched();") != std::string::npos && vertex.find("orientation") == std::string::npos,
            "paint specialization corrupted stock auxiliary coordinates");
        std::string missing = "wrong shader";
        check(!TerrainPaint::Specialize(missing, false, config) && !TerrainPaint::Specialize(missing, true, config), "unknown source shape accepted");
        std::uint64_t hash = UINT64_C(14695981039346656037);
        TerrainPaint::HashU32(hash, 0x12345678);
        check(TerrainPaint::HashString(hash) == "cccfd053e47c3365", "map fingerprint byte order changed");
        // Multi-map table: select by fingerprint and bounds, never by position or name.
        TerrainPaint::Config table = config;
        table.maps = {{"0123456789abcdef", {-320,-640,960,640}, "control_a.png"},
                      {"fedcba9876543210", {-320,-640,960,640}, "control_b.png"},
                      {"0123456789abcdef", {-3190,-2570,3210,2550}, "control_c.png"}};
        table.Validate();
        check(TerrainPaint::SelectMap(table, "fedcba9876543210", {-320,-640,960,640})->control == "control_b.png", "multi-map pick failed");
        check(TerrainPaint::SelectMap(table, "0123456789abcdef", {-3190,-2570,3210,2550})->control == "control_c.png", "bounds must disambiguate");
        check(!TerrainPaint::SelectMap(table, "0123456789abcdef", {-320,-640,960,641}), "bounds mismatch selected a map");
        check(!TerrainPaint::SelectMap(table, "0000000000000000", {-320,-640,960,640}), "unknown fingerprint selected a map");
        // A partial zone set (fewer zones built than the map has) waits; a full or larger one declines.
        // The 6400 x 5120 entry is a 5 x 4 grid of 1280 m zones.
        check(TerrainPaint::MapMayGrow(table, {-3190,-2570,650,2550}, 12, 1280), "partial terrain must wait for more zones");
        check(TerrainPaint::MapMayGrow(table, {-3190,-2570,3210,2550}, 19, 1280), "full bounds with missing zones must wait");
        check(!TerrainPaint::MapMayGrow(table, {-3190,-2570,3210,2550}, 20, 1280), "complete terrain must not wait");
        check(!TerrainPaint::MapMayGrow(table, {-3190,-2570,3210,2560}, 12, 1280), "terrain outside every entry must not wait");
        check(!TerrainPaint::MapMayGrow(table, {-3190,-2570,650,2550}, 12, 0), "unknown zone size must not wait");
        for (int bad = 0; bad < 3; ++bad)
        {
            TerrainPaint::Config broken = table;
            if (bad == 0) broken.maps[1].control.clear();
            if (bad == 1) broken.maps[1] = broken.maps[0];
            if (bad == 2) broken.maps[1].fingerprint = "FEDCBA9876543210";
            bool rejected = false; try { broken.Validate(); } catch (...) { rejected = true; }
            check(rejected, "invalid multi-map table accepted");
        }
        // Full material form: 9 slices, normal/specular follow paint UVs.
        TerrainPaint::Config material = config;
        material.sliceCount = 9; material.heightMeters = {0.5f, 0, 2, 0};
        material.Validate();
        TerrainPaint::Config varied = material;
        varied.farScale = {5, 40, 250, 0.6f}; varied.macro = {260, 0.12f, 0.15f, 0.35f};
        varied.craters = {6, 0.2f, 0.5f, 3}; varied.craterLayers = {1, 0, 1, 0};
        varied.Validate();
        check(std::abs(varied.CraterMeters() - 0.75f * 0.2f * 2 * 0.42f * (6 + 0.75f * 18 + 0.5f * 54)) < 1e-4f &&
            material.CraterMeters() == 0, "crater displacement bound wrong");
        varied.detail = {40, 1, 4, 1}; varied.detailLayers = {0, 0, 0.5f, 0};
        varied.Validate();
        check(varied.DetailMeters() == 1 && material.DetailMeters() == 0, "detail displacement bound wrong");
        varied.parallax = {1, 40, 12, 0};
        varied.Validate();
        for (int bad = 0; bad < 24; ++bad)
        {
            TerrainPaint::Config broken = bad == 2 ? config : bad >= 4 ? varied : material;
            if (bad == 0) broken.sliceCount = 7;
            if (bad == 1) broken.heightMeters[0] = 40;
            if (bad == 2) broken.heightMeters[1] = 1;
            if (bad == 3) broken.detile[2] = 0.5f;
            if (bad == 4) broken.farScale[0] = 1;
            if (bad == 5) broken.farScale[2] = 30;
            if (bad == 6) broken.macro[0] = 5;
            if (bad == 7) broken.craters[3] = 4;
            if (bad == 8) broken.craterLayers = {};
            if (bad == 9) broken.sliceCount = 5, broken.heightMeters = {};
            if (bad == 10) broken.craters = {};
            if (bad == 11) broken.macro[3] = 2;
            if (bad == 12) broken.detail[1] = 5;
            if (bad == 13) broken.detail[2] = 2.5f;
            if (bad == 14) broken.detailLayers = {};
            if (bad == 15) broken.detailLayers[3] = 2;
            if (bad == 16) broken.detail = {}, broken.detailLayers = {0, 0, 0.5f, 0};
            if (bad == 17) broken.detailLayers[6] = 0.5f;
            if (bad == 18) broken.parallax[0] = 3;
            if (bad == 19) broken.parallax[2] = 12.5f;
            if (bad == 20) broken.parallax[0] = 0;
            if (bad == 21) broken.parallax[1] = 1;
            if (bad == 22) broken.nearOnly[1] = 0.5f;
            if (bad == 23) broken.nearOnly[5] = 1;
            bool rejected = false; try { broken.Validate(); } catch (...) { rejected = true; }
            check(rejected, "invalid paint material accepted");
        }
        // Eight layers: 18 slices in two banks, per-layer lists of eight, and
        // a second control per map entry.
        TerrainPaint::Config eight = material;
        eight.sliceCount = 18; eight.repeatMeters = {12,16,24,32,8,10,14,20}; eight.heightMeters[6] = 1;
        eight.Validate();
        check(eight.Layers() == 8 && material.Layers() == 4 && eight.Material(), "layer count wrong");
        TerrainPaint::Config eightTable = eight;
        eightTable.maps = {{"0123456789abcdef", {-320,-640,960,640}, "control_a.png", "control_a2.png"}};
        eightTable.Validate();
        for (int bad = 0; bad < 4; ++bad)
        {
            TerrainPaint::Config broken = bad < 2 ? eight : bad == 2 ? eightTable : table;
            if (bad == 0) broken.repeatMeters[5] = 0;
            if (bad == 1) broken.sliceCount = 9;
            if (bad == 2) broken.maps[0].control2.clear();
            if (bad == 3) broken.maps[0].control2 = "control_x.png";
            bool rejected = false; try { broken.Validate(); } catch (...) { rejected = true; }
            check(rejected, "invalid eight-layer paint accepted");
        }
        // Liquid layers: glow strength per layer plus a seamlessly looping flow.
        TerrainPaint::Config lava = material;
        lava.liquid = {0, 2, 0, 0}; lava.liquidFlow = {1.5f, 40, 4, 0.5f};
        lava.Validate();
        for (int bad = 0; bad < 11; ++bad)
        {
            TerrainPaint::Config broken = lava;
            if (bad == 0) broken.liquidFlow[1] = 30;
            if (bad == 1) broken.liquid[1] = 5;
            if (bad == 2) broken.liquidFlow = {};
            if (bad == 3) broken.liquid = {};
            if (bad == 4) broken.liquid[5] = 1;
            if (bad == 5) broken.liquidFlow[0] = 9;
            if (bad == 6) broken.liquidFlow[2] = 0.2f;
            if (bad == 7) broken.liquidFlow[3] = 2;
            if (bad == 8) broken.liquid[1] = -1;
            if (bad == 9) broken.liquidFlow[1] = 0.001f;
            if (bad == 10) broken.liquidFlow[1] = NAN;
            bool rejected = false; try { broken.Validate(); } catch (...) { rejected = true; }
            check(rejected, "invalid liquid config accepted");
        }
        // Ice layers: parallax marches only the ice share of each layer, and
        // the ice helpers compile in only for packs that name ice.
        TerrainPaint::Config ice = material;
        ice.iceLayers = {0, 0, 1, 0};
        ice.parallax = {1, 30, 12, 0};
        ice.Validate();
        check(ice.Ice() && !material.Ice(), "ice pack flag wrong");
        for (int bad = 0; bad < 4; ++bad)
        {
            TerrainPaint::Config broken = bad == 3 ? config : ice;
            if (bad == 0) broken.iceLayers[2] = 1.5f;
            if (bad == 1) broken.iceLayers[0] = -0.1f;
            if (bad == 2) broken.iceLayers[6] = 1;
            if (bad == 3) broken.iceLayers = {0, 0, 1, 0};
            bool rejected = false; try { broken.Validate(); } catch (...) { rejected = true; }
            check(rejected, "invalid ice config accepted");
        }
        const std::string pixelSource =
            "float4 d = diffuseMap.Sample(diffuseSam, float3(openShimHdUV, openShimTileSlice));\n"
            "float3x3 tbn = cotangent_frame(geometryNormal, vViewPosition.xyz, vTexCoord);\n"
            "float3x3 tbn = float3x3(baseTangent, binormal, baseNormal);\n"
            "float4 normalSample = normalMap.Sample(normalSam, vTexCoord);\n"
            "float3 specularTex = specularMap.Sample(specularSam, vTexCoord).xyz;\n"
            "float2 detail = vTexCoord * 8.0;\n";
        {
            std::string iced = pixelSource, rocky = pixelSource;
            check(TerrainPaint::Specialize(iced, true, ice) && TerrainPaint::Specialize(rocky, true, material),
                "ice PS specialization failed");
            check(iced.find("#define OPENSHIM_PAINT_ICE 1") != std::string::npos &&
                iced.find("openShimPaintParallaxMeters[4] = {0.000000000e+00,0.000000000e+00,2.000000000e+00,0.000000000e+00}") != std::string::npos &&
                iced.find("openShimPaintIce[4] = {0.000000000e+00,0.000000000e+00,1.000000000e+00,0.000000000e+00}") != std::string::npos,
                "ice pack did not make parallax ice-only");
            check(rocky.find("#define OPENSHIM_PAINT_ICE 0") != std::string::npos &&
                rocky.find("openShimPaintParallaxMeters[4] = {5.000000000e-01,0.000000000e+00,2.000000000e+00,0.000000000e+00}") != std::string::npos,
                "pack without ice lost its full-height parallax");
        }
        {
            // Near shading is a player switch: only the material form, and only
            // a pass with view depth for its fade, turns it on.
            TerrainPaint::Config shaded = material, flat = config;
            shaded.selfShadow = shaded.cavity = flat.selfShadow = flat.cavity = true;
            const std::string withDepth = pixelSource + "in float vDepth : TEXCOORD5,\n";
            std::string lit = withDepth, noDepth = pixelSource, diffuseOnly = withDepth, off = withDepth;
            check(TerrainPaint::Specialize(lit, true, shaded) && TerrainPaint::Specialize(noDepth, true, shaded) &&
                TerrainPaint::Specialize(diffuseOnly, true, flat) && TerrainPaint::Specialize(off, true, material),
                "near shading PS specialization failed");
            const auto has = [](const std::string& s, const char* define) { return s.find(define) != std::string::npos; };
            check(has(lit, "#define OPENSHIM_PAINT_SELF_SHADOW 1") && has(lit, "#define OPENSHIM_PAINT_CAVITY 1"),
                "near shading switches did not reach the shader");
            check(has(noDepth, "#define OPENSHIM_PAINT_SELF_SHADOW 0") && has(noDepth, "#define OPENSHIM_PAINT_CAVITY 0") &&
                has(diffuseOnly, "#define OPENSHIM_PAINT_SELF_SHADOW 0") && has(diffuseOnly, "#define OPENSHIM_PAINT_CAVITY 0") &&
                has(off, "#define OPENSHIM_PAINT_SELF_SHADOW 0") && has(off, "#define OPENSHIM_PAINT_CAVITY 0"),
                "near shading ran without view depth, without height, or while off");
        }
        {
            // #1710: the stock emissive atlas follows stock ground the paint has replaced.
            const std::string glowSource = pixelSource +
                "float3 emissiveTex = emissiveMap.Sample(emissiveSam, vTexCoord).xyz;\n"
                "float4 emissiveRaw = emissiveMap.Sample(emissiveSam, vTexCoord);\n";
            std::string plainGlow = glowSource, fullGlow = glowSource;
            check(TerrainPaint::Specialize(plainGlow, true, config) && TerrainPaint::Specialize(fullGlow, true, material),
                "emissive PS specialization failed");
            for (const auto* glow : {&plainGlow, &fullGlow})
                check(glow->find("emissiveMap.Sample") == std::string::npos &&
                    glow->find("float3 emissiveTex = float3(0, 0, 0);") != std::string::npos &&
                    glow->find("float4 emissiveRaw = float4(0, 0, 0, 0);") != std::string::npos,
                    "paint kept the stock emissive atlas sample");
        }
        std::string plain = pixelSource, full = pixelSource;
        check(TerrainPaint::Specialize(plain, true, config) && TerrainPaint::Specialize(full, true, material), "paint PS specialization failed");
        check(plain.find("normalMap.Sample(normalSam, vTexCoord)") != std::string::npos &&
            plain.find("#define OPENSHIM_PAINT_MATERIAL 0") != std::string::npos, "diffuse-only paint touched stock normals");
        check(full.find("normalMap.Sample") == std::string::npos && full.find("specularMap.Sample") == std::string::npos &&
            full.find("OpenShimSampleTerrainPaintNormal(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO)") != std::string::npos &&
            full.find("float3x3 tbn = OPENSHIM_PAINT_TBN(geometryNormal);") != std::string::npos &&
            full.find("#define OPENSHIM_PAINT_TRIPLANAR_SOURCE 0") != std::string::npos &&
            full.find("vTexCoord * 8.0") != std::string::npos &&
            full.find("#define OPENSHIM_PAINT_MATERIAL 1") != std::string::npos &&
            full.find("#define OPENSHIM_PAINT_LAYERS 4") != std::string::npos, "material paint specialization incomplete");
        // The glow is injected before the final colour line, only for liquid packs and only where it exists.
        const std::string anchor = "    oColor.xyz = aerialSurface * surfaceTransmission + 1;\n";
        const std::string entry = "void terrain_fragment(out float4 oTarget : SV_TARGET)\n{\n";
        const std::string anchored = pixelSource + entry + anchor;
        std::string solid = anchored, wet = anchored, wetNoAnchor = pixelSource + entry, wetNoEntry = pixelSource + anchor;
        check(TerrainPaint::Specialize(solid, true, material) && TerrainPaint::Specialize(wet, true, lava),
            "liquid PS specialization failed");
        check(solid.find("#define OPENSHIM_PAINT_LIQUID 0") != std::string::npos &&
            solid.find("openShimPaintGlowColour = srgb_to_linear") == std::string::npos &&
            solid.find("openShimPaintTime") == std::string::npos, "solid pack got the glow block or the time parameter");
        // A pass missing the entry point or the anchor skips liquid, not the map.
        std::string skipWhy;
        check(TerrainPaint::Specialize(wetNoEntry, true, lava, &skipWhy) && skipWhy == "liquid skipped: no emissive anchor or entry point" &&
            wetNoEntry.find("#define OPENSHIM_PAINT_LIQUID 0") != std::string::npos &&
            wetNoEntry.find("openShimPaintTime") == std::string::npos, "liquid pass without the entry point did not skip liquid");
        check(wet.find("void terrain_fragment(uniform float openShimPaintTime, out float4 oTarget") != std::string::npos,
            "liquid time is not an entry-point parameter");
        check(wet.find("#define OPENSHIM_PAINT_LIQUID 1") != std::string::npos &&
            wet.find("#if OPENSHIM_PAINT_GLOW\n#if OSE_LINEAR_LIGHT_ACTIVE\n    openShimPaintGlowColour = srgb_to_linear(openShimPaintGlowColour);\n"
                "    openShimPaintGlowEmissive = srgb_to_linear(openShimPaintGlowEmissive);\n#endif\n"
                "    emissiveContribution += openShimPaintGlowColour * openShimPaintGlowAmount + openShimPaintGlowEmissive;\n#endif\n"
                "    oColor.xyz = aerialSurface * surfaceTransmission") != std::string::npos &&
            wet.find("#define OPENSHIM_PAINT_EMISSIVE 0") != std::string::npos &&
            wet.find("openShimPaintLiquid[4] = {0.000000000e+00,2.000000000e+00,0.000000000e+00,0.000000000e+00}") != std::string::npos,
            "liquid pack missed the glow block");
        {
            // With VolumetricFog the enhanced shader adds the emissive sum in its
            // own branch: the glow must land before the fog wake and that branch.
            const std::string fogged = pixelSource + entry + "    atmos(fogValue, emissiveTransmission);\r\n"
                "#if defined(OSE_FOG_WAKES_DECLARED)\r\n    emissiveContribution *= 1;\r\n#endif\r\n"
                "#if OSE_LINEAR_LIGHT_ACTIVE\r\n    float hdrFlagVal = oseHdrLinearFlag.Load(int3(0, 0, 0));\r\n    if (owned) oColor.xyz += emissiveContribution;\r\n    else\r\n#endif\r\n" + anchor;
            std::string foggedWet = fogged;
            const auto glow = (TerrainPaint::Specialize(foggedWet, true, lava), foggedWet.find("emissiveContribution += openShimPaintGlowColour"));
            check(glow != std::string::npos && glow > foggedWet.find("emissiveTransmission);") &&
                glow < foggedWet.find("#if defined(OSE_FOG_WAKES_DECLARED)\r\n    emissiveContribution *= 1"),
                "glow is not injected ahead of the volumetric-fog emissive branch");
        }
        skipWhy.clear();
        check(TerrainPaint::Specialize(wetNoAnchor, true, lava, &skipWhy) && skipWhy == "liquid skipped: no emissive anchor or entry point" &&
            wetNoAnchor.find("#define OPENSHIM_PAINT_LIQUID 0") != std::string::npos &&
            wetNoAnchor.find("openShimPaintTime") == std::string::npos, "liquid pass without the glow anchor did not skip liquid");
        {
            // Emissive layers: one slice each after the layout, in layer order;
            // glow needs only the anchor, never the liquid time parameter.
            TerrainPaint::Config lit = material;
            lit.emissive = {0, 1.5f, 0, 2};
            lit.Validate();
            check(lit.EmissiveSlices() == 2 && lit.EmissiveSlice(0) == -1 && lit.EmissiveSlice(1) == 9 &&
                lit.EmissiveSlice(3) == 10, "emissive slices not appended after the layout");
            TerrainPaint::Config litEight = eight;
            litEight.emissive = {0, 0, 0, 0, 1, 0, 0, 0};
            litEight.Validate();
            check(litEight.EmissiveSlice(4) == 18, "eight-layer emissive slice not after slice 17");
            for (int bad = 0; bad < 3; ++bad)
            {
                TerrainPaint::Config broken = lit;
                if (bad == 0) broken.emissive[1] = 5;
                if (bad == 1) broken.emissive[1] = -1;
                if (bad == 2) broken.emissive[5] = 1;
                bool rejected = false; try { broken.Validate(); } catch (...) { rejected = true; }
                check(rejected, "invalid emissive config accepted");
            }
            std::string glow = anchored, glowNoAnchor = pixelSource + entry;
            check(TerrainPaint::Specialize(glow, true, lit), "emissive PS specialization failed");
            check(glow.find("#define OPENSHIM_PAINT_EMISSIVE 1") != std::string::npos &&
                glow.find("#define OPENSHIM_PAINT_GLOW 1") != std::string::npos &&
                glow.find("#define OPENSHIM_PAINT_LIQUID 0") != std::string::npos &&
                glow.find("openShimPaintTime") == std::string::npos &&
                glow.find("openShimPaintEmissiveSlice[4] = {-1.000000000e+00,9.000000000e+00,-1.000000000e+00,1.000000000e+01}") != std::string::npos &&
                glow.find("emissiveContribution += openShimPaintGlowColour * openShimPaintGlowAmount + openShimPaintGlowEmissive;") != std::string::npos,
                "emissive pack missed the glow block");
            std::string why;
            check(TerrainPaint::Specialize(glowNoAnchor, true, lit, &why) && why == "emissive skipped: no emissive anchor" &&
                glowNoAnchor.find("#define OPENSHIM_PAINT_EMISSIVE 0") != std::string::npos,
                "emissive pass without the anchor did not skip glow");
            check(solid.find("#define OPENSHIM_PAINT_GLOW 0") != std::string::npos, "dark pack enabled glow");
        }
        std::string wide = pixelSource;
        check(TerrainPaint::Specialize(wide, true, eight) && wide.find("#define OPENSHIM_PAINT_LAYERS 8") != std::string::npos &&
            wide.find("openShimPaintRepeats[8]") != std::string::npos, "eight-layer specialization failed");
        // A split control array declares its own register; without one the
        // combined bank slices stay in use; past t127 the pack declines.
        check(wide.find("#define OPENSHIM_PAINT_CONTROL_SPLIT 0") != std::string::npos &&
            wide.find("Texture2DArray openShimPaintControlMap") == std::string::npos, "combined control path changed");
        std::string split = pixelSource, beyond = pixelSource;
        check(TerrainPaint::Specialize(split, true, eight, nullptr, 5) &&
            split.find("#define OPENSHIM_PAINT_CONTROL_SPLIT 1") != std::string::npos &&
            split.find("Texture2DArray openShimPaintControlMap : register(t5);") != std::string::npos,
            "split control declaration missing");
        check(!TerrainPaint::Specialize(beyond, true, eight, nullptr, 128), "control register past t127 accepted");
        // A colour-only pass (terrain glow) keeps working; a normal sample in
        // an unknown form must decline rather than follow stock atlas UVs.
        std::string noNormals = "float4 d = diffuseMap.Sample(diffuseSam, float3(openShimHdUV, openShimTileSlice));";
        check(TerrainPaint::Specialize(noNormals, true, material) && noNormals.find("OpenShimSampleTerrainPaint(") != std::string::npos,
            "material paint declined a colour-only pass");
        std::string oddNormals = pixelSource;
        oddNormals.replace(oddNormals.find("normalMap.Sample(normalSam, vTexCoord)"), 38, "normalMap.Sample(normalSam, uv2)");
        check(!TerrainPaint::Specialize(oddNormals, true, material), "material paint accepted an unknown normal sample");
        // The shipping enhanced terrain PS must keep every token the material
        // form rewrites. With an argument, export it for fxc validation.
        std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() /
            "resources/renderer/enhanced/openshim_enhanced_terrain-sm4.hlsl");
        std::string shipping{std::istreambuf_iterator<char>(file), {}};
        const auto rewrite = [&](const std::string& from, const std::string& to) {
            const auto at = shipping.find(from);
            check(at != std::string::npos, "enhanced terrain PS contract missing");
            shipping.replace(at, from.size(), to); };
        rewrite("uniform Texture2D diffuseMap : register(t0),", "uniform Texture2DArray diffuseMap : register(t0),");
        rewrite("in float2 vTexCoord : TEXCOORD0,",
            "in float2 vTexCoord : TEXCOORD0,\n in float2 openShimHdUV : TEXCOORD9,\n in float openShimTileSlice : TEXCOORD10,");
        rewrite("diffuseMap.Sample(diffuseSam, vTexCoord)", "diffuseMap.Sample(diffuseSam, float3(openShimHdUV, openShimTileSlice))");
        // Export with both player effects on so the fxc step compiles their code too.
        TerrainPaint::Config shading = material;
        shading.selfShadow = shading.cavity = true;
        check(TerrainPaint::Specialize(shipping, true, shading), "shipping terrain PS rejected the material form");
        check(shipping.find("#define OPENSHIM_PAINT_SELF_SHADOW 1") != std::string::npos &&
              shipping.find("#define OPENSHIM_PAINT_CAVITY 1") != std::string::npos,
            "shipping terrain PS dropped self-shadow or cavity");
        check(shipping.find("#define OPENSHIM_PAINT_TRIPLANAR_SOURCE 1") != std::string::npos,
            "shipping terrain PS lost the view normal or inverse view triplanar needs");
        check(shipping.find("#define OPENSHIM_PAINT_ONE_GEO 1") != std::string::npos,
            "shipping terrain PS kept the geometry-keyed paint caches");
        check(!TerrainPaint::OneGeometry("OpenShimSampleTerrainPaint(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO); "
                                         "OpenShimSampleTerrainPaintNormal(diffuseMap, diffuseSam, otherGeo);") &&
              TerrainPaint::OneGeometry("OpenShimSampleTerrainPaint(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO); "
                                        "OpenShimSampleTerrainPaintSpecular(diffuseMap, diffuseSam, OPENSHIM_PAINT_GEO);"),
            "paint reads with another geometry dropped the cache key");
        if (argc == 2) { std::ofstream out(argv[1]); out << shipping; check(bool(out), "specialized PS export failed"); }
        std::cout << "PASS: material form, triplanar inputs, map contracts, multi-map selection, native cluster seam and preserved auxiliary UVs\n";
        return 0;
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
