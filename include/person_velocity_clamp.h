// person_velocity_clamp.h -- pure velocity-clamp logic for Person::Simulate
// (issue #1974).
//
// Craft::Simulate (0x004AB380, GOG Redux 2.2.301, FUN_004ab380.c:131-162)
// zeroes non-finite velocity and clamps speed to 1000 m/s, but
// Person::Simulate (0x0059D340, FUN_0059d340.c) never calls Craft::Simulate
// and performs no velocity cap. High-objDrag magnet mines under network
// catch-up steps (dt = 0.1 s) or far-off-map boundary pulls can accelerate a
// pilot to millions of m/s, amplified further by Person::Simulate's quadratic
// falling air resistance (accel.y += 0.1 * vy^2 at FUN_0059d340.c:717).
//
// Header-only and free of Windows/engine dependencies so
// tests/person_velocity_clamp_tests.cpp can verify it on the host.

#pragma once

#include <cmath>
#include <cstddef>

namespace BZROpenShim::PersonVelocityClamp
{
    // GameObject physics block offsets (GOG Redux 2.2.301, Craft::Simulate
    // FUN_004ab380.c:135-162 and Person::Simulate FUN_0059d340.c:835-1113).
    constexpr size_t kSpeedOffset = 0x11C;     // float (local_344[0x47])
    constexpr size_t kInvSpeedOffset = 0x120;  // float (local_344[0x48])
    constexpr size_t kVelocityOffset = 0x12C;  // float[3] (local_344[0x4B..0x4D])

    // Matches Craft::Simulate's stock 1000.0 m/s ceiling (FUN_004ab380.c:135)
    // and zero-speed inverse sentinel (FUN_004ab380.c:158).
    constexpr float kMaxSpeed = 1000.0f;
    constexpr float kZeroInvSpeed = 1e30f;
    // Speeds at or below 1 / kZeroInvSpeed would invert to > kZeroInvSpeed or
    // overflow float to +Inf (e.g. subnormals), so use kZeroInvSpeed instead.
    constexpr float kMinInvertibleSpeed = 1.0f / kZeroInvSpeed;

    inline float SafeInvSpeed(float speed)
    {
        return (speed > kMinInvertibleSpeed) ? (1.0f / speed) : kZeroInvSpeed;
    }

    enum class Action
    {
        None,
        ZeroedNonFinite,
        ClampedSpeed,
    };

    struct Result
    {
        Action action = Action::None;
        double originalSpeed = 0.0;
        bool modified = false;
    };

    // Clamps `velocity[3]` (in place) to `maxSpeed` preserving direction, or
    // zeroes it if any velocity component or `speed` is NaN/Inf. Computes
    // magnitude in double precision so huge finite floats (up to FLT_MAX)
    // cannot overflow the squared norm before scaling.
    inline Result ClampVelocity(
        float velocity[3],
        float& speed,
        float& invSpeed,
        float maxSpeed = kMaxSpeed)
    {
        Result r;
        if (!velocity || !std::isfinite(maxSpeed) || maxSpeed <= 0.0f)
            return r;

        if (!std::isfinite(velocity[0]) || !std::isfinite(velocity[1]) ||
            !std::isfinite(velocity[2]) || !std::isfinite(speed))
        {
            velocity[0] = 0.0f;
            velocity[1] = 0.0f;
            velocity[2] = 0.0f;
            speed = 0.0f;
            invSpeed = kZeroInvSpeed;
            r.action = Action::ZeroedNonFinite;
            r.modified = true;
            return r;
        }

        const double vx = static_cast<double>(velocity[0]);
        const double vy = static_cast<double>(velocity[1]);
        const double vz = static_cast<double>(velocity[2]);
        const double mag = std::sqrt(vx * vx + vy * vy + vz * vz);
        r.originalSpeed = mag;

        if (!std::isfinite(mag))
        {
            velocity[0] = 0.0f;
            velocity[1] = 0.0f;
            velocity[2] = 0.0f;
            speed = 0.0f;
            invSpeed = kZeroInvSpeed;
            r.action = Action::ZeroedNonFinite;
            r.originalSpeed = 0.0;
            r.modified = true;
            return r;
        }

        const double limit = static_cast<double>(maxSpeed);
        if (mag > limit)
        {
            const double scale = limit / mag;
            velocity[0] = static_cast<float>(vx * scale);
            velocity[1] = static_cast<float>(vy * scale);
            velocity[2] = static_cast<float>(vz * scale);
            speed = maxSpeed;
            invSpeed = SafeInvSpeed(maxSpeed);
            r.action = Action::ClampedSpeed;
            r.modified = true;
            return r;
        }

        // Repair a stale cached speed/invSpeed without altering valid velocity.
        if (speed > maxSpeed || speed < 0.0f || !std::isfinite(invSpeed))
        {
            speed = static_cast<float>(mag);
            invSpeed = SafeInvSpeed(speed);
            r.modified = true;
        }
        return r;
    }
}
