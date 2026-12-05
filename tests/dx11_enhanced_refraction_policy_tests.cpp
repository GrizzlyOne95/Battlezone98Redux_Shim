// dx11_enhanced_refraction_policy_tests.cpp
//
// Pins the decisions in include/dx11_enhanced_refraction_policy.h: the
// special flag decode, the visibility rule, the own-craft cue, and the
// screen projection/cull of a unit's bounding sphere.

#include "dx11_enhanced_refraction_policy.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::RefractionPolicy;

namespace
{
    bool Near(float a, float b, float tolerance = 1e-4f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    void Identity(float m[16])
    {
        for (int i = 0; i < 16; ++i)
            m[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    }

    // D3D-depth perspective as Ogre's getProjectionMatrixWithRSDepth builds
    // it: 90 degree vertical FOV, square aspect, near 1, far 1000.
    void Perspective(float m[16])
    {
        const float n = 1.0f;
        const float f = 1000.0f;
        for (int i = 0; i < 16; ++i)
            m[i] = 0.0f;
        m[0] = 1.0f;
        m[5] = 1.0f;
        m[10] = f / (n - f);
        m[11] = n * f / (n - f);
        m[14] = -1.0f;
    }

    void Decode()
    {
        Check(DecodeSpecial(0u) == SpecialKind::None, "no flags");
        Check(DecodeSpecial(0x40000400u) == SpecialKind::Cloak, "ImageRefract::Activate bits");
        Check(DecodeSpecial(0x40000400u | 0x8u) == SpecialKind::Cloak, "cloak with unrelated bits");
        Check(DecodeSpecial(0x40000000u) == SpecialKind::None, "half a cloak pair is not a cloak");
        Check(DecodeSpecial(0x00000400u) == SpecialKind::None, "0x400 alone (other hide reasons) is not a cloak");
        Check(DecodeSpecial(0x20000001u) == SpecialKind::RedField, "RadarDamper::Activate bits");
        Check(DecodeSpecial(0x00000001u) == SpecialKind::None, "bit 0 alone is not a RED Field");
        Check(DecodeSpecial(0x20000000u) == SpecialKind::None, "bit 29 alone is not a RED Field");
        Check(DecodeSpecial(0x60000401u) == SpecialKind::Cloak, "cloak wins when both pairs are set");
    }

    void Visibility()
    {
        Check(IsFriendly(1, 1, false), "same team");
        Check(IsFriendly(1, 2, true), "engine ally");
        Check(!IsFriendly(1, 2, false), "enemy");
        Check(!IsFriendly(1, 0, true), "neutral is never friendly");
        Check(!IsFriendly(0, 1, true), "unknown local team is never friendly");

        // ShouldDraw(kind, friendly, singlePlayer, mpGateLift, depthTested)
        const SpecialKind cloak = SpecialKind::Cloak;
        const SpecialKind red = SpecialKind::RedField;
        Check(ShouldDraw(cloak, true, true, false, true), "friendly cloak, single player");
        Check(ShouldDraw(cloak, true, false, false, true), "friendly cloak, multiplayer");
        Check(ShouldDraw(cloak, false, true, false, true), "enemy cloak shows in single player");
        Check(ShouldDraw(red, false, true, false, true), "enemy RED Field shows in single player");
        Check(!ShouldDraw(cloak, false, false, false, true), "enemy cloak hidden in multiplayer without the gate lift");
        Check(!ShouldDraw(red, false, false, false, true), "enemy RED Field hidden in multiplayer without the gate lift");
        Check(ShouldDraw(cloak, false, false, true, true), "enemy cloak shows in multiplayer with the gate lift");
        Check(ShouldDraw(red, false, false, true, true), "enemy RED Field shows in multiplayer with the gate lift");
        Check(ShouldDraw(red, true, false, false, true), "friendly RED Field, multiplayer");
        Check(!ShouldDraw(SpecialKind::None, true, true, true, true), "no special, nothing drawn");

        // No depth test: friendly only, so nothing shows through terrain.
        Check(!ShouldDraw(red, false, true, false, false), "enemy RED Field skipped without a depth test, single player");
        Check(!ShouldDraw(cloak, false, true, false, false), "enemy cloak skipped without a depth test, single player");
        Check(!ShouldDraw(cloak, false, false, true, false), "enemy cloak skipped without a depth test, gate lift");
        Check(ShouldDraw(red, true, true, false, false), "friendly RED Field without depth test");
        Check(ShouldDraw(cloak, true, false, false, false), "friendly cloak without depth test");

        // Decode still needs both bits, so the 0x400 hide bit alone (other
        // hide reasons, e.g. multiplayer flags) never lights a unit up.
        Check(DecodeSpecial(0x00000400u) == SpecialKind::None, "hide bit alone decodes to nothing");
        Check(BubbleScale(SpecialKind::RedField) > BubbleScale(SpecialKind::Cloak), "RED bubble is wider");
    }

    void OwnCraft()
    {
        Check(OwnCraftCue(SpecialKind::Cloak, 1) == OwnCraftDraw::Edge, "own cloak, cockpit view: edge cue");
        Check(OwnCraftCue(SpecialKind::RedField, 1) == OwnCraftDraw::Edge, "own RED Field, cockpit view: edge cue");
        Check(OwnCraftCue(SpecialKind::Cloak, std::nullopt) == OwnCraftDraw::Edge,
              "unreadable view mode counts as cockpit");
        Check(OwnCraftCue(SpecialKind::Cloak, 0) == OwnCraftDraw::Normal, "own cloak, external view: ellipse");
        Check(OwnCraftCue(SpecialKind::RedField, 2) == OwnCraftDraw::Normal, "own RED Field, other view: ellipse");
        Check(OwnCraftCue(SpecialKind::None, 1) == OwnCraftDraw::None, "no special, no cue in cockpit");
        Check(OwnCraftCue(SpecialKind::None, 0) == OwnCraftDraw::None, "no special, no cue outside");

        Check(ShaderKind(SpecialKind::Cloak, false) == 1.0f, "cloak ellipse shader kind");
        Check(ShaderKind(SpecialKind::RedField, false) == 2.0f, "RED ellipse shader kind");
        Check(ShaderKind(SpecialKind::Cloak, true) == kShaderSelfCloakEdge, "own cloak edge shader kind");
        Check(ShaderKind(SpecialKind::RedField, true) == kShaderSelfRedEdge, "own RED edge shader kind");
    }

    void Fade()
    {
        Check(Near(DistanceFade(0.0f, 400.0f), 1.0f), "full strength up close");
        Check(Near(DistanceFade(240.0f, 400.0f), 1.0f), "full strength at 60%");
        Check(Near(DistanceFade(320.0f, 400.0f), 0.5f), "half way through the fade");
        Check(Near(DistanceFade(400.0f, 400.0f), 0.0f), "gone at the range");
        Check(Near(DistanceFade(500.0f, 400.0f), 0.0f), "gone past the range");
        Check(Near(DistanceFade(-1.0f, 400.0f), 0.0f), "negative distance rejected");
    }

    void Projection()
    {
        float view[16];
        float proj[16];
        Identity(view);
        Perspective(proj);
        ScreenEllipse e;

        const float ahead[3] = { 0.0f, 0.0f, -20.0f };
        Check(ProjectSphere(view, proj, ahead, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "unit straight ahead");
        Check(Near(e.centerX, 0.0f) && Near(e.centerY, 0.0f), "centred");
        Check(Near(e.radiusX, 0.1f) && Near(e.radiusY, 0.1f), "radius / depth at unit focal length");
        Check(Near(e.distance, 20.0f), "distance");
        Check(Near(e.strength, 1.0f), "full strength");
        Check(e.depth > 0.0f && e.depth < 1.0f, "near-point depth inside the D3D range");

        const float right[3] = { 10.0f, 5.0f, -20.0f };
        Check(ProjectSphere(view, proj, right, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "unit right and up");
        Check(Near(e.centerX, 0.5f) && Near(e.centerY, 0.25f), "x right, y up in NDC");

        const float behind[3] = { 0.0f, 0.0f, 20.0f };
        Check(!ProjectSphere(view, proj, behind, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "behind the camera");

        const float inside[3] = { 0.0f, 0.0f, -1.5f };
        Check(!ProjectSphere(view, proj, inside, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "camera inside the bubble");

        const float far[3] = { 0.0f, 0.0f, -450.0f };
        Check(!ProjectSphere(view, proj, far, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "beyond 400 m");

        const float fading[3] = { 0.0f, 0.0f, -320.0f };
        Check(ProjectSphere(view, proj, fading, 20.0f, kMaxDistance, 1000.0f, 1000.0f, e), "inside the fade band");
        Check(Near(e.strength, 0.5f, 1e-3f), "distance fade applied");

        const float offscreen[3] = { 60.0f, 0.0f, -20.0f };
        Check(!ProjectSphere(view, proj, offscreen, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "off screen right");

        const float edge[3] = { 21.0f, 0.0f, -20.0f };
        Check(ProjectSphere(view, proj, edge, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e), "partly on screen is kept");

        const float tiny[3] = { 0.0f, 0.0f, -300.0f };
        Check(!ProjectSphere(view, proj, tiny, 0.5f, kMaxDistance, 1000.0f, 1000.0f, e), "sub-2-pixel bubble skipped");

        const float close[3] = { 0.0f, 0.0f, -4.0f };
        Check(ProjectSphere(view, proj, close, 3.0f, kMaxDistance, 1000.0f, 1000.0f, e), "large bubble kept");
        Check(Near(e.strength, 0.75f, 1e-3f), "large bubble fades with its screen size");
        Check(!ProjectSphere(view, proj, close, 3.6f, kMaxDistance, 1000.0f, 1000.0f, e),
              "camera within half a metre of the surface is culled");

        float zoomed[16];
        Perspective(zoomed);
        zoomed[0] = 2.0f;
        zoomed[5] = 2.0f;
        const float zoomClose[3] = { 0.0f, 0.0f, -4.5f };
        Check(!ProjectSphere(view, zoomed, zoomClose, 3.0f, kMaxDistance, 1000.0f, 1000.0f, e),
              "bubble filling the zoomed screen is dropped");

        Check(!ProjectSphere(view, proj, ahead, 0.0f, kMaxDistance, 1000.0f, 1000.0f, e), "zero radius");
        Check(!ProjectSphere(view, proj, ahead, 150.0f, kMaxDistance, 1000.0f, 1000.0f, e), "junk radius");
        Check(!ProjectSphere(view, proj, ahead, NAN, kMaxDistance, 1000.0f, 1000.0f, e), "NaN radius");
        Check(!ProjectSphere(view, proj, ahead, 2.0f, kMaxDistance, 0.0f, 1000.0f, e), "no viewport");

        // A translated camera: view moves the world by -cameraPosition.
        view[3] = -100.0f;
        const float moved[3] = { 100.0f, 0.0f, -20.0f };
        Check(ProjectSphere(view, proj, moved, 2.0f, kMaxDistance, 1000.0f, 1000.0f, e) && Near(e.centerX, 0.0f),
              "view translation (row-major, column vectors)");
    }
}

namespace
{
    void MeshMethod()
    {
        Check(kSceneSeamGroup == 59 && kMeshRenderQueueGroup == 59, "mesh group sits before the screen-space groups");
        Check(ChooseDrawMethod(SpecialKind::None, true, true, false) == DrawMethod::None, "no special, nothing");
        Check(ChooseDrawMethod(SpecialKind::Cloak, true, true, false) == DrawMethod::Mesh, "proven cloak uses the mesh");
        Check(ChooseDrawMethod(SpecialKind::RedField, true, true, false) == DrawMethod::Mesh, "proven RED uses the shell");
        Check(ChooseDrawMethod(SpecialKind::Cloak, false, true, false) == DrawMethod::Ellipse,
              "mesh path unavailable falls back to the ellipse");
        Check(ChooseDrawMethod(SpecialKind::RedField, true, false, false) == DrawMethod::Ellipse,
              "unproven Entity falls back to the ellipse");
        Check(ChooseDrawMethod(SpecialKind::Cloak, true, true, true) == DrawMethod::Ellipse,
              "cloak mid alpha fade keeps the ellipse (the fade edits the materials)");
        Check(ChooseDrawMethod(SpecialKind::RedField, true, true, true) == DrawMethod::Mesh,
              "the RED shell never touches the unit's materials, so a fade does not matter");

        Check(DecideMeshRecord(true, true, true, true) == MeshRecordAction::Keep, "still wanted: keep");
        Check(DecideMeshRecord(false, true, true, true) == MeshRecordAction::Restore, "decloak / RED off: restore");
        Check(DecideMeshRecord(true, false, true, true) == MeshRecordAction::Forget,
              "slot reused / Entity no longer at root+0x94: forget, never write to another unit's Entity");
        Check(DecideMeshRecord(false, false, true, true) == MeshRecordAction::Forget,
              "decloak seen on a different unit at the same address: forget");
        Check(DecideMeshRecord(true, true, false, true) == MeshRecordAction::Forget,
              "dead Entity: forget without touching");
        Check(DecideMeshRecord(false, false, false, true) == MeshRecordAction::Forget, "death: forget");
        Check(DecideMeshRecord(true, true, true, false) == MeshRecordAction::Forget,
              "SceneManager changed: forget without touching");

        Check(DrawEllipse(SpecialKind::Cloak, false), "uncovered cloak draws the ellipse");
        Check(!DrawEllipse(SpecialKind::Cloak, true), "mesh-covered cloak draws no ellipse");
        Check(!DrawEllipse(SpecialKind::RedField, true), "mesh-covered RED draws no ellipse");
        Check(!DrawEllipse(SpecialKind::None, false), "no special, no ellipse");

        Check(NextGameGroup(0, 0) == 0, "cloaked unit: the game's group 0");
        Check(NextGameGroup(0, 7) == 7, "forced unit: the game's group 7");
        Check(NextGameGroup(7, kMeshRenderQueueGroup) == 7, "a frame without a sim tick keeps the remembered group");
    }
}

int main()
{
    Decode();
    Visibility();
    OwnCraft();
    Fade();
    Projection();
    MeshMethod();
    return OpenShimTest::ExitCode();
}
