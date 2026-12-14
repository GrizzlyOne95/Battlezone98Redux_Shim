#pragma once

// Pure, engine-independent controller vibration policy (#1476).
//
// The runtime (ui_controller.cpp) samples the local player's craft once a
// frame through the read-only accessor rows the HUD already uses (handle,
// hull, hull maximum, ammo) and passes the sample here. Nothing is hooked
// and nothing the game reads is written, so it behaves the same in single
// player and multiplayer.
//
//   Hull drops on the same craft   -> a hit: both motors, scaled by how much
//                                     of the hull the hit took.
//   Ammo drops while the pad's fire
//   or special input was just used -> a shot: a short, light pulse on the
//                                     small motor only.
//
// A new craft (hop out, snipe, respawn, new mission) or an unreadable sample
// only resets the baseline, so stepping into a damaged tank is not a "hit".
// With vibration off, an invalid sample, or no pulse running, the motors
// are zero.

#include <cmath>
#include <cstdint>

namespace BZROpenShim::ControllerRumble
{
    struct Config
    {
        // [General] ControllerVibration: 0 = off, 1-100 = strength percent.
        int strengthPercent = 0;
    };

    struct Sample
    {
        bool valid = false;      // false: no readable local craft this frame
        uint32_t handle = 0;     // craft identity; a change resets the baseline
        float health = 0.0f;
        float maxHealth = 0.0f;
        uint32_t ammo = 0;
    };

    // XInput motor speeds: left is the heavy low-frequency motor, right the
    // light high-frequency one.
    struct Motors
    {
        uint16_t left = 0;
        uint16_t right = 0;
    };

    constexpr int ClampStrengthPercent(int percent) noexcept
    {
        return percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    }

    // Same sanity bounds the HUD sampler applies before trusting a craft.
    inline bool SampleLooksSane(const Sample& sample) noexcept
    {
        return sample.valid && sample.handle != 0 &&
               std::isfinite(sample.health) && std::isfinite(sample.maxHealth) &&
               sample.health >= 0.0f && sample.maxHealth > 0.0f &&
               sample.health <= 100000000.0f && sample.maxHealth <= 100000000.0f &&
               sample.ammo <= 100000000u;
    }

    // A hit that takes this share of the hull (or more) is a full-strength
    // pulse; smaller hits scale down to kMinHitLevel.
    inline constexpr float kFullHitHullShare = 0.20f;
    inline constexpr float kMinHitLevel = 0.30f;
    // A hull loss must pass this share to pulse. Smaller losses are kept in
    // the baseline and add up over frames (float noise never does: it has no
    // net direction, and any gain resets the baseline).
    inline constexpr float kHitNoiseShare = 0.002f;
    inline constexpr float kHitMinSeconds = 0.12f;
    inline constexpr float kHitExtraSeconds = 0.28f;
    inline constexpr float kHitFadeSeconds = 0.12f;
    inline constexpr float kShotLevel = 0.35f;
    inline constexpr float kShotSeconds = 0.07f;
    // How long after the pad's fire/special input an ammo drop still counts
    // as the player's own shot.
    inline constexpr float kFireInputWindowSeconds = 0.30f;

    class Processor
    {
    public:
        void Reset() noexcept
        {
            hasBaseline_ = false;
            baseHandle_ = 0;
            baseHealth_ = 0.0f;
            baseAmmo_ = 0;
            hitLevel_ = 0.0f;
            hitSecondsLeft_ = 0.0f;
            shotSecondsLeft_ = 0.0f;
            fireWindowLeft_ = 0.0f;
        }

        // `fireInput`: the pad's fire or special action is active this frame.
        Motors Step(const Sample& sample, bool fireInput, float dtSec, const Config& cfg) noexcept
        {
            const int strength = ClampStrengthPercent(cfg.strengthPercent);
            if (strength <= 0 || !SampleLooksSane(sample))
            {
                Reset();
                return {};
            }

            const float dt = (dtSec > 0.0f && dtSec == dtSec)
                ? (dtSec > 0.1f ? 0.1f : dtSec)
                : 0.0f;

            // Run down what is already playing before adding this frame's.
            hitSecondsLeft_ = hitSecondsLeft_ > dt ? hitSecondsLeft_ - dt : 0.0f;
            shotSecondsLeft_ = shotSecondsLeft_ > dt ? shotSecondsLeft_ - dt : 0.0f;
            fireWindowLeft_ = fireWindowLeft_ > dt ? fireWindowLeft_ - dt : 0.0f;
            if (hitSecondsLeft_ <= 0.0f)
                hitLevel_ = 0.0f;
            if (fireInput)
                fireWindowLeft_ = kFireInputWindowSeconds;

            if (!hasBaseline_ || sample.handle != baseHandle_)
            {
                // New craft: take its numbers as the baseline and drop any
                // pulse that belonged to the craft before it.
                hitLevel_ = 0.0f;
                hitSecondsLeft_ = 0.0f;
                shotSecondsLeft_ = 0.0f;
            }
            else
            {
                const float lost = baseHealth_ - sample.health;
                if (lost > sample.maxHealth * kHitNoiseShare)
                {
                    float level = lost / (sample.maxHealth * kFullHitHullShare);
                    level = level < kMinHitLevel ? kMinHitLevel : (level > 1.0f ? 1.0f : level);
                    if (level > hitLevel_ || hitSecondsLeft_ <= 0.0f)
                        hitLevel_ = level;
                    const float seconds = kHitMinSeconds + kHitExtraSeconds * level;
                    if (seconds > hitSecondsLeft_)
                        hitSecondsLeft_ = seconds;
                }
                if (sample.ammo < baseAmmo_ && fireWindowLeft_ > 0.0f)
                    shotSecondsLeft_ = kShotSeconds;
            }
            // A loss too small to count this frame stays in the baseline, so a
            // steady stream of light hits adds up to a pulse at any frame
            // rate. Gains (repair) and counted hits move the baseline.
            const bool sameCraft = hasBaseline_ && sample.handle == baseHandle_;
            const float smallLoss = sameCraft ? baseHealth_ - sample.health : 0.0f;
            const bool keepHealthBase =
                smallLoss > 0.0f && smallLoss <= sample.maxHealth * kHitNoiseShare;
            hasBaseline_ = true;
            baseHandle_ = sample.handle;
            if (!keepHealthBase)
                baseHealth_ = sample.health;
            baseAmmo_ = sample.ammo;

            // A hit fades out over its last kHitFadeSeconds.
            float hit = 0.0f;
            if (hitSecondsLeft_ > 0.0f)
            {
                const float fade = hitSecondsLeft_ >= kHitFadeSeconds
                    ? 1.0f
                    : hitSecondsLeft_ / kHitFadeSeconds;
                hit = hitLevel_ * fade;
            }
            const float shot = shotSecondsLeft_ > 0.0f ? kShotLevel : 0.0f;

            const float scale = static_cast<float>(strength) * 0.01f;
            const float left = hit * scale;
            const float halfHit = hit * 0.5f;
            const float right = (shot > halfHit ? shot : halfHit) * scale;
            return { ToMotor(left), ToMotor(right) };
        }

    private:
        static uint16_t ToMotor(float level) noexcept
        {
            if (!(level > 0.0f))
                return 0;
            if (level >= 1.0f)
                return 65535;
            return static_cast<uint16_t>(level * 65535.0f);
        }

        bool hasBaseline_ = false;
        uint32_t baseHandle_ = 0;
        float baseHealth_ = 0.0f;
        uint32_t baseAmmo_ = 0;
        float hitLevel_ = 0.0f;
        float hitSecondsLeft_ = 0.0f;
        float shotSecondsLeft_ = 0.0f;
        float fireWindowLeft_ = 0.0f;
    };
} // namespace BZROpenShim::ControllerRumble
