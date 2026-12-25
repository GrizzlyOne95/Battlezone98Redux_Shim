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
#include <unordered_map>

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

    // The ball leans as the craft turns and settles back, as in the film.
    struct Ball { float roll = 0, pitch = 0; };
    constexpr float kBallLimit = 0.19f;     // about 11 degrees
    constexpr float kBallPerRate = 0.16f;   // lean per rad/s of turn
    constexpr float kBallSettle = 4.0f;     // per second

    inline void StepBall(Ball& ball, float yawRate, float pitchRate, float dt) noexcept
    {
        if (!(dt > 0) || !std::isfinite(yawRate) || !std::isfinite(pitchRate)) return;
        const float k = 1.0f - std::exp(-kBallSettle * std::min(dt, 0.25f));
        ball.roll += (std::clamp(yawRate * kBallPerRate, -kBallLimit, kBallLimit) - ball.roll) * k;
        ball.pitch += (std::clamp(pitchRate * kBallPerRate, -kBallLimit, kBallLimit) - ball.pitch) * k;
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

    // Visibility flags of the stock cockpit parts hidden by the dash. Only
    // objects found attached right now are ever acted on; an address here is
    // a key, never followed.
    class HiddenParts
    {
    public:
        // True when the part must be hidden now.
        bool Hide(const void* part, uint32_t flags)
        {
            if (flags == 0) return false;
            m_flags[part] = flags;
            return true;
        }
        // The flags to put back, or 0 to leave the part alone.
        uint32_t Restore(const void* part, uint32_t flags)
        {
            const auto it = m_flags.find(part);
            if (it == m_flags.end()) return 0;
            const uint32_t saved = flags == 0 ? it->second : 0;
            m_flags.erase(it);
            return saved;
        }
        bool Empty() const { return m_flags.empty(); }
        void Clear() { m_flags.clear(); }
    private:
        std::unordered_map<const void*, uint32_t> m_flags;
    };
}
