// Backend-selection boot-request and transport decision tests. Pure logic:
// no engine, no game, no Win32. Build+run via
// scripts/run_backend_selection_tests.ps1.

#include "backend_selection.h"
#include "anti_aliasing_policy.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim::BackendSelection;
using namespace std::string_literals;
using BZROpenShim::RenderProfiles::ActiveBackend;
using BZROpenShim::RenderProfiles::RendererBackend;

namespace
{
    void ExpectToken(RendererToken actual, RendererToken expected, const char* what)
    {
        if (actual != expected)
        {
            OpenShimTest::Fail("%s (actual=%u expected=%u)", what,
                        static_cast<unsigned>(actual), static_cast<unsigned>(expected));
        }
    }

    void ExpectReason(SelectionReason actual, SelectionReason expected, const char* what)
    {
        if (actual != expected)
        {
            OpenShimTest::Fail("%s (actual=%s expected=%s)", what,
                        ReasonName(actual), ReasonName(expected));
        }
    }

    void ExpectStr(std::string_view actual, std::string_view expected, const char* what)
    {
        if (actual != expected)
        {
            OpenShimTest::Fail("%s (actual='%.*s' expected='%.*s')", what,
                        static_cast<int>(actual.size()), actual.data(),
                        static_cast<int>(expected.size()), expected.data());
        }
    }
}

void TestTokenClassification()
{
    std::printf("TestTokenClassification\n");
    ExpectToken(ClassifyRendererToken("dx9"), RendererToken::Dx9, "dx9");
    ExpectToken(ClassifyRendererToken("DX9"), RendererToken::Dx9, "DX9 case");
    ExpectToken(ClassifyRendererToken("d3d9"), RendererToken::Dx9, "d3d9 alias");
    ExpectToken(ClassifyRendererToken("DirectX9"), RendererToken::Dx9, "directx9 alias");
    ExpectToken(ClassifyRendererToken("dx11"), RendererToken::Dx11, "dx11");
    ExpectToken(ClassifyRendererToken("D3D11"), RendererToken::Dx11, "d3d11 alias");
    ExpectToken(ClassifyRendererToken("gl"), RendererToken::Gl, "gl");
    ExpectToken(ClassifyRendererToken("OpenGL"), RendererToken::Gl, "opengl alias");
    ExpectToken(ClassifyRendererToken(""), RendererToken::None, "empty token");
    ExpectToken(ClassifyRendererToken("garbage"), RendererToken::None, "garbage token");
    ExpectToken(ClassifyRendererToken("dx1"), RendererToken::None, "prefix trap dx1");
    ExpectToken(ClassifyRendererToken("dx11 "), RendererToken::None, "trailing space is not part of token");
}

void TestCommandLineScan()
{
    std::printf("TestCommandLineScan\n");
    ExpectToken(FindCommandLineRendererOverride(
                    "battlezone98redux.exe lcbench.bzn"), RendererToken::None,
                "no override");
    ExpectToken(FindCommandLineRendererOverride("/renderer:dx9"),
                RendererToken::Dx9, "/renderer:dx9");
    ExpectToken(FindCommandLineRendererOverride("-renderer=dx11"),
                RendererToken::Dx11, "-renderer=dx11");
    ExpectToken(FindCommandLineRendererOverride("+renderer:D3D9"),
                RendererToken::Dx9, "+renderer:D3D9 case-insensitive value");
    ExpectToken(FindCommandLineRendererOverride(
                    "game.exe /multi lcbench.bzn /RENDERER:DX11"),
                RendererToken::Dx11, "mixed args, uppercase key");
    ExpectToken(FindCommandLineRendererOverride(
                    "game.exe /renderer:dx9 /renderer:dx11"),
                RendererToken::Dx11, "last occurrence wins");
    ExpectToken(FindCommandLineRendererOverride(
                    "game.exe /renderer:dx11 /renderer:dx9"),
                RendererToken::Dx9, "last occurrence wins reversed");
    ExpectToken(FindCommandLineRendererOverride("renderer:dx9"),
                RendererToken::None, "missing introducer");
    ExpectToken(FindCommandLineRendererOverride("/rendered:dx9"),
                RendererToken::None, "wrong key");
    ExpectToken(FindCommandLineRendererOverride("/renderer:"),
                RendererToken::None, "missing value");
    ExpectToken(FindCommandLineRendererOverride("/renderer:gl"),
                RendererToken::Gl, "gl recognized on CLI");
    ExpectToken(FindCommandLineRendererOverride("/renderer:nonsense"),
                RendererToken::None, "unknown CLI value ignored");
    // A bare argument that merely CONTAINS the key text must not match.
    ExpectToken(FindCommandLineRendererOverride("/xrenderer:dx9"),
                RendererToken::None, "substring key rejected");
}

void TestBootRequestResolution()
{
    std::printf("TestBootRequestResolution\n");
    const BootRequest stock =
        ResolveBootRequest(RendererBackend::Auto, RendererToken::None);
    Check(stock.backend == RendererBackend::Auto &&
              stock.source == RequestSource::None,
          "auto+no-cli -> stock");

    const BootRequest persistent =
        ResolveBootRequest(RendererBackend::DX11, RendererToken::None);
    Check(persistent.backend == RendererBackend::DX11 &&
              persistent.source == RequestSource::Persistent,
          "persistent wins over no cli");

    const BootRequest cli =
        ResolveBootRequest(RendererBackend::DX11, RendererToken::Dx9);
    Check(cli.backend == RendererBackend::DX9 &&
              cli.source == RequestSource::CliOverride,
          "cli beats persistent for this boot");

    // GL is explicit but unsupported by the resolver space -> stock.
    const BootRequest gl =
        ResolveBootRequest(RendererBackend::Auto, RendererToken::Gl);
    Check(gl.backend == RendererBackend::Auto && gl.source == RequestSource::None,
          "gl cli collapses to stock");

    const BootRequest glOverPersistent =
        ResolveBootRequest(RendererBackend::DX9, RendererToken::Gl);
    Check(glOverPersistent.backend == RendererBackend::Auto,
           "gl cli over persistent still yields stock this boot");

    // Case B contract: a /renderer:gl boot must not consume or alter the
    // persistent preference — this boot collapses to stock selection and the
    // next normal boot re-asserts the stored request.
    const BootRequest glOverDx11 =
        ResolveBootRequest(RendererBackend::DX11, RendererToken::Gl);
    Check(glOverDx11.backend == RendererBackend::Auto &&
              glOverDx11.source == RequestSource::None,
          "gl cli over persistent dx11: stock this boot");
    const BootRequest bootAfterGl =
        ResolveBootRequest(RendererBackend::DX11, RendererToken::None);
    Check(bootAfterGl.backend == RendererBackend::DX11 &&
              bootAfterGl.source == RequestSource::Persistent,
          "persistent dx11 reasserted on the boot after gl");
}

void TestSubsystemNames()
{
    std::printf("TestSubsystemNames\n");
    ExpectStr(SubsystemNameFor(RendererBackend::DX9),
              "Direct3D9 Rendering Subsystem", "dx9 subsystem name");
    ExpectStr(SubsystemNameFor(RendererBackend::DX11),
              "Direct3D11 Rendering Subsystem", "dx11 subsystem name");
    Check(SubsystemNameFor(RendererBackend::Auto) == nullptr,
          "auto has no subsystem name");

    RendererBackend parsed = RendererBackend::Auto;
    Check(BackendFromSubsystemName("Direct3D11 Rendering Subsystem", parsed) &&
              parsed == RendererBackend::DX11,
          "inverse map dx11");
    Check(BackendFromSubsystemName("OpenGL Rendering Subsystem", parsed) == false,
          "gl not transportable");
}

void TestTransportImage()
{
    std::printf("TestTransportImage\n");

    // CRLF file, line present.
    std::string crlf =
        "Render System=Direct3D9 Rendering Subsystem\r\n"
        "\r\n"
        "[Direct3D9 Rendering Subsystem]\r\n"
        "Full Screen=Yes\r\n";
    Check(ApplyTransportToConfigImage(crlf, "Direct3D11 Rendering Subsystem"),
          "crlf replace succeeds");
    Check(crlf ==
          "Render System=Direct3D11 Rendering Subsystem\r\n"
          "\r\n"
          "[Direct3D9 Rendering Subsystem]\r\n"
          "Full Screen=Yes\r\n",
          "only the Render System line changed (CRLF preserved)");

    // LF-only file.
    std::string lf = "Render System=A\nOther=1\n";
    Check(ApplyTransportToConfigImage(lf, "B"), "lf replace succeeds");
    ExpectStr(lf, "Render System=B\nOther=1\n", "lf preserved");

    // No trailing newline on the target line.
    std::string nonl = "[Section]\nRender System=Old";
    Check(ApplyTransportToConfigImage(nonl, "New"), "final-line replace");
    ExpectStr(nonl, "[Section]\nRender System=New", "final-line content");

    // Absent key: prepend minimal keyed line.
    std::string absent = "[Sections only]\nKey=V";
    Check(ApplyTransportToConfigImage(absent, "Direct3D9 Rendering Subsystem"),
          "absent key prepend");
    ExpectStr(absent,
              "Render System=Direct3D9 Rendering Subsystem\r\n[Sections only]\nKey=V",
              "prepended keyed line keeps document");

    // Refuse-to-touch cases.
    std::string empty;
    Check(!ApplyTransportToConfigImage(empty, "X"), "empty refused");
    std::string binary = "Render System=X\x00\xFF"s + "tail";
    Check(!ApplyTransportToConfigImage(binary, "Y"), "non-ASCII refused");
    ExpectStr(binary, "Render System=X\x00\xFF"s + "tail", "refused input untouched");

    // Extraction round-trip.
    ExpectStr(ExtractStockRenderSystemValue(crlf), "Direct3D11 Rendering Subsystem",
              "extract after rewrite");
    ExpectStr(ExtractStockRenderSystemValue("[a]\nb=c\n"), "", "absent extracts empty");
}

void TestOutcomeClassification()
{
    std::printf("TestOutcomeClassification\n");

    OutcomeInput in;

    in = {};
    ExpectReason(ClassifyOutcome(in), SelectionReason::Stock, "no request -> stock");

    in = {};
    in.haveRequest = true;
    in.requested = RendererBackend::DX11;
    in.backendIdentified = true;
    in.effective = ActiveBackend::DX11;
    in.stockLineAfterBoot = "Direct3D11 Rendering Subsystem";
    ExpectReason(ClassifyOutcome(in), SelectionReason::None,
                 "requested==effective persistent -> none");

    in.source = RequestSource::CliOverride;
    ExpectReason(ClassifyOutcome(in), SelectionReason::CliOverride,
                 "requested==effective via cli -> cli-override");

    // Ladder fallback burned the transport: effective DX9 while requested
    // DX11 and the stock line was rewritten underneath us.
    in.effective = ActiveBackend::DX9;
    in.stockLineAfterBoot = "Direct3D9 Rendering Subsystem";
    ExpectReason(ClassifyOutcome(in), SelectionReason::BackendUnavailable,
                 "fallback with burned line -> backend-unavailable");

    // Mismatch without a burned line should NOT be reported as unavailable.
    in.stockLineAfterBoot = "Direct3D11 Rendering Subsystem";
    ExpectReason(ClassifyOutcome(in), SelectionReason::UnresolvedMismatch,
                 "mismatch with intact line -> unresolved-mismatch");

    // Device-init failure signature: process died before identification.
    in = {};
    in.haveRequest = true;
    in.requested = RendererBackend::DX11;
    in.backendIdentified = false;
    ExpectReason(ClassifyOutcome(in), SelectionReason::NoEstablishment,
                 "no establishment -> no-establishment");
}

void TestReasonNames()
{
    std::printf("TestReasonNames\n");
    ExpectStr(ReasonName(SelectionReason::None), "none", "none name");
    ExpectStr(ReasonName(SelectionReason::CliOverride), "cli-override", "cli name");
    ExpectStr(ReasonName(SelectionReason::BackendUnavailable), "backend-unavailable",
              "unavailable name");
    ExpectStr(ReasonName(SelectionReason::UnresolvedMismatch), "unresolved-mismatch",
              "mismatch name");
    ExpectStr(ReasonName(SelectionReason::NoEstablishment), "no-establishment",
              "no-establishment name");
    ExpectStr(ReasonName(SelectionReason::Stock), "stock", "stock name");
}

void TestMinimalConfigImage()
{
    std::printf("TestMinimalConfigImage\n");
    const std::string dx11 = BuildMinimalConfigImage(
        "Direct3D11 Rendering Subsystem");
    ExpectStr(dx11, "Render System=Direct3D11 Rendering Subsystem\r\n",
              "minimal dx11 image");

    // Stock's own parser accepts this image: the key extracts cleanly.
    ExpectStr(ExtractStockRenderSystemValue(dx11),
              "Direct3D11 Rendering Subsystem", "minimal image round-trips");

    // And a second transport pass on the image is idempotent.
    std::string again = dx11;
    Check(ApplyTransportToConfigImage(again,
                                      "Direct3D9 Rendering Subsystem"),
          "minimal image is rewritable");
    ExpectStr(again, "Render System=Direct3D9 Rendering Subsystem\r\n",
              "rewritten minimal image");

    ExpectStr(BuildMinimalConfigImage(""), "", "empty subsystem refused");
}

void TestTransportTempFileName()
{
    std::printf("TestTransportTempFileName\n");
    const std::string a = MakeTransportTempFileName(1234u);
    ExpectStr(a, "Ogre.cfg.openshim-1234.tmp", "pid 1234 format");
    Check(MakeTransportTempFileName(0u) == "Ogre.cfg.openshim-0.tmp",
          "pid 0 format");
    Check(MakeTransportTempFileName(4294967295u) ==
              "Ogre.cfg.openshim-4294967295.tmp",
          "max pid format");
    // Distinct processes must never share a temp file.
    Check(MakeTransportTempFileName(1u) != MakeTransportTempFileName(2u),
          "distinct pids disjoint");
    Check(a.find("Ogre.cfg") == 0, "name anchored to Ogre.cfg prefix");
    Check(a.ends_with(".tmp"), "tmp suffix present");
}

void TestParseTransportEnabled()
{
    std::printf("TestParseTransportEnabled\n");
    Check(ParseTransportEnabled(""), "empty enables");
    Check(ParseTransportEnabled("1"), "1 enables");
    Check(ParseTransportEnabled("yes"), "yes enables");
    Check(ParseTransportEnabled("true"), "true enables");
    Check(ParseTransportEnabled("on"), "on enables");
    Check(ParseTransportEnabled("garbage"), "garbage enables (fail-open)");
    Check(ParseTransportEnabled(" ENABLED "), "whitespace + unknown word enables");
    Check(!ParseTransportEnabled(" FALSE "), "whitespace + case-insensitive false disables");
    Check(!ParseTransportEnabled("0"), "0 disables");
    Check(!ParseTransportEnabled("false"), "false disables");
    Check(!ParseTransportEnabled("No"), "No disables");
    Check(!ParseTransportEnabled("OFF"), "OFF disables");
    Check(!ParseTransportEnabled("\toff\t"), "surrounding tabs tolerated");
}

void TestStartupFilenameRecognition()
{
    std::printf("TestStartupFilenameRecognition\n");
    Check(IsStartupConfigFilename("Ogre.cfg"), "bare name");
    Check(IsStartupConfigFilename("ogre.cfg"), "case-insensitive bare");
    Check(IsStartupConfigFilename(R"(C:\Games\BZR\Ogre.cfg)"),
          "windows absolute path");
    Check(IsStartupConfigFilename("/game/root/ogre.CFG"),
          "slash path, mixed case");
    Check(!IsStartupConfigFilename("bz_resources.cfg"),
          "other config rejected");
    Check(!IsStartupConfigFilename(""), "empty rejected");
    Check(!IsStartupConfigFilename("Ogre.cfg.bak"), "suffix trap");
    Check(!IsStartupConfigFilename("myOgre.cfg"), "prefix trap");
    Check(!IsStartupConfigFilename("Ogre.cf"), "truncated rejected");
}

void TestCarryDisplayMode()
{
    std::printf("TestCarryDisplayMode\n");
    const std::string base =
        "Render System=Direct3D11 Rendering Subsystem\r\n"
        "\r\n"
        "[Direct3D9 Rendering Subsystem]\r\n"
        "Full Screen=Yes\r\n"
        "Video Mode=1920 x 1080 @ 32-bit colour\r\n"
        "\r\n"
        "[Direct3D11 Rendering Subsystem]\r\n"
        "Full Screen=No\r\n"
        "Video Mode=1024 x 768 @ 32-bit colour\r\n"
        "\r\n"
        "[OpenGL Rendering Subsystem]\r\n"
        "Full Screen=No\r\n"
        "Video Mode=1024 x 576\r\n";

    // DX9 -> DX11: both values carried, nothing else touched.
    std::string cfg = base;
    Check(CarryDisplayModeAcrossSections(cfg, "Direct3D9 Rendering Subsystem",
                                         "Direct3D11 Rendering Subsystem"),
          "dx9->dx11 carries");
    std::string expect = base;
    const size_t dx11 = expect.find("[Direct3D11");
    expect.replace(expect.find("Full Screen=No", dx11), 14, "Full Screen=Yes");
    expect.replace(expect.find("1024 x 768 @ 32-bit colour"), 26,
                   "1920 x 1080 @ 32-bit colour");
    ExpectStr(cfg, expect, "only the DX11 display values changed");

    // DX11 -> DX9 (source section after target): offsets stay valid.
    std::string back = base;
    Check(CarryDisplayModeAcrossSections(back, "Direct3D11 Rendering Subsystem",
                                         "Direct3D9 Rendering Subsystem"),
          "dx11->dx9 carries");
    Check(back.find("[Direct3D9 Rendering Subsystem]\r\nFull Screen=No\r\n"
                    "Video Mode=1024 x 768 @ 32-bit colour\r\n") != std::string::npos,
          "dx9 section took dx11 values");

    // No-ops: same section, OpenGL or empty source, already equal.
    std::string same = base;
    Check(!CarryDisplayModeAcrossSections(same, "Direct3D11 Rendering Subsystem",
                                          "Direct3D11 Rendering Subsystem"),
          "same section no-op");
    Check(!CarryDisplayModeAcrossSections(same, "OpenGL Rendering Subsystem",
                                          "Direct3D11 Rendering Subsystem"),
          "opengl source refused");
    Check(!CarryDisplayModeAcrossSections(same, "", "Direct3D11 Rendering Subsystem"),
          "empty previous refused");
    ExpectStr(same, base, "refused input untouched");
    Check(!CarryDisplayModeAcrossSections(cfg, "Direct3D9 Rendering Subsystem",
                                          "Direct3D11 Rendering Subsystem"),
          "already equal is a no-op");

    // Target section lacking the keys: nothing is added.
    std::string sparse =
        "[Direct3D9 Rendering Subsystem]\nVideo Mode=800 x 600 @ 32-bit colour\n"
        "[Direct3D11 Rendering Subsystem]\nVSync=Yes\n";
    const std::string sparseCopy = sparse;
    Check(!CarryDisplayModeAcrossSections(sparse, "Direct3D9 Rendering Subsystem",
                                          "Direct3D11 Rendering Subsystem"),
          "missing target keys not added");
    ExpectStr(sparse, sparseCopy, "sparse untouched");
}

void TestAntiAliasing()
{
    std::printf("TestAntiAliasing\n");
    namespace AA = BZROpenShim::AntiAliasing;
    Check(AA::ParseMode("") == AA::Mode::Auto && AA::ParseMode("bogus") == AA::Mode::Auto, "unknown is Auto");
    Check(AA::ParseMode(" TAA ") == AA::Mode::Taa && AA::ParseMode("msaa4") == AA::Mode::Msaa4 &&
          AA::ParseMode("Off") == AA::Mode::Off && AA::ParseMode("FXAA") == AA::Mode::Fxaa, "modes parse");
    Check(AA::MsaaSamples(AA::Mode::Auto) == -1 && AA::MsaaSamples(AA::Mode::Taa) == 0 &&
          AA::MsaaSamples(AA::Mode::Fxaa) == 0 && AA::MsaaSamples(AA::Mode::Msaa8) == 8, "sample counts");
    Check(AA::TaaEnabled(AA::Mode::Auto, true) && !AA::TaaEnabled(AA::Mode::Msaa4, true) &&
          AA::TaaEnabled(AA::Mode::Taa, false), "TAA follows the mode, Auto keeps the key");
    Check(AA::FxaaEnabled(AA::Mode::Auto, true) && !AA::FxaaEnabled(AA::Mode::Taa, true) &&
          AA::FxaaEnabled(AA::Mode::Fxaa, false), "FXAA follows the mode, Auto keeps the key");

    std::string cfg = "Render System=Direct3D11 Rendering Subsystem\r\n"
                      "[Direct3D9 Rendering Subsystem]\r\nFSAA=0\r\n"
                      "[Direct3D11 Rendering Subsystem]\r\nFSAA=4\r\nVSync=Yes\r\n";
    VSyncApplyResult r = ApplyFsaaToConfigImage(cfg, 0);
    Check(r.accepted && r.found == 2 && r.changed == 1, "FSAA 0: one line changes");
    ExpectStr(cfg, "Render System=Direct3D11 Rendering Subsystem\r\n"
                   "[Direct3D9 Rendering Subsystem]\r\nFSAA=0\r\n"
                   "[Direct3D11 Rendering Subsystem]\r\nFSAA=0\r\nVSync=Yes\r\n", "FSAA rewritten, rest kept");
    r = ApplyFsaaToConfigImage(cfg, 8);
    Check(r.changed == 2 && cfg.find("FSAA=8\r\n[Direct3D11") != std::string::npos, "FSAA 8 in every section");
    r = ApplyFsaaToConfigImage(cfg, 0, "Direct3D11 Rendering Subsystem");
    Check(r.found == 1 && r.changed == 1 && cfg.find("Subsystem]\r\nFSAA=8\r\n[Direct3D11") != std::string::npos,
          "FXAA/TAA clear only the Direct3D11 section");
    Check(AA::MsaaClearOnlyForDx11Enhanced(AA::Mode::Taa) && !AA::MsaaClearOnlyForDx11Enhanced(AA::Mode::Off),
          "only FXAA/TAA are profile-limited");
}

void TestVSyncPreference()
{
    std::printf("TestVSyncPreference\n");
    const auto expect = [](std::string_view text, VSyncPreference expected,
                           const char* what)
    {
        if (ParseVSyncPreference(text) != expected)
        {
            OpenShimTest::Fail("vsync preference: %s", what);
        }
    };
    expect("1", VSyncPreference::On, "1 is on");
    expect(" On ", VSyncPreference::On, "on with spaces");
    expect("YES", VSyncPreference::On, "yes");
    expect("true", VSyncPreference::On, "true");
    expect("Enabled", VSyncPreference::On, "enabled");
    expect("disabled", VSyncPreference::Off, "disabled");
    expect("0", VSyncPreference::Off, "0 is off");
    expect("off\r\n", VSyncPreference::Off, "off with eol");
    expect("No", VSyncPreference::Off, "no");
    expect("FALSE", VSyncPreference::Off, "false");
    // Anything else leaves Ogre.cfg alone: a typo must not switch VSync.
    expect("", VSyncPreference::Unset, "empty");
    expect("2", VSyncPreference::Unset, "2");
    expect("adaptive", VSyncPreference::Unset, "unknown word");
    expect("10", VSyncPreference::Unset, "10 is not 1");
}

void TestVSyncImage()
{
    std::printf("TestVSyncImage\n");
    // A stock-shaped file: both Direct3D sections carry the key, and the
    // neighbouring "VSync Interval" key must survive untouched.
    const std::string stock =
        "Render System=Direct3D11 Rendering Subsystem\r\n"
        "\r\n"
        "[Direct3D11 Rendering Subsystem]\r\n"
        "Full Screen=No\r\n"
        "VSync=Yes\r\n"
        "VSync Interval=1\r\n"
        "Video Mode=1920 x 1080\r\n"
        "\r\n"
        "[Direct3D9 Rendering Subsystem]\r\n"
        "Full Screen=No\r\n"
        "VSync=Yes\r\n"
        "VSync Interval=1\r\n"
        "Video Mode=1920 x 1080 @ 32-bit colour\r\n";

    std::string off = stock;
    VSyncApplyResult r = ApplyVSyncToConfigImage(off, false);
    Check(r.accepted && r.found == 2 && r.changed == 2, "vsync off rewrites both sections");
    ExpectStr(off,
              "Render System=Direct3D11 Rendering Subsystem\r\n"
              "\r\n"
              "[Direct3D11 Rendering Subsystem]\r\n"
              "Full Screen=No\r\n"
              "VSync=No\r\n"
              "VSync Interval=1\r\n"
              "Video Mode=1920 x 1080\r\n"
              "\r\n"
              "[Direct3D9 Rendering Subsystem]\r\n"
              "Full Screen=No\r\n"
              "VSync=No\r\n"
              "VSync Interval=1\r\n"
              "Video Mode=1920 x 1080 @ 32-bit colour\r\n",
              "vsync off changes only the two value spans");

    // Applying the same preference again is a no-op the caller can skip
    // writing for.
    const std::string offCopy = off;
    r = ApplyVSyncToConfigImage(off, false);
    Check(r.accepted && r.found == 2 && r.changed == 0, "vsync off is idempotent");
    ExpectStr(off, offCopy, "idempotent apply leaves bytes alone");

    // And back: the round trip restores the stock image byte for byte.
    r = ApplyVSyncToConfigImage(off, true);
    Check(r.accepted && r.found == 2 && r.changed == 2, "vsync on rewrites both sections");
    ExpectStr(off, stock, "round trip restores the stock image");

    // Mixed state (the player switched renderer between boots), LF endings,
    // odd case and spacing, no trailing newline.
    std::string mixed =
        "Render System=Direct3D9 Rendering Subsystem\n"
        "[Direct3D9 Rendering Subsystem]\n"
        "  vsync = yes\n"
        "[Direct3D11 Rendering Subsystem]\n"
        "VSync=No";
    r = ApplyVSyncToConfigImage(mixed, false);
    Check(r.accepted && r.found == 2 && r.changed == 1, "only the differing line changes");
    ExpectStr(mixed,
              "Render System=Direct3D9 Rendering Subsystem\n"
              "[Direct3D9 Rendering Subsystem]\n"
              "  vsync =No\n"
              "[Direct3D11 Rendering Subsystem]\n"
              "VSync=No",
              "mixed image keeps LF endings and the last line");

    // The key outside a render-system section is somebody else's.
    std::string foreign =
        "VSync=Yes\n"
        "[Some Other Section]\n"
        "VSync=Yes\n"
        "[OpenGL Rendering Subsystem]\n"
        "VSync=Yes\n";
    r = ApplyVSyncToConfigImage(foreign, false);
    Check(r.accepted && r.found == 1 && r.changed == 1, "only render-system sections count");
    ExpectStr(foreign,
              "VSync=Yes\n"
              "[Some Other Section]\n"
              "VSync=Yes\n"
              "[OpenGL Rendering Subsystem]\n"
              "VSync=No\n",
              "top-level and foreign-section keys untouched");

    // A section without the key gets nothing added.
    std::string sparse =
        "[Direct3D9 Rendering Subsystem]\r\nFull Screen=No\r\nVSync Interval=1\r\n";
    const std::string sparseCopy = sparse;
    r = ApplyVSyncToConfigImage(sparse, false);
    Check(r.accepted && r.found == 0 && r.changed == 0, "missing key is not added");
    ExpectStr(sparse, sparseCopy, "sparse image untouched");

    // Refuse-to-touch: empty and non-ASCII images.
    std::string empty;
    r = ApplyVSyncToConfigImage(empty, false);
    Check(!r.accepted && r.changed == 0 && empty.empty(), "empty image refused");
    std::string utf8 = "[Direct3D9 Rendering Subsystem]\nVSync=Yes\nName=\xC3\xA9\n";
    const std::string utf8Copy = utf8;
    r = ApplyVSyncToConfigImage(utf8, false);
    Check(!r.accepted && r.changed == 0, "non-ASCII image refused");
    ExpectStr(utf8, utf8Copy, "refused image untouched");
    std::string nul = "[Direct3D9 Rendering Subsystem]\nVSync=Yes\n"s + '\0';
    const std::string nulCopy = nul;
    r = ApplyVSyncToConfigImage(nul, false);
    Check(!r.accepted, "image with NUL refused");
    Check(nul == nulCopy, "NUL image untouched");
}

int main()
{
    std::printf("backend_selection_tests\n");
    TestTokenClassification();
    TestCommandLineScan();
    TestBootRequestResolution();
    TestSubsystemNames();
    TestTransportImage();
    TestCarryDisplayMode();
    TestOutcomeClassification();
    TestReasonNames();
    TestMinimalConfigImage();
    TestTransportTempFileName();
    TestParseTransportEnabled();
    TestStartupFilenameRecognition();
    TestVSyncPreference();
    TestAntiAliasing();
    TestVSyncImage();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("FAILED: %d assertion(s)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("all backend selection tests passed\n");
    return 0;
}
