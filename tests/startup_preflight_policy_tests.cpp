// startup_preflight_policy_tests.cpp
// Unit tests for startup pre-flight diagnostics and Ogre.cfg validation (#1079).

#include "startup_preflight_policy.h"

#include <cstdio>
#include <cstring>

namespace
{
    int g_Failed = 0;

    void Check(bool cond, const char* expr, int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
            ++g_Failed;
        }
    }

#define CHECK(expr) Check((expr), #expr, __LINE__)

    using namespace BZROpenShim::StartupPreflight;

    void TestCompatLayerDetection()
    {
        CHECK(FindLegacyCompatLayerTokens("").empty());
        CHECK(FindLegacyCompatLayerTokens("RUNASADMIN HIGHDPIAWARE").empty());

        const auto win98 = FindLegacyCompatLayerTokens("WIN98 RUNASADMIN");
        CHECK(win98.size() == 1);
        CHECK(win98[0] == "WIN98");

        const auto multi = FindLegacyCompatLayerTokens("  winxpsp3   256COLOR  ");
        CHECK(multi.size() == 2);
        CHECK(multi[0] == "winxpsp3");
        CHECK(multi[1] == "256COLOR");
        CHECK(JoinCompatLayerTokens(multi) == "winxpsp3, 256COLOR");
        CHECK(FormatCompatLayerWarningLine({}).empty());
        CHECK(FormatCompatLayerWarningLine(win98) ==
              "Windows compatibility mode (WIN98) is enabled; turn it off in Properties > Compatibility on battlezone98redux.exe.");
    }

    void TestOverlayClassification()
    {
        CHECK(ClassifyOverlayModule("GameOverlayRenderer.dll") != nullptr);
        CHECK(ClassifyOverlayModule("C:\\Program Files (x86)\\Steam\\gameoverlayrenderer.dll") != nullptr);
        CHECK(ClassifyOverlayModule("RTSSHooks.dll") != nullptr);
        CHECK(ClassifyOverlayModule("DiscordHook.dll") != nullptr);
        CHECK(ClassifyOverlayModule("ow-graphics-hook32.dll") != nullptr);
        CHECK(ClassifyOverlayModule("OgreMain.dll") == nullptr);
        CHECK(ClassifyOverlayModule("d3d11.dll") == nullptr);
    }

    void TestOverlaySnapshotDiffAndFormat()
    {
        const auto first = CollectOverlayEntries({
            "OgreMain.dll",
            "GameOverlayRenderer.dll",
            "C:\\Steam\\gameoverlayrenderer.dll", // duplicate, different case/path
            "d3d11.dll",
        });
        CHECK(first.size() == 1);
        CHECK(FormatOverlaySummary(first) == "GameOverlayRenderer.dll (Steam Overlay)");

        // Second snapshot adds RTSS and OBS; Steam Overlay was already reported.
        const auto second = CollectOverlayEntries({
            "OgreMain.dll",
            "gameoverlayrenderer.dll",
            "RTSSHooks.dll",
            "graphics-hook32.dll",
        });
        CHECK(second.size() == 3);

        const auto added = DiffNewOverlayEntries(first, second);
        CHECK(added.size() == 2);
        CHECK(FormatOverlaySummary(added) ==
              "RTSSHooks.dll (RivaTuner / MSI Afterburner), graphics-hook32.dll (OBS Game Capture)");

        // No new overlays on an unchanged snapshot.
        CHECK(DiffNewOverlayEntries(second, second).empty());

        // Empty snapshot formats to empty string.
        CHECK(FormatOverlaySummary(CollectOverlayEntries({ "OgreMain.dll" })).empty());
    }

    void TestOgreCfgValidation()
    {
        const std::string validCfg =
            "Render System=Direct3D11 Rendering Subsystem\r\n"
            "\r\n"
            "[Direct3D11 Rendering Subsystem]\r\n"
            "Full Screen=No\r\n"
            "Video Mode=1600 x  900 @ 32-bit colour\r\n";
        const auto ok = ValidateOgreCfg(validCfg);
        CHECK(ok.valid);
        CHECK(ok.renderSystem == "Direct3D11 Rendering Subsystem");
        CHECK(ok.requiredPluginDll == "RenderSystem_Direct3D11.dll");
        CHECK(ok.width == 1600u && ok.height == 900u);
        CHECK(!ok.fullScreen);

        // Minimal bootstrap Ogre.cfg (no section yet) is valid.
        const auto minimal = ValidateOgreCfg("Render System=Direct3D9 Rendering Subsystem\n");
        CHECK(minimal.valid);
        CHECK(minimal.requiredPluginDll == "RenderSystem_Direct3D9.dll");

        // Empty file is invalid.
        CHECK(!ValidateOgreCfg("").valid);
        CHECK(!ValidateOgreCfg("   \r\n").valid);

        // Empty Render System= is invalid.
        CHECK(!ValidateOgreCfg("Render System=\r\n").valid);

        // Unknown Render System= is invalid.
        CHECK(!ValidateOgreCfg("Render System=Vulkan Rendering Subsystem\r\n").valid);

        // Malformed Video Mode= in active section is invalid.
        const std::string badMode =
            "Render System=OpenGL Rendering Subsystem\r\n"
            "[OpenGL Rendering Subsystem]\r\n"
            "Video Mode=not_a_mode\r\n";
        CHECK(!ValidateOgreCfg(badMode).valid);

        // Out-of-range Video Mode= is invalid.
        const std::string zeroMode =
            "Render System=OpenGL Rendering Subsystem\r\n"
            "[OpenGL Rendering Subsystem]\r\n"
            "Video Mode=0 x 0 @ 32-bit colour\r\n";
        CHECK(!ValidateOgreCfg(zeroMode).valid);

        // Baseline generator produces a valid Ogre.cfg.
        const std::string baseline = BuildSafeBaselineOgreCfg("Direct3D11 Rendering Subsystem", 1920u, 1080u);
        const auto baseCheck = ValidateOgreCfg(baseline);
        CHECK(baseCheck.valid);
        CHECK(baseCheck.width == 1920u && baseCheck.height == 1080u);
        CHECK(!baseCheck.fullScreen);
    }

    void TestUnsupportedFullscreenFallback()
    {
        const std::vector<DisplayModeSize> modes = {
            { 1920u, 1080u },
            { 2560u, 1440u },
            { 3840u, 2160u },
        };
        CHECK(IsDisplayModeSupported(modes, 1920u, 1080u));
        CHECK(!IsDisplayModeSupported(modes, 7680u, 4320u));
        // Empty mode list fails safe (treated as supported so we never rewrite).
        CHECK(IsDisplayModeSupported({}, 7680u, 4320u));

        const std::string cfg =
            "Render System=Direct3D9 Rendering Subsystem\r\n"
            "\r\n"
            "[Direct3D9 Rendering Subsystem]\r\n"
            "FSAA=4\r\n"
            "Full Screen=Yes\r\n"
            "VSync=No\r\n"
            "Video Mode=7680 x 4320 @ 32-bit colour\r\n"
            "\r\n"
            "[Direct3D11 Rendering Subsystem]\r\n"
            "Full Screen=Yes\r\n"
            "Video Mode=7680 x 4320 @ 32-bit colour\r\n";

        const auto before = ValidateOgreCfg(cfg);
        CHECK(before.valid);
        CHECK(before.fullScreen);
        CHECK(before.width == 7680u && before.height == 4320u);

        const std::string rewritten =
            RewriteActiveSectionToWindowed(cfg, before.renderSystem, 3840u, 2160u);
        const auto after = ValidateOgreCfg(rewritten);
        CHECK(after.valid);
        CHECK(!after.fullScreen);
        CHECK(after.width == 3840u && after.height == 2160u);
        // Preserves unrelated keys and inactive sections.
        CHECK(rewritten.find("FSAA=4\r\n") != std::string::npos);
        CHECK(rewritten.find("VSync=No\r\n") != std::string::npos);
        CHECK(rewritten.find("[Direct3D11 Rendering Subsystem]\r\nFull Screen=Yes\r\n") != std::string::npos);
    }
} // namespace

int main()
{
    TestCompatLayerDetection();
    TestOverlayClassification();
    TestOverlaySnapshotDiffAndFormat();
    TestOgreCfgValidation();
    TestUnsupportedFullscreenFallback();

    if (g_Failed != 0)
    {
        std::fprintf(stderr, "startup_preflight_policy_tests: %d failure(s)\n", g_Failed);
        return 1;
    }
    std::printf("startup_preflight_policy_tests: PASS\n");
    return 0;
}
