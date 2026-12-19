#pragma once

// Pure rule and arithmetic for [Gameplay] PilotFpsAim
// (src/patches/pilot_fps_aim.cpp, issue #1619): direct mouse aim while the
// player is on foot. No engine or Windows calls
// (tests/pilot_fps_aim_policy_tests.cpp).
//
// Stock, GOG Redux 2.2.301. A pilot on foot turns like a small vehicle:
//  - UserProcess::Execute eases the steer and pitch controls toward the
//    input (cur += (target - cur) * dt * 5), see Docs/control-smoothing.md;
//  - the input mapping clamps the steer axis to +-1 before that;
//  - Person::Simulate turns the body by an angular acceleration,
//      alpha.y = clamp(steer - omega.y / omega, -1, 1) * alphaSteer
//    where omega blends the parameter block's omegaSpin (standing) and
//    omegaTurn (moving) by how hard the pilot is moving. The class defaults
//    for a walking pilot are omegaSpin 3, omegaTurn 2, alphaSteer 5, so a
//    turn takes about half a second to build and tops out at 3 rad/s.
// The pitch angle is already a position: aim pitch = pitch control * 0.5,
// and the pitch control is clamped to +-1, so only the easing delays it.
//
// With the option on, for the local player's own pilot only:
//  - the easing is bypassed (the engine's own bypass flag, held for the one
//    UserProcess::Execute call);
//  - the yaw rate is set directly, omega.y = omegaSpin * steer, with no
//    angular acceleration, and steer may exceed the +-1 clamp when the mouse
//    is moved faster than the stock cap.
// The pitch range is untouched, so the camera cannot flip.

#include <cmath>
#include <cstddef>

namespace BZROpenShim
{
    namespace PilotFpsAimPolicy
    {
        // PersonClass keeps three movement parameter blocks. Stock picks
        // [2] while airborne, else [0] while the crouch state is non-zero
        // (sniper rifle selected), else [1].
        constexpr int kBlockCrouch = 0;
        constexpr int kBlockWalk = 1;
        constexpr int kBlockAirborne = 2;
        constexpr size_t kBlockCount = 3;

        // The steer control counts as "at the clamp" from here up.
        constexpr float kSaturatedSteer = 0.999f;
        // Bound on the unclamped steer, in multiples of the stock cap. A fast
        // 180 degree flick is about ten; this only rejects garbage.
        constexpr float kMaxSteer = 64.0f;
        // Bound on a believable omegaSpin (rad/s per unit steer). Stock ODFs
        // use 0.5 to 3.
        constexpr float kMaxOmegaSpin = 50.0f;

        struct Session
        {
            bool optionOn = false;      // [Gameplay] PilotFpsAim
            bool singlePlayer = false;  // IsSinglePlayerSession()
            bool mpGateLift = false;    // OsVersionHandshake::MpGateLiftActive()
        };

        // Aim response changes sniper balance, so a network game needs the
        // host's gate lift (AGENTS.md, "Policy decisions"). No other setting
        // turns it on there.
        inline bool Active(const Session& s)
        {
            return s.optionOn && (s.singlePlayer || s.mpGateLift);
        }

        // The block whose omegaSpin scales the mouse. One value for standing,
        // moving and airborne, so the sensitivity does not drop when the
        // pilot starts to run or jumps; the crouch block keeps its low value,
        // which is the fine aim of the scoped sniper stance.
        inline int SensitivityBlock(int crouchState)
        {
            return crouchState != 0 ? kBlockCrouch : kBlockWalk;
        }

        // The steer the yaw follows. `controlSteer` is what stock computed for
        // this frame (arrow keys, steer assist, disabled inputs all included)
        // and is the answer whenever it is below the clamp. Only when it sits
        // at the clamp, and the unclamped axis agrees in direction, does the
        // unclamped value replace it: that is the turn-rate cap coming off.
        inline float EffectiveSteer(float controlSteer, bool rawValid, float rawSteer)
        {
            if (!rawValid || !std::isfinite(rawSteer))
                return controlSteer;
            if (std::fabs(controlSteer) < kSaturatedSteer || std::fabs(rawSteer) <= 1.0f)
                return controlSteer;
            if ((controlSteer > 0.0f) != (rawSteer > 0.0f))
                return controlSteer;
            if (rawSteer > kMaxSteer)
                return kMaxSteer;
            if (rawSteer < -kMaxSteer)
                return -kMaxSteer;
            return rawSteer;
        }

        struct YawQuery
        {
            bool active = false;          // Active(session)
            bool isUserPilot = false;     // the Person is the local player's object
            bool userDriven = false;      // UserProcess::Execute ran for it this frame
            float controlSteer = 0.0f;    // controls +0xC4 after UserProcess::Execute
            bool rawValid = false;        // the unclamped steer axis was found
            float rawSteer = 0.0f;        // unclamped steer, 1.0 = the stock clamp
            float omegaSpin = 0.0f;       // of the SensitivityBlock
        };

        struct YawResult
        {
            bool drive = false;   // false: leave Person::Simulate stock this frame
            float yawRate = 0.0f; // omega.y to set, rad/s, stock sign
        };

        inline YawResult Decide(const YawQuery& q)
        {
            YawResult r;
            if (!q.active || !q.isUserPilot || !q.userDriven)
                return r;
            if (!std::isfinite(q.controlSteer) || !std::isfinite(q.omegaSpin))
                return r;
            // A class that cannot turn (omegaSpin <= 0) stays stock.
            if (!(q.omegaSpin > 0.0f) || q.omegaSpin > kMaxOmegaSpin)
                return r;
            if (std::fabs(q.controlSteer) > kMaxSteer)
                return r;
            r.drive = true;
            r.yawRate = q.omegaSpin * EffectiveSteer(q.controlSteer, q.rawValid, q.rawSteer);
            return r;
        }
    }
}
