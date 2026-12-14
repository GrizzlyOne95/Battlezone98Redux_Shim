// Host tests for the camera shake view steadier ([Display] CameraShake, #1477).
// The rattles here are synthetic (sums of sines); nothing in this file was
// measured in the game.
#include "camera_shake_policy.h"
#include "test_check.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>

using namespace BZROpenShim::CameraShakePolicy;
using OpenShimTest::Check;

namespace
{
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kDegrees = 180.0 / kPi;

    // Camera-axis rotation: pitch about right, yaw about up, roll about front.
    Quat Rotation(double pitch, double yaw, double roll)
    {
        const double p[3] = { pitch, 0, 0 };
        const double y[3] = { 0, yaw, 0 };
        const double r[3] = { 0, 0, roll };
        return Normalized(Multiply(Multiply(FromRotationVector(y), FromRotationVector(p)), FromRotationVector(r)));
    }

    Basis BasisOf(const Quat& q)
    {
        Basis b;
        QuatToBasis(q, b);
        return b;
    }

    double Dot(const float a[3], const float b[3])
    {
        return static_cast<double>(a[0]) * b[0] + static_cast<double>(a[1]) * b[1] + static_cast<double>(a[2]) * b[2];
    }

    bool IsOrthonormal(const Basis& b)
    {
        return std::fabs(Dot(b.right, b.right) - 1) < 1e-5 && std::fabs(Dot(b.up, b.up) - 1) < 1e-5 &&
               std::fabs(Dot(b.front, b.front) - 1) < 1e-5 && std::fabs(Dot(b.right, b.up)) < 1e-5 &&
               std::fabs(Dot(b.right, b.front)) < 1e-5 && std::fabs(Dot(b.up, b.front)) < 1e-5;
    }

    // A quake-like rattle: a few sines per axis, mostly pitch and roll.
    Quat Rattle(double t, double amplitudeRadians)
    {
        const double pitch = amplitudeRadians * (0.6 * std::sin(2 * kPi * 3.1 * t) + 0.4 * std::sin(2 * kPi * 7.3 * t + 1.0));
        const double yaw = 0.3 * amplitudeRadians * (0.6 * std::sin(2 * kPi * 4.3 * t + 2.0) + 0.4 * std::sin(2 * kPi * 8.9 * t));
        const double roll = amplitudeRadians * (0.6 * std::sin(2 * kPi * 2.7 * t + 0.5) + 0.4 * std::sin(2 * kPi * 6.1 * t + 3.0));
        return Rotation(pitch, yaw, roll);
    }

    struct RunResult
    {
        double rawRate = 0;       // RMS frame-to-frame view turn, rad/s
        double drawnRate = 0;
        double worstCorrection = 0; // largest angle between drawn and real view
        double meanYawLag = 0;      // drawn view behind the intended heading
        bool allOrthonormal = true;
        int framesSteadied = 0;
    };

    // `seconds` of quake at `fps`, the craft turning at `turnRate` rad/s about
    // its up axis; statistics skip the first two seconds.
    RunResult Run(int mode, double fps, double seconds, double turnRate, double amplitudeRadians)
    {
        RunResult result;
        State state;
        const double dt = 1.0 / fps;
        Quat lastRaw = { 1, 0, 0, 0 };
        Quat lastDrawn = { 1, 0, 0, 0 };
        double rawSquares = 0, drawnSquares = 0, yawLag = 0;
        int samples = 0;
        const int frames = static_cast<int>(seconds * fps);
        for (int frame = 0; frame < frames; ++frame)
        {
            const double t = frame * dt;
            const Quat intended = Rotation(0, turnRate * t, 0);
            const Quat raw = Normalized(Multiply(intended, Rattle(t, amplitudeRadians)));
            const Basis rawBasis = BasisOf(raw);
            Basis drawnBasis = rawBasis;
            const bool steadied = Step(state, mode, true, true, dt, rawBasis, drawnBasis);
            Quat drawn = raw;
            if (steadied)
            {
                ++result.framesSteadied;
                result.allOrthonormal = result.allOrthonormal && IsOrthonormal(drawnBasis);
                if (!BasisToQuat(drawnBasis, drawn))
                    result.allOrthonormal = false;
            }
            if (t >= 2.0)
            {
                const double rawTurn = AngleBetween(lastRaw, raw) / dt - std::fabs(turnRate);
                const double drawnTurn = AngleBetween(lastDrawn, drawn) / dt - std::fabs(turnRate);
                rawSquares += rawTurn * rawTurn;
                drawnSquares += drawnTurn * drawnTurn;
                const double correction = AngleBetween(raw, drawn);
                if (correction > result.worstCorrection)
                    result.worstCorrection = correction;
                double behind[3];
                ToRotationVector(Multiply(Conjugate(drawn), intended), behind);
                yawLag += behind[1];
                ++samples;
            }
            lastRaw = raw;
            lastDrawn = drawn;
        }
        if (samples > 0)
        {
            result.rawRate = std::sqrt(rawSquares / samples);
            result.drawnRate = std::sqrt(drawnSquares / samples);
            result.meanYawLag = yawLag / samples;
        }
        return result;
    }

    void TestParseMode()
    {
        int mode = -1;
        Check(ParseMode("Stock", mode) && mode == kModeStock, "Stock parses");
        Check(ParseMode("reduced", mode) && mode == kModeReduced, "names ignore case");
        Check(ParseMode(" Off \t", mode) && mode == kModeOff, "blanks are trimmed");
        Check(ParseMode("0", mode) && mode == kModeStock, "0 is Stock");
        Check(ParseMode("1", mode) && mode == kModeReduced, "1 is Reduced");
        Check(ParseMode("2", mode) && mode == kModeOff, "2 is Off");
        mode = 7;
        for (const char* bad : { "", "  ", "3", "-1", "Soft", "Offf", "On", "Reduced please, as far as it goes" })
            Check(!ParseMode(bad, mode) && mode == 7, "an unknown value is refused and leaves the mode alone");
        Check(!ParseMode(nullptr, mode), "a missing value is refused");
        Check(ModeStrength(kModeStock) == 0.0 && ModeStrength(kModeReduced) == 0.5 && ModeStrength(kModeOff) == 1.0,
              "Stock removes nothing, Reduced half, Off all");
        Check(ModeStrength(99) == 0.0 && ModeStrength(-1) == 0.0, "an out-of-range mode is Stock");
        Check(IsSteadiedViewMode(0) && IsSteadiedViewMode(1), "cockpit and chase views are steadied");
        for (unsigned other : { 2u, 3u, 6u, 7u, 9u, 10u, 11u, 12u, 0xFFFFFFFFu })
            Check(!IsSteadiedViewMode(other), "satellite, free eye and the other cameras are left alone");
    }

    void TestBasisRoundTrip()
    {
        double worst = 0;
        for (int i = 0; i < 400; ++i)
        {
            // Angles up to a full turn on every axis reach all four branches.
            const Quat q = Rotation(std::sin(i * 0.37) * 3.1, std::cos(i * 0.61) * 3.1, std::sin(i * 0.83 + 1) * 3.1);
            Quat back;
            const Basis basis = BasisOf(q);
            Check(IsOrthonormal(basis), "a quaternion gives an orthonormal basis");
            if (!Check(BasisToQuat(basis, back), "an orthonormal basis converts"))
                continue;
            const double angle = AngleBetween(q, back);
            if (angle > worst)
                worst = angle;
        }
        Check(worst < 1e-5, "basis -> quaternion -> basis keeps the rotation");

        const Basis identity = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        Quat q;
        Check(BasisToQuat(identity, q) && AngleBetween(q, Quat{ 1, 0, 0, 0 }) < 1e-9, "identity basis is no rotation");
        Basis broken = identity;
        broken.front[2] = -1; // mirrored
        Check(!BasisToQuat(broken, q), "a mirrored basis is refused");
        broken = identity;
        broken.up[1] = 2; // scaled
        Check(!BasisToQuat(broken, q), "a scaled basis is refused");
        broken = identity;
        broken.right[1] = 0.2f; // sheared
        Check(!BasisToQuat(broken, q), "a sheared basis is refused");
        broken = identity;
        broken.up[0] = std::numeric_limits<float>::quiet_NaN();
        Check(!BasisToQuat(broken, q), "a NaN basis is refused");
        broken = identity;
        broken.up[0] = std::numeric_limits<float>::infinity();
        Check(!BasisToQuat(broken, q), "an infinite basis is refused");
    }

    void TestPassThrough()
    {
        const double dt = 1.0 / 60;
        Basis out;
        // Stock never steadies, quake or not, and keeps no state.
        State state;
        for (int frame = 0; frame < 240; ++frame)
        {
            const Basis raw = BasisOf(Rattle(frame * dt, 0.05));
            Check(!Step(state, kModeStock, true, true, dt, raw, out), "Stock draws the stock camera");
        }
        Check(!state.tracking && state.gate == 0.0, "Stock keeps no filter state");

        // No quake: nothing is steadied however hard the view moves.
        state = State{};
        for (int frame = 0; frame < 240; ++frame)
        {
            const Basis raw = BasisOf(Rattle(frame * dt, 0.05));
            Check(!Step(state, kModeOff, true, false, dt, raw, out), "no quake, no change");
        }
        Check(!state.tracking && state.gate == 0.0, "no quake keeps no filter state");

        // Not eligible (network game or another camera): nothing, and a
        // running filter is dropped at once.
        state = State{};
        for (int frame = 0; frame < 60; ++frame)
            Step(state, kModeOff, true, true, dt, BasisOf(Rattle(frame * dt, 0.05)), out);
        Check(state.tracking && state.gate > 0.99, "the filter is running after a second of quake");
        Check(!Step(state, kModeOff, false, true, dt, BasisOf(Rattle(1.0, 0.05)), out),
              "an ineligible frame draws the stock camera");
        Check(!state.tracking && state.gate == 0.0, "an ineligible frame drops the filter");

        // A camera that is not a plain rotation is never touched.
        state = State{};
        Basis scaled = BasisOf(Quat{ 1, 0, 0, 0 });
        scaled.right[0] = 2;
        for (int frame = 0; frame < 30; ++frame)
            Check(!Step(state, kModeOff, true, true, dt, scaled, out), "a scaled camera is left alone");

        // Bad frame times.
        state = State{};
        const Basis still = BasisOf(Quat{ 1, 0, 0, 0 });
        Check(!Step(state, kModeOff, true, true, 0.0, still, out), "a zero frame time is left alone");
        Check(!Step(state, kModeOff, true, true, -1.0, still, out), "a negative frame time is left alone");
        Check(!Step(state, kModeOff, true, true, std::numeric_limits<double>::quiet_NaN(), still, out),
              "a NaN frame time is left alone");
    }

    void TestSteadies()
    {
        const double amplitude = 3.0 / kDegrees;
        for (double fps : { 30.0, 60.0, 144.0 })
        {
            const RunResult off = Run(kModeOff, fps, 12, 0, amplitude);
            const RunResult reduced = Run(kModeReduced, fps, 12, 0, amplitude);
            std::printf("fps %.0f: raw %.1f deg/s, Reduced %.1f deg/s, Off %.1f deg/s, worst correction %.2f deg\n",
                        fps, off.rawRate * kDegrees, reduced.drawnRate * kDegrees, off.drawnRate * kDegrees,
                        off.worstCorrection * kDegrees);
            Check(off.rawRate > 0.5, "the test rattle really moves the view");
            Check(off.drawnRate < off.rawRate * 0.25, "Off removes at least three quarters of the rattle's motion");
            Check(reduced.drawnRate < off.rawRate * 0.65 && reduced.drawnRate > off.rawRate * 0.35,
                  "Reduced removes about half");
            Check(off.allOrthonormal && reduced.allOrthonormal, "every drawn basis is orthonormal");
            Check(off.worstCorrection <= kMaxCorrectionRadians + 1e-6, "the correction stays inside its limit");
            Check(off.framesSteadied > static_cast<int>(fps * 11), "the quake frames are steadied");
        }
    }

    void TestFollowsTurns()
    {
        const double amplitude = 3.0 / kDegrees;
        for (double turnRate : { 0.5, 1.0, 2.0, -1.5 })
        {
            const RunResult off = Run(kModeOff, 60, 12, turnRate, amplitude);
            const double lagDegrees = off.meanYawLag * kDegrees * (turnRate < 0 ? -1 : 1);
            std::printf("turn %.1f rad/s: mean lag %.2f deg, worst correction %.2f deg, drawn %.1f of raw %.1f deg/s\n",
                        turnRate, lagDegrees, off.worstCorrection * kDegrees, off.drawnRate * kDegrees,
                        off.rawRate * kDegrees);
            Check(lagDegrees > -0.5, "the drawn view never leads a steady turn");
            Check(lagDegrees < 4.0, "the drawn view stays within 4 degrees of a steady turn on average");
            Check(off.worstCorrection <= kMaxCorrectionRadians + 1e-6, "the correction stays inside its limit in a turn");
            Check(off.drawnRate < off.rawRate, "a turn is still steadier than stock");
        }
    }

    void TestLimitsAndReseeds()
    {
        const double dt = 1.0 / 60;
        Basis out;
        State state;
        const Quat start = { 1, 0, 0, 0 };
        for (int frame = 0; frame < 60; ++frame)
            Step(state, kModeOff, true, true, dt, BasisOf(start), out);

        // A 20 degree step (under the snap) is still softened, but never
        // further behind than the limit.
        const Quat stepped = Rotation(0, 20.0 / kDegrees, 0);
        Check(Step(state, kModeOff, true, true, dt, BasisOf(stepped), out), "a 20 degree step is still steadied");
        Quat drawn;
        Check(BasisToQuat(out, drawn), "the stepped frame converts");
        const double behind = AngleBetween(stepped, drawn);
        Check(behind <= kMaxCorrectionRadians + 1e-6 && behind > kMaxCorrectionRadians * 0.5,
              "the drawn view is held back, but inside the correction limit");
        Check(SoftLimitedAngle(0.02) == 0.02 && SoftLimitedAngle(0.5 * kMaxCorrectionRadians) == 0.5 * kMaxCorrectionRadians,
              "the limit leaves small corrections alone");
        Check(SoftLimitedAngle(3.0) <= kMaxCorrectionRadians && SoftLimitedAngle(3.0) > 0.99 * kMaxCorrectionRadians,
              "and never passes the limit");
        Check(SoftLimitedAngle(0.12) < SoftLimitedAngle(0.14) && SoftLimitedAngle(0.14) < 0.14,
              "and keeps rising towards it, so a shake at the limit is still damped");

        // A cut (more than the snap in one frame) reseeds: that frame is stock.
        const Quat cut = Rotation(0, 80.0 / kDegrees, 0);
        Check(!Step(state, kModeOff, true, true, dt, BasisOf(cut), out), "a camera cut draws the stock camera");
        Check(AngleBetween(state.filtered, cut) < 1e-5, "a camera cut reseeds the filter on the new view");
        Check(Step(state, kModeOff, true, true, dt, BasisOf(cut), out), "the frame after a cut is steadied again");
        Check(BasisToQuat(out, drawn) && AngleBetween(cut, drawn) < 1e-4, "and starts from the new view");

        // A long frame (hitch, alt-tab) reseeds too.
        Check(!Step(state, kModeOff, true, true, 0.6, BasisOf(Rotation(0.1, 80.0 / kDegrees, 0)), out),
              "a long frame draws the stock camera");
        Check(state.tracking, "and tracking restarts from it");
    }

    void TestRamps()
    {
        const double dt = 1.0 / 60;
        const double amplitude = 3.0 / kDegrees;
        Basis out;
        State state;
        // First quake frame only seeds; the blend then grows from nothing.
        Check(!Step(state, kModeOff, true, true, dt, BasisOf(Rattle(0, amplitude)), out), "the first quake frame is stock");
        const Quat first = Rattle(0, amplitude);
        const Quat second = Rattle(dt, amplitude);
        Check(Step(state, kModeOff, true, true, dt, BasisOf(second), out), "the second quake frame is steadied");
        Quat drawn;
        Check(BasisToQuat(out, drawn) &&
                  AngleBetween(first, drawn) + AngleBetween(drawn, second) < AngleBetween(first, second) + 1e-4,
              "the steadying starts from the real view: the first steadied frame lies between the two real ones");

        int frame = 2;
        for (; frame < 180; ++frame)
            Step(state, kModeOff, true, true, dt, BasisOf(Rattle(frame * dt, amplitude)), out);
        Check(state.gate == 1.0, "the blend is full after the ramp");

        // The quake ends but the craft keeps rocking: steadying fades out
        // over kRampOutSeconds, then stops completely.
        int steadiedAfter = 0;
        double lastCorrection = 0;
        bool stopped = false;
        for (int after = 0; after < 240; ++after, ++frame)
        {
            const Quat raw = Rattle(frame * dt, amplitude);
            if (Step(state, kModeOff, true, false, dt, BasisOf(raw), out))
            {
                Check(!stopped, "steadying does not restart without a quake");
                ++steadiedAfter;
                if (BasisToQuat(out, drawn))
                    lastCorrection = AngleBetween(raw, drawn);
            }
            else
            {
                stopped = true;
            }
        }
        Check(stopped, "steadying stops after the quake");
        Check(std::abs(steadiedAfter - static_cast<int>(kRampOutSeconds * 60)) <= 2, "the fade-out lasts kRampOutSeconds");
        Check(lastCorrection < 0.25 / kDegrees, "the last steadied frame is almost the stock view (no pop)");
        Check(!state.tracking && state.gate == 0.0, "nothing is kept once it has faded out");
    }

    // The reviewer's cases: turns too slow for the rate term, the start of a
    // turn, and a rattle larger than the tuning one.
    void TestSlowTurnsAndOnset()
    {
        const double amplitude = 3.0 / kDegrees;
        for (double turnRate : { 0.05, 0.1, 0.2, 0.3 })
        {
            const RunResult off = Run(kModeOff, 60, 14, turnRate, amplitude);
            std::printf("slow turn %.2f rad/s: mean lag %.2f deg, worst correction %.2f deg\n", turnRate,
                        off.meanYawLag * kDegrees, off.worstCorrection * kDegrees);
            Check(off.meanYawLag * kDegrees < 4.0, "a slow deliberate turn is followed within 4 degrees on average");
            Check(off.worstCorrection * kDegrees < 7.0, "and never far behind");
        }

        // Still for three seconds of shake, then a turn starts at once.
        for (double turnRate : { 0.3, 1.0, 2.0 })
        {
            State state;
            Basis out;
            const double dt = 1.0 / 60;
            double worst = 0;
            for (int frame = 0; frame < 360; ++frame)
            {
                const double t = frame * dt;
                const Quat intended = Rotation(0, t > 3.0 ? turnRate * (t - 3.0) : 0.0, 0);
                const Quat raw = Normalized(Multiply(intended, Rattle(t, amplitude)));
                Quat drawn = raw;
                if (Step(state, kModeOff, true, true, dt, BasisOf(raw), out))
                    BasisToQuat(out, drawn);
                if (t > 3.0)
                {
                    double behind[3];
                    ToRotationVector(Multiply(Conjugate(drawn), intended), behind);
                    if (behind[1] > worst)
                        worst = behind[1];
                }
            }
            std::printf("turn starting at %.1f rad/s: worst lag %.2f deg\n", turnRate, worst * kDegrees);
            Check(worst * kDegrees < 7.5, "the start of a turn is never more than 7.5 degrees behind");
        }

        const RunResult big = Run(kModeOff, 60, 12, 0.0, 6.0 / kDegrees);
        std::printf("6 degree rattle: raw %.1f deg/s, Off %.1f deg/s\n", big.rawRate * kDegrees, big.drawnRate * kDegrees);
        Check(big.drawnRate < 0.35 * big.rawRate, "a rattle twice the tuning size is still cut by about two thirds");
    }

    // One kick that rings down, with the last report at its start.
    void TestSteadiesAJolt()
    {
        const double dt = 1.0 / 60;
        State state;
        Basis out;
        double rawPeakRate = 0, drawnPeakRate = 0;
        Quat lastRaw = { 1, 0, 0, 0 }, lastDrawn = { 1, 0, 0, 0 };
        int steadied = 0;
        for (int frame = 0; frame < 150; ++frame)
        {
            const double t = frame * dt;
            const double ring = 8.0 / kDegrees * std::exp(-t / 0.2) * std::sin(2 * kPi * 3.0 * t);
            const Quat raw = Rotation(ring, 0.3 * ring, 0.5 * ring);
            Quat drawn = raw;
            // Held for one report's hold, as the hooks report it.
            if (Step(state, kModeOff, true, t < kPushHoldMs / 1000.0, dt, BasisOf(raw), out))
            {
                ++steadied;
                BasisToQuat(out, drawn);
            }
            if (frame > 0)
            {
                const double rawRate = AngleBetween(lastRaw, raw) / dt;
                const double drawnRate = AngleBetween(lastDrawn, drawn) / dt;
                if (rawRate > rawPeakRate)
                    rawPeakRate = rawRate;
                if (drawnRate > drawnPeakRate)
                    drawnPeakRate = drawnRate;
            }
            lastRaw = raw;
            lastDrawn = drawn;
        }
        std::printf("jolt: raw peak %.0f deg/s, Off peak %.0f deg/s, %d frames steadied\n", rawPeakRate * kDegrees,
                    drawnPeakRate * kDegrees, steadied);
        Check(drawnPeakRate < 0.5 * rawPeakRate, "a kick reaches the picture at under half its speed");
        Check(steadied > 60 && steadied < 100, "and the steadying ends about a second after the hold");
        Check(!state.tracking, "leaving nothing behind");
    }

    void TestImpactShakeScale()
    {
        Check(ImpactShakeScale(kModeStock) == 1.0f, "Stock leaves the collision screen shake whole");
        Check(ImpactShakeScale(kModeReduced) == 0.5f, "Reduced halves it");
        Check(ImpactShakeScale(kModeOff) == 0.0f, "Off removes it");
        Check(ImpactShakeScale(7) == 1.0f, "an unknown mode leaves it whole");
    }

    void TestShakeHold()
    {
        ShakeHold hold;
        Check(!ShakeHeld(hold, 1000), "nothing is held before a shake is reported");
        MarkShake(hold, 1000, 300);
        Check(ShakeHeld(hold, 1000) && ShakeHeld(hold, 1299), "a report holds for its time");
        Check(!ShakeHeld(hold, 1300) && !hold.armed, "and runs out");
        MarkShake(hold, 2000, 500);
        MarkShake(hold, 2100, 300);
        Check(ShakeHeld(hold, 2450) && !ShakeHeld(hold, 2500), "a shorter later report never shortens a longer one");
        MarkShake(hold, 3000, 300);
        MarkShake(hold, 3200, 300);
        Check(ShakeHeld(hold, 3499) && !ShakeHeld(hold, 3500), "a later report extends the hold");
        // The millisecond counter wraps.
        MarkShake(hold, 0xFFFFFF00u, 500);
        Check(ShakeHeld(hold, 0xFFFFFFF0u) && ShakeHeld(hold, 0x00000010u), "a hold carries across the tick wrap");
        Check(!ShakeHeld(hold, 0x00000200u), "and ends after it");
        Check(!ShakeHeld(hold, 0x90000000u), "a run-out hold stays run out however far the counter moves on");
    }

    // The camera record stores the inverse; for a rotation that is the
    // transpose. Model Matrix_Inverse on a known basis and read it back.
    void TestBasisFromInverse()
    {
        const Basis basis = BasisOf(Rotation(0.3, -1.1, 0.2));
        const float* rows[3] = { basis.right, basis.up, basis.front };
        float inverse[9];
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                inverse[row * 3 + column] = rows[column][row];
        Basis back;
        BasisFromInverse(inverse, back);
        Check(std::memcmp(&back, &basis, sizeof(basis)) == 0, "the basis is read back from the stored inverse");
        // Not symmetric, so a missing transpose would show.
        Check(std::fabs(inverse[1] - inverse[3]) > 0.1, "the model rotation is not its own transpose");
    }
}

int main()
{
    TestParseMode();
    TestBasisRoundTrip();
    TestPassThrough();
    TestSteadies();
    TestFollowsTurns();
    TestLimitsAndReseeds();
    TestRamps();
    TestSlowTurnsAndOnset();
    TestSteadiesAJolt();
    TestShakeHold();
    TestImpactShakeScale();
    TestBasisFromInverse();
    std::puts(OpenShimTest::FailureCount() == 0 ? "camera shake policy tests passed" : "camera shake policy tests FAILED");
    return OpenShimTest::ExitCode();
}
