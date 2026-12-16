// Tests for [Fixes] TurretRemoteAim (include/turret_remote_aim.h).

#include "turret_remote_aim.h"

#include <cmath>
#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;

namespace
{
    using namespace BZROpenShim::TurretRemoteAim;
    namespace TN = BZROpenShim::TrackedNet;

    Mat Identity()
    {
        Mat m{};
        m.m[0] = m.m[4] = m.m[8] = 1.0f;
        return m;
    }

    Mat Mul(const Mat& a, const Mat& b)
    {
        Mat r{};
        for (int i = 0; i < 3; ++i)
        {
            for (int j = 0; j < 3; ++j)
                r.m[i * 3 + j] = a.m[i * 3] * b.m[j] + a.m[i * 3 + 1] * b.m[3 + j] + a.m[i * 3 + 2] * b.m[6 + j];
            r.p[i] = a.p[0] * b.m[i] + a.p[1] * b.m[3 + i] + a.p[2] * b.m[6 + i] + b.p[i];
        }
        return r;
    }

    Mat YawMat(double a)
    {
        Mat m = Identity();
        m.m[0] = m.m[8] = static_cast<float>(std::cos(a));
        m.m[2] = static_cast<float>(-std::sin(a));
        m.m[6] = static_cast<float>(std::sin(a));
        return m;
    }

    Mat PitchMat(double a)
    {
        Mat m = Identity();
        m.m[4] = m.m[8] = static_cast<float>(std::cos(a));
        m.m[5] = static_cast<float>(std::sin(a));
        m.m[7] = static_cast<float>(-std::sin(a));
        return m;
    }

    bool Near(const Mat& a, const Mat& b, double tolerance)
    {
        for (int i = 0; i < 9; ++i)
            if (std::fabs(a.m[i] - b.m[i]) > tolerance)
                return false;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(a.p[i] - b.p[i]) > tolerance)
                return false;
        return true;
    }

    void TestBaseHoldsOnSlope()
    {
        // Deployed on a 20 degree slope, then the turret turns well past a
        // full circle in uneven steps.
        Mat root = Mul(YawMat(0.7), PitchMat(0.35));
        root.p[0] = 100.0; root.p[1] = 5.0; root.p[2] = -40.0;
        Mat base = Mul(YawMat(0.1), Identity());
        base.p[0] = 1.5; base.p[1] = -0.5; base.p[2] = 2.0;
        Mat piece = Identity();
        piece.p[1] = 1.0;
        const Mat baseWorld = Mul(base, root);
        double turned = 0.0;
        for (int i = 0; i < 400; ++i)
        {
            const double step = (i % 3 == 0) ? 0.09 : (i % 7 == 0 ? -0.04 : 0.02);
            const Mat prev = root;
            root = Mul(YawMat(step), prev);
            turned += step;
            Yaw yaw;
            Check(YawBetween(prev, root, yaw), "a normal turn is measured");
            Check(std::fabs(yaw.s - std::sin(step)) < 1e-4, "the measured yaw is the root's own turn");
            TurnChildBack(base, yaw);
            TurnForward(piece, yaw);
        }
        Check(Near(Mul(base, root), baseWorld, 5e-3), "the base keeps its deploy heading and place");
        Check(Near(piece, [&] { Mat m = YawMat(turned); m.p[1] = 1.0; return m; }(), 5e-3),
              "the yaw piece carries the whole turn and stays on its ring");
    }

    void TestTiltIsNotYaw()
    {
        Yaw yaw;
        const Mat a = YawMat(0.4);
        Check(YawBetween(a, Mul(PitchMat(0.2), a), yaw), "tilt is measurable");
        Check(std::fabs(yaw.s) < 1e-5 && yaw.c > 0.9999f, "pure tilt has no yaw");
        Mat bad = a;
        bad.m[0] = NAN;
        Check(!YawBetween(a, bad, yaw), "NaN is refused");
        Check(!YawBetween(Mat{}, a, yaw), "a zero matrix is refused");
    }

    void TestPitchBatch()
    {
        TN::TurretRecord in[3];
        in[0].id = 7;  in[0].delta = -0.5f;
        in[1].id = 8;  in[1].delta = 1.5f;   // outside the input range
        in[2].id = 9;  in[2].delta = 1.0f;
        uint8_t buf[TN::kMaxPacketLen];
        const unsigned len = PackPitch(in, 3, buf);
        Check(len == TN::kHeaderLen + 3 * TN::kRecordLen, "three records");
        uint16_t tag = 0;
        std::memcpy(&tag, buf, sizeof(tag));
        Check(tag == kTagPitch, "tag reads as kTagPitch little-endian");
        TN::TurretBatch out;
        Check(UnpackPitch(buf, len, out) == TN::UnpackResult::Ok, "round trip");
        Check(out.count == 2 && out.rejected == 1, "the out-of-range pitch is skipped");
        Check(out.records[0].id == 7 && out.records[0].delta == -0.5f && out.records[1].id == 9, "values survive");
        Check(TN::Unpack(buf, len, out) == TN::UnpackResult::NotOurs, "the 'T','Y' reader ignores it");
        Check(UnpackPitch(buf, len - 1, out) == TN::UnpackResult::Invalid, "a short packet is refused");
        TN::Pack(in, 1, buf);
        Check(UnpackPitch(buf, len, out) == TN::UnpackResult::NotOurs, "a 'T','Y' packet is not ours");
        Check(UnpackPitch(nullptr, 0, out) == TN::UnpackResult::NotOurs, "null is not ours");
    }

    void TestSendPolicy()
    {
        TN::SendState s;
        Check(ShouldSendPitch(s, 0.0f, 1000), "the first pitch is always sent");
        TN::MarkSent(s, 0.0f, 0.0f, 1000);
        Check(!ShouldSendPitch(s, 1.0f, 1030), "held to the send interval");
        Check(ShouldSendPitch(s, 0.1f, 1070), "a change goes out");
        Check(!ShouldSendPitch(s, 0.001f, 1070), "a change stock would round away does not");
        Check(ShouldSendPitch(s, 0.0f, 2000), "refreshed while still");
        Check(ClampPitch(NAN) == 0.0f && ClampPitch(3.0f) == 1.0f && ClampPitch(-3.0f) == -1.0f, "clamped");
    }
}

int main()
{
    TestBaseHoldsOnSlope();
    TestTiltIsNotYaw();
    TestPitchBatch();
    TestSendPolicy();
    if (OpenShimTest::ExitCode() == 0)
        std::printf("turret_remote_aim_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
