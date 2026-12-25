#pragma once
// intro_cockpit_policy.h
// Pure rules for the intro film cockpit (intro_cockpit.cpp). No Windows or
// Ogre calls, so tests/intro_cockpit_policy_tests.cpp can exercise them.
//
// The dash was built from the film's own picture: a point at film pixel (u, v)
// is seen at that place on screen, with 317.5 film pixels to half the screen
// height and (445, 342.5) at the centre (the shader keeps that field of view
// whatever the player's is).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_set>

namespace BZROpenShim::IntroCockpitPolicy
{
    constexpr double kFilmHalfHeight = 317.5, kFilmCentreU = 445.0, kFilmCentreV = 342.5;
    constexpr double kDishU = 147.0, kDishV = 552.0, kDishRadius = 126.0;

    struct RadarPlace { int x = 0, y = 0, radius = 0; };

    // The dish's place in a width x height picture. radius 0: no picture yet.
    inline RadarPlace DishOnScreen(int width, int height) noexcept
    {
        if (width <= 0 || height <= 0) return {};
        const double scale = height * 0.5 / kFilmHalfHeight;
        return { static_cast<int>(std::lround(width * 0.5 + (kDishU - kFilmCentreU) * scale)),
                 static_cast<int>(std::lround(height * 0.5 + (kDishV - kFilmCentreV) * scale)),
                 static_cast<int>(std::lround(kDishRadius * scale)) };
    }

    inline float Fraction(float value, float maximum) noexcept
    {
        if (!std::isfinite(value) || !std::isfinite(maximum) || maximum <= 0) return 0.0f;
        return std::clamp(value / maximum, 0.0f, 1.0f);
    }

    // Like a track ball, the ball rolls the way the craft goes: ahead, to the
    // side and into a turn. It also gives a little on a slope, and settles
    // back. A driving hovercraft dips its nose about 0.1, so the speed term
    // must stay the larger one or the two cancel.
    // Mesh axes: x left, y up, z ahead, so a positive roll takes the top to
    // the right and a positive pitch takes it ahead.
    struct Motion { float yawRate = 0, pitchRate = 0, upLeft = 0, upAhead = 0, speedLeft = 0, speedAhead = 0; };
    struct Ball { float roll = 0, pitch = 0; };
    constexpr float kBallLimit = 0.19f;     // about 11 degrees
    constexpr float kBallPerRate = 0.16f;   // lean per rad/s of turn
    constexpr float kBallPerSlope = 0.3f;   // share of the slope
    constexpr float kBallPerSpeed = 0.006f; // lean per m/s
    constexpr float kMaxSpeed = 150.0f;     // faster is a jump to another place
    constexpr float kBallSettle = 4.0f;     // per second

    inline void StepBall(Ball& ball, const Motion& m, float dt) noexcept
    {
        const bool placed = std::hypot(m.speedLeft, m.speedAhead) > kMaxSpeed;
        const float roll = -m.yawRate * kBallPerRate - m.upLeft * kBallPerSlope - (placed ? 0 : m.speedLeft * kBallPerSpeed);
        const float pitch = m.pitchRate * kBallPerRate + m.upAhead * kBallPerSlope + (placed ? 0 : m.speedAhead * kBallPerSpeed);
        if (!(dt > 0) || !std::isfinite(roll) || !std::isfinite(pitch)) return;
        const float k = 1.0f - std::exp(-kBallSettle * std::min(dt, 0.25f));
        ball.roll += (std::clamp(roll, -kBallLimit, kBallLimit) - ball.roll) * k;
        ball.pitch += (std::clamp(pitch, -kBallLimit, kBallLimit) - ball.pitch) * k;
    }

    // Small turns about the mesh's ahead (z) and side (x) axes, x y z w.
    inline void BallQuaternion(const Ball& ball, float out[4]) noexcept
    {
        const float x = std::sin(ball.pitch * 0.5f), z = std::sin(ball.roll * 0.5f);
        out[0] = x; out[1] = 0; out[2] = z;
        out[3] = std::sqrt(std::max(0.0f, 1.0f - x * x - z * z));
    }

    // Turn rates (about x and y, rad/s) between two w x y z orientations.
    inline void TurnRates(const float from[4], const float to[4], float dt, float& pitchRate, float& yawRate) noexcept
    {
        pitchRate = yawRate = 0;
        if (!(dt > 0)) return;
        const float w = from[0] * to[0] + from[1] * to[1] + from[2] * to[2] + from[3] * to[3];
        const float x = from[0] * to[1] - from[1] * to[0] - from[2] * to[3] + from[3] * to[2];
        const float y = from[0] * to[2] + from[1] * to[3] - from[2] * to[0] - from[3] * to[1];
        const float s = (w < 0 ? -2.0f : 2.0f) / dt;
        pitchRate = x * s; yawRate = y * s;
    }

    // A world direction seen from a craft with this w x y z orientation.
    inline void IntoCraft(const float turn[4], const float world[3], float out[3]) noexcept
    {
        const float w = turn[0], x = -turn[1], y = -turn[2], z = -turn[3];
        const float tx = 2 * (y * world[2] - z * world[1]), ty = 2 * (z * world[0] - x * world[2]), tz = 2 * (x * world[1] - y * world[0]);
        out[0] = world[0] + w * tx + y * tz - z * ty;
        out[1] = world[1] + w * ty + z * tx - x * tz;
        out[2] = world[2] + w * tz + x * ty - y * tx;
    }

    // Stock cockpit submeshes hidden by the dash. Only those found attached
    // right now are ever acted on; an address here is a key, never followed.
    class HiddenParts
    {
    public:
        // True when the part must be hidden now.
        bool Hide(const void* part, bool visible) { return visible && (m_parts.insert(part), true); }
        // True when it is ours to show again.
        bool Restore(const void* part, bool visible) { return m_parts.erase(part) && !visible; }
        bool Empty() const { return m_parts.empty(); }
        void Clear() { m_parts.clear(); }
    private:
        std::unordered_set<const void*> m_parts;
    };
}
