#pragma once

#include "weapon_presentation_native_policy.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace BZROpenShim::PilotFpPresentationPolicy
{
    constexpr size_t kPilotWeaponSlots = WeaponPresentation::NativePolicy::kCraftSlots;
    constexpr size_t kMaxClipNameLength = 63;
    constexpr int kMaxWeaponAmmo = 100000;
    constexpr float kMaxReloadTimeSeconds = 60.0f;
    constexpr float kMaxAmmoRegenPerSecond = 10000.0f;
    constexpr float kMaxStepDtSeconds = 0.5f;
    constexpr float kIdleSpeedSqThreshold = 0.04f; // 0.2 m/s

    enum class ReloadMode : uint8_t
    {
        Magazine = 0,
        Shell = 1,
    };

    struct PilotWeaponSlotConfig
    {
        std::string emptyAnimation;
        std::string reloadAnimation;
        std::string drawAnimation;
        int maxAmmo = 0;         // 0 = stock shared GameObject maxAmmo
        int ammoCost = 1;        // >= 1 when independent pool is active
        float reloadTime = 0.0f; // seconds; 0 = instant / no reload clip timer
        float ammoRegen = 0.0f;  // ammo per second; 0 = disabled
        ReloadMode reloadMode = ReloadMode::Magazine;

        bool HasIndependentAmmoPool() const noexcept { return maxAmmo > 0; }
        bool HasAnyPresentation() const noexcept
        {
            return !emptyAnimation.empty() || !reloadAnimation.empty() || !drawAnimation.empty();
        }
    };

    struct PilotPresentationConfig
    {
        std::string inspectAnimation;
        std::array<PilotWeaponSlotConfig, kPilotWeaponSlots> slots{};

        bool HasAnyPresentation() const noexcept
        {
            if (!inspectAnimation.empty()) return true;
            for (const auto& slot : slots)
                if (slot.HasAnyPresentation()) return true;
            return false;
        }
    };

    inline std::optional<std::string> ParseClipName(std::string_view raw)
    {
        const auto name = WeaponPresentation::NativePolicy::Name(raw);
        if (!name || name->empty() || name->size() > kMaxClipNameLength) return std::nullopt;
        return std::string(*name);
    }

    inline std::optional<int> ParseBoundedInt(std::string_view raw, int minAllowed, int maxAllowed) noexcept
    {
        raw = WeaponPresentation::NativePolicy::Trim(raw);
        if (!raw.empty() && raw.front() == '+') raw.remove_prefix(1);
        if (raw.empty()) return std::nullopt;
        int value = 0;
        const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size()) return std::nullopt;
        if (value < minAllowed || value > maxAllowed) return std::nullopt;
        return value;
    }

    inline std::optional<float> ParseBoundedFloat(std::string_view raw, float minAllowed, float maxAllowed) noexcept
    {
        const float value = WeaponPresentation::NativePolicy::Scalar(raw);
        if (!std::isfinite(value) || value < minAllowed || value > maxAllowed) return std::nullopt;
        return value;
    }

    inline std::optional<ReloadMode> ParseReloadMode(std::string_view raw)
    {
        const auto name = WeaponPresentation::NativePolicy::Name(raw);
        if (!name || name->empty()) return std::nullopt;
        const std::string lower = WeaponPresentation::NativePolicy::LowerAscii(*name);
        if (lower == "magazine") return ReloadMode::Magazine;
        if (lower == "shell") return ReloadMode::Shell;
        return std::nullopt;
    }

    // Parses a single non-modifier key name for [SinglePlayer] WeaponInspectKey.
    // Returns 0 when disabled (empty / "0" / "off" / "none") or invalid.
    inline uint16_t ParseInspectKeyVk(std::string_view raw) noexcept
    {
        raw = WeaponPresentation::NativePolicy::Trim(raw);
        if (raw.empty()) return 0;
        if (raw.size() == 1)
        {
            unsigned char c = static_cast<unsigned char>(raw[0]);
            if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - ('a' - 'A'));
            if (c >= 'A' && c <= 'Z') return static_cast<uint16_t>(c);
            if (c >= '1' && c <= '9') return static_cast<uint16_t>(c);
            return 0; // '0' disables
        }
        std::string lower;
        lower.reserve(raw.size());
        for (char ch : raw)
        {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
            lower.push_back(ch);
        }
        if (lower == "off" || lower == "none" || lower == "disabled") return 0;
        if (lower.size() >= 2 && lower[0] == 'f')
        {
            int num = 0;
            const auto parsed = std::from_chars(lower.data() + 1, lower.data() + lower.size(), num);
            if (parsed.ec == std::errc{} && parsed.ptr == lower.data() + lower.size() && num >= 1 && num <= 12)
                return static_cast<uint16_t>(0x70 + (num - 1)); // VK_F1..VK_F12
        }
        return 0;
    }

    // Extracts the lowest active weapon slot index (0..4) from Carrier::selectedMask.
    inline int ActiveSlotFromSelectedMask(uint32_t selectedMask) noexcept
    {
        for (int slot = 0; slot < static_cast<int>(kPilotWeaponSlots); ++slot)
        {
            if ((selectedMask & (1u << slot)) != 0u) return slot;
        }
        return -1;
    }

    inline bool IsStandingIdle(uint32_t animState, bool grounded, float vx, float vy, float vz) noexcept
    {
        if (animState != 0u || !grounded) return false;
        if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz)) return false;
        const float speedSq = vx * vx + vy * vy + vz * vz;
        return speedSq <= kIdleSpeedSqThreshold;
    }

    struct TickInput
    {
        float dt = 0.0f;
        uint32_t ownerHandle = 0;
        bool cockpitView = false;
        int activeSlot = -1;
        bool slotEmpty = false;
        bool standingIdle = false;
        bool shotFired = false;
        bool inspectPressed = false;
    };

    enum class ActiveChannel : uint8_t
    {
        None = 0,
        EmptyHold = 1,
        Inspect = 2,
    };

    // Pure controller for pilot FP presentation channels (emptyAnimation<N> and
    // inspectAnimation). Backend callback signature:
    //   int apply(uint32_t ownerHandle, const std::string& clip, int mode, float time, float* outLength)
    // matching EXU_OdfRecoilAnimation(handle, clip, cockpit=1, mode, time, length).
    // mode 0 = probe, 1 = apply/hold, 2 = restore.
    class PilotFpPresentationController
    {
    public:
        ActiveChannel Channel() const noexcept { return channel_; }
        uint32_t OwnerHandle() const noexcept { return ownerHandle_; }
        const std::string& ActiveClip() const noexcept { return activeClip_; }
        float ClipTime() const noexcept { return clipTime_; }
        bool EmptyYielded() const noexcept { return emptyYielded_; }

        template <class ApplyFn>
        void Reset(ApplyFn&& apply)
        {
            RestoreActive(apply);
            ownerHandle_ = 0;
            lastSlot_ = -1;
            lastEmpty_ = false;
            emptyYielded_ = false;
        }

        template <class ApplyFn>
        void Tick(const TickInput& input, const PilotPresentationConfig* config, ApplyFn&& apply)
        {
            const float dt = (std::isfinite(input.dt) && input.dt > 0.0f)
                ? (input.dt > kMaxStepDtSeconds ? kMaxStepDtSeconds : input.dt)
                : 0.0f;

            if (input.ownerHandle == 0 || !input.cockpitView || !config || !config->HasAnyPresentation())
            {
                Reset(apply);
                return;
            }

            const bool ownerChanged = (input.ownerHandle != ownerHandle_);
            const bool slotChanged = (!ownerChanged && input.activeSlot != lastSlot_);
            if (ownerChanged)
            {
                RestoreActive(apply);
                ownerHandle_ = input.ownerHandle;
                lastSlot_ = input.activeSlot;
                lastEmpty_ = input.slotEmpty;
                emptyYielded_ = false;
            }
            else if (slotChanged)
            {
                RestoreActive(apply);
                lastSlot_ = input.activeSlot;
                lastEmpty_ = input.slotEmpty;
                emptyYielded_ = false;
            }
            else if (input.slotEmpty != lastEmpty_)
            {
                lastEmpty_ = input.slotEmpty;
                emptyYielded_ = false;
            }

            const bool cancelInspect = !input.standingIdle || input.shotFired || ownerChanged || slotChanged;

            // 1. Update running inspect clip.
            if (channel_ == ActiveChannel::Inspect)
            {
                if (cancelInspect)
                {
                    RestoreActive(apply);
                }
                else
                {
                    clipTime_ += dt;
                    if (clipTime_ >= clipLength_)
                    {
                        RestoreActive(apply);
                    }
                    else
                    {
                        float length = clipLength_;
                        if (apply(ownerHandle_, activeClip_, 1, clipTime_, &length) == 0)
                        {
                            RestoreActive(apply);
                        }
                        else
                        {
                            if (std::isfinite(length) && length > 0.0f) clipLength_ = length;
                            return;
                        }
                    }
                }
            }

            // 2. Start inspect on explicit rising edge while standing idle.
            if (input.inspectPressed && !cancelInspect && !config->inspectAnimation.empty())
            {
                float length = 0.0f;
                if (apply(ownerHandle_, config->inspectAnimation, 0, 0.0f, &length) != 0 &&
                    std::isfinite(length) && length > 0.0f)
                {
                    // Suspend empty-hold while inspect owns the viewmodel.
                    if (channel_ == ActiveChannel::EmptyHold) RestoreActive(apply);
                    if (apply(ownerHandle_, config->inspectAnimation, 1, 0.0f, &length) != 0)
                    {
                        channel_ = ActiveChannel::Inspect;
                        activeClip_ = config->inspectAnimation;
                        clipTime_ = 0.0f;
                        clipLength_ = length;
                        return;
                    }
                }
            }

            // 3. Drive emptyAnimation<N> additive hold when active slot is empty.
            const bool validSlot = input.activeSlot >= 0 &&
                input.activeSlot < static_cast<int>(kPilotWeaponSlots);
            const std::string* desiredEmpty = (validSlot && input.slotEmpty)
                ? &config->slots[static_cast<size_t>(input.activeSlot)].emptyAnimation
                : nullptr;
            const bool wantEmpty = desiredEmpty && !desiredEmpty->empty();

            if (!wantEmpty)
            {
                if (channel_ == ActiveChannel::EmptyHold) RestoreActive(apply);
                return;
            }

            if (channel_ == ActiveChannel::EmptyHold)
            {
                if (activeClip_ != *desiredEmpty)
                {
                    RestoreActive(apply);
                }
                else
                {
                    clipTime_ += dt;
                    if (clipTime_ > clipLength_) clipTime_ = clipLength_;
                    float length = clipLength_;
                    if (apply(ownerHandle_, activeClip_, 1, clipTime_, &length) == 0)
                    {
                        RestoreActive(apply);
                        emptyYielded_ = true;
                    }
                    else if (std::isfinite(length) && length > 0.0f)
                    {
                        clipLength_ = length;
                    }
                    return;
                }
            }

            if (emptyYielded_) return;

            float length = 0.0f;
            if (apply(ownerHandle_, *desiredEmpty, 0, 0.0f, &length) != 0 &&
                std::isfinite(length) && length > 0.0f &&
                apply(ownerHandle_, *desiredEmpty, 1, 0.0f, &length) != 0)
            {
                channel_ = ActiveChannel::EmptyHold;
                activeClip_ = *desiredEmpty;
                clipTime_ = 0.0f;
                clipLength_ = length;
            }
            else
            {
                // Yield until owner, slot, or empty state changes (e.g. EXU/Lua owns clip or clip absent).
                emptyYielded_ = true;
            }
        }

    private:
        template <class ApplyFn>
        void RestoreActive(ApplyFn&& apply)
        {
            if (channel_ != ActiveChannel::None && ownerHandle_ != 0 && !activeClip_.empty())
            {
                apply(ownerHandle_, activeClip_, 2, 0.0f, nullptr);
            }
            channel_ = ActiveChannel::None;
            activeClip_.clear();
            clipTime_ = 0.0f;
            clipLength_ = 0.0f;
        }

        ActiveChannel channel_ = ActiveChannel::None;
        uint32_t ownerHandle_ = 0;
        int lastSlot_ = -1;
        bool lastEmpty_ = false;
        bool emptyYielded_ = false;
        std::string activeClip_;
        float clipTime_ = 0.0f;
        float clipLength_ = 0.0f;
    };
}
