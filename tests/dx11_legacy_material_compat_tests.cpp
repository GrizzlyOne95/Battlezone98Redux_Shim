// DX11 legacy material compatibility policy tests. Pure logic: no engine,
// no game. Build+run via scripts/run_render_profile_tests.ps1 and CTest.

#include "dx11_legacy_material_compat.h"

#include <cstdio>
#include <cstring>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim::RenderProfiles::Dx11Compat;

namespace
{
    void ExpectContains(const std::string& haystack, const char* needle,
                        const char* what)
    {
        if (haystack.find(needle) == std::string::npos)
        {
            OpenShimTest::Fail("%s ('%s' missing '%s')", what,
                        haystack.c_str(), needle);
        }
    }

    LegacyPassDesc FixedFuncDesc(int units, const char* op = "modulate")
    {
        LegacyPassDesc d;
        d.textureUnits = units;
        d.colorOp0 = (op != nullptr) ? op : "";
        return d;
    }

    LegacyPassDesc ProgramDesc(const char* vs, const char* vsTarget,
                               const char* ps, const char* psTarget)
    {
        LegacyPassDesc d;
        if (vs != nullptr)
        {
            d.hasVertexRef = true;
            d.vertexProgram = vs;
            d.vertexTarget = (vsTarget != nullptr) ? vsTarget : "";
        }
        if (ps != nullptr)
        {
            d.hasFragmentRef = true;
            d.fragmentProgram = ps;
            d.fragmentTarget = (psTarget != nullptr) ? psTarget : "";
        }
        return d;
    }
}

void TestSupportedTargets()
{
    std::printf("TestSupportedTargets\n");
    Check(IsDx11SupportedShaderTarget("vs_4_0"), "vs_4_0 supported");
    Check(IsDx11SupportedShaderTarget("ps_4_0"), "ps_4_0 supported");
    Check(IsDx11SupportedShaderTarget("vs_5_0"), "vs_5_0 supported");
    Check(IsDx11SupportedShaderTarget("ps_5_0"), "ps_5_0 supported");
    Check(IsDx11SupportedShaderTarget("VS_4_0"), "case-insensitive");
    Check(IsDx11SupportedShaderTarget("vs_4_0_level_9_1"), "fl9.1 vs");
    Check(IsDx11SupportedShaderTarget("ps_4_0_level_9_3"), "fl9.3 ps");
    Check(!IsDx11SupportedShaderTarget("vs_3_0"), "vs_3_0 legacy");
    Check(!IsDx11SupportedShaderTarget("ps_3_0"), "ps_3_0 legacy");
    Check(!IsDx11SupportedShaderTarget("vs_2_0"), "vs_2_0 legacy");
    Check(!IsDx11SupportedShaderTarget("arbvp1"), "arbvp legacy");
    Check(!IsDx11SupportedShaderTarget("cg"), "cg legacy");
    Check(!IsDx11SupportedShaderTarget(""), "empty unsupported");
    Check(!IsDx11SupportedShaderTarget("glsl"), "glsl not an HLSL target");
}

void TestParseCompatFlag()
{
    std::printf("TestParseCompatFlag\n");
    Check(ParseCompatFlag("1", false), "1 true");
    Check(ParseCompatFlag("true", false), "true");
    Check(ParseCompatFlag("ON", false), "on case-insensitive");
    Check(ParseCompatFlag(" yes ", false), "trimmed yes");
    Check(ParseCompatFlag("enabled", false), "enabled");
    Check(!ParseCompatFlag("0", true), "0 false");
    Check(!ParseCompatFlag("off", true), "off");
    Check(!ParseCompatFlag("No", true), "no");
    Check(!ParseCompatFlag("disabled", true), "disabled");
    Check(ParseCompatFlag("bogus", true), "unknown keeps true default");
    Check(!ParseCompatFlag("bogus", false), "unknown keeps false default");
    Check(ParseCompatFlag("", true), "empty keeps default");
    const CompatConfig defaults = DefaultCompatConfig();
    Check(defaults.compatEnabled, "compat default on");
    Check(defaults.guardEnabled, "guard default on");
    Check(!defaults.aggressiveEnabled, "aggressive default off");
}

void TestFamilyMapping()
{
    std::printf("TestFamilyMapping\n");
    std::string out;
    Check(MapLegacyFamilyProgram("Effect_vertexHLSL", out) &&
              out == "OSE_Compat_Effect_vertex",
          "effect vs maps");
    Check(MapLegacyFamilyProgram("Effect_fragmentHLSL", out) &&
              out == "OSE_Compat_Effect_fragment",
          "effect ps maps");
    Check(MapLegacyFamilyProgram("TEXTURED_VERTEXHLSL", out) &&
              out == "OSE_Compat_Textured_vertex",
          "case-insensitive textured vs");
    Check(MapLegacyFamilyProgram("untextured_fragmenthlsl", out) &&
              out == "OSE_Compat_Untextured_fragment",
          "untextured ps maps");
    Check(MapLegacyFamilyProgram("Sky_vertexHLSL", out) &&
              out == "OSE_Compat_Sky_vertex",
          "sky vs maps");
    Check(MapLegacyFamilyProgram("simple_one_tex_fragmentHLSL", out) &&
              out == "OSE_Compat_SimpleOneTex_fragment",
          "simple_one_tex ps maps");
    Check(MapLegacyFamilyProgram("UI_vertexHLSL", out) &&
              out == "OSE_Compat_Ui_vertex",
          "ui vs maps");
    Check(MapLegacyFamilyProgram("Base_pixelHLSL", out) &&
              out == "OSE_Compat_Base_fragment",
          "base pixel alias maps to fragment");
    Check(IsKnownLegacyFamilyProgram("Effect_vertexHLSL"),
          "known family recognized");
    Check(!IsKnownLegacyFamilyProgram("ModWaterVS"),
          "unknown custom not known");
    // Native delegates must never remap: they are already DX11-usable.
    Check(!MapLegacyFamilyProgram("OSE_Compat_Effect_vertex", out),
          "own compat output not remapped");
    Check(!MapLegacyFamilyProgram("OSE_BaseHighNoShadow_vertexHLSL4", out),
          "native HLSL4 not remapped");
    Check(!MapLegacyFamilyProgram("ModWaterVS", out),
          "unknown custom not remapped");
    Check(!MapLegacyFamilyProgram("", out), "empty not remapped");
}

void TestClassification()
{
    std::printf("TestClassification\n");
    Check(ClassifyLegacyPass(FixedFuncDesc(0)) ==
              LegacyPassKind::TrueFixedFunction,
          "no programs is fixed function");
    Check(ClassifyLegacyPass(FixedFuncDesc(1)) ==
              LegacyPassKind::TrueFixedFunction,
          "texture state alone is still fixed function");
    Check(ClassifyLegacyPass(ProgramDesc("Effect_vertexHLSL", "vs_3_0",
                                         "Effect_fragmentHLSL",
                                         "ps_3_0")) ==
              LegacyPassKind::KnownLegacyFamily,
          "sm3 effect family classifies as known");
    Check(ClassifyLegacyPass(ProgramDesc("Effect_vertexHLSL", "",
                                         "Effect_fragmentHLSL", "")) ==
              LegacyPassKind::KnownLegacyFamily,
          "known names classify even without targets");
    Check(ClassifyLegacyPass(ProgramDesc("ModWaterVS", "vs_3_0",
                                         "ModWaterPS", "ps_3_0")) ==
              LegacyPassKind::UnknownCustom,
          "unknown sm3 classifies custom");
    Check(ClassifyLegacyPass(ProgramDesc("OSE_BaseHighNoShadow_vertexHLSL4",
                                         "vs_4_0",
                                         "OSE_BaseHighNoShadow_fragmentHLSL4",
                                         "ps_4_0")) ==
              LegacyPassKind::NativeDx11,
          "sm4 native classifies native");
    // Half-bound passes are never native on D3D11 (needs BOTH shaders).
    Check(ClassifyLegacyPass(ProgramDesc("Effect_vertexHLSL", "vs_3_0",
                                         nullptr, nullptr)) !=
              LegacyPassKind::NativeDx11,
          "vertex-only is not native");
    Check(ClassifyLegacyPass(ProgramDesc("ModWaterVS", "vs_3_0", nullptr,
                                         nullptr)) ==
              LegacyPassKind::UnknownCustom,
          "single unknown stage is custom");
}

void TestFixedFuncSupport()
{
    std::printf("TestFixedFuncSupport\n");
    Check(IsSupportedFixedFuncCombo(0, ""), "0 units always");
    Check(IsSupportedFixedFuncCombo(0, "weird"), "0 units ignores op");
    Check(IsSupportedFixedFuncCombo(1, "modulate"), "modulate");
    Check(IsSupportedFixedFuncCombo(1, "MODULATE"), "case-insensitive");
    Check(IsSupportedFixedFuncCombo(1, "replace"), "replace");
    Check(IsSupportedFixedFuncCombo(1, "add"), "add");
    Check(IsSupportedFixedFuncCombo(1, "alpha_blend"), "alpha_blend");
    Check(IsSupportedFixedFuncCombo(1, ""), "empty op defaults");
    Check(!IsSupportedFixedFuncCombo(1, "dotproduct"),
          "exotic combine unsupported");
    Check(!IsSupportedFixedFuncCombo(2, "modulate"), "multi-texture out");
    Check(!IsSupportedFixedFuncCombo(-1, ""), "negative rejected");
}

void TestDecidePaths()
{
    std::printf("TestDecidePaths\n");
    CompatConfig on;
    on.compatEnabled = true;
    on.guardEnabled = true;
    on.aggressiveEnabled = false;

    LegacyPassDesc native;
    native.hasVertexRef = true;
    native.hasFragmentRef = true;
    Check(DecideCompatPath(LegacyPassKind::NativeDx11, native, on) ==
              CompatPath::KeepNative,
          "native keeps native");

    LegacyPassDesc prog;
    prog.hasVertexRef = true;
    prog.hasFragmentRef = true;
    Check(DecideCompatPath(LegacyPassKind::KnownLegacyFamily, prog, on) ==
              CompatPath::FamilyRemap,
          "known family remaps when enabled");
    CompatConfig off = on;
    off.compatEnabled = false;
    Check(DecideCompatPath(LegacyPassKind::KnownLegacyFamily, prog, off) ==
              CompatPath::SkipShaderless,
          "known family skips when compat off");

    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction,
                           FixedFuncDesc(0), on) ==
              CompatPath::FixedFuncUntextured,
          "0 units untextured");
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction,
                           FixedFuncDesc(1, "modulate"), on) ==
              CompatPath::FixedFuncTextured,
          "1 unit modulate textured");
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction,
                           FixedFuncDesc(2, "modulate"), on) ==
              CompatPath::SkipShaderless,
          "multi-texture skips without aggressive");
    CompatConfig aggro = on;
    aggro.aggressiveEnabled = true;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction,
                           FixedFuncDesc(2, "modulate"), aggro) ==
              CompatPath::AggressiveGeneric,
          "multi-texture aggressive fallback");
    Check(DecideCompatPath(LegacyPassKind::UnknownCustom, prog, on) ==
              CompatPath::SkipShaderless,
          "unknown skips by default");
    Check(DecideCompatPath(LegacyPassKind::UnknownCustom, prog, aggro) ==
              CompatPath::AggressiveGeneric,
          "unknown aggressive fallback when enabled");
    // Missing resources fail closed for every non-native pass.
    Check(DecideCompatPath(LegacyPassKind::KnownLegacyFamily, prog, aggro,
                           false) == CompatPath::SkipShaderless,
          "no resources fails closed");
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction,
                           FixedFuncDesc(0), aggro,
                           false) == CompatPath::SkipShaderless,
          "fixedfunc without resources fails closed");
    Check(DecideCompatPath(LegacyPassKind::NativeDx11, native, aggro,
                           false) == CompatPath::KeepNative,
          "native unaffected by missing resources");
}

void TestSourceSelection()
{
    std::printf("TestSourceSelection\n");
    Check(SelectSourceTechniqueIndex({}, "high-pssm", 0) ==
              kNoSourceTechnique,
          "empty has no source");
    const std::vector<TechniqueCandidate> candidates = {
        { "high-pssm", 0, 0, false },
        { "high-pssm", 1, 1, false },
        { "", 0, 2, false },
        { "default", 0, 3, false },
    };
    Check(SelectSourceTechniqueIndex(candidates, "high-pssm", 0) == 0,
          "exact scheme+lod wins");
    Check(SelectSourceTechniqueIndex(candidates, "high-pssm", 3) == 1,
          "exact scheme closest lod wins");
    Check(SelectSourceTechniqueIndex(candidates, "medium", 0) == 2,
          "blank scheme fallback");
    const std::vector<TechniqueCandidate> onlyForeign = {
        { "weird-scheme", 5, 7, false },
    };
    Check(SelectSourceTechniqueIndex(onlyForeign, "high-pssm", 0) == 7,
          "first technique as last resort");
}

void TestRetargetInPlaceGate()
{
    std::printf("TestRetargetInPlaceGate\n");
    Check(CanRetargetTechniqueInPlace("high-pssm", 0, "high-pssm", 0),
          "matching scheme+lod retargets in place");
    Check(!CanRetargetTechniqueInPlace("high-pssm", 1, "high-pssm", 0),
          "lod mismatch declines");
    Check(!CanRetargetTechniqueInPlace("Default", 0, "high-pssm", 0),
          "scheme mismatch declines");
    Check(!CanRetargetTechniqueInPlace("Default", 0, "default", 0),
          "scheme compare is case-sensitive");
}

void TestCacheKeys()
{
    std::printf("TestCacheKeys\n");
    const std::string a =
        BuildCompatCacheKey("xrain", "high-pssm", 0, 0, "fixedfunc-textured");
    const std::string b =
        BuildCompatCacheKey("xrain", "high-pssm", 0, 0, "fixedfunc-textured");
    Check(a == b, "keys stable");
    Check(a != BuildCompatCacheKey("xrain", "high-pssm", 0, 0,
                                   "fixedfunc-untextured"),
          "variant distinguishes keys");
    Check(a != BuildCompatCacheKey("White_Clouds", "high-pssm", 0, 0,
                                   "fixedfunc-textured"),
          "material distinguishes keys");
    Check(a.find("xrain") != std::string::npos, "material survives");
    const std::string weird =
        BuildCompatCacheKey("a/b c", "s", 0, 0, "v");
    Check(weird.find('/') == std::string::npos &&
              weird.find(' ') == std::string::npos,
          "keys sanitized");
}

void TestLogFormats()
{
    std::printf("TestLogFormats\n");
    ExpectContains(FormatCompatAppliedLog("xrain", "default/0",
                                          CompatPath::FixedFuncTextured, true),
                   "[DX11COMPAT]", "applied tag");
    ExpectContains(FormatCompatAppliedLog("xrain", "default/0",
                                          CompatPath::FixedFuncTextured, true),
                   "xrain", "applied names material");
    ExpectContains(FormatCompatAppliedLog("", "", CompatPath::SkipShaderless,
                                          false),
                   "<unknown>", "empty material placeholder");
    ExpectContains(
        FormatFamilyRemapLog("White_Clouds", "Effect", "Effect_vertexHLSL",
                             "Effect_fragmentHLSL"),
        "family-remap", "remap names path");
    ExpectContains(FormatUnsupportedLog("FancyWater", "ModWaterVS",
                                        "ModWaterPS", false),
                   "action=skip", "unsupported default skips");
    ExpectContains(FormatUnsupportedLog("FancyWater", "ModWaterVS",
                                        "ModWaterPS", true),
                   "aggressive-fallback", "aggressive action named");
    ExpectContains(
        FormatShaderlessSkippedLog("xrain", 0, 0, "", ""), "<none>",
        "missing programs render as <none>");
    ExpectContains(FormatRtssUnavailableLog("xrain"), "rtss=",
                   "rtss unavailable named");
    const CompatCounters counters{};
    ExpectContains(FormatCompatSummary(counters), "summary",
                   "summary tagged");
}

void TestStageMapping()
{
    std::printf("TestStageMapping\n");
    std::string out;

    // The heuristic form reads the stage out of the name; the stage-explicit
    // form ignores the name entirely. Both agree when the name is explicit.
    Check(MapLegacyFamilyProgramForStage("Effect_vertexHLSL", true, out) &&
              out == "OSE_Compat_Effect_vertex",
          "explicit vertex stage");
    Check(MapLegacyFamilyProgramForStage("Effect_fragmentHLSL", false,
                                         out) &&
              out == "OSE_Compat_Effect_fragment",
          "explicit fragment stage");

    // The point of the stage-explicit form: a name carrying one stage still
    // answers for the other. ResolveCompatPrograms relies on this to pair a
    // missing stage off the family the surviving stage names.
    Check(MapLegacyFamilyProgramForStage("Effect_fragmentHLSL", true,
                                         out) &&
              out == "OSE_Compat_Effect_vertex",
          "asked stage beats the spelled stage");
    Check(MapLegacyFamilyProgramForStage("Sky_vertexHLSL", false, out) &&
              out == "OSE_Compat_Sky_fragment",
          "vertex-spelled name answers for fragment");

    // A family name with no stage hint at all stays refused in both forms.
    // The table declines to guess rather than binding a coin-flip adapter.
    Check(!MapLegacyFamilyProgram("simple_one_tex", out),
          "unhinted family name is refused by the heuristic form");
    Check(!MapLegacyFamilyProgramForStage("simple_one_tex", true, out),
          "unhinted family name is refused stage-explicitly too");

    Check(!MapLegacyFamilyProgramForStage("ModWaterVS", true, out) &&
              out.empty(),
          "unknown family resolves no stage");
    Check(!MapLegacyFamilyProgramForStage("", false, out),
          "empty name resolves no stage");
}

void TestCustomProgramWithFamily()
{
    std::printf("TestCustomProgramWithFamily\n");
    CompatConfig on;
    on.compatEnabled = true;

    // #1809: ISDFC_FX/ParticleAlphaBlend. The runtime reads no targets.
    LegacyPassDesc mote = ProgramDesc("ISDFC_OgreParticle_vertex", nullptr,
                                      "Effect_fragment", nullptr);
    mote.textureUnits = 1;
    const LegacyPassKind kind = ClassifyLegacyPass(mote);
    Check(kind == LegacyPassKind::KnownLegacyFamily,
          "custom vertex with a family fragment is still a family pass");
    Check(DecideCompatPath(kind, mote, on, true) == CompatPath::FamilyRemap,
          "an unsupported technique is still remapped");
    mote.sourceSupported = true;
    Check(DecideCompatPath(kind, mote, on, true) == CompatPath::KeepNative,
          "a supported technique keeps the author's vertex program");

    LegacyPassDesc customPs = ProgramDesc("Effect_vertex", nullptr,
                                          "MyGlow_fragment", nullptr);
    customPs.sourceSupported = true;
    Check(DecideCompatPath(ClassifyLegacyPass(customPs), customPs, on, true) ==
              CompatPath::KeepNative,
          "a supported technique keeps the author's fragment program");

    LegacyPassDesc stock = ProgramDesc("Effect_vertex", nullptr,
                                       "Effect_fragment", nullptr);
    stock.sourceSupported = true;
    Check(DecideCompatPath(ClassifyLegacyPass(stock), stock, on, true) ==
              CompatPath::FamilyRemap,
          "a stock family pair is still remapped");

    LegacyPassDesc half = ProgramDesc(nullptr, nullptr, "Effect_fragment",
                                      nullptr);
    half.sourceSupported = true;
    Check(DecideCompatPath(ClassifyLegacyPass(half), half, on, true) ==
              CompatPath::FamilyRemap,
          "a pass with one stage missing is still remapped");
}

void TestResolveCompatPrograms()
{
    std::printf("TestResolveCompatPrograms\n");
    std::string vs;
    std::string ps;

    // Paths that synthesize nothing must refuse, so the runtime never
    // mutates a material it had no plan for.
    Check(!ResolveCompatPrograms(CompatPath::KeepNative,
                                 ProgramDesc("A", "vs_4_0", "B", "ps_4_0"),
                                 vs, ps),
          "KeepNative resolves nothing");
    Check(!ResolveCompatPrograms(CompatPath::SkipShaderless,
                                 FixedFuncDesc(1), vs, ps),
          "SkipShaderless resolves nothing");

    // Both stages remapped from the family table.
    LegacyPassDesc effect =
        ProgramDesc("Effect_vertexHLSL", "vs_3_0", "Effect_fragmentHLSL",
                    "ps_3_0");
    effect.textureUnits = 1;
    Check(ResolveCompatPrograms(CompatPath::FamilyRemap, effect, vs, ps) &&
              vs == "OSE_Compat_Effect_vertex" &&
              ps == "OSE_Compat_Effect_fragment",
          "family remap fills both stages");

    // Half a remap is the failure this exists to prevent: a pass with only a
    // fragment reference still has to come back with a vertex program bound,
    // and it should be the one authored to pair with that fragment adapter.
    LegacyPassDesc psOnly = ProgramDesc(nullptr, nullptr, "Effect_fragmentHLSL",
                                        "ps_3_0");
    psOnly.textureUnits = 1;
    Check(ResolveCompatPrograms(CompatPath::FamilyRemap, psOnly, vs, ps) &&
              vs == "OSE_Compat_Effect_vertex" &&
              ps == "OSE_Compat_Effect_fragment",
          "missing vertex stage pairs off the fragment's family");

    // An unknown name on one stage is the same hole, reached differently.
    LegacyPassDesc mixed =
        ProgramDesc("ModWaterVS", "vs_3_0", "Effect_fragmentHLSL", "ps_3_0");
    Check(ResolveCompatPrograms(CompatPath::FamilyRemap, mixed, vs, ps) &&
              vs == "OSE_Compat_Effect_vertex" &&
              ps == "OSE_Compat_Effect_fragment",
          "unmappable vertex stage pairs off the fragment's family");

    // Only when neither stage names a family does the generic adapter stand
    // in, and then texturing picks which one.
    LegacyPassDesc unknownBoth =
        ProgramDesc("ModWaterVS", "vs_3_0", "ModWaterPS", "ps_3_0");
    unknownBoth.textureUnits = 1;
    Check(ResolveCompatPrograms(CompatPath::FamilyRemap, unknownBoth, vs,
                                ps) &&
              vs == "OSE_FixedFunc_Textured_vertex" &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "no family on either stage falls back on texturing");

    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured,
                                FixedFuncDesc(1), vs, ps) &&
              vs == "OSE_FixedFunc_Textured_vertex" &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "textured fixed function pair");
    Check(ResolveCompatPrograms(CompatPath::FixedFuncUntextured,
                                FixedFuncDesc(0), vs, ps) &&
              vs == "OSE_FixedFunc_Untextured_vertex" &&
              ps == "OSE_FixedFunc_Untextured_fragment",
          "untextured fixed function pair");

    Check(ResolveCompatPrograms(CompatPath::AggressiveGeneric,
                                FixedFuncDesc(2), vs, ps) &&
              vs == "OSE_FixedFunc_Textured_vertex" &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "aggressive generic follows texturing");
}

void TestSynthesisExclusions()
{
    std::printf("TestSynthesisExclusions\n");

    // The exact shape that took the process down on 2026-09-19: a UI family
    // reached through the en-high-pssm scheme miss. Either the material name
    // or the program name must be enough to refuse it.
    LegacyPassDesc ui = ProgramDesc("UI_vertex", "vs_3_0", "UI_fragment",
                                    "ps_3_0");
    Check(IsExcludedFromSynthesis("SomeMenuThing", ui),
          "UI program family is excluded on program name alone");
    Check(IsExcludedFromSynthesis("UI_Background", FixedFuncDesc(1)),
          "UI material name is excluded on name alone");

    Check(IsExcludedFromSynthesis("overlay_frame", FixedFuncDesc(1)),
          "overlays excluded");
    Check(IsExcludedFromSynthesis("bzfont", FixedFuncDesc(1)),
          "font surfaces excluded");
    Check(IsExcludedFromSynthesis("avtank_cockpit", FixedFuncDesc(1)),
          "cockpit excluded");
    Check(IsExcludedFromSynthesis("Scope_overlay", FixedFuncDesc(1)),
          "scope excluded");
    Check(IsExcludedFromSynthesis("Ogre/Compositor/StdQuad",
                                  FixedFuncDesc(0)),
          "compositor quad excluded");
    Check(IsExcludedFromSynthesis("sprites", FixedFuncDesc(1)),
          "sprite sheets excluded");

    // Ordinary scene content must still be eligible, or the exclusion would
    // quietly disable the whole feature.
    LegacyPassDesc tank = ProgramDesc("BaseHighPSSM_vertex", "vs_3_0",
                                      "BaseHighPSSM_fragment", "ps_3_0");
    Check(!IsExcludedFromSynthesis("avltnk00", tank),
          "a vehicle material is eligible");
    Check(!IsExcludedFromSynthesis("abstor", tank),
          "a building material is eligible");
    LegacyPassDesc terrain = ProgramDesc("TerrainHighPSSM_vertex", "vs_3_0",
                                         "TerrainHighPSSM_fragment", "ps_3_0");
    Check(!IsExcludedFromSynthesis("MN_DETAIL_ATLAS", terrain),
          "a terrain atlas is eligible");
    Check(!IsExcludedFromSynthesis("", FixedFuncDesc(0)),
          "an empty name is not excluded here (the caller rejects it)");
}

std::string ReadTextFile(const char* path)
{
    std::string text;
    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr)
    {
        return text;
    }
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
    {
        text.append(buf, n);
    }
    std::fclose(f);
    return text;
}

// The block of a "<kind> <name> hlsl" declaration, or "" if absent.
std::string ProgramBlock(const std::string& script, const std::string& name,
                         const char* kind = "vertex_program")
{
    const std::string header = std::string(kind) + " " + name + " hlsl";
    size_t at = 0;
    while ((at = script.find(header, at)) != std::string::npos)
    {
        const size_t after = at + header.size();
        // Reject a longer name that merely starts with this one.
        if (after < script.size() && script[after] != '\r' &&
            script[after] != '\n' && script[after] != ' ')
        {
            at = after;
            continue;
        }
        const size_t close = script.find("\n}", after);
        return script.substr(at, close == std::string::npos
                                     ? std::string::npos
                                     : close - at);
    }
    return std::string();
}

void TestVertexInputFit()
{
    std::printf("TestVertexInputFit\n");
    std::string vs;

    // ISDF Chronicles prop.mesh: POSITION/NORMAL/TANGENT/TEXCOORD0, no
    // DIFFUSE. The full-input program made D3D11 throw per draw; this is
    // the exact case that quit isdfms10 under DX11.
    VertexInputs noColour;
    noColour.known = true;
    noColour.position = true;
    noColour.diffuse = false;
    noColour.texcoord0 = true;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured_vertex",
                                   noColour, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured_vertex_novc",
          "textured fixed function on a mesh without DIFFUSE drops COLOR0");
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Untextured_vertex",
                                   noColour, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Untextured_vertex_novc",
          "untextured fixed function on a mesh without DIFFUSE drops COLOR0");
    // Family adapters share the entry points, so they take the same variant.
    Check(FitVertexProgramToInputs("OSE_Compat_Effect_vertex", noColour,
                                   vs) == VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured_vertex_novc",
          "a textured-entry family adapter adapts to the generic variant");
    Check(FitVertexProgramToInputs("OSE_Compat_Untextured_vertex",
                                   noColour, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Untextured_vertex_novc",
          "the untextured family keeps the untextured entry");

    // Native BZR geometry (mire foliage: POSITION/NORMAL/DIFFUSE/TEXCOORD0)
    // keeps the program that was resolved, family name and all.
    VertexInputs full;
    full.known = true;
    full.diffuse = true;
    full.texcoord0 = true;
    Check(FitVertexProgramToInputs("OSE_Compat_Effect_vertex", full, vs) ==
                  VertexInputFit::Unchanged &&
              vs == "OSE_Compat_Effect_vertex",
          "a mesh with every input keeps the resolved program");
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Untextured_vertex",
                                   full, vs) == VertexInputFit::Unchanged &&
              vs == "OSE_FixedFunc_Untextured_vertex",
          "untextured with DIFFUSE is unchanged");

    VertexInputs noUv = full;
    noUv.texcoord0 = false;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured_vertex", noUv,
                                   vs) == VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured_vertex_nouv",
          "textured program on a mesh without TEXCOORD0 drops the UV input");
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Untextured_vertex",
                                   noUv, vs) == VertexInputFit::Unchanged,
          "the untextured entry never needed TEXCOORD0");
    VertexInputs bare;
    bare.known = true;
    bare.diffuse = false;
    bare.texcoord0 = false;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured_vertex", bare,
                                   vs) == VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured_vertex_novc_nouv",
          "position-only mesh gets the position-only textured variant");

    VertexInputs noPosition = full;
    noPosition.position = false;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured_vertex",
                                   noPosition, vs) ==
                  VertexInputFit::Unsatisfiable && vs.empty(),
          "no POSITION is unsatisfiable and fails closed");

    // Unknown declaration: never require COLOR0 (fatal if absent), keep UVs.
    VertexInputs unknown;
    Check(!unknown.known, "default VertexInputs is unknown");
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured_vertex",
                                   unknown, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured_vertex_novc",
          "unknown inputs take the no-colour variant");
    unknown.diffuse = true; // ignored while known == false
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured_vertex",
                                   unknown, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured_vertex_novc",
          "an unverified diffuse flag is not trusted");

    // Programs this layer does not own are never touched.
    Check(FitVertexProgramToInputs("BaseHighPSSM_vertexSM4", noColour,
                                   vs) == VertexInputFit::Unchanged &&
              vs == "BaseHighPSSM_vertexSM4",
          "foreign programs are left alone");

    Check(DescribeVertexInputs(VertexInputs{}) == "unknown",
          "unknown inputs describe as unknown");
    Check(DescribeVertexInputs(noColour) == "position,texcoord0",
          "prop.mesh inputs describe as position,texcoord0");
    Check(std::strcmp(VertexInputFitName(VertexInputFit::Adapted),
                      "adapted") == 0,
          "fit names");

    // Every variant the fitter can emit must be declared by the shipped
    // .program with the matching entry point and defines, or the runtime's
    // program-absent guard would silently decline every adaptation.
    const std::string script = ReadTextFile(BZR_FIXEDFUNC_PROGRAM);
    const std::string hlsl = ReadTextFile(BZR_FIXEDFUNC_HLSL);
    Check(!script.empty() && !hlsl.empty(), "payload files readable");
    struct Expected
    {
        const char* name;
        const char* entry;
        bool noColour;
        bool noUv;
    };
    const Expected expected[] = {
        { "OSE_FixedFunc_Textured_vertex_novc", "fixedfunc_vertex", true, false },
        { "OSE_FixedFunc_Textured_vertex_nouv", "fixedfunc_vertex", false, true },
        { "OSE_FixedFunc_Textured_vertex_novc_nouv", "fixedfunc_vertex", true, true },
        { "OSE_FixedFunc_Untextured_vertex_novc", "fixedfunc_untextured_vertex", true, false },
    };
    for (const Expected& e : expected)
    {
        const std::string block = ProgramBlock(script, e.name);
        ExpectContains(block, "vs_4_0", e.name);
        // "entry_point fixedfunc_vertex" is not a substring of the
        // untextured entry's line, so this distinguishes the two.
        ExpectContains(block, (std::string("entry_point ") + e.entry).c_str(),
                       e.name);
        const bool hasNoColour =
            block.find("COMPAT_NO_VERTEX_COLOUR") != std::string::npos;
        const bool hasNoUv = block.find("COMPAT_NO_TEXCOORD") != std::string::npos;
        Check(hasNoColour == e.noColour && hasNoUv == e.noUv, e.name);
        ExpectContains(block, "wvpMat worldviewproj_matrix", e.name);
    }
    ExpectContains(hlsl, "#ifndef COMPAT_NO_VERTEX_COLOUR",
                   "hlsl guards the COLOR0 input");
    ExpectContains(hlsl, "#ifndef COMPAT_NO_TEXCOORD",
                   "hlsl guards the TEXCOORD0 input");
}

namespace
{
    // As TextureUnitState::setColourOperation stores the shorthands.
    TextureStageDesc Stage(int colourOp, int src1 = BlendSource::Texture,
                           int src2 = BlendSource::Current)
    {
        TextureStageDesc stage;
        stage.known = true;
        stage.colourOp = colourOp;
        stage.colourSrc1 = src1;
        stage.colourSrc2 = src2;
        stage.alphaOp = BlendOpEx::Modulate;
        stage.alphaSrc1 = BlendSource::Texture;
        stage.alphaSrc2 = BlendSource::Current;
        stage.texCoordSet = 0;
        return stage;
    }

    // ISDF Chronicles xrain.material: unit 0 xrain.dds (scroll_anim, default
    // modulate), unit 1 xrainmask.dds with colour_op alpha_blend.
    LegacyPassDesc XrainDesc()
    {
        LegacyPassDesc d;
        d.textureUnits = 2;
        d.stages.push_back(Stage(BlendOpEx::Modulate));
        d.stages.push_back(Stage(BlendOpEx::BlendTextureAlpha));
        return d;
    }
}

void TestNativeInputGuards()
{
    std::printf("TestNativeInputGuards\n");

    const NativeInputGuard* glow = FindNativeInputGuard("Glow/Null");
    Check(glow != nullptr, "Glow/Null has a native input guard");
    if (glow != nullptr)
    {
        Check(std::strcmp(glow->expectVertex, "Untextured_vertex") == 0 &&
                  std::strcmp(glow->expectFragment,
                              "Untextured_fragment") == 0,
              "guard pins the stock program pair");
        Check(std::strcmp(glow->replacementVertex,
                          "OSE_FixedFunc_Untextured_vertex_novc") == 0,
              "guard uses the POSITION-only untextured variant");

        const std::string line = FormatNativeInputGuardLog(*glow, "applied");
        ExpectContains(line,
                       "[DX11COMPAT] material=Glow/Null native-input-guard",
                       "guard log prefix");
        ExpectContains(line, "action=applied", "guard log action");
        ExpectContains(FormatNativeInputGuardLog(*glow, ""),
                       "action=applied", "empty action defaults to applied");
    }

    Check(FindNativeInputGuard("glow/null") == nullptr,
          "guard names follow Ogre's case-sensitive lookup");
    Check(FindNativeInputGuard("BaseWhite") == nullptr,
          "unrelated materials have no guard");
    Check(NativeInputGuardCount() == 1 &&
              NativeInputGuardAt(0) != nullptr &&
              NativeInputGuardAt(NativeInputGuardCount()) == nullptr,
          "guard table bounds");
}

void TestTwoStageFixedFunction()
{
    std::printf("TestTwoStageFixedFunction\n");

    // Stage colour classification from the expanded LayerBlendModeEx.
    Check(ClassifyStageColour(Stage(BlendOpEx::Modulate)) ==
              StageCombine::Modulate,
          "modulate");
    Check(ClassifyStageColour(Stage(BlendOpEx::Modulate,
                                    BlendSource::Current,
                                    BlendSource::Texture)) ==
              StageCombine::Modulate,
          "modulate is commutative");
    Check(ClassifyStageColour(Stage(BlendOpEx::Add)) == StageCombine::Add,
          "add");
    Check(ClassifyStageColour(Stage(BlendOpEx::Source1)) ==
              StageCombine::Replace,
          "replace");
    Check(ClassifyStageColour(Stage(BlendOpEx::BlendTextureAlpha)) ==
              StageCombine::AlphaBlendTexture,
          "alpha_blend");
    Check(ClassifyStageColour(Stage(BlendOpEx::BlendTextureAlpha,
                                    BlendSource::Current,
                                    BlendSource::Texture)) ==
              StageCombine::Unsupported,
          "alpha_blend with swapped operands is a different combine");
    Check(ClassifyStageColour(Stage(13 /* LBX_DOTPRODUCT */)) ==
              StageCombine::Unsupported,
          "dotproduct unsupported");
    Check(ClassifyStageColour(Stage(BlendOpEx::Modulate, 2 /* diffuse */,
                                    BlendSource::Current)) ==
              StageCombine::Unsupported,
          "non-texture source unsupported");
    TextureStageDesc unread = Stage(BlendOpEx::Modulate);
    unread.known = false;
    Check(ClassifyStageColour(unread) == StageCombine::Unsupported,
          "unread stage is unsupported");
    Check(IsDefaultStageAlpha(Stage(BlendOpEx::Add)), "default alpha");
    TextureStageDesc replaceAlpha = Stage(BlendOpEx::Modulate);
    replaceAlpha.alphaOp = BlendOpEx::Source1;
    Check(!IsDefaultStageAlpha(replaceAlpha),
          "alpha_op_ex source1 is not default");
    Check(std::strcmp(StageCombineName(StageCombine::AlphaBlendTexture),
                      "alpha_blend") == 0,
          "stage combine names");

    // The support set.
    Check(IsSupportedTwoStageCombo(XrainDesc()), "xrain is supported");
    LegacyPassDesc modulate2 = XrainDesc();
    modulate2.stages[1] = Stage(BlendOpEx::Modulate);
    Check(IsSupportedTwoStageCombo(modulate2),
          "modulate/modulate supported");

    LegacyPassDesc add2 = XrainDesc();
    add2.stages[1] = Stage(BlendOpEx::Add);
    Check(IsSupportedTwoStageCombo(add2),
          "modulate/add supported (BZBase emissive overlay)");

    LegacyPassDesc d = XrainDesc();
    d.stages[1] = Stage(BlendOpEx::Source1);
    Check(!IsSupportedTwoStageCombo(d),
          "stage 1 replace is outside the bounded set");
    d = XrainDesc();
    d.stages[0] = Stage(BlendOpEx::Source1);
    Check(!IsSupportedTwoStageCombo(d), "stage 0 must modulate");
    d = XrainDesc();
    d.stages[1].texCoordSet = 1;
    Check(!IsSupportedTwoStageCombo(d), "a second UV set is declined");
    d = XrainDesc();
    d.stages[1].known = false;
    Check(!IsSupportedTwoStageCombo(d), "an unread stage is declined");
    d = XrainDesc();
    d.stages[0].alphaOp = BlendOpEx::Source1;
    Check(!IsSupportedTwoStageCombo(d), "non-default alpha is declined");
    d = XrainDesc();
    d.stages.pop_back();
    Check(!IsSupportedTwoStageCombo(d),
          "stage count must match the units");
    d = XrainDesc();
    d.textureUnits = 3;
    d.stages.push_back(Stage(BlendOpEx::Modulate));
    Check(!IsSupportedTwoStageCombo(d), "three units are declined");
    Check(!IsSupportedTwoStageCombo(FixedFuncDesc(2, "modulate")),
          "two units with no stage state (ABI unavailable) are declined");

    // Decision ladder.
    CompatConfig on;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, XrainDesc(),
                           on) == CompatPath::FixedFuncTextured2,
          "xrain takes the two-stage path");
    CompatConfig off = on;
    off.compatEnabled = false;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, XrainDesc(),
                           off) == CompatPath::SkipShaderless,
          "compat off still skips");
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, XrainDesc(),
                           on, false) == CompatPath::SkipShaderless,
          "missing resources still fail closed");
    d = XrainDesc();
    d.stages[1].texCoordSet = 1;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, d, on) ==
              CompatPath::SkipShaderless,
          "unsupported two-unit pass still skips");
    Check(std::strcmp(CompatPathName(CompatPath::FixedFuncTextured2),
                      "fixedfunc-textured2") == 0,
          "path name");

    // Program resolution follows the stage 1 combine.
    std::string vs;
    std::string ps;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured2,
                                XrainDesc(), vs, ps) &&
              vs == "OSE_FixedFunc_Textured2_vertex" &&
              ps == "OSE_FixedFunc_Textured2_fragment_alphablend",
          "xrain resolves to the alpha_blend pair");
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured2, modulate2,
                                vs, ps) &&
              ps == "OSE_FixedFunc_Textured2_fragment_modulate",
          "modulate/modulate resolves to the modulate pair");
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured2, add2, vs, ps) &&
              ps == "OSE_FixedFunc_Textured2_fragment_add",
          "modulate/add resolves to the add pair");
    Check(!ResolveCompatPrograms(CompatPath::FixedFuncTextured2,
                                 FixedFuncDesc(2, "modulate"), vs, ps) &&
              vs.empty() && ps.empty(),
          "an unsupported desc never half-resolves");

    // Vertex-input fitting: own entry, own variant, TEXCOORD0 required.
    VertexInputs full;
    full.known = true;
    full.diffuse = true;
    full.texcoord0 = true;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured2_vertex", full,
                                   vs) == VertexInputFit::Unchanged &&
              vs == "OSE_FixedFunc_Textured2_vertex",
          "full inputs keep the two-stage program");
    VertexInputs noColour = full;
    noColour.diffuse = false;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured2_vertex",
                                   noColour, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured2_vertex_novc",
          "no DIFFUSE takes the two-stage no-colour variant, not the "
          "one-stage one");
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured2_vertex",
                                   VertexInputs{}, vs) ==
                  VertexInputFit::Adapted &&
              vs == "OSE_FixedFunc_Textured2_vertex_novc",
          "unknown inputs take the two-stage no-colour variant");
    VertexInputs noUv = full;
    noUv.texcoord0 = false;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Textured2_vertex", noUv,
                                   vs) == VertexInputFit::Unsatisfiable &&
              vs.empty(),
          "no TEXCOORD0 is unsatisfiable for two stages");

    // Every name the policy can emit is declared by the shipped payload with
    // the two-stage entry points.
    const std::string script = ReadTextFile(BZR_FIXEDFUNC_PROGRAM);
    const std::string hlsl = ReadTextFile(BZR_FIXEDFUNC_HLSL);
    struct Expected
    {
        const char* kind;
        const char* name;
        const char* entry;
        const char* define;
    };
    const Expected expected[] = {
        { "vertex_program", "OSE_FixedFunc_Textured2_vertex",
          "fixedfunc2_vertex", nullptr },
        { "vertex_program", "OSE_FixedFunc_Textured2_vertex_novc",
          "fixedfunc2_vertex", "COMPAT_NO_VERTEX_COLOUR" },
        { "fragment_program", "OSE_FixedFunc_Textured2_fragment_modulate",
          "fixedfunc2_fragment", "COMPAT_OP1_MODULATE" },
        { "fragment_program", "OSE_FixedFunc_Textured2_fragment_add",
          "fixedfunc2_fragment", "COMPAT_OP1_ADD" },
        { "fragment_program", "OSE_FixedFunc_Textured2_fragment_alphablend",
          "fixedfunc2_fragment", "COMPAT_OP1_ALPHABLEND" },
        { "vertex_program", "OSE_FixedFunc_Suppress_vertex",
          "suppress_vertex", nullptr },
        { "fragment_program", "OSE_FixedFunc_Suppress_fragment",
          "suppress_fragment", nullptr },
    };
    for (const Expected& e : expected)
    {
        const std::string block = ProgramBlock(script, e.name, e.kind);
        ExpectContains(block, (std::string("entry_point ") + e.entry).c_str(),
                       e.name);
        if (e.define != nullptr)
        {
            ExpectContains(block, e.define, e.name);
        }
        else
        {
            Check(!block.empty() &&
                      block.find("preprocessor_defines") ==
                          std::string::npos,
                  e.name);
        }
    }
    ExpectContains(ProgramBlock(script, "OSE_FixedFunc_Textured2_vertex"),
                   "texMatrix1 texture_matrix 1",
                   "stage 1 keeps its own texture matrix");
    ExpectContains(hlsl, "void fixedfunc2_vertex(", "two-stage vertex entry");
    ExpectContains(hlsl, "void fixedfunc2_fragment(",
                   "two-stage fragment entry");
    ExpectContains(hlsl, "register(t1)", "stage 1 samples texture slot 1");
    ExpectContains(hlsl, "#if defined(COMPAT_OP1_ADD)", "stage 1 add combine");
    ExpectContains(hlsl, "void suppress_vertex(", "suppress vertex entry");
    ExpectContains(hlsl, "float4 suppress_fragment(", "suppress fragment entry");
}

void TestSuppressAndInPlace()
{
    std::printf("TestSuppressAndInPlace\n");
    CompatConfig on;
    std::string vs;
    std::string ps;

    // Unsupported two-unit pass: decline while a programmable fallback
    // exists, suppress when every fallback is shaderless too.
    LegacyPassDesc uv1 = XrainDesc();
    uv1.stages[1] = Stage(BlendOpEx::Modulate);
    uv1.stages[1].texCoordSet = 1;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, uv1, on) ==
              CompatPath::SkipShaderless,
          "unsupported with a programmable fallback declines");
    uv1.fallbackShaderless = true;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, uv1, on) ==
              CompatPath::SuppressPass,
          "unsupported with only shaderless fallbacks is suppressed");
    CompatConfig aggressive = on;
    aggressive.aggressiveEnabled = true;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, uv1,
                           aggressive) == CompatPath::AggressiveGeneric,
          "aggressive mode still takes precedence");
    CompatConfig off = on;
    off.compatEnabled = false;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, uv1, off) ==
              CompatPath::SkipShaderless,
          "compat disabled never suppresses");
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, uv1, on,
                           false) == CompatPath::SkipShaderless,
          "missing resources never suppress");
    Check(ResolveCompatPrograms(CompatPath::SuppressPass, uv1, vs, ps) &&
              vs == "OSE_FixedFunc_Suppress_vertex" &&
              ps == "OSE_FixedFunc_Suppress_fragment",
          "suppress pair");

    // Multi-pass fixed function is never synthesized; it is suppressed only
    // when nothing programmable remains.
    LegacyPassDesc multi = FixedFuncDesc(1);
    multi.passCount = 2;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, multi, on) ==
              CompatPath::SkipShaderless,
          "multi-pass with a programmable fallback declines");
    multi.fallbackShaderless = true;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, multi, on) ==
              CompatPath::SuppressPass,
          "multi-pass with only shaderless fallbacks is suppressed");

    // A supported pass is synthesized whatever its fallbacks are.
    LegacyPassDesc xrain = XrainDesc();
    xrain.fallbackShaderless = true;
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, xrain, on) ==
              CompatPath::FixedFuncTextured2,
          "a supported pass is never suppressed");

    // A pass already converted in place is native on the next miss, not
    // "unsupported custom": the runtime never reads targets.
    Check(ClassifyLegacyPass(ProgramDesc(
              "OSE_FixedFunc_Textured2_vertex", "",
              "OSE_FixedFunc_Textured2_fragment_alphablend", "")) ==
              LegacyPassKind::NativeDx11,
          "converted OSE pass classifies native");
    Check(ClassifyLegacyPass(ProgramDesc("OSE_FixedFunc_Textured_vertex", "",
                                         "Effect_fragment", "")) !=
              LegacyPassKind::NativeDx11,
          "a half-converted pass is still legacy");
    Check(ClassifyLegacyPass(ProgramDesc("OSE_FixedFunc_Textured_vertex",
                                         "vs_2_0",
                                         "OSE_FixedFunc_Textured_fragment",
                                         "ps_2_0")) !=
              LegacyPassKind::NativeDx11,
          "an explicit legacy target is still legacy");

    VertexInputs bare;
    bare.known = true;
    bare.diffuse = false;
    bare.texcoord0 = false;
    Check(FitVertexProgramToInputs("OSE_FixedFunc_Suppress_vertex", bare,
                                   vs) == VertexInputFit::Unchanged &&
              vs == "OSE_FixedFunc_Suppress_vertex",
          "suppress binds on position only");

    const std::string line = FormatSuppressedLog(
        "xrain_test", "unsupported-texture-stages", uv1);
    ExpectContains(line, "[DX11COMPAT] material=xrain_test path=suppress",
                   "suppress log prefix");
    ExpectContains(line, "passes=1 units=2", "suppress log counts");
    ExpectContains(line, "stages=modulate,modulate@uv1",
                   "suppress log stages");
    ExpectContains(line, "action=skip-draw", "suppress log action");
    Check(std::strcmp(CompatPathName(CompatPath::SuppressPass), "suppress") ==
              0,
          "path name");
    Check(std::strcmp(LegacyPassKindName(LegacyPassKind::TrueFixedFunction),
                      "fixedfunc") == 0,
          "pass kind name");
}

namespace
{
    // One shaderless pass of an N-pass technique as the runtime describes it:
    // a one-unit pass takes colorOp0 from its stage and carries the stage.
    LegacyPassDesc FixedFuncPass(int passCount, int stage0Op,
                                 bool fallbackShaderless)
    {
        LegacyPassDesc d = FixedFuncDesc(1, "modulate");
        d.stages.push_back(Stage(stage0Op));
        d.colorOp0 = OneUnitColorOp(d.stages[0]);
        d.passCount = passCount;
        d.fallbackShaderless = fallbackShaderless;
        return d;
    }

    // BZP startdor.material: 3 passes, lighting off, one scrolling
    // startdor.png unit each (alpha_blend / alpha_blend / add scene blends).
    std::vector<LegacyPassDesc> StartdorPasses(bool fallbackShaderless)
    {
        std::vector<LegacyPassDesc> passes;
        for (int i = 0; i < 3; ++i)
        {
            passes.push_back(
                FixedFuncPass(3, BlendOpEx::Modulate, fallbackShaderless));
        }
        return passes;
    }

    // BZP startdom.material: pass 2 is scene_blend modulate with its unit's
    // colour_op add.
    std::vector<LegacyPassDesc> StartdomPasses(bool fallbackShaderless)
    {
        std::vector<LegacyPassDesc> passes;
        passes.push_back(
            FixedFuncPass(2, BlendOpEx::Modulate, fallbackShaderless));
        passes.push_back(FixedFuncPass(2, BlendOpEx::Add, fallbackShaderless));
        return passes;
    }
}

void TestOneUnitColourOp()
{
    std::printf("TestOneUnitColourOp\n");
    Check(std::strcmp(OneUnitColorOp(Stage(BlendOpEx::Modulate)), "modulate") ==
              0,
          "modulate stage");
    Check(std::strcmp(OneUnitColorOp(Stage(BlendOpEx::Add)), "add") == 0,
          "add stage");
    Check(std::strcmp(OneUnitColorOp(Stage(BlendOpEx::Source1)), "replace") ==
              0,
          "replace stage");
    Check(std::strcmp(OneUnitColorOp(Stage(BlendOpEx::BlendTextureAlpha)),
                      "alpha_blend") == 0,
          "alpha_blend stage");

    // Anything the policy cannot read or represent keeps modulate, so a
    // single-pass material never newly declines.
    TextureStageDesc unread = Stage(BlendOpEx::Add);
    unread.known = false;
    Check(std::strcmp(OneUnitColorOp(unread), "modulate") == 0,
          "unread stage stays modulate");
    Check(std::strcmp(OneUnitColorOp(Stage(BlendOpEx::Add, 2 /* diffuse */,
                                           BlendSource::Current)),
                      "modulate") == 0,
          "unsupported combine stays modulate");
    TextureStageDesc oddAlpha = Stage(BlendOpEx::Add);
    oddAlpha.alphaOp = BlendOpEx::Source1;
    Check(std::strcmp(OneUnitColorOp(oddAlpha), "modulate") == 0,
          "non-default alpha stays modulate");

    // Fragment per colour_op: add has a lit twin, replace does not (it drops
    // the lit colour), alpha_blend has no one-unit variant.
    Check(std::strcmp(FixedFuncTexturedFragmentForOp("add", false),
                      "OSE_FixedFunc_Textured_fragment_add") == 0,
          "add fragment");
    Check(std::strcmp(FixedFuncTexturedFragmentForOp("add", true),
                      "OSE_FixedFunc_Textured_fragment_add_lit") == 0,
          "lit add fragment");
    Check(std::strcmp(FixedFuncTexturedFragmentForOp("replace", true),
                      "OSE_FixedFunc_Textured_fragment_replace") == 0,
          "replace ignores lighting");
    Check(std::strcmp(FixedFuncTexturedFragmentForOp("alpha_blend", false),
                      "OSE_FixedFunc_Textured_fragment") == 0,
          "alpha_blend keeps modulate");
    Check(std::strcmp(FixedFuncTexturedFragmentForOp("", true),
                      "OSE_FixedFunc_Textured_fragment_lit") == 0,
          "empty op keeps lit modulate");

    std::string vs;
    std::string ps;
    for (const char* op : { "modulate", "add", "replace" })
    {
        LegacyPassDesc d = FixedFuncDesc(1, op);
        Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured, d, vs, ps) &&
                  vs == "OSE_FixedFunc_Textured_vertex" &&
                  ps == FixedFuncTexturedFragmentForOp(op, false),
              op);
    }
    LegacyPassDesc unknown = FixedFuncDesc(1, "modulate");
    unknown.stages.push_back(Stage(BlendOpEx::Add));
    unknown.stages[0].known = false;
    unknown.colorOp0 = OneUnitColorOp(unknown.stages[0]);
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured, unknown, vs,
                                ps) &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "an unknown stage resolves the modulate fragment");
}

void TestMultiPassFixedFunction()
{
    std::printf("TestMultiPassFixedFunction\n");
    CompatConfig on;
    std::string vs;
    std::string ps;

    // startdor: every pass converts with the one-unit textured pair, whatever
    // the material's fallbacks are.
    for (const bool fallback : { true, false })
    {
        const MultiPassCompatDecision d =
            DecideMultiPassCompat(StartdorPasses(fallback), on);
        Check(d.path == CompatPath::FixedFuncMultiPass,
              "startdor converts pass by pass");
        Check(d.passPaths.size() == 3 &&
                  d.passPaths[0] == CompatPath::FixedFuncTextured &&
                  d.passPaths[1] == CompatPath::FixedFuncTextured &&
                  d.passPaths[2] == CompatPath::FixedFuncTextured,
              "startdor passes are each fixedfunc-textured");
        Check(d.failingPass == -1, "startdor has no failing pass");
        Check(d.fallback == (fallback ? CompatPath::SuppressPass
                                      : CompatPath::SkipShaderless),
              "startdor fallback is the old multi-pass answer");
    }
    const std::vector<LegacyPassDesc> startdor = StartdorPasses(true);
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured, startdor[1], vs,
                                ps) &&
              vs == "OSE_FixedFunc_Textured_vertex" &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "an unlit startdor pass resolves the no-emissive textured pair");
    Check(!ResolveCompatPrograms(CompatPath::FixedFuncMultiPass, startdor[0],
                                 vs, ps) &&
              vs.empty() && ps.empty(),
          "the technique-level path never resolves a pair itself");

    // startdom: pass 2's unit is colour_op add, so it binds the add fragment.
    {
        const std::vector<LegacyPassDesc> startdom = StartdomPasses(true);
        const MultiPassCompatDecision d = DecideMultiPassCompat(startdom, on);
        Check(d.path == CompatPath::FixedFuncMultiPass &&
                  d.passPaths.size() == 2 &&
                  d.passPaths[0] == CompatPath::FixedFuncTextured &&
                  d.passPaths[1] == CompatPath::FixedFuncTextured,
              "startdom converts");
        Check(ResolveCompatPrograms(d.passPaths[0], startdom[0], vs, ps) &&
                  ps == "OSE_FixedFunc_Textured_fragment",
              "startdom pass 1 resolves the modulate fragment");
        Check(ResolveCompatPrograms(d.passPaths[1], startdom[1], vs, ps) &&
                  vs == "OSE_FixedFunc_Textured_vertex" &&
                  ps == "OSE_FixedFunc_Textured_fragment_add",
              "startdom pass 2 resolves the add fragment");
    }

    // Mixed texturing: each pass takes its own single-pass path.
    {
        std::vector<LegacyPassDesc> mixed;
        mixed.push_back(FixedFuncDesc(0, nullptr));
        mixed.push_back(XrainDesc());
        const MultiPassCompatDecision d = DecideMultiPassCompat(mixed, on);
        Check(d.path == CompatPath::FixedFuncMultiPass &&
                  d.passPaths.size() == 2 &&
                  d.passPaths[0] == CompatPath::FixedFuncUntextured &&
                  d.passPaths[1] == CompatPath::FixedFuncTextured2,
              "untextured + two-stage passes convert with their own paths");
    }

    // One pass outside the support set refuses the whole technique.
    std::vector<LegacyPassDesc> threeUnits = StartdomPasses(true);
    threeUnits[1].textureUnits = 3;
    threeUnits[1].colorOp0.clear();
    threeUnits[1].stages.assign(3, Stage(BlendOpEx::Modulate));
    {
        const MultiPassCompatDecision d = DecideMultiPassCompat(threeUnits, on);
        Check(d.path == CompatPath::SuppressPass && d.passPaths.empty() &&
                  d.failingPass == 1,
              "a three-unit pass suppresses when every fallback is shaderless");
    }
    for (LegacyPassDesc& p : threeUnits)
    {
        p.fallbackShaderless = false;
    }
    {
        const MultiPassCompatDecision d = DecideMultiPassCompat(threeUnits, on);
        Check(d.path == CompatPath::SkipShaderless && d.passPaths.empty() &&
                  d.failingPass == 1,
              "a three-unit pass declines with a programmable fallback");
    }

    // Aggressive mode never turns a multi-pass technique into a partial or
    // aggressive conversion.
    {
        CompatConfig aggressive = on;
        aggressive.aggressiveEnabled = true;
        std::vector<LegacyPassDesc> uv1 = StartdomPasses(false);
        uv1[1] = XrainDesc();
        uv1[1].stages[1].texCoordSet = 1;
        uv1[1].passCount = 2;
        const MultiPassCompatDecision d =
            DecideMultiPassCompat(uv1, aggressive);
        Check(d.path == CompatPath::SkipShaderless && d.failingPass == 1,
              "an aggressive-only pass keeps the old multi-pass answer");
    }

    // A programmable pass next to a shaderless one is not fixed function.
    {
        std::vector<LegacyPassDesc> mixed = StartdomPasses(true);
        LegacyPassDesc programmed =
            ProgramDesc("Custom_vs", "vs_2_0", nullptr, nullptr);
        programmed.textureUnits = 1;
        programmed.passCount = 2;
        mixed[1] = programmed;
        const MultiPassCompatDecision d = DecideMultiPassCompat(mixed, on);
        Check(d.path != CompatPath::FixedFuncMultiPass &&
                  d.path == CompatPath::SuppressPass && d.failingPass == 1,
              "a vertex-program pass beside a shaderless one is not multipass");
    }

    // Disabled compat and missing resources fail closed, with no failing pass.
    {
        CompatConfig off = on;
        off.compatEnabled = false;
        MultiPassCompatDecision d = DecideMultiPassCompat(StartdorPasses(true), off);
        Check(d.path == CompatPath::SkipShaderless && d.failingPass == -1,
              "compat off never converts or suppresses");
        d = DecideMultiPassCompat(StartdorPasses(true), on, false);
        Check(d.path == CompatPath::SkipShaderless && d.failingPass == -1,
              "missing resources never convert");
        d = DecideMultiPassCompat({}, on);
        Check(d.path == CompatPath::SkipShaderless && d.passPaths.empty(),
              "no passes decide nothing");
    }

    // The fallback uses the real pass count even if a desc understates it.
    {
        std::vector<LegacyPassDesc> understated = threeUnits;
        for (LegacyPassDesc& p : understated)
        {
            p.passCount = 1;
            p.fallbackShaderless = true;
        }
        const MultiPassCompatDecision d = DecideMultiPassCompat(understated, on);
        Check(d.path == CompatPath::SuppressPass,
              "fallback counts the passes it was given");
    }

    const MultiPassCompatDecision d =
        DecideMultiPassCompat(StartdorPasses(true), on);
    Check(FormatMultiPassLog("startdor", d.passPaths) ==
              "[DX11COMPAT] material=startdor path=fixedfunc-multipass passes=3 "
              "pass-paths=fixedfunc-textured,fixedfunc-textured,fixedfunc-textured",
          "multipass log line");
    Check(std::strcmp(CompatPathName(CompatPath::FixedFuncMultiPass),
                      "fixedfunc-multipass") == 0,
          "path name");
    CompatPath single = CompatPath::SkipShaderless;
    Check(FixedFuncPathForPass(XrainDesc(), single) &&
              single == CompatPath::FixedFuncTextured2,
          "the shared single-pass rule");
}

void TestFixedFunctionEmissive()
{
    std::printf("TestFixedFunctionEmissive\n");
    std::string vs;
    std::string ps;

    // Lighting off (the default and the "unknown" reading): historical
    // programs, no emissive -- fixed function ignores emissive when unlit.
    LegacyPassDesc unlit1 = FixedFuncDesc(1);
    Check(!unlit1.lightingEnabled, "lighting defaults off when unread");
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured, unlit1, vs,
                                ps) &&
              vs == "OSE_FixedFunc_Textured_vertex" &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "unlit textured pass keeps the no-emissive fragment");

    // Lighting on: the *_lit twin adds the pass emissive (ivptank_ck_*).
    LegacyPassDesc lit1 = FixedFuncDesc(1);
    lit1.lightingEnabled = true;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured, lit1, vs,
                                ps) &&
              vs == "OSE_FixedFunc_Textured_vertex" &&
              ps == "OSE_FixedFunc_Textured_fragment_lit",
          "lit textured pass takes the emissive fragment, same vertex");
    LegacyPassDesc lit0 = FixedFuncDesc(0, nullptr);
    lit0.lightingEnabled = true;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncUntextured, lit0, vs,
                                ps) &&
              vs == "OSE_FixedFunc_Untextured_vertex" &&
              ps == "OSE_FixedFunc_Untextured_fragment_lit",
          "lit untextured pass takes the emissive fragment");
    lit0.lightingEnabled = false;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncUntextured, lit0, vs,
                                ps) &&
              ps == "OSE_FixedFunc_Untextured_fragment",
          "unlit untextured pass keeps the no-emissive fragment");

    LegacyPassDesc xrain = XrainDesc();
    xrain.lightingEnabled = true;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured2, xrain, vs,
                                ps) &&
              vs == "OSE_FixedFunc_Textured2_vertex" &&
              ps == "OSE_FixedFunc_Textured2_fragment_alphablend_lit",
          "lit two-stage alpha_blend takes its emissive twin");
    LegacyPassDesc add2 = XrainDesc();
    add2.stages[1] = Stage(BlendOpEx::Add);
    add2.lightingEnabled = true;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured2, add2, vs,
                                ps) &&
              ps == "OSE_FixedFunc_Textured2_fragment_add_lit",
          "lit two-stage add takes its emissive twin");
    LegacyPassDesc mod2 = XrainDesc();
    mod2.stages[1] = Stage(BlendOpEx::Modulate);
    mod2.lightingEnabled = true;
    Check(ResolveCompatPrograms(CompatPath::FixedFuncTextured2, mod2, vs,
                                ps) &&
              ps == "OSE_FixedFunc_Textured2_fragment_modulate_lit",
          "lit two-stage modulate takes its emissive twin");
    Check(FixedFuncTextured2Fragment(StageCombine::Replace, true) == nullptr,
          "lit replace has no twin");

    // Programmable sources replaced fixed-function lighting with their own
    // shader: neither the generic remap fallback nor the aggressive stand-in
    // adds it.
    LegacyPassDesc unknown = ProgramDesc("MyOwn_vs", "vs_2_0", "MyOwn_ps",
                                         "ps_2_0");
    unknown.textureUnits = 1;
    unknown.lightingEnabled = true;
    Check(ResolveCompatPrograms(CompatPath::FamilyRemap, unknown, vs, ps) &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "family remap fallback never takes the emissive twin");
    Check(ResolveCompatPrograms(CompatPath::AggressiveGeneric, unknown, vs,
                                ps) &&
              ps == "OSE_FixedFunc_Textured_fragment",
          "aggressive generic never takes the emissive twin");

    // Stale payload fallback: each *_lit twin maps to its sibling; nothing
    // else does.
    std::string unlit;
    Check(UnlitFragmentTwin("OSE_FixedFunc_Textured_fragment_lit", unlit) &&
              unlit == "OSE_FixedFunc_Textured_fragment",
          "textured twin falls back to its sibling");
    Check(UnlitFragmentTwin("OSE_FixedFunc_Textured2_fragment_add_lit",
                            unlit) &&
              unlit == "OSE_FixedFunc_Textured2_fragment_add",
          "two-stage twin falls back to its sibling");
    Check(UnlitFragmentTwin("OSE_FixedFunc_Textured_fragment_add_lit",
                            unlit) &&
              unlit == "OSE_FixedFunc_Textured_fragment_add",
          "one-unit add twin falls back to its sibling");
    Check(!UnlitFragmentTwin("OSE_FixedFunc_Textured_fragment", unlit) &&
              unlit.empty(),
          "an unlit name has no fallback");
    Check(!UnlitFragmentTwin("OSE_Compat_Effect_fragment_lit", unlit),
          "only OSE_FixedFunc names fall back");
    Check(!UnlitFragmentTwin("OSE_FixedFunc_Textured_vertex_lit", unlit),
          "only fragment programs fall back");

    // Payload contract: every *_lit twin exists with its sibling's entry and
    // defines plus COMPAT_LIGHTING_EMISSIVE and the live emissive auto param;
    // nothing else binds emissiveColour (the uniform only exists under the
    // define, and binding a stripped uniform is a program load error).
    const std::string script = ReadTextFile(BZR_FIXEDFUNC_PROGRAM);
    const std::string hlsl = ReadTextFile(BZR_FIXEDFUNC_HLSL);
    struct LitTwin
    {
        const char* name;
        const char* sibling;
        const char* entry;
        const char* extraDefine;
    };
    const LitTwin twins[] = {
        { "OSE_FixedFunc_Textured_fragment_lit",
          "OSE_FixedFunc_Textured_fragment", "fixedfunc_fragment", nullptr },
        { "OSE_FixedFunc_Textured_fragment_add_lit",
          "OSE_FixedFunc_Textured_fragment_add", "fixedfunc_fragment",
          "COMPAT_OP_ADD" },
        { "OSE_FixedFunc_Untextured_fragment_lit",
          "OSE_FixedFunc_Untextured_fragment", "fixedfunc_untextured_fragment",
          nullptr },
        { "OSE_FixedFunc_Textured2_fragment_modulate_lit",
          "OSE_FixedFunc_Textured2_fragment_modulate", "fixedfunc2_fragment",
          "COMPAT_OP1_MODULATE" },
        { "OSE_FixedFunc_Textured2_fragment_add_lit",
          "OSE_FixedFunc_Textured2_fragment_add", "fixedfunc2_fragment",
          "COMPAT_OP1_ADD" },
        { "OSE_FixedFunc_Textured2_fragment_alphablend_lit",
          "OSE_FixedFunc_Textured2_fragment_alphablend", "fixedfunc2_fragment",
          "COMPAT_OP1_ALPHABLEND" },
    };
    for (const LitTwin& t : twins)
    {
        const std::string block =
            ProgramBlock(script, t.name, "fragment_program");
        Check(!block.empty(), t.name);
        ExpectContains(block, (std::string("entry_point ") + t.entry).c_str(),
                       t.name);
        ExpectContains(block, "COMPAT_LIGHTING_EMISSIVE", t.name);
        ExpectContains(block,
                       "param_named_auto emissiveColour surface_emissive_colour",
                       t.name);
        ExpectContains(block,
                       "param_named_auto sceneAmbient derived_ambient_light_colour",
                       t.name);
        ExpectContains(block, "param_named_auto fogParams fog_params", t.name);
        if (t.extraDefine != nullptr)
        {
            ExpectContains(block, t.extraDefine, t.name);
        }
        const std::string sibling =
            ProgramBlock(script, t.sibling, "fragment_program");
        Check(!sibling.empty() &&
                  sibling.find("emissiveColour") == std::string::npos &&
                  sibling.find("COMPAT_LIGHTING_EMISSIVE") == std::string::npos,
              t.sibling);
    }
    size_t binds = 0;
    for (size_t at = script.find("emissiveColour surface_emissive_colour");
         at != std::string::npos;
         at = script.find("emissiveColour surface_emissive_colour", at + 1))
    {
        ++binds;
    }
    Check(binds == sizeof(twins) / sizeof(twins[0]),
          "only the *_lit twins bind emissiveColour");
    ExpectContains(hlsl,
                   "float3 ApplyFfpEmissive(float3 colour, float3 emissive)",
                   "emissive helper");
    ExpectContains(hlsl, "return min(colour + emissive, max(colour, 1.0));",
                   "black emissive is the identity");
    ExpectContains(hlsl, "float3 albedo = saturate(lit + tex.xyz);",
                   "one-unit add clamps like a fixed-function stage");
    size_t uniforms = 0;
    for (size_t at = hlsl.find("    uniform float4 emissiveColour,");
         at != std::string::npos;
         at = hlsl.find("    uniform float4 emissiveColour,", at + 1))
    {
        ++uniforms;
    }
    Check(uniforms == 3,
          "textured, untextured and two-stage fragments declare it");
}

void TestOpenShimOwnedMaterials()
{
    std::printf("TestOpenShimOwnedMaterials\n");
    Check(IsOpenShimOwnedMaterial("OpenShimFlag_97b629693a595be2"),
          "flag billboard material is OpenShim-owned");
    Check(!IsOpenShimOwnedMaterial("OpenShim"), "bare prefix is not a material");
    Check(!IsOpenShimOwnedMaterial(""), "empty name is not owned");
    Check(!IsOpenShimOwnedMaterial("xrain"), "mod material is not owned");
    Check(!IsOpenShimOwnedMaterial("MyOpenShimFlag"), "prefix must lead the name");

    CompatConfig off;
    off.compatEnabled = false;
    off.guardEnabled = true;
    off.aggressiveEnabled = false;
    const CompatConfig owned =
        EffectiveCompatConfigForMaterial(off, "OpenShimFlag_97b629693a595be2");
    Check(owned.compatEnabled, "owned material converts although compat is off");
    Check(owned.guardEnabled && !owned.aggressiveEnabled,
          "other settings are preserved");
    const CompatConfig mod = EffectiveCompatConfigForMaterial(off, "xrain");
    Check(!mod.compatEnabled, "third-party material still honours compat off");

    Check(IsGpuSkinningClone("OpenShim/GpuSkin/1/w1/__bz_material_default"),
          "skinned clone is recognised");
    Check(!IsGpuSkinningClone("OpenShim/GpuSkin/"), "bare clone root is not a material");
    Check(!IsGpuSkinningClone("OpenShim/GpuInst/1/x"), "instancing twin is not a clone");
    Check(!IsGpuSkinningClone("OpenShimFlag_97b629693a595be2"), "flag is not a clone");

    // End to end through the policy: the flag pass is plain fixed function,
    // which compat-off declines (shaderless) but the effective config converts.
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, FixedFuncDesc(1),
                           off) == CompatPath::SkipShaderless,
          "flag pass is declined under the raw user config");
    Check(DecideCompatPath(LegacyPassKind::TrueFixedFunction, FixedFuncDesc(1),
                           owned) == CompatPath::FixedFuncTextured,
          "flag pass is converted under the effective config");
}

int main()
{
    TestOpenShimOwnedMaterials();
    TestFixedFunctionEmissive();
    TestNativeInputGuards();
    TestVertexInputFit();
    TestTwoStageFixedFunction();
    TestSuppressAndInPlace();
    TestOneUnitColourOp();
    TestMultiPassFixedFunction();
    TestSynthesisExclusions();
    TestSupportedTargets();
    TestParseCompatFlag();
    TestFamilyMapping();
    TestStageMapping();
    TestCustomProgramWithFamily();
    TestResolveCompatPrograms();
    TestClassification();
    TestFixedFuncSupport();
    TestDecidePaths();
    TestSourceSelection();
    TestRetargetInPlaceGate();
    TestCacheKeys();
    TestLogFormats();

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("\ndx11_legacy_material_compat_tests FAILED (%d)\n",
                    OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("\ndx11_legacy_material_compat_tests passed\n");
    return 0;
}
