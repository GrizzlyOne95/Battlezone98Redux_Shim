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
    constexpr double kDishU = 147.0, kDishV = 554.0, kDishRadius = 135.0, kDishHalfHeight = 84.0;    // the film's is 126 at v 552; ours is larger, for a larger radar

    // The view key's mode (CurrentViewMode, 1 = cockpit) stays put while a
    // mission script runs the camera; only the camera's own view
    // (View_Record.Current_View, 0 = cockpit, 5 = scripted) changes then. The
    // camera reads 0 with the cockpit switched off too, so both must agree.
    constexpr int kCockpitKeyMode = 1, kCockpitCamera = 0;
    constexpr bool InCockpitView(int keyMode, int camera) noexcept
    {
        return keyMode == kCockpitKeyMode && camera == kCockpitCamera;
    }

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

    // On-screen messages end here, above the brow and its wiring, so they do
    // not cover the dash's screen.
    constexpr double kNoticeBottomV = 473.0;
    inline int NoticeBottomOnScreen(int height) noexcept
    {
        if (height <= 0) return 0;
        return static_cast<int>(std::lround(height * 0.5 + (kNoticeBottomV - kFilmCentreV) * height * 0.5 / kFilmHalfHeight));
    }

    // The weapon list sits between the right pod's four rings, as in the 1998
    // beta: its left edge, and the middle of its rows' top edges.
    constexpr double kListU = 669.7, kListV = 518.7;
    struct ListPlace { int left = 0, middle = 0; };
    inline ListPlace ListOnScreen(int width, int height) noexcept
    {
        const double scale = height * 0.5 / kFilmHalfHeight;
        return { static_cast<int>(std::lround(width * 0.5 + (kListU - kFilmCentreU) * scale)),
                 static_cast<int>(std::lround(height * 0.5 + (kListV - kFilmCentreV) * scale)) };
    }

    // Where the game put the list, from the frame before: any number of
    // weapons and any interface scale ends up in the same place.
    struct ListBounds
    {
        int left = 0, top = 0, bottom = 0;
        bool any = false;
        void Add(int x, int y) noexcept
        {
            left = any ? (std::min)(left, x) : x;
            top = any ? (std::min)(top, y) : y;
            bottom = any ? (std::max)(bottom, y) : y;
            any = true;
        }
    };
    struct WeaponList { ListBounds last, now; };
    inline void NextListFrame(WeaponList& list) noexcept
    {
        if (list.now.any) list.last = list.now;
        list.now = {};
    }
    inline void PlaceRow(WeaponList& list, const ListPlace* place, int& x, int& y) noexcept
    {
        list.now.Add(x, y);
        if (!place || !list.last.any) return;
        x += place->left - list.last.left;
        y += place->middle - (list.last.top + list.last.bottom) / 2;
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

    // Heavy damage breaks the radar up, timed like the film's at 87 s: static,
    // the radar for a moment, static again, twice over. `held` is the hull a
    // hit is measured from; it sinks slowly, so light fire never adds up.
    constexpr float kHeavyHit = 0.12f;      // of the full hull
    constexpr float kHeldPerSecond = 0.05f;
    constexpr float kStaticLength = 1.6f, kStaticRest = 4.0f;
    struct Static { const void* craft = nullptr; float held = 0, time = -1; };

    inline void StepStatic(Static& s, const void* craft, float hull, float dt) noexcept
    {
        if (craft != s.craft || !std::isfinite(hull)) { s = {craft, std::isfinite(hull) ? hull : 0.0f, -1}; return; }
        if (!(dt > 0)) return;
        if (s.time >= 0)
        {
            s.time += dt; s.held = hull;
            if (s.time > kStaticLength + kStaticRest) s.time = -1;
            return;
        }
        s.held = std::max(hull, s.held - kHeldPerSecond * dt);
        if (s.held - hull >= kHeavyHit) { s.time = 0; s.held = hull; }
    }

    // 0 clear, 0.5 mixed with the radar, 1 only static (the radar is gone).
    inline float StaticLevel(const Static& s) noexcept
    {
        const float t = s.time;
        if (t < 0 || t >= kStaticLength || (t >= 0.33f && t < 0.47f) || (t >= 0.735f && t < 0.86f)) return 0;
        return t < 0.07f || t >= 1.53f ? 0.5f : 1.0f;
    }

    // Warning lights: on below `low`, off again above `low` + 0.05. A craft
    // without that gauge (no ammo of its own) has nothing to warn about.
    constexpr float kLowHull = 0.25f, kLowAmmo = 0.15f;
    inline bool Warn(bool on, float value, float maximum, float low) noexcept
    {
        return std::isfinite(maximum) && maximum > 0 && Fraction(value, maximum) < low + (on ? 0.05f : 0.0f);
    }

    // Heading, clockwise from north, from north as the craft sees it.
    inline float Heading(float northRight, float northAhead) noexcept
    {
        const float h = -std::atan2(northRight, northAhead);
        return std::isfinite(h) ? h : 0.0f;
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
