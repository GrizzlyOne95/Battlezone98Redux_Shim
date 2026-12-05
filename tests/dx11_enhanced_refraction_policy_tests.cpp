// dx11_enhanced_refraction_policy_tests.cpp
//
// Pins the decisions in include/dx11_enhanced_refraction_policy.h: the
// special flag decode, the never-reveal-enemies visibility rule, and the
// screen projection/cull of a unit's bounding sphere.

#include "dx11_enhanced_refraction_policy.h"

#include <cmath>
#include <cstdint>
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

        const std::uint32_t cloak = kImageRefractActiveBits;
        const std::uint32_t red = kRadarDamperActiveBits;
        Check(ShouldDraw(SpecialKind::Cloak, cloak, false, true, true, true), "friendly cloak, single player");
        Check(ShouldDraw(SpecialKind::Cloak, cloak, false, true, false, true), "friendly cloak, multiplayer");
        Check(!ShouldDraw(SpecialKind::Cloak, cloak, false, false, true, true), "enemy cloak never shows, single player");
        Check(!ShouldDraw(SpecialKind::Cloak, cloak, false, false, false, true), "enemy cloak never shows, multiplayer");
        Check(ShouldDraw(SpecialKind::RedField, red, false, false, true, true), "enemy RED Field shows in single player");
        Check(!ShouldDraw(SpecialKind::RedField, red, false, false, false, true), "enemy RED Field hidden in multiplayer");
        Check(ShouldDraw(SpecialKind::RedField, red, false, true, false, true), "friendly RED Field, multiplayer");
        Check(!ShouldDraw(SpecialKind::Cloak, cloak, true, true, true, true), "own craft skipped (cloak)");
        Check(!ShouldDraw(SpecialKind::RedField, red, true, true, true, true), "own craft skipped (RED Field)");
        Check(!ShouldDraw(SpecialKind::None, 0u, false, true, true, true), "no special, nothing drawn");

        // No depth test: friendly only, so nothing shows through terrain.
        Check(!ShouldDraw(SpecialKind::RedField, red, false, false, true, false),
              "enemy RED Field skipped without a depth test, single player");
        Check(ShouldDraw(SpecialKind::RedField, red, false, true, true, false), "friendly RED Field without depth test");
        Check(ShouldDraw(SpecialKind::Cloak, cloak, false, true, false, false), "friendly cloak without depth test");

        // Any cloak bit on a non-friendly unit vetoes every kind.
        Check(!ShouldDraw(SpecialKind::RedField, red | 0x400u, false, false, true, true),
              "enemy RED Field with the 0x400 hide bit never shows");
        Check(!ShouldDraw(SpecialKind::RedField, red | 0x40000000u, false, false, true, true),
              "enemy RED Field with the cloak-active bit never shows");
        Check(ShouldDraw(SpecialKind::RedField, red | 0x400u, false, true, true, true),
              "friendly RED Field with a cloak bit still shows");
        Check(BubbleScale(SpecialKind::RedField) > BubbleScale(SpecialKind::Cloak), "RED bubble is wider");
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

int main()
{
    Decode();
    Visibility();
    Fade();
    Projection();
    return OpenShimTest::ExitCode();
}
