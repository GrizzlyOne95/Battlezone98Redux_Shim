#include "pilot_fp_motion_policy.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace Motion = BZROpenShim::PilotFpMotionPolicy;

static void Require(bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::abort();
    }
}

int main()
{
    // Parsing: exact counts, bounds, junk.
    Require(Motion::ParseKick("0.03 0.006 2.5 0.8 1.5").has_value(), "kick");
    Require(Motion::ParseKick(" 0.03, 0.006, 2.5, 0.8, 1.5 ").has_value(), "kick with commas");
    for (const char* bad : { "", "0.03", "0.03 0 2 1", "0.03 0 2 1 1 1", "0.03 0 2 1 x", "0.03 0 2 1 1x", "9 0 2 1 1", "0 0 90 0 0", "nan 0 0 0 0" })
        Require(!Motion::ParseKick(bad), bad);
    Require(Motion::ParseKick("\"0.03 0.006 2.5 0.8 1.5\"") && Motion::ParseBone("\"fp_proc\"") == "fp_proc" &&
        Motion::ParseVec3(" \"0 -0.05 0\" ", 0.5f) && Motion::ParseKickSpeed("\"20\"") == 20.0f, "quoted values");
    Require(!Motion::ParseBone("\"") && !Motion::ParseBone("\"\""), "bad quotes");
    Require(Motion::ParseVec3("0 -0.05 0", 0.5f)->y == -0.05f, "vec3");
    Require(!Motion::ParseVec3("0 -0.9 0", 0.5f), "vec3 bound");
    Require(Motion::ParseKickSpeed("20") == 20.0f && !Motion::ParseKickSpeed("1") && !Motion::ParseKickSpeed("200"), "speed");
    Require(Motion::ParseBone(" fp_proc ") == "fp_proc" && !Motion::ParseBone("") && !Motion::ParseBone("a b"), "bone");

    Require(Motion::IsMoving(0, true, 3, 0) && !Motion::IsMoving(1, true, 3, 0) && !Motion::IsMoving(0, false, 3, 0) &&
        !Motion::IsMoving(0, true, 0.2f, 0.2f), "moving");

    Motion::Config cfg;
    cfg.bone = "fp_proc";
    cfg.moveOffset = { 0, -0.05f, 0 };
    cfg.kicks[1] = Motion::Kick{ 0.03f, 0.006f, 2.5f, 1.0f, 2.0f, 26.0f };

    // Every shot: near its authored size, a different side pull each time,
    // then still again. Same at 60 and 144 fps.
    for (const float dt : { 1.0f / 60, 1.0f / 144 })
    {
        Motion::Controller c;
        Motion::TickInput in; in.dt = dt; in.owner = 7; in.slot = 1;
        c.Tick(in, cfg);
        Require(c.AtRest(), "starts at rest");
        std::vector<float> yaws;
        for (int shot = 0; shot < 40; ++shot)
        {
            in.shotFired = true;
            float back = 0, pitch = 0, yaw = 0;
            for (float t = 0; t < 1.5f; t += dt)
            {
                const auto pose = c.Tick(in, cfg);
                in.shotFired = false;
                back = (std::min)(back, pose.offset.z);
                pitch = (std::max)(pitch, pose.rotation.x);
                if (std::fabs(pose.rotation.y) > std::fabs(yaw)) yaw = pose.rotation.y;
            }
            Require(back < -0.022f && back > -0.038f, "back kick size");
            Require(pitch > 1.6f && pitch < 3.4f, "muzzle rise size");
            Require(std::fabs(yaw) <= 1.05f, "side pull size");
            Require(c.AtRest(), "settles");
            if (!yaws.empty()) Require(std::fabs(yaw - yaws.back()) > 0.3f, "side pull repeated");
            yaws.push_back(yaw);
        }
    }

    // Rapid fire stays bounded; a slot without kickMotion does nothing.
    {
        Motion::Controller c;
        Motion::TickInput in; in.dt = 1.0f / 60; in.owner = 7; in.slot = 1; in.shotFired = true;
        for (int i = 0; i < 600; ++i)
        {
            const auto pose = c.Tick(in, cfg);
            Require(std::isfinite(pose.offset.z) && std::fabs(pose.offset.z) <= Motion::kPoseOffsetLimit &&
                std::fabs(pose.rotation.x) <= Motion::kPoseDegreesLimit, "rapid fire bound");
        }
        c.Reset(); in.slot = 0; c.Tick(in, cfg);
        Require(c.AtRest(), "unconfigured slot kicked");
        in.slot = -1; c.Tick(in, cfg);
        Require(c.AtRest(), "no slot kicked");
    }

    // Moving eases the carry down with no jump or overshoot, and back up.
    {
        Motion::Controller c;
        Motion::TickInput in; in.dt = 1.0f / 60; in.owner = 7; in.slot = 1; in.moving = true;
        float last = 0;
        for (int i = 0; i < 60; ++i)
        {
            const float y = c.Tick(in, cfg).offset.y;
            Require(y <= last + 1e-6f && last - y < 0.006f && y >= -0.0501f, "lowering not smooth");
            last = y;
        }
        Require(last < -0.049f && !c.AtRest(), "did not reach the lowered carry");
        in.moving = false;
        for (int i = 0; i < 90; ++i) last = c.Tick(in, cfg).offset.y;
        Require(std::fabs(last) < 1e-4f && c.AtRest(), "did not come back up");
        in.moving = true; for (int i = 0; i < 30; ++i) c.Tick(in, cfg);
        in.owner = 8; in.moving = false;
        Require(c.Tick(in, cfg).offset.y == 0 && c.AtRest(), "new pilot inherited motion");
        in.dt = NAN; in.shotFired = true;
        Require(std::isfinite(c.Tick(in, cfg).offset.z), "bad dt");
    }

    // Muzzle up turns +Z toward +Y; the result is a unit quaternion.
    {
        Motion::Pose pose; pose.rotation = { 10, 0, 0 };
        const auto q = pose.Orientation();
        const float forwardY = 2 * (q.y * q.z - q.w * q.x);
        Require(forwardY > 0.17f && forwardY < 0.18f, "pitch sign");
        pose.rotation = { 5, -7, 12 };
        const auto n = pose.Orientation();
        Require(std::fabs(n.w * n.w + n.x * n.x + n.y * n.y + n.z * n.z - 1) < 1e-5f, "unit");
    }

    std::printf("pilot_fp_motion_policy_tests: all checks passed\n");
    return 0;
}
