// camera_shake_policy.h
// BZR Open Shim - camera shake comfort setting ([Display] CameraShake, #1477).
//
// Pure math for the render-only view steadier: no engine access, so the host
// tests run it. src/patches/camera_shake.cpp feeds it the camera basis the
// stock simulation produced for this frame and draws with what it returns.
//
// What it does: while something shakes the player's craft (an earthquake, a
// ground wave or an explosion's shake pushing it), the drawn view direction
// follows a low-pass copy of the real one. The filter's cutoff rises with the
// smoothed turn rate on each axis (the "1 euro" filter idea) and with how far
// the drawn view has fallen behind, so a deliberate turn is followed closely
// while the zero-mean rattle of a shake is not.
// The constants were picked against synthetic rattles (host tests), not
// measured in the game.
// Only the rotation is steadied; the eye position is never moved.
//
// The screen shake of a hard collision is a separate, purely drawn effect in
// the game; the setting scales that one directly (ImpactShakeScale) and the
// filter is not involved.
#pragma once

#include <cctype>
#include <cmath>
#include <cstring>

namespace BZROpenShim::CameraShakePolicy
{
    constexpr int kModeStock = 0;
    constexpr int kModeReduced = 1;
    constexpr int kModeOff = 2;

    // Lowest cutoff: how slowly the drawn view follows when the craft is not
    // being turned on purpose.
    constexpr double kMinCutoffHz = 0.3;
    // Cutoff gained per rad/s of smoothed turn rate above the deadband.
    constexpr double kRateGainHzPerRadSec = 6.0;
    // Low-pass on the turn rate itself, so a rattle's rate averages out.
    constexpr double kRateCutoffHz = 0.4;
    // Smoothed turn rate a rattle alone can leave behind; below it the
    // cutoff does not rise with the rate.
    constexpr double kRateDeadbandRadSec = 0.15;
    // Cutoff gained per radian the drawn view trails the real one beyond the
    // knee. A rattle stays inside the knee; a slow deliberate turn, too slow
    // for the rate term, does not, so it is followed a few degrees behind.
    constexpr double kErrorKneeRadians = 4.0 * 3.14159265358979323846 / 180.0;
    constexpr double kErrorGainHzPerRad = 15.0;
    // The drawn view never points further than this from the real one. The
    // limit is soft: the second half of it is approached, not hit, so a shake
    // that drifts that far is still damped instead of passed straight through.
    constexpr double kMaxCorrectionRadians = 10.0 * 3.14159265358979323846 / 180.0;
    // A single-frame turn larger than this is a cut or a teleport: start over.
    constexpr double kSnapRadians = 25.0 * 3.14159265358979323846 / 180.0;
    // A frame longer than this is a hitch or a pause: start over.
    constexpr double kMaxFrameSeconds = 0.25;
    // The filter starts from the real view, so the fade-in only has to cover
    // the frame it is seeded on.
    constexpr double kRampInSeconds = 0.05;
    // The craft keeps rocking after the shake's source has stopped.
    constexpr double kRampOutSeconds = 1.0;
    // How long one report of a shake keeps the steadying on, in milliseconds.
    // An explosion's shake or a ground wave reports on every simulation tick
    // it pushes the player's craft.
    constexpr unsigned kPushHoldMs = 300;

    struct Basis
    {
        float right[3];
        float up[3];
        float front[3];
    };

    struct Quat
    {
        double w, x, y, z;
    };

    struct State
    {
        bool tracking = false;
        double gate = 0.0;      // 0 = stock view, 1 = fully steadied
        Quat filtered = { 1, 0, 0, 0 };
        Quat lastRaw = { 1, 0, 0, 0 };
        double rate[3] = { 0, 0, 0 }; // smoothed turn rate, rad/s, camera axes
    };

    // "A shake was reported, keep steadying until this tick." Ticks are a
    // wrapping millisecond counter (GetTickCount).
    struct ShakeHold
    {
        bool armed = false;
        unsigned until = 0;
    };

    inline void MarkShake(ShakeHold& hold, unsigned nowMs, unsigned holdMs)
    {
        const unsigned until = nowMs + holdMs;
        if (!hold.armed || static_cast<int>(until - hold.until) > 0)
            hold.until = until;
        hold.armed = true;
    }

    // True while a reported shake is still held. Disarms once it has run
    // out, so a stale tick can never read as "in the future" after a wrap.
    inline bool ShakeHeld(ShakeHold& hold, unsigned nowMs)
    {
        if (!hold.armed)
            return false;
        if (static_cast<int>(hold.until - nowMs) > 0)
            return true;
        hold.armed = false;
        return false;
    }

    // The camera record keeps the inverse of the view matrix, nine floats in
    // rows; the view's own basis rows are that rotation transposed.
    inline void BasisFromInverse(const float inverse[9], Basis& out)
    {
        out.right[0] = inverse[0]; out.right[1] = inverse[3]; out.right[2] = inverse[6];
        out.up[0] = inverse[1];    out.up[1] = inverse[4];    out.up[2] = inverse[7];
        out.front[0] = inverse[2]; out.front[1] = inverse[5]; out.front[2] = inverse[8];
    }

    inline bool EqualsNoCase(const char* a, const char* b)
    {
        for (; *a && *b; ++a, ++b)
        {
            if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b)))
                return false;
        }
        return *a == '\0' && *b == '\0';
    }

    // Accepts the names the options menu writes and 0/1/2. Leading and
    // trailing blanks are ignored. False: not a value this key takes.
    inline bool ParseMode(const char* text, int& mode)
    {
        if (!text)
            return false;
        while (*text && std::isspace(static_cast<unsigned char>(*text)))
            ++text;
        char word[16];
        size_t length = std::strlen(text);
        while (length > 0 && std::isspace(static_cast<unsigned char>(text[length - 1])))
            --length;
        if (length == 0 || length >= sizeof(word))
            return false;
        std::memcpy(word, text, length);
        word[length] = '\0';
        if (EqualsNoCase(word, "Stock") || EqualsNoCase(word, "0"))
            mode = kModeStock;
        else if (EqualsNoCase(word, "Reduced") || EqualsNoCase(word, "1"))
            mode = kModeReduced;
        else if (EqualsNoCase(word, "Off") || EqualsNoCase(word, "2"))
            mode = kModeOff;
        else
            return false;
        return true;
    }

    // Share of the shake that is removed.
    inline double ModeStrength(int mode)
    {
        return mode == kModeOff ? 1.0 : mode == kModeReduced ? 0.5 : 0.0;
    }

    // What the game's own collision screen shake is multiplied by. Its
    // angles are linear in one amplitude factor, so this scales it exactly.
    inline float ImpactShakeScale(int mode)
    {
        return mode == kModeOff ? 0.0f : mode == kModeReduced ? 0.5f : 1.0f;
    }

    // Only the two views that sit on the player's craft. Satellite, free eye,
    // cinematic and target cameras are left alone.
    inline bool IsSteadiedViewMode(unsigned viewMode)
    {
        return viewMode == 0 || viewMode == 1;
    }

    inline Quat Multiply(const Quat& a, const Quat& b)
    {
        return { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                 a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                 a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                 a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w };
    }

    inline Quat Conjugate(const Quat& q)
    {
        return { q.w, -q.x, -q.y, -q.z };
    }

    inline Quat Normalized(const Quat& q)
    {
        const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
        if (!(n > 1e-12))
            return { 1, 0, 0, 0 };
        return { q.w / n, q.x / n, q.y / n, q.z / n };
    }

    // Rotation vector (axis * angle, shortest way round) of a unit quaternion.
    inline void ToRotationVector(const Quat& unit, double out[3])
    {
        Quat q = unit;
        if (q.w < 0)
            q = { -q.w, -q.x, -q.y, -q.z };
        const double s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
        if (s < 1e-9)
        {
            out[0] = 2 * q.x;
            out[1] = 2 * q.y;
            out[2] = 2 * q.z;
            return;
        }
        const double k = 2 * std::atan2(s, q.w) / s;
        out[0] = q.x * k;
        out[1] = q.y * k;
        out[2] = q.z * k;
    }

    inline Quat FromRotationVector(const double v[3])
    {
        const double angle = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (angle < 1e-9)
            return Normalized({ 1, v[0] * 0.5, v[1] * 0.5, v[2] * 0.5 });
        const double k = std::sin(angle * 0.5) / angle;
        return { std::cos(angle * 0.5), v[0] * k, v[1] * k, v[2] * k };
    }

    // The basis rows are the camera's right, up and front in world space, so
    // the matrix with those as columns turns camera-space into world-space.
    // False: the rows are not an orthonormal, same-handed set (a scaled or
    // mirrored camera), which this filter must not touch.
    inline bool BasisToQuat(const Basis& b, Quat& out)
    {
        const double m00 = b.right[0], m10 = b.right[1], m20 = b.right[2];
        const double m01 = b.up[0], m11 = b.up[1], m21 = b.up[2];
        const double m02 = b.front[0], m12 = b.front[1], m22 = b.front[2];
        const double all[9] = { m00, m10, m20, m01, m11, m21, m02, m12, m22 };
        for (double value : all)
        {
            if (!std::isfinite(value))
                return false;
        }
        constexpr double kTolerance = 1e-3;
        const double rr = m00 * m00 + m10 * m10 + m20 * m20;
        const double uu = m01 * m01 + m11 * m11 + m21 * m21;
        const double ff = m02 * m02 + m12 * m12 + m22 * m22;
        const double ru = m00 * m01 + m10 * m11 + m20 * m21;
        const double rf = m00 * m02 + m10 * m12 + m20 * m22;
        const double uf = m01 * m02 + m11 * m12 + m21 * m22;
        if (std::fabs(rr - 1) > kTolerance || std::fabs(uu - 1) > kTolerance || std::fabs(ff - 1) > kTolerance ||
            std::fabs(ru) > kTolerance || std::fabs(rf) > kTolerance || std::fabs(uf) > kTolerance)
            return false;
        // right x up must be front (determinant +1).
        const double cx = m10 * m21 - m20 * m11;
        const double cy = m20 * m01 - m00 * m21;
        const double cz = m00 * m11 - m10 * m01;
        if (cx * m02 + cy * m12 + cz * m22 < 0.5)
            return false;

        Quat q;
        const double trace = m00 + m11 + m22;
        if (trace > 0)
        {
            const double s = std::sqrt(trace + 1.0) * 2;
            q = { 0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s };
        }
        else if (m00 > m11 && m00 > m22)
        {
            const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2;
            q = { (m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s };
        }
        else if (m11 > m22)
        {
            const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2;
            q = { (m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s };
        }
        else
        {
            const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2;
            q = { (m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s };
        }
        out = Normalized(q);
        return true;
    }

    inline void QuatToBasis(const Quat& q, Basis& out)
    {
        const double xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        const double xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const double wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
        out.right[0] = static_cast<float>(1 - 2 * (yy + zz));
        out.right[1] = static_cast<float>(2 * (xy + wz));
        out.right[2] = static_cast<float>(2 * (xz - wy));
        out.up[0] = static_cast<float>(2 * (xy - wz));
        out.up[1] = static_cast<float>(1 - 2 * (xx + zz));
        out.up[2] = static_cast<float>(2 * (yz + wx));
        out.front[0] = static_cast<float>(2 * (xz + wy));
        out.front[1] = static_cast<float>(2 * (yz - wx));
        out.front[2] = static_cast<float>(1 - 2 * (xx + yy));
    }

    inline double SmoothingAlpha(double cutoffHz, double dt)
    {
        return 1.0 - std::exp(-2.0 * 3.14159265358979323846 * cutoffHz * dt);
    }

    // Angle between two unit quaternions' rotations, in radians.
    inline double AngleBetween(const Quat& a, const Quat& b)
    {
        double v[3];
        ToRotationVector(Multiply(Conjugate(a), b), v);
        return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    }

    // How far the drawn view may trail the real one when the filter alone
    // would leave it `angle` behind: unchanged up to half the limit, then
    // easing towards the limit.
    inline double SoftLimitedAngle(double angle)
    {
        const double knee = 0.5 * kMaxCorrectionRadians;
        if (!(angle > knee))
            return angle;
        const double span = kMaxCorrectionRadians - knee;
        return knee + span * std::tanh((angle - knee) / span);
    }

    // One rendered frame. `eligible` is everything but the shake itself
    // (single player, a craft view); `shakeActive` is "something is shaking
    // the player's craft now". Returns true and fills `out` when the frame
    // should be drawn with a steadied basis; false means draw the stock
    // camera untouched (Stock, not eligible, no shake, or a frame it reseeds on).
    inline bool Step(State& state, int mode, bool eligible, bool shakeActive, double dt,
                     const Basis& raw, Basis& out)
    {
        const double strength = ModeStrength(mode);
        Quat rawQuat;
        if (!(strength > 0) || !eligible || !(dt > 0) || !BasisToQuat(raw, rawQuat))
        {
            state = State{};
            return false;
        }
        if (dt > kMaxFrameSeconds)
        {
            state.tracking = false;
            dt = kMaxFrameSeconds;
        }
        state.gate = shakeActive ? state.gate + dt / kRampInSeconds : state.gate - dt / kRampOutSeconds;
        if (state.gate > 1)
            state.gate = 1;
        if (!(state.gate > 0))
        {
            state = State{};
            return false;
        }
        if (!state.tracking)
        {
            state.tracking = true;
            state.filtered = rawQuat;
            state.lastRaw = rawQuat;
            state.rate[0] = state.rate[1] = state.rate[2] = 0;
            return false;
        }

        double turned[3];
        ToRotationVector(Multiply(Conjugate(state.lastRaw), rawQuat), turned);
        state.lastRaw = rawQuat;
        if (std::sqrt(turned[0] * turned[0] + turned[1] * turned[1] + turned[2] * turned[2]) > kSnapRadians)
        {
            state.filtered = rawQuat;
            state.rate[0] = state.rate[1] = state.rate[2] = 0;
            return false;
        }

        const double rateAlpha = SmoothingAlpha(kRateCutoffHz, dt);
        double error[3];
        ToRotationVector(Multiply(Conjugate(state.filtered), rawQuat), error);
        const double behind = std::sqrt(error[0] * error[0] + error[1] * error[1] + error[2] * error[2]);
        const double catchUp = behind > kErrorKneeRadians ? kErrorGainHzPerRad * (behind - kErrorKneeRadians) : 0.0;
        double stepVector[3];
        for (int axis = 0; axis < 3; ++axis)
        {
            state.rate[axis] += rateAlpha * (turned[axis] / dt - state.rate[axis]);
            const double deliberate = std::fabs(state.rate[axis]) - kRateDeadbandRadSec;
            const double cutoff = kMinCutoffHz + kRateGainHzPerRadSec * (deliberate > 0 ? deliberate : 0) + catchUp;
            stepVector[axis] = SmoothingAlpha(cutoff, dt) * error[axis];
        }
        state.filtered = Normalized(Multiply(state.filtered, FromRotationVector(stepVector)));

        ToRotationVector(Multiply(Conjugate(state.filtered), rawQuat), error);
        const double angle = std::sqrt(error[0] * error[0] + error[1] * error[1] + error[2] * error[2]);
        const double allowed = SoftLimitedAngle(angle);
        if (angle > allowed)
        {
            const double pull = (angle - allowed) / angle;
            const double back[3] = { error[0] * pull, error[1] * pull, error[2] * pull };
            state.filtered = Normalized(Multiply(state.filtered, FromRotationVector(back)));
        }

        // Blend from the real view towards the steadied one.
        double toFiltered[3];
        ToRotationVector(Multiply(Conjugate(rawQuat), state.filtered), toFiltered);
        const double weight = strength * state.gate;
        const double blended[3] = { toFiltered[0] * weight, toFiltered[1] * weight, toFiltered[2] * weight };
        QuatToBasis(Normalized(Multiply(rawQuat, FromRotationVector(blended))), out);
        return true;
    }
}
