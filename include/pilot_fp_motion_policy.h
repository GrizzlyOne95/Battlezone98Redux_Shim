#pragma once
// Procedural first-person motion for pilot viewmodels: a randomised spring
// kick for every shot and an eased carry offset while moving. It drives one
// bone that no animation clip may key (ODF motionBone), so it stacks with the
// authored clips. Pure maths; the native side reads the ODF and writes the
// bone. Cosmetic and local: it uses its own random stream, never the engine's.

#include "weapon_presentation_native_policy.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace BZROpenShim::PilotFpMotionPolicy
{
    constexpr size_t kSlots = 5;
    constexpr size_t kMaxBoneName = 63;
    constexpr float kMaxOffset = 0.5f;    // metres, any authored value
    constexpr float kMaxDegrees = 45.0f;  // any authored value
    constexpr float kMinKickSpeed = 4.0f, kMaxKickSpeed = 80.0f, kDefaultKickSpeed = 26.0f;
    constexpr float kPoseOffsetLimit = 0.25f, kPoseDegreesLimit = 25.0f; // stacked shots
    constexpr float kMoveSpeedMin = 1.0f; // m/s, level speed that counts as moving
    constexpr float kMoveEase = 14.0f;    // rad/s, about 0.35 s to settle
    constexpr float kMaxStep = 0.1f;

    struct Vec3 { float x = 0, y = 0, z = 0; };

    // Typical peak of one shot, metres and degrees. pitch lifts the muzzle; yaw
    // and roll are the widest swing to either side.
    struct Kick
    {
        float back = 0, up = 0, pitch = 0, yaw = 0, roll = 0;
        float speed = kDefaultKickSpeed; // spring rate, rad/s
    };

    struct Config
    {
        std::string bone;
        Vec3 moveOffset;   // metres in the bone's parent frame: left, up, forward
        Vec3 moveRotation; // degrees: pitch (muzzle up), yaw, roll
        std::array<std::optional<Kick>, kSlots> kicks{};

        bool Enabled() const noexcept { return !bone.empty(); }
    };

    // A value inherited through baseName keeps its quotes; a direct one has none.
    inline std::string_view Unquote(std::string_view raw) noexcept
    {
        raw = WeaponPresentation::NativePolicy::Trim(raw);
        if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"')
            raw = WeaponPresentation::NativePolicy::Trim(raw.substr(1, raw.size() - 2));
        return raw;
    }

    // Exactly N finite numbers within +-limit, split by spaces or commas.
    template<size_t N>
    std::optional<std::array<float, N>> ParseNumbers(std::string_view raw, const std::array<float, N>& limits) noexcept
    {
        std::array<float, N> out{};
        size_t count = 0;
        raw = Unquote(raw);
        const char* at = raw.data();
        const char* const end = at + raw.size();
        for (;;)
        {
            while (at != end && (*at == ' ' || *at == '\t' || *at == ',')) ++at;
            if (at == end) break;
            if (count == N) return std::nullopt;
            float value = 0;
            const auto parsed = std::from_chars(at, end, value);
            if (parsed.ec != std::errc{} || !std::isfinite(value) || std::fabs(value) > limits[count]) return std::nullopt;
            if (parsed.ptr != end && *parsed.ptr != ' ' && *parsed.ptr != '\t' && *parsed.ptr != ',') return std::nullopt;
            out[count++] = value;
            at = parsed.ptr;
        }
        if (count != N) return std::nullopt;
        return out;
    }

    inline std::optional<Vec3> ParseVec3(std::string_view raw, float limit) noexcept
    {
        const auto v = ParseNumbers<3>(raw, { limit, limit, limit });
        if (!v) return std::nullopt;
        return Vec3{ (*v)[0], (*v)[1], (*v)[2] };
    }

    inline std::optional<Kick> ParseKick(std::string_view raw) noexcept
    {
        const auto v = ParseNumbers<5>(raw, { kMaxOffset, kMaxOffset, kMaxDegrees, kMaxDegrees, kMaxDegrees });
        if (!v) return std::nullopt;
        return Kick{ (*v)[0], (*v)[1], (*v)[2], (*v)[3], (*v)[4] };
    }

    inline std::optional<float> ParseKickSpeed(std::string_view raw) noexcept
    {
        const auto v = ParseNumbers<1>(raw, { kMaxKickSpeed });
        if (!v || (*v)[0] < kMinKickSpeed) return std::nullopt;
        return (*v)[0];
    }

    inline std::optional<std::string> ParseBone(std::string_view raw)
    {
        raw = Unquote(raw);
        if (raw.empty() || raw.size() > kMaxBoneName) return std::nullopt;
        for (const char c : raw)
            if (static_cast<unsigned char>(c) < 0x21 || static_cast<unsigned char>(c) > 0x7e || c == '"') return std::nullopt;
        return std::string(raw);
    }

    inline bool IsMoving(uint32_t stance, bool grounded, float vx, float vz) noexcept
    {
        return stance == 0 && grounded && std::isfinite(vx) && std::isfinite(vz) &&
            vx * vx + vz * vz > kMoveSpeedMin * kMoveSpeedMin;
    }

    struct Quat { float w = 1, x = 0, y = 0, z = 0; };

    inline Quat Multiply(const Quat& a, const Quat& b) noexcept
    {
        return { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                 a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                 a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                 a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w };
    }

    struct Pose
    {
        Vec3 offset;   // metres
        Vec3 rotation; // degrees: pitch (muzzle up), yaw, roll

        // +Z forward, +Y up, +X left: raising the muzzle is a negative turn about X.
        Quat Orientation() const noexcept
        {
            constexpr float kHalfRadians = 3.14159265f / 360.0f;
            const float p = -rotation.x * kHalfRadians, y = rotation.y * kHalfRadians, r = rotation.z * kHalfRadians;
            return Multiply(Multiply({ std::cos(y), 0, std::sin(y), 0 }, { std::cos(p), std::sin(p), 0, 0 }),
                { std::cos(r), 0, 0, std::sin(r) });
        }
    };

    struct TickInput
    {
        float dt = 0;
        uint32_t owner = 0;
        int slot = -1;
        bool shotFired = false;
        bool moving = false;
    };

    class Controller
    {
    public:
        void Reset() noexcept
        {
            const uint32_t random = random_;
            const float side = lastSide_;
            *this = Controller{};
            random_ = random;
            lastSide_ = side;
        }

        // Nothing to draw and nothing in motion: the bone may stay at rest.
        bool AtRest() const noexcept { return atRest_; }
        uint32_t Owner() const noexcept { return owner_; }

        Pose Tick(const TickInput& input, const Config& config) noexcept
        {
            if (input.owner != owner_) { Reset(); owner_ = input.owner; }
            if (input.shotFired && input.slot >= 0 && input.slot < static_cast<int>(kSlots) && config.kicks[input.slot])
                Fire(*config.kicks[input.slot]);

            float left = std::isfinite(input.dt) ? (std::clamp)(input.dt, 0.0f, kMaxStep) : 0.0f;
            const float target = input.moving ? 1.0f : 0.0f;
            while (left > 0)
            {
                const float h = (std::min)(left, 0.002f);
                left -= h;
                for (auto& axis : axes_)
                {
                    axis.velocity += (-speed_ * speed_ * axis.value - 2 * kDamping * speed_ * axis.velocity) * h;
                    axis.value += axis.velocity * h;
                }
                move_.velocity += (kMoveEase * kMoveEase * (target - move_.value) - 2 * kMoveEase * move_.velocity) * h;
                move_.value += move_.velocity * h;
            }

            bool still = std::fabs(move_.value - target) < 1e-4f && std::fabs(move_.velocity) < 1e-3f;
            if (still) move_ = { target, 0 };
            for (const auto& axis : axes_)
                still = still && std::fabs(axis.value) < 1e-5f && std::fabs(axis.velocity) < 1e-3f;
            if (still) for (auto& axis : axes_) axis = {};
            atRest_ = still && target == 0;

            const float m = move_.value;
            auto limit = [](float value, float most) { return (std::clamp)(value, -most, most); };
            Pose pose;
            pose.offset = { config.moveOffset.x * m,
                config.moveOffset.y * m + limit(axes_[Up].value, kPoseOffsetLimit),
                config.moveOffset.z * m - limit(axes_[Back].value, kPoseOffsetLimit) };
            pose.rotation = { config.moveRotation.x * m + limit(axes_[Pitch].value, kPoseDegreesLimit),
                config.moveRotation.y * m + limit(axes_[Yaw].value, kPoseDegreesLimit),
                config.moveRotation.z * m + limit(axes_[Roll].value, kPoseDegreesLimit) };
            return pose;
        }

    private:
        enum Axis { Back, Up, Pitch, Yaw, Roll, AxisCount };
        struct State { float value = 0, velocity = 0; };
        static constexpr float kDamping = 0.5f; // one small overshoot, then still
        static constexpr float kPeakPerImpulse = 0.5463f; // peak of that spring for a speed-sized impulse

        float Random(float low, float high) noexcept
        {
            random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
            return low + (high - low) * (static_cast<float>(random_ >> 8) / 16777215.0f);
        }

        void Fire(const Kick& kick) noexcept
        {
            // Never the same side pull twice in a row.
            float side = Random(-1, 1);
            if (std::fabs(side - lastSide_) < 0.5f) side = lastSide_ > 0 ? side - 1.0f : side + 1.0f;
            side = (std::clamp)(side, -1.0f, 1.0f);
            lastSide_ = side;
            speed_ = kick.speed;
            const float impulse = speed_ / kPeakPerImpulse;
            axes_[Back].velocity += kick.back * Random(0.85f, 1.15f) * impulse;
            axes_[Up].velocity += kick.up * Random(0.6f, 1.4f) * impulse;
            axes_[Pitch].velocity += kick.pitch * Random(0.75f, 1.25f) * impulse;
            axes_[Yaw].velocity += kick.yaw * side * impulse;
            axes_[Roll].velocity += kick.roll * (0.6f * side + 0.4f * Random(-1, 1)) * impulse;
        }

        std::array<State, AxisCount> axes_{};
        State move_;
        float speed_ = kDefaultKickSpeed;
        float lastSide_ = 0;
        uint32_t owner_ = 0;
        uint32_t random_ = 0x9E3779B9u;
        bool atRest_ = true;
    };
}
