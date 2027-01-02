#include "person_velocity_clamp.h"
#include "test_check.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace BZROpenShim::PersonVelocityClamp;
using OpenShimTest::Check;

namespace
{
    bool Near(float a, float b, float eps = 1e-3f)
    {
        return std::fabs(a - b) <= eps;
    }
}

int main()
{
    // 1. Normal speeds at or below 1000 m/s stay untouched.
    {
        float v[3] = { 6.0f, -8.0f, 0.0f };
        float speed = 10.0f;
        float invSpeed = 0.1f;
        const Result r = ClampVelocity(v, speed, invSpeed);
        Check(r.action == Action::None && !r.modified, "normal pilot velocity untouched");
        Check(v[0] == 6.0f && v[1] == -8.0f && v[2] == 0.0f, "components unchanged");
        Check(speed == 10.0f && invSpeed == 0.1f, "speed and invSpeed unchanged");
    }
    {
        float v[3] = { 1000.0f, 0.0f, 0.0f };
        float speed = 1000.0f;
        float invSpeed = 0.001f;
        const Result r = ClampVelocity(v, speed, invSpeed);
        Check(r.action == Action::None && !r.modified, "exact 1000 m/s boundary untouched");
    }

    // 2. Speed above 1000 m/s is reduced to 1000 m/s in the same direction.
    {
        float v[3] = { 3000.0f, -4000.0f, 0.0f };
        float speed = 5000.0f;
        float invSpeed = 0.0002f;
        const Result r = ClampVelocity(v, speed, invSpeed);
        Check(r.action == Action::ClampedSpeed && r.modified, "5000 m/s clamped");
        Check(Near(static_cast<float>(r.originalSpeed), 5000.0f, 1.0f), "original speed reported");
        Check(Near(v[0], 600.0f) && Near(v[1], -800.0f) && Near(v[2], 0.0f), "direction preserved at 1000 m/s");
        Check(speed == 1000.0f && Near(invSpeed, 0.001f, 1e-6f), "speed and invSpeed updated to cap");
    }

    // 3. Huge finite floats (up to FLT_MAX, where float vx*vx overflows) clamp cleanly in double.
    {
        float v[3] = { 1e30f, -1e30f, 0.0f };
        float speed = 1e30f;
        float invSpeed = 1e-30f;
        const Result r = ClampVelocity(v, speed, invSpeed);
        Check(r.action == Action::ClampedSpeed && r.modified, "1e30 m/s clamps cleanly without Inf overflow");
        Check(std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]), "clamped huge velocity is finite");
        Check(Near(v[0], 707.1068f, 0.01f) && Near(v[1], -707.1068f, 0.01f), "huge velocity direction preserved");
        Check(speed == 1000.0f, "huge velocity speed capped to 1000");

        const float fmax = std::numeric_limits<float>::max();
        float vmax[3] = { fmax, fmax, fmax };
        float smax = fmax, ismax = 0.0f;
        const Result rmax = ClampVelocity(vmax, smax, ismax);
        Check(rmax.action == Action::ClampedSpeed && rmax.modified, "FLT_MAX vector clamps cleanly");
        Check(std::isfinite(vmax[0]) && std::isfinite(vmax[1]) && std::isfinite(vmax[2]), "clamped FLT_MAX is finite");
        Check(Near(vmax[0], 577.3503f, 0.05f), "FLT_MAX diagonal clamped to 1000/sqrt(3)");
        Check(smax == 1000.0f && Near(ismax, 0.001f, 1e-6f), "FLT_MAX speed/invSpeed capped");
    }

    // 3b. Stale cached speed/invSpeed repair and subnormal velocity safety.
    {
        const float inf = std::numeric_limits<float>::infinity();

        float vStale[3] = { 3.0f, 4.0f, 0.0f };
        float sStale = 5000.0f, isStale = 0.0002f;
        const Result rStale = ClampVelocity(vStale, sStale, isStale);
        Check(rStale.action == Action::None && rStale.modified, "stale speed > maxSpeed repaired");
        Check(Near(sStale, 5.0f) && Near(isStale, 0.2f), "stale speed/invSpeed recalculated from velocity");

        float vNeg[3] = { 0.0f, 0.0f, 0.0f };
        float sNeg = -1.0f, isNeg = 1.0f;
        const Result rNeg = ClampVelocity(vNeg, sNeg, isNeg);
        Check(rNeg.action == Action::None && rNeg.modified, "negative cached speed repaired");
        Check(sNeg == 0.0f && isNeg == kZeroInvSpeed, "zero velocity gets kZeroInvSpeed");

        float vSub[3] = { 1e-40f, 0.0f, 0.0f };
        float sSub = 1e-40f, isSub = inf;
        const Result rSub = ClampVelocity(vSub, sSub, isSub);
        Check(rSub.action == Action::None && rSub.modified, "non-finite invSpeed on subnormal velocity repaired");
        Check(std::isfinite(isSub) && isSub == kZeroInvSpeed, "subnormal velocity does not overflow 1/speed to +Inf");
    }

    // 4. Non-finite velocity or speed is zeroed.
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();

        float v1[3] = { nan, 1.0f, 2.0f };
        float s1 = 10.0f, is1 = 0.1f;
        const Result r1 = ClampVelocity(v1, s1, is1);
        Check(r1.action == Action::ZeroedNonFinite && r1.modified, "NaN velocity zeroed");
        Check(v1[0] == 0.0f && v1[1] == 0.0f && v1[2] == 0.0f && s1 == 0.0f && is1 == kZeroInvSpeed,
              "NaN state reset to zero");

        float v2[3] = { 0.0f, -inf, 0.0f };
        float s2 = 10.0f, is2 = 0.1f;
        const Result r2 = ClampVelocity(v2, s2, is2);
        Check(r2.action == Action::ZeroedNonFinite && r2.modified, "-Inf velocity zeroed");
        Check(v2[1] == 0.0f && s2 == 0.0f && is2 == kZeroInvSpeed, "-Inf state reset to zero");

        float v3[3] = { 1.0f, 0.0f, 0.0f };
        float s3 = nan, is3 = 1.0f;
        const Result r3 = ClampVelocity(v3, s3, is3);
        Check(r3.action == Action::ZeroedNonFinite && r3.modified, "NaN cached speed zeroes velocity");
        Check(v3[0] == 0.0f && s3 == 0.0f && is3 == kZeroInvSpeed, "NaN speed resets motion");
    }

    // 5. High-objDrag magnet mine catch-up loop (objDrag=60, dt=0.1 => -5x per step) stays bounded.
    {
        float v[3] = { 0.18f, -0.18f, 0.0f };
        float speed = 0.25f;
        float invSpeed = 4.0f;
        bool clamped = false;
        for (int step = 0; step < 12; ++step)
        {
            // MagnetMine::Simulate: vel += -vel * objDrag * dt => vel *= -5.
            v[0] *= -5.0f;
            v[1] *= -5.0f;
            v[2] *= -5.0f;
            const Result r = ClampVelocity(v, speed, invSpeed);
            if (r.action == Action::ClampedSpeed)
                clamped = true;
            const double mag = std::sqrt(
                static_cast<double>(v[0]) * v[0] +
                static_cast<double>(v[1]) * v[1] +
                static_cast<double>(v[2]) * v[2]);
            Check(std::isfinite(mag) && mag <= 1000.01, "magnet-mine catch-up velocity stays <= 1000 m/s");
        }
        Check(clamped, "magnet-mine runaway triggered the clamp");
    }

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("person_velocity_clamp_tests FAILED (%d)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("person_velocity_clamp_tests passed\n");
    return 0;
}
