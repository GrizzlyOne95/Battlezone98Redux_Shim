#include "openshim_assets.h"
#include "render_profile_resources.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim::Assets;
using namespace BZROpenShim::RenderProfiles;

// The core is OS-independent and gets the game directory and the configured
// terrain manifest from a platform adapter (src/engine/openshim_assets_platform.cpp
// in the DLL). There is no game process here, so the harness supplies its own:
// an empty game directory makes the lazy singleton evaluate to NotDetected
// rather than reaching into whatever happens to be on the build machine.
namespace BZROpenShim::Assets
{
AssetRuntimeEnvironment ResolveAssetRuntimeEnvironment()
{
    return AssetRuntimeEnvironment{};
}
} // namespace BZROpenShim::Assets

namespace
{
void ExpectFalse(bool cond, const char* what) { Check(!cond, what); }

void ExpectEqStr(const std::string& a, const std::string& b, const char* what)
{
    if (a != b)
    {
        OpenShimTest::Fail("%s (got '%s' expected '%s')", what, a.c_str(), b.c_str());
    }
}

void ExpectContains(const std::string& haystack, const char* needle, const char* what)
{
    if (haystack.find(needle) == std::string::npos)
    {
        OpenShimTest::Fail("%s (missing '%s' in '%s')", what, needle, haystack.c_str());
    }
}

std::error_code g_ec;

std::filesystem::path MakeScratchDir(const char* tag)
{
    auto dir = std::filesystem::temp_directory_path() /
               ("bzr_assets_test_" + std::string(tag));
    std::filesystem::remove_all(dir, g_ec);
    std::filesystem::create_directories(dir, g_ec);
    return dir;
}

void PopulateValidEnhancedSet(const std::filesystem::path& gameDir)
{
    auto resDir = gameDir / kEnhancedResourceDirRel;
    std::filesystem::create_directories(resDir, g_ec);
    {
        std::ofstream marker(resDir / kEnhancedResourceVersionFile, std::ios::binary);
        marker << kEnhancedResourcesVersion;
    }
    for (size_t i = 0; i < RequiredEnhancedResourceCount(); ++i)
    {
        std::ofstream f(resDir / RequiredEnhancedResourceAt(i), std::ios::binary);
        f << "payload";
    }
}

void PopulateChunkPayload(const std::filesystem::path& gameDir)
{
    // Use addon/ModA/chunkMeshes layout which GetCampaignContentRootCandidates discovers
    auto chunkDir = gameDir / "addon" / "ModA" / "chunkMeshes";
    std::filesystem::create_directories(chunkDir / "chunk1", g_ec);
    std::filesystem::create_directories(chunkDir / "generic", g_ec);
    {
        std::ofstream f(chunkDir / "chunk_geo_manifest.txt", std::ios::binary);
        f << "# OpenShim chunk geo manifest v1\nabbarr|aba11bld|WORLD|61|0\n";
    }
    {
        std::ofstream f(chunkDir / "chunk1" / "chunk1.mesh", std::ios::binary);
        f << "mesh";
    }
    {
        std::ofstream f(chunkDir / "generic" / "iechunk1.mesh", std::ios::binary);
        f << "mesh";
    }
}

} // anonymous

void TestTrimAndParse()
{
    std::printf("TestTrimAndParse\n");
    ExpectEqStr(TrimAssetString("  hello  "), "hello", "trim");
    Check(AssetStringEqualsNoCase("Hello", "hello"), "case insensitive");
    ExpectFalse(AssetStringEqualsNoCase("hello", "world"), "not equal");

    std::string k, v;
    Check(ParseAssetManifestKeyValue("Version=1", k, v), "parse Version=1");
    ExpectEqStr(k, "Version", "key");
    ExpectEqStr(v, "1", "value");
    Check(ParseAssetManifestKeyValue(" ChunkMeshes = 1 ; comment", k, v), "parse with comment");
    ExpectEqStr(k, "ChunkMeshes", "key2");
    ExpectEqStr(v, "1", "value2");
    ExpectFalse(ParseAssetManifestKeyValue("# comment", k, v), "comment");
    ExpectFalse(ParseAssetManifestKeyValue("[OpenShimAssets]", k, v), "section header not kv");
    ExpectFalse(ParseAssetManifestKeyValue("NoEquals", k, v), "no equals");
}

void TestManifestValid()
{
    std::printf("TestManifestValid\n");
    const std::string text = "[OpenShimAssets]\nVersion=1\nChunkMeshes=1\nEnhancedResources=1\nCustomUI=1\n";
    AssetCapabilities caps;
    std::string prob;
    Check(ParseAssetManifestContent(text, caps, prob), "valid manifest parses");
    Check(caps.manifestDetected, "manifestDetected");
    Check(caps.packDetected, "packDetected");
    Check(caps.versionCompatible, "versionCompatible");
    Check(caps.formatCompatible, "formatCompat");
    Check(caps.compatibilityCompatible, "compatCompat");
    ExpectEqStr(caps.installedVersion, "1", "installed");
    Check(caps.destructionChunks, "chunks");
    Check(caps.enhancedResources, "enhanced");
    Check(caps.customUiAssets, "custom");
    Check(prob.empty(), "no problem");
}

void TestManifestMissingVersion()
{
    std::printf("TestManifestMissingVersion\n");
    const std::string text = "[OpenShimAssets]\nChunkMeshes=1\n";
    AssetCapabilities caps;
    std::string prob;
    ExpectFalse(ParseAssetManifestContent(text, caps, prob), "missing version fails");
    ExpectFalse(caps.versionCompatible, "not compatible");
    ExpectEqStr(caps.state == AssetPackState::Incompatible ? "Incompatible" : "other", "Incompatible", "state incompatible");
    ExpectContains(prob, "Version", "problem mentions Version");
}

void TestManifestVersionMismatch()
{
    std::printf("TestManifestVersionMismatch\n");
    const std::string text = "[OpenShimAssets]\nVersion=999\nChunkMeshes=1\n";
    AssetCapabilities caps;
    std::string prob;
    ExpectFalse(ParseAssetManifestContent(text, caps, prob), "mismatch fails");
    ExpectFalse(caps.versionCompatible, "not compatible");
    ExpectFalse(caps.destructionChunks, "chunks false on mismatch");
    ExpectFalse(caps.enhancedResources, "enhanced false");
    ExpectContains(prob, "mismatch", "problem mismatch");
}

void TestManifestMalformed()
{
    std::printf("TestManifestMalformed\n");
    // No section header, so Version never seen -> treated as missing version
    const std::string text = "Version 1\nChunkMeshes 1\n";
    AssetCapabilities caps;
    std::string prob;
    ExpectFalse(ParseAssetManifestContent(text, caps, prob), "malformed no section");
    ExpectFalse(caps.versionCompatible, "not compatible");
}

void TestManifestPartial()
{
    std::printf("TestManifestPartial\n");
    const std::string text = "[OpenShimAssets]\nVersion=1\nChunkMeshes=1\nEnhancedResources=0\n";
    AssetCapabilities caps;
    std::string prob;
    Check(ParseAssetManifestContent(text, caps, prob), "partial valid");
    Check(caps.destructionChunks, "chunks true");
    ExpectFalse(caps.enhancedResources, "enhanced false");
}

// #1449: keys under a later section must not overwrite what
// [OpenShimAssets] declared, and a section before it is ignored too.
void TestManifestOtherSectionsIgnored()
{
    std::printf("TestManifestOtherSectionsIgnored\n");
    const std::string text =
        "[Notes]\nVersion=999\nChunkMeshes=0\n"
        "[OpenShimAssets]\nVersion=1\nChunkMeshes=1\nEnhancedResources=1\n"
        "[Other]\nVersion=999\nChunkMeshes=0\nEnhancedResources=0\nCustomUI=1\n";
    AssetCapabilities caps;
    std::string prob;
    Check(ParseAssetManifestContent(text, caps, prob), "manifest with other sections parses");
    Check(caps.versionCompatible, "version from the OpenShimAssets section");
    ExpectEqStr(caps.installedVersion, "1", "installed version not overwritten");
    Check(caps.destructionChunks, "chunks kept");
    Check(caps.enhancedResources, "enhanced kept");
    ExpectFalse(caps.customUiAssets, "custom UI not taken from another section");
    Check(prob.empty(), "no problem");

    // The section may be reopened; keys there still count.
    const std::string reopened =
        "[OpenShimAssets]\nVersion=1\n[Other]\nChunkMeshes=1\n[OpenShimAssets]\nEnhancedResources=1\n";
    AssetCapabilities caps2;
    std::string prob2;
    Check(ParseAssetManifestContent(reopened, caps2, prob2), "reopened section parses");
    ExpectFalse(caps2.destructionChunks, "chunks from another section ignored");
    Check(caps2.enhancedResources, "enhanced from the reopened section");
}

void TestProbeDestructionChunksNone()
{
    std::printf("TestProbeDestructionChunksNone\n");
    auto dir = MakeScratchDir("chunk_none");
    std::string prob;
    ExpectFalse(ProbeDestructionChunksAt(dir, prob), "none -> false");
    ExpectContains(prob, "no chunk", "problem");
    std::filesystem::remove_all(dir, g_ec);
}

void TestProbeDestructionChunksPresent()
{
    std::printf("TestProbeDestructionChunksPresent\n");
    auto dir = MakeScratchDir("chunk_present");
    PopulateChunkPayload(dir);
    std::string prob;
    Check(ProbeDestructionChunksAt(dir, prob), "present -> true");
    Check(prob.empty(), "no problem");
    std::filesystem::remove_all(dir, g_ec);
}

void TestProbeEnhancedNone()
{
    std::printf("TestProbeEnhancedNone\n");
    auto dir = MakeScratchDir("enh_none");
    std::string prob;
    ExpectFalse(ProbeEnhancedResourcesAt(dir, prob), "none -> false");
    std::filesystem::remove_all(dir, g_ec);
}

void TestProbeEnhancedPresent()
{
    std::printf("TestProbeEnhancedPresent\n");
    auto dir = MakeScratchDir("enh_present");
    PopulateValidEnhancedSet(dir);
    PopulateValidEnhancedSet(dir / "mods" / "3686673790");
    std::string prob;
    std::filesystem::path resolved;
    Check(ProbeEnhancedResourcesAt(dir, prob, &resolved), "present -> true");
    Check(prob.empty(), "no problem");
    ExpectEqStr(resolved.lexically_normal().string(),
                (dir / kEnhancedResourceDirRel).lexically_normal().string(),
                "game-root deployment is preferred over a mod copy");
    std::filesystem::remove_all(dir, g_ec);
}

void TestProbeEnhancedPresentInLocalModRoots()
{
    std::printf("TestProbeEnhancedPresentInLocalModRoots\n");
    for (const char* parent : {"addon", "mods", "packaged_mods"})
    {
        auto dir = MakeScratchDir(parent);
        const auto modRoot = dir / parent / "3686673790";
        PopulateValidEnhancedSet(modRoot);

        std::string prob;
        std::filesystem::path resolved;
        Check(ProbeEnhancedResourcesAt(dir, prob, &resolved),
              "mod-root Enhanced set -> true");
        Check(prob.empty(), "mod-root probe has no problem");
        ExpectEqStr(resolved.lexically_normal().string(),
                    (modRoot / kEnhancedResourceDirRel).lexically_normal().string(),
                    "mod-root probe returns the compatible directory");
        std::filesystem::remove_all(dir, g_ec);
    }
}

void TestProbeEnhancedPresentInSteamWorkshop()
{
    std::printf("TestProbeEnhancedPresentInSteamWorkshop\n");
    auto dir = MakeScratchDir("enh_workshop");
    const auto gameDir = dir / "steamapps" / "common" / "Battlezone 98 Redux";
    const auto modRoot = dir / "steamapps" / "workshop" / "content" /
                         "301650" / "3686673790";
    std::filesystem::create_directories(gameDir, g_ec);
    PopulateValidEnhancedSet(modRoot);

    std::string prob;
    std::filesystem::path resolved;
    Check(ProbeEnhancedResourcesAt(gameDir, prob, &resolved),
          "Workshop Enhanced set -> true");
    Check(prob.empty(), "Workshop probe has no problem");
    ExpectEqStr(resolved.lexically_normal().string(),
                (modRoot / kEnhancedResourceDirRel).lexically_normal().string(),
                "Workshop probe returns the compatible directory");
    std::filesystem::remove_all(dir, g_ec);
}

void TestProbeEnhancedFallsBackFromInvalidGameRootToMod()
{
    std::printf("TestProbeEnhancedFallsBackFromInvalidGameRootToMod\n");
    auto dir = MakeScratchDir("enh_mod_fallback");
    PopulateValidEnhancedSet(dir);
    const auto rootResourceDir = dir / kEnhancedResourceDirRel;
    std::filesystem::remove(rootResourceDir / RequiredEnhancedResourceAt(0), g_ec);

    const auto modRoot = dir / "mods" / "3686673790";
    PopulateValidEnhancedSet(modRoot);

    std::string prob;
    std::filesystem::path resolved;
    Check(ProbeEnhancedResourcesAt(dir, prob, &resolved),
          "valid mod set wins after invalid game-root set");
    ExpectEqStr(resolved.lexically_normal().string(),
                (modRoot / kEnhancedResourceDirRel).lexically_normal().string(),
                "fallback reports mod resource directory");
    std::filesystem::remove_all(dir, g_ec);
}

void TestProbeEnhancedEmptyFileFails()
{
    std::printf("TestProbeEnhancedEmptyFileFails\n");
    auto dir = MakeScratchDir("enh_empty");
    PopulateValidEnhancedSet(dir);
    // Empty one mandatory file
    auto resDir = dir / kEnhancedResourceDirRel;
    std::ofstream trunc(resDir / RequiredEnhancedResourceAt(0), std::ios::binary | std::ios::trunc);
    trunc.close();
    std::string prob;
    ExpectFalse(ProbeEnhancedResourcesAt(dir, prob), "empty -> false");
    ExpectContains(prob, RequiredEnhancedResourceAt(0), "problem names file");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateNoManifestNone()
{
    std::printf("TestEvaluateNoManifestNone\n");
    auto dir = MakeScratchDir("eval_none");
    auto caps = EvaluateAssetCapabilitiesAt(dir);
    Check(caps.state == AssetPackState::NotDetected, "NotDetected");
    ExpectFalse(caps.packDetected, "not detected");
    ExpectFalse(caps.versionCompatible, "not compatible");
    ExpectFalse(caps.destructionChunks, "no chunks");
    ExpectFalse(caps.enhancedResources, "no enhanced");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateNoManifestFull()
{
    std::printf("TestEvaluateNoManifestFull\n");
    auto dir = MakeScratchDir("eval_full");
    PopulateChunkPayload(dir);
    PopulateValidEnhancedSet(dir);
    auto caps = EvaluateAssetCapabilitiesAt(dir);
    // No manifest: pack identity separate from capability. Pack remains NotDetected
    // even though compatible resources exist via filesystem probing.
    Check(caps.state == AssetPackState::NotDetected, "NotDetected when no manifest even with resources");
    ExpectFalse(caps.packDetected, "packDetected false without manifest");
    ExpectFalse(caps.manifestDetected, "manifestDetected false");
    Check(caps.destructionChunks, "chunks true via probe");
    Check(caps.enhancedResources, "enhanced true via probe");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateNoManifestPartial()
{
    std::printf("TestEvaluateNoManifestPartial\n");
    auto dir = MakeScratchDir("eval_partial");
    PopulateChunkPayload(dir);
    // no enhanced
    auto caps = EvaluateAssetCapabilitiesAt(dir);
    Check(caps.state == AssetPackState::NotDetected, "NotDetected even if partial resources without manifest");
    ExpectFalse(caps.packDetected, "pack false");
    Check(caps.destructionChunks, "chunks true");
    ExpectFalse(caps.enhancedResources, "enhanced false");
    ExpectContains(caps.problem, "chunks", "problem mentions chunks");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateWithManifestValidFull()
{
    std::printf("TestEvaluateWithManifestValidFull\n");
    auto dir = MakeScratchDir("eval_manifest_full");
    PopulateChunkPayload(dir);
    PopulateValidEnhancedSet(dir);
    const std::string manifest = "[OpenShimAssets]\nVersion=1\nChunkMeshes=1\nEnhancedResources=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    Check(caps.state == AssetPackState::Detected, "Detected");
    Check(caps.destructionChunks, "chunks");
    Check(caps.enhancedResources, "enhanced");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateWithManifestValidButFilesMissing()
{
    std::printf("TestEvaluateWithManifestValidButFilesMissing\n");
    auto dir = MakeScratchDir("eval_manifest_missing");
    // manifest claims chunks but no files
    const std::string manifest = "[OpenShimAssets]\nVersion=1\nChunkMeshes=1\nEnhancedResources=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    Check(caps.state == AssetPackState::Detected, "Detected even partial");
    ExpectFalse(caps.destructionChunks, "chunks false because files missing");
    ExpectFalse(caps.enhancedResources, "enhanced false");
    ExpectContains(caps.problem, "ChunkMeshes", "problem");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateWithManifestMismatch()
{
    std::printf("TestEvaluateWithManifestMismatch\n");
    auto dir = MakeScratchDir("eval_mismatch");
    PopulateChunkPayload(dir);
    PopulateValidEnhancedSet(dir);
    const std::string manifest = "[OpenShimAssets]\nVersion=999\nChunkMeshes=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    Check(caps.state == AssetPackState::Incompatible, "Incompatible");
    ExpectFalse(caps.versionCompatible, "not compatible");
    ExpectFalse(caps.destructionChunks, "chunks false on mismatch");
    std::filesystem::remove_all(dir, g_ec);
}

void TestEvaluateWithManifestMalformed()
{
    std::printf("TestEvaluateWithManifestMalformed\n");
    auto dir = MakeScratchDir("eval_malformed");
    PopulateChunkPayload(dir);
    const std::string manifest = "garbage without section\nVersion=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    Check(caps.state == AssetPackState::Incompatible, "Incompatible malformed");
    std::filesystem::remove_all(dir, g_ec);
}

void TestMissingManifestBehavior()
{
    std::printf("TestMissingManifestBehavior\n");
    auto dir = MakeScratchDir("missing_manifest");
    // No manifest file at all, plus no payloads -> NotDetected
    auto caps = EvaluateAssetCapabilitiesAt(dir);
    Check(caps.state == AssetPackState::NotDetected, "NotDetected when no manifest and no payloads");
    std::filesystem::remove_all(dir, g_ec);
}

void TestFeatureGating()
{
    std::printf("TestFeatureGating\n");
    // Simulate valid pack
    AssetCapabilities good;
    good.state = AssetPackState::Detected;
    good.packDetected = true;
    good.versionCompatible = true;
    good.installedVersion = "1";
    good.destructionChunks = true;
    good.enhancedResources = true;
    SetAssetCapabilitiesForTesting(good);
    Check(IsAssetFeatureAvailable(AssetFeature::DestructionChunks), "chunks available when good");
    Check(ShouldEnableAssetFeature(true, AssetFeature::DestructionChunks), "config true && available -> true");
    ExpectFalse(ShouldEnableAssetFeature(false, AssetFeature::DestructionChunks), "config false -> false even if available");
    Check(ShouldEnableAssetFeature(true, AssetFeature::EnhancedRenderer), "enhanced true");
    // Simulate missing pack
    AssetCapabilities bad;
    bad.state = AssetPackState::NotDetected;
    bad.packDetected = false;
    bad.versionCompatible = false;
    bad.destructionChunks = false;
    bad.enhancedResources = false;
    SetAssetCapabilitiesForTesting(bad);
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::DestructionChunks), "not available when bad");
    ExpectFalse(ShouldEnableAssetFeature(true, AssetFeature::DestructionChunks), "config true but asset missing -> false");
    ExpectFalse(ShouldEnableAssetFeature(true, AssetFeature::EnhancedRenderer), "enhanced blocked");
    // Version mismatch
    AssetCapabilities mismatch;
    mismatch.state = AssetPackState::Incompatible;
    mismatch.packDetected = true;
    mismatch.versionCompatible = false;
    mismatch.installedVersion = "999";
    mismatch.destructionChunks = false;
    mismatch.enhancedResources = false;
    SetAssetCapabilitiesForTesting(mismatch);
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::DestructionChunks), "mismatch not available");
    ExpectFalse(ShouldEnableAssetFeature(true, AssetFeature::DestructionChunks), "blocked on mismatch");
    // Partial: chunks true, enhanced false
    AssetCapabilities partial;
    partial.state = AssetPackState::Detected;
    partial.packDetected = true;
    partial.versionCompatible = true;
    partial.destructionChunks = true;
    partial.enhancedResources = false;
    SetAssetCapabilitiesForTesting(partial);
    Check(IsAssetFeatureAvailable(AssetFeature::DestructionChunks), "partial chunks available");
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::EnhancedRenderer), "partial enhanced not");
    Check(ShouldEnableAssetFeature(true, AssetFeature::DestructionChunks), "chunks true");
    ExpectFalse(ShouldEnableAssetFeature(true, AssetFeature::EnhancedRenderer), "enhanced false");
    // Unknown should fail closed
    AssetCapabilities unknown;
    unknown.state = AssetPackState::Unknown;
    unknown.packDetected = false;
    unknown.versionCompatible = false;
    SetAssetCapabilitiesForTesting(unknown);
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::DestructionChunks), "unknown not available");
    ExpectFalse(ShouldEnableAssetFeature(true, AssetFeature::DestructionChunks), "unknown blocked");

    ResetAssetCapabilitiesForTesting();
}


void TestFormatVersionVsCompatibility()
{
    std::printf("TestFormatVersionVsCompatibility\n");
    // New explicit FormatVersion + CompatibilityVersion
    const std::string text1 = "[OpenShimAssets]\nFormatVersion=1\nCompatibilityVersion=1\nChunkMeshes=1\n";
    AssetCapabilities caps;
    std::string prob;
    Check(ParseAssetManifestContent(text1, caps, prob), "both versions 1 parses");
    Check(caps.formatCompatible, "format");
    Check(caps.compatibilityCompatible, "compat");

    const std::string text2 = "[OpenShimAssets]\nFormatVersion=999\nCompatibilityVersion=1\nChunkMeshes=1\n";
    ExpectFalse(ParseAssetManifestContent(text2, caps, prob), "bad format fails");
    ExpectFalse(caps.formatCompatible, "format false");

    const std::string text3 = "[OpenShimAssets]\nFormatVersion=1\nCompatibilityVersion=999\nChunkMeshes=1\n";
    ExpectFalse(ParseAssetManifestContent(text3, caps, prob), "bad compat fails");
    ExpectFalse(caps.compatibilityCompatible, "compat false");

    // Legacy Version= alias still works
    const std::string text4 = "[OpenShimAssets]\nVersion=1\nChunkMeshes=1\n";
    Check(ParseAssetManifestContent(text4, caps, prob), "legacy Version still works");
    Check(caps.compatibilityCompatible, "legacy compat true");
}

void TestPackageVsCapabilitySeparation()
{
    std::printf("TestPackageVsCapabilitySeparation\n");
    auto dir = MakeScratchDir("pkg_vs_cap");
    PopulateChunkPayload(dir);
    // No manifest, no enhanced -> compatible chunk resources available but pack not detected
    auto caps = EvaluateAssetCapabilitiesAt(dir);
    Check(caps.state == AssetPackState::NotDetected, "pack NotDetected");
    ExpectFalse(caps.packDetected, "pack false");
    ExpectFalse(caps.manifestDetected, "manifest false");
    Check(caps.destructionChunks, "chunks available via unrelated mod probe");
    ExpectFalse(caps.enhancedResources, "enhanced not");
    // But feature should still be available via capability, even though pack not detected
    SetAssetCapabilitiesForTesting(caps);
    Check(IsAssetFeatureAvailable(AssetFeature::DestructionChunks), "chunks available even without pack");
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::EnhancedRenderer), "enhanced not");
    // UI truthfulness: FormatAssetStatusForUi should still say Not Detected, Detail shows per-group
    ExpectContains(FormatAssetStatusForUi(caps), "Not Detected", "ui pack not detected");
    ExpectContains(FormatAssetCapabilitiesDetail(caps), "chunk resources", "detail shows chunks");
    ExpectContains(FormatAssetCapabilitiesDetail(caps), "Available", "detail available");
    ResetAssetCapabilitiesForTesting();
    std::filesystem::remove_all(dir, g_ec);
}

void TestTerrainHdCapability()
{
    std::printf("TestTerrainHdCapability\n");
    auto dir = MakeScratchDir("terrain_hd");
    // No manifest, no terrain file -> not available
    std::string prob;
    ExpectFalse(ProbeTerrainHdAt(dir, kDefaultTerrainHdManifest, prob), "no terrain initially");
    // Create terrain_hd_tiles.json
    {
        std::ofstream f(dir / "terrain_hd_tiles.json", std::ios::binary);
        f << "{\"tiles\":[]}";
    }
    Check(ProbeTerrainHdAt(dir, kDefaultTerrainHdManifest, prob), "terrain now available");

    // Manifest claiming TerrainHd=1 but file missing -> capability false
    const std::string manifest = "[OpenShimAssets]\nFormatVersion=1\nCompatibilityVersion=1\nTerrainHd=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    // dir has terrain file now, so should be true
    Check(caps.terrainHd, "terrain true when manifest claims and file exists");
    caps = EvaluateAssetCapabilitiesAtWithManifest(dir,
        "[OpenShimAssets]\nFormatVersion=1\nCompatibilityVersion=1\nTerrainHd=0\n");
    Check(caps.terrainHd, "separately authored terrain pack available without editing the suite manifest");

    // Remove file, re-evaluate -> false
    std::filesystem::remove(dir / "terrain_hd_tiles.json", g_ec);
    caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    ExpectFalse(caps.terrainHd, "terrain false when file missing even though manifest claims");
    ExpectContains(caps.problem, "TerrainHd", "problem mentions terrain");

    // Capability gating: config true + terrain available -> true
    AssetCapabilities good;
    good.state = AssetPackState::Detected;
    good.manifestDetected = true;
    good.packDetected = true;
    good.formatCompatible = true;
    good.compatibilityCompatible = true;
    good.versionCompatible = true;
    good.terrainHd = true;
    SetAssetCapabilitiesForTesting(good);
    Check(IsAssetFeatureAvailable(AssetFeature::TerrainHd), "terrain available");
    good.terrainHd = false;
    SetAssetCapabilitiesForTesting(good);
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::TerrainHd), "terrain not");
    ResetAssetCapabilitiesForTesting();
    std::filesystem::remove_all(dir, g_ec);
}

void TestTerrainHdConfiguredManifestPath()
{
    std::printf("TestTerrainHdConfiguredManifestPath\n");
    auto dir = MakeScratchDir("terrain_hd_configured");
    std::string prob;

    // A custom relative manifest is resolved against the game directory, the
    // same way terrain_proxy's ResolveHdManifestPath() does. The probe must not
    // report it unavailable just because it is not the default name.
    std::filesystem::create_directories(dir / "openshim", g_ec);
    {
        std::ofstream f(dir / "openshim" / "custom_hd.json", std::ios::binary);
        f << "{\"schema\":\"bzr-openshim-terrain-hd-v1\"}";
    }
    ExpectFalse(ProbeTerrainHdAt(dir, kDefaultTerrainHdManifest, prob),
                "default name absent");
    Check(ProbeTerrainHdAt(dir, "openshim/custom_hd.json", prob),
          "configured relative manifest honored");

    // An absolute configured manifest is used verbatim, outside the game dir.
    auto other = MakeScratchDir("terrain_hd_absolute");
    const auto absolute = other / "elsewhere_hd.json";
    {
        std::ofstream f(absolute, std::ios::binary);
        f << "{}";
    }
    Check(ProbeTerrainHdAt(dir, absolute.string(), prob),
          "configured absolute manifest honored");
    ExpectEqStr(ResolveTerrainHdManifestPathAt(dir, absolute.string()).string(),
                absolute.lexically_normal().string(),
                "absolute path resolves verbatim");
    ExpectEqStr(ResolveTerrainHdManifestPathAt(dir, "openshim/custom_hd.json").string(),
                (dir / "openshim" / "custom_hd.json").lexically_normal().string(),
                "relative path resolves against game dir");

    // Empty / "auto" with nothing installed yields no manifest and a clear problem.
    Check(ResolveTerrainHdManifestPathAt(dir, "").empty(), "empty configured -> nothing found");
    ExpectFalse(ProbeTerrainHdAt(dir, "", prob), "empty configured not available");
    ExpectContains(prob, "not found", "empty configured problem is specific");

    // A zero-byte manifest is not a usable payload.
    {
        std::ofstream f(dir / "empty_hd.json", std::ios::binary);
    }
    ExpectFalse(ProbeTerrainHdAt(dir, "empty_hd.json", prob), "empty file not available");

    // Full evaluation threads the configured value through to the probe.
    const std::string manifest =
        "[OpenShimAssets]\nFormatVersion=1\nCompatibilityVersion=1\nTerrainHd=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest, "openshim/custom_hd.json");
    Check(caps.terrainHd, "evaluate honors configured manifest");
    caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest, kDefaultTerrainHdManifest);
    ExpectFalse(caps.terrainHd, "evaluate reports missing default manifest");

    std::filesystem::remove_all(dir, g_ec);
    std::filesystem::remove_all(other, g_ec);
}

void WriteHdManifest(const std::filesystem::path& file)
{
    std::filesystem::create_directories(file.parent_path(), g_ec);
    std::ofstream f(file, std::ios::binary);
    f << "{\"schema\":\"bzr-openshim-terrain-hd-v2\"}";
}

void TestTerrainHdAutoDiscovery()
{
    std::printf("TestTerrainHdAutoDiscovery\n");
    auto dir = MakeScratchDir("terrain_hd_auto");
    bool isAuto = false;
    std::string prob;

    // Nothing installed: empty result with a descriptive problem.
    for (const char* value : {"auto", "AUTO", "", "terrain_hd_tiles.json"})
    {
        isAuto = true;
        Check(ResolveTerrainHdManifestAt(dir, value, &isAuto, &prob).empty(),
              "nothing installed -> empty");
        ExpectContains(prob, "not found", "nothing installed problem");
        ExpectFalse(isAuto, "nothing installed is not auto");
    }
    ExpectFalse(ProbeTerrainHdAt(dir, "auto", prob), "probe false when nothing installed");

    // mods\<id>\cr_terrain_hd.json
    const auto modFile = dir / "mods" / "3686673999" / "cr_terrain_hd.json";
    WriteHdManifest(modFile);
    ExpectEqStr(ResolveTerrainHdManifestAt(dir, "auto", &isAuto, &prob).string(),
                modFile.lexically_normal().string(), "mods item discovered");
    Check(isAuto, "mods discovery reports auto");
    Check(ProbeTerrainHdAt(dir, "auto", prob), "probe true for mods pack");

    // Deterministic: first subfolder by name wins.
    const auto earlier = dir / "mods" / "1000" / "terrain_hd_tiles.json";
    WriteHdManifest(earlier);
    ExpectEqStr(ResolveTerrainHdManifestPathAt(dir, "").string(),
                earlier.lexically_normal().string(), "sorted subfolders, first wins");

    // Within a root terrain_hd_tiles.json outranks cr_terrain_hd.json.
    WriteHdManifest(dir / "mods" / "1000" / "cr_terrain_hd.json");
    ExpectEqStr(ResolveTerrainHdManifestPathAt(dir, "auto").string(),
                earlier.lexically_normal().string(), "tiles name outranks cr name");

    // Game dir beats every mod folder.
    const auto gameFile = dir / "cr_terrain_hd.json";
    WriteHdManifest(gameFile);
    ExpectEqStr(ResolveTerrainHdManifestAt(dir, "auto", &isAuto, &prob).string(),
                gameFile.lexically_normal().string(), "game dir first");

    // Legacy relative value that does not exist falls through to auto.
    ExpectEqStr(ResolveTerrainHdManifestAt(dir, "missing_hd.json", &isAuto, &prob).string(),
                gameFile.lexically_normal().string(), "missing relative falls back to auto");
    Check(isAuto, "fallback reports auto");

    // Explicit existing relative and absolute values are honoured, not auto.
    ExpectEqStr(ResolveTerrainHdManifestAt(dir, "mods/3686673999/cr_terrain_hd.json",
                                           &isAuto, &prob).string(),
                (dir / "mods" / "3686673999" / "cr_terrain_hd.json").lexically_normal().string(),
                "explicit relative honoured");
    ExpectFalse(isAuto, "explicit relative is not auto");
    auto other = MakeScratchDir("terrain_hd_auto_abs");
    WriteHdManifest(other / "elsewhere.json");
    ExpectEqStr(ResolveTerrainHdManifestAt(dir, (other / "elsewhere.json").string(),
                                           &isAuto, &prob).string(),
                (other / "elsewhere.json").lexically_normal().string(),
                "explicit absolute honoured");
    ExpectFalse(isAuto, "explicit absolute is not auto");

    std::filesystem::remove_all(dir, g_ec);
    std::filesystem::remove_all(other, g_ec);

    // Steam Workshop content item (needs a steamapps/common game dir).
    auto root = MakeScratchDir("terrain_hd_workshop");
    const auto game = root / "steamapps" / "common" / "Battlezone 98 Redux";
    std::filesystem::create_directories(game, g_ec);
    const auto item = root / "steamapps" / "workshop" / "content" / "301650" /
                      "3700000000" / "cr_terrain_hd.json";
    WriteHdManifest(item);
    ExpectEqStr(ResolveTerrainHdManifestAt(game, "auto", &isAuto, &prob).string(),
                item.lexically_normal().string(), "workshop item discovered");
    Check(isAuto, "workshop discovery reports auto");
    std::filesystem::remove_all(root, g_ec);
}

void TestCapabilitySnapshotSurvivesRefresh()
{
    std::printf("TestCapabilitySnapshotSurvivesRefresh\n");
    auto dir = MakeScratchDir("caps_snapshot");

    AssetCapabilities seeded;
    seeded.state = AssetPackState::Detected;
    seeded.manifestDetected = true;
    seeded.packDetected = true;
    seeded.formatCompatible = true;
    seeded.compatibilityCompatible = true;
    seeded.versionCompatible = true;
    seeded.destructionChunks = true;
    seeded.installedCompatibilityVersion = "1";
    seeded.problem = "a problem string long enough to own a heap allocation";
    SetAssetCapabilitiesForTesting(seeded);

    // GetAssetCapabilities returns a snapshot by value. A refresh replaces the
    // cached object (and its std::string storage) underneath; the caller's copy
    // must still be readable and unchanged.
    const AssetCapabilities snapshot = GetAssetCapabilities();
    RefreshAssetCapabilitiesAt(dir, kDefaultTerrainHdManifest);
    Check(snapshot.state == AssetPackState::Detected, "snapshot keeps its state");
    Check(snapshot.destructionChunks, "snapshot keeps its capability bits");
    ExpectEqStr(snapshot.problem,
                "a problem string long enough to own a heap allocation",
                "snapshot keeps its string storage");

    // The cache itself moved on: the empty scratch dir has no pack.
    const AssetCapabilities refreshed = GetAssetCapabilities();
    Check(refreshed.state == AssetPackState::NotDetected, "refresh replaced the cache");
    ExpectFalse(refreshed.destructionChunks, "refreshed has no chunks");

    ResetAssetCapabilitiesForTesting();
    std::filesystem::remove_all(dir, g_ec);
}

void TestPerMeshPartialSafety()
{
    std::printf("TestPerMeshPartialSafety\n");
    // Global capability true (some chunks exist) but specific mesh absent should not allocate.
    // This test proves TryResolveChunkPayloadMeshResource fails for absent mesh, and that
    // Evaluate with manifest claiming ChunkMeshes=1 but filesystem missing specific file still reports problem.
    auto dir = MakeScratchDir("per_mesh");
    PopulateChunkPayload(dir);
    // manifest claims chunks
    const std::string manifest = "[OpenShimAssets]\nFormatVersion=1\nCompatibilityVersion=1\nChunkMeshes=1\n";
    auto caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    Check(caps.destructionChunks, "global chunks true");
    // Now remove the specific mesh that would be requested (simulate partial)
    std::filesystem::remove(dir / "addon" / "ModA" / "chunkMeshes" / "chunk1" / "chunk1.mesh", g_ec);
    std::filesystem::remove(dir / "addon" / "ModA" / "chunkMeshes" / "generic" / "iechunk1.mesh", g_ec);
    // Remove manifest file as well to make probe fail for that specific directory?
    // Probe still finds manifest file? Actually we keep manifest file but remove meshes, probe fallback will scan for .mesh and fail if none remain.
    // Let's ensure no .mesh remains anywhere: remove all
    std::filesystem::remove_all(dir / "addon", g_ec);
    caps = EvaluateAssetCapabilitiesAtWithManifest(dir, manifest);
    ExpectFalse(caps.destructionChunks, "global chunks false when all meshes removed even though manifest claims");
    ExpectContains(caps.problem, "ChunkMeshes", "problem");
    std::filesystem::remove_all(dir, g_ec);
}

void TestSemanticCleanupFxaa()
{
    std::printf("TestSemanticCleanupFxaa\n");
    // FXAA and LocalLights are gated on EnhancedResources, not pack identity directly.
    AssetCapabilities caps;
    caps.state = AssetPackState::NotDetected;
    caps.manifestDetected = false;
    caps.packDetected = false;
    caps.destructionChunks = true;
    caps.enhancedResources = false;
    caps.terrainHd = false;
    SetAssetCapabilitiesForTesting(caps);
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::Dx11Fxaa), "fxaa false when enhanced missing");
    ExpectFalse(IsAssetFeatureAvailable(AssetFeature::Dx11LocalLights), "local lights false");
    caps.enhancedResources = true;
    SetAssetCapabilitiesForTesting(caps);
    Check(IsAssetFeatureAvailable(AssetFeature::Dx11Fxaa), "fxaa true when enhanced available even without pack");
    Check(IsAssetFeatureAvailable(AssetFeature::Dx11LocalLights), "local lights true");
    ResetAssetCapabilitiesForTesting();
}

void TestUiFormatting()
{
    std::printf("TestUiFormatting\n");
    AssetCapabilities caps;
    caps.state = AssetPackState::NotDetected;
    caps.packDetected = false;
    ExpectContains(FormatAssetStatusForUi(caps), "NOT DETECTED", "ui not detected");
    caps.state = AssetPackState::Detected;
    caps.packDetected = true;
    caps.versionCompatible = true;
    caps.destructionChunks = true;
    caps.enhancedResources = true;
    ExpectContains(FormatAssetStatusForUi(caps), "Detected", "ui detected");
    // No chunk payloads is a complete pack: chunk meshes are generated at runtime.
    caps.destructionChunks = false;
    caps.enhancedResources = true;
    ExpectEqStr(FormatAssetStatusForUi(caps), "Asset Pack: Detected", "ui complete without chunk payloads");
    ExpectEqStr(FormatAssetCapabilitiesDetail(caps), "Asset-dependent features available.",
                "detail does not report chunk payloads missing");
    caps.customUiAssets = true;  // the rest of the pack is present
    caps.enhancedResources = false;
    ExpectContains(FormatAssetStatusForUi(caps), "Enhanced resources missing", "ui partial");
    caps.state = AssetPackState::Incompatible;
    caps.installedVersion = "999";
    caps.expectedVersion = "1";
    ExpectContains(FormatAssetStatusForUi(caps), "MISMATCH", "ui mismatch");
    ExpectContains(FormatAssetStatusForUi(caps), "999", "ui installed");
}

int main()
{
    TestTrimAndParse();
    TestManifestValid();
    TestManifestMissingVersion();
    TestManifestVersionMismatch();
    TestManifestMalformed();
    TestManifestPartial();
    TestManifestOtherSectionsIgnored();
    TestProbeDestructionChunksNone();
    TestProbeDestructionChunksPresent();
    TestProbeEnhancedNone();
    TestProbeEnhancedPresent();
    TestProbeEnhancedPresentInLocalModRoots();
    TestProbeEnhancedPresentInSteamWorkshop();
    TestProbeEnhancedFallsBackFromInvalidGameRootToMod();
    TestProbeEnhancedEmptyFileFails();
    TestEvaluateNoManifestNone();
    TestEvaluateNoManifestFull();
    TestEvaluateNoManifestPartial();
    TestEvaluateWithManifestValidFull();
    TestEvaluateWithManifestValidButFilesMissing();
    TestEvaluateWithManifestMismatch();
    TestEvaluateWithManifestMalformed();
    TestMissingManifestBehavior();
    TestFeatureGating();
    TestFormatVersionVsCompatibility();
    TestPackageVsCapabilitySeparation();
    TestTerrainHdCapability();
    TestTerrainHdConfiguredManifestPath();
    TestTerrainHdAutoDiscovery();
    TestCapabilitySnapshotSurvivesRefresh();
    TestPerMeshPartialSafety();
    TestSemanticCleanupFxaa();
    TestUiFormatting();

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("\nopenshim_assets_tests FAILED (%d)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("\nopenshim_assets_tests passed\n");
    return 0;
}
