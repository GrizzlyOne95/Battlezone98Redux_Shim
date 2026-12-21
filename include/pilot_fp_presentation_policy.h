#pragma once

#include "weapon_presentation_native_policy.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

    // One sound of a cue list: played `delay` seconds after its action starts.
    struct SoundCue
    {
        std::string file;
        float delay = 0.0f;
    };
    constexpr size_t kMaxSoundCues = 4;
    constexpr size_t kMaxSoundNameLength = 15; // the engine keeps names in 16-byte buffers
    constexpr float kMaxSoundDelaySeconds = 10.0f;

    struct PilotWeaponSlotConfig
    {
        std::vector<SoundCue> recoilSound; // after each local shot
        std::vector<SoundCue> reloadSound; // each reload (each shell in shell mode)
        std::vector<SoundCue> drawSound;   // on switching to this slot
        std::string emptyAnimation;
        std::string reloadAnimation;
        std::string drawAnimation;
        int maxAmmo = 0;         // 0 = stock shared GameObject maxAmmo
        int ammoCost = 1;        // >= 1 when independent pool is active
        float reloadTime = 0.0f; // seconds; 0 = instant / no reload timer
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
        std::vector<SoundCue> inspectSound;
        std::array<PilotWeaponSlotConfig, kPilotWeaponSlots> slots{};

        bool HasAnyPresentation() const noexcept
        {
            if (!inspectAnimation.empty()) return true;
            for (const auto& slot : slots)
                if (slot.HasAnyPresentation()) return true;
            return false;
        }

        bool HasAnySound() const noexcept
        {
            if (!inspectSound.empty()) return true;
            for (const auto& slot : slots)
                if (!slot.recoilSound.empty() || !slot.reloadSound.empty() || !slot.drawSound.empty()) return true;
            return false;
        }

        bool HasAnyAmmoPool() const noexcept
        {
            for (const auto& slot : slots)
                if (slot.HasIndependentAmmoPool()) return true;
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

    // "file.wav [delay], file.wav [delay]": delays in seconds, default 0.
    // Any malformed entry rejects the whole list (nullopt); "" is an empty list.
    inline std::optional<std::vector<SoundCue>> ParseSoundCues(std::string_view raw)
    {
        const auto unquoted = WeaponPresentation::NativePolicy::Name(raw);
        if (!unquoted) return std::nullopt;
        const std::string text(*unquoted);
        std::vector<SoundCue> cues;
        if (WeaponPresentation::NativePolicy::Trim(text).empty()) return cues;
        std::string_view rest = text;
        for (;;)
        {
            const size_t comma = rest.find(',');
            const auto entry = WeaponPresentation::NativePolicy::Trim(rest.substr(0, comma));
            const size_t space = entry.find_first_of(" \t");
            SoundCue cue;
            cue.file = std::string(entry.substr(0, space));
            if (cue.file.empty() || cue.file.size() > kMaxSoundNameLength || cues.size() >= kMaxSoundCues)
                return std::nullopt;
            if (space != std::string_view::npos)
            {
                const auto delay = ParseBoundedFloat(entry.substr(space), 0.0f, kMaxSoundDelaySeconds);
                if (!delay) return std::nullopt;
                cue.delay = *delay;
            }
            cues.push_back(std::move(cue));
            if (comma == std::string_view::npos) return cues;
            rest.remove_prefix(comma + 1);
        }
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

    // Parses a single non-modifier key name for [SinglePlayer] WeaponInspectKey / WeaponReloadKey.
    // Returns 0 when disabled (empty / "0" / "off" / "none") or invalid.
    inline uint16_t ParseKeyVk(std::string_view raw) noexcept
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

    inline uint16_t ParseInspectKeyVk(std::string_view raw) noexcept { return ParseKeyVk(raw); }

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

    inline bool AmmoPoolsAllowed(bool singlePlayer, bool mpGateLift) noexcept
    {
        return singlePlayer || mpGateLift;
    }

    // ---- Per-weapon pilot ammo pools (Phase 3) ------------------------------
    struct AmmoPoolTickInput
    {
        float dt = 0.0f;
        uint32_t ownerHandle = 0;
        int activeSlot = -1;
        int32_t liveCurAmmo = 0;
        int32_t liveMaxAmmo = 0;
        bool shotFired = false;
        bool reloadPressed = false;
    };

    struct AmmoPoolTickResult
    {
        bool writeNative = false;
        int32_t desiredCurAmmo = 0;
        int32_t desiredMaxAmmo = 0;
        float desiredAmmoRatio = 0.0f;
        bool activeSlotEmpty = false;
        bool reloading = false;
        bool reloadRestarted = false; // true on each new shell cycle in Shell mode
        bool slotSwitched = false;
    };

    class PilotAmmoPoolController
    {
    public:
        void Reset() noexcept
        {
            ownerHandle_ = 0;
            activeSlot_ = -1;
            stockCur_ = 0;
            stockMax_ = 0;
            lastProjectedCur_ = 0;
            lastProjectedMax_ = 0;
            hasProjection_ = false;
            slots_.fill({});
        }

        uint32_t OwnerHandle() const noexcept { return ownerHandle_; }
        // Stock cur/max to write back before Reset() when pools stop applying
        // (MP gate dropped, config gone) while the same pilot is still live;
        // false if nothing native was ever overwritten for this handle.
        bool TakeStockRestore(uint32_t liveHandle, int32_t& cur, int32_t& max) const noexcept
        {
            if (!hasProjection_ || liveHandle == 0 || liveHandle != ownerHandle_)
                return false;
            cur = stockCur_;
            max = stockMax_;
            return true;
        }
        int SlotAmmo(size_t slot) const noexcept
        {
            return slot < kPilotWeaponSlots ? slots_[slot].cur : 0;
        }
        bool IsReloading(size_t slot) const noexcept
        {
            return slot < kPilotWeaponSlots && slots_[slot].reloading;
        }

        AmmoPoolTickResult Tick(const AmmoPoolTickInput& in, const PilotPresentationConfig* config) noexcept
        {
            AmmoPoolTickResult out;
            const float dt = (std::isfinite(in.dt) && in.dt > 0.0f)
                ? (in.dt > kMaxStepDtSeconds ? kMaxStepDtSeconds : in.dt)
                : 0.0f;

            if (in.ownerHandle == 0 || !config || !config->HasAnyAmmoPool())
            {
                Reset();
                out.activeSlotEmpty = (in.liveMaxAmmo > 0 && in.liveCurAmmo <= 0);
                return out;
            }

            if (in.ownerHandle != ownerHandle_)
            {
                Reset();
                ownerHandle_ = in.ownerHandle;
                activeSlot_ = in.activeSlot;
                stockCur_ = (std::max)(0, static_cast<int>(in.liveCurAmmo));
                stockMax_ = (std::max)(0, static_cast<int>(in.liveMaxAmmo));
                for (size_t i = 0; i < kPilotWeaponSlots; ++i)
                {
                    slots_[i].cur = config->slots[i].maxAmmo;
                    slots_[i].regenAccum = 0.0f;
                    slots_[i].reloading = false;
                    slots_[i].reloadTimer = 0.0f;
                }
            }
            else if (hasProjection_)
            {
                // Reconcile native ammo changes since last tick on previous activeSlot_.
                const int liveCur = (std::max)(0, static_cast<int>(in.liveCurAmmo));
                const bool prevValid = activeSlot_ >= 0 && activeSlot_ < static_cast<int>(kPilotWeaponSlots);
                const bool prevIndependent = prevValid && config->slots[static_cast<size_t>(activeSlot_)].HasIndependentAmmoPool();

                if (liveCur < lastProjectedCur_)
                {
                    if (prevIndependent)
                    {
                        auto& prev = slots_[static_cast<size_t>(activeSlot_)];
                        const auto& slotCfg = config->slots[static_cast<size_t>(activeSlot_)];
                        if (in.shotFired && slotCfg.ammoCost > 0)
                            prev.cur = (std::max)(0, prev.cur - slotCfg.ammoCost);
                        else
                            prev.cur = (std::min)(slotCfg.maxAmmo, liveCur);
                        if (prev.reloading && slotCfg.reloadMode == ReloadMode::Shell)
                        {
                            prev.reloading = false;
                            prev.reloadTimer = 0.0f;
                        }
                    }
                    else
                    {
                        stockCur_ = (std::min)(stockMax_, liveCur);
                    }
                }
                else if (liveCur > lastProjectedCur_)
                {
                    // External refill (ammo pod, powerup, Lua SetCurAmmo).
                    const bool fullRefill = (lastProjectedMax_ > 0 && liveCur >= lastProjectedMax_);
                    if (fullRefill)
                    {
                        stockCur_ = stockMax_;
                        for (size_t i = 0; i < kPilotWeaponSlots; ++i)
                        {
                            if (config->slots[i].HasIndependentAmmoPool())
                            {
                                slots_[i].cur = config->slots[i].maxAmmo;
                                slots_[i].reloading = false;
                                slots_[i].reloadTimer = 0.0f;
                            }
                        }
                    }
                    else if (prevIndependent)
                    {
                        auto& prev = slots_[static_cast<size_t>(activeSlot_)];
                        prev.cur = (std::min)(config->slots[static_cast<size_t>(activeSlot_)].maxAmmo, liveCur);
                    }
                    else
                    {
                        stockCur_ = (std::min)(stockMax_, liveCur);
                    }
                }
            }

            // Detect weapon slot switch.
            if (in.activeSlot != activeSlot_)
            {
                if (activeSlot_ >= 0 && activeSlot_ < static_cast<int>(kPilotWeaponSlots))
                {
                    slots_[static_cast<size_t>(activeSlot_)].reloading = false;
                    slots_[static_cast<size_t>(activeSlot_)].reloadTimer = 0.0f;
                }
                activeSlot_ = in.activeSlot;
                out.slotSwitched = (activeSlot_ >= 0 && activeSlot_ < static_cast<int>(kPilotWeaponSlots));
            }

            // Per-slot passive regen.
            for (size_t i = 0; i < kPilotWeaponSlots; ++i)
            {
                const auto& cfg = config->slots[i];
                if (!cfg.HasIndependentAmmoPool() || cfg.ammoRegen <= 0.0f) continue;
                auto& st = slots_[i];
                if (st.cur >= cfg.maxAmmo)
                {
                    st.regenAccum = 0.0f;
                    continue;
                }
                st.regenAccum += dt * cfg.ammoRegen;
                const int whole = static_cast<int>(std::floor(st.regenAccum));
                if (whole > 0)
                {
                    st.cur = (std::min)(cfg.maxAmmo, st.cur + whole);
                    st.regenAccum -= static_cast<float>(whole);
                    if (st.cur >= cfg.maxAmmo) st.regenAccum = 0.0f;
                }
            }

            // Active slot reload handling.
            const bool curValid = activeSlot_ >= 0 && activeSlot_ < static_cast<int>(kPilotWeaponSlots);
            if (curValid && config->slots[static_cast<size_t>(activeSlot_)].HasIndependentAmmoPool())
            {
                const auto& cfg = config->slots[static_cast<size_t>(activeSlot_)];
                auto& st = slots_[static_cast<size_t>(activeSlot_)];

                if (in.shotFired && st.reloading && cfg.reloadMode == ReloadMode::Shell)
                {
                    st.reloading = false;
                    st.reloadTimer = 0.0f;
                }

                if (in.reloadPressed && !st.reloading && st.cur < cfg.maxAmmo)
                {
                    if (cfg.reloadTime <= 0.0f)
                    {
                        st.cur = cfg.maxAmmo;
                    }
                    else
                    {
                        st.reloading = true;
                        st.reloadTimer = 0.0f;
                    }
                }

                if (st.reloading)
                {
                    st.reloadTimer += dt;
                    if (cfg.reloadMode == ReloadMode::Shell)
                    {
                        while (st.reloadTimer >= cfg.reloadTime && st.cur < cfg.maxAmmo)
                        {
                            st.reloadTimer -= cfg.reloadTime;
                            ++st.cur;
                            if (st.cur < cfg.maxAmmo) out.reloadRestarted = true;
                        }
                        if (st.cur >= cfg.maxAmmo)
                        {
                            st.reloading = false;
                            st.reloadTimer = 0.0f;
                        }
                    }
                    else
                    {
                        if (st.reloadTimer >= cfg.reloadTime)
                        {
                            st.cur = cfg.maxAmmo;
                            st.reloading = false;
                            st.reloadTimer = 0.0f;
                        }
                    }
                }

                out.reloading = st.reloading;
                out.desiredCurAmmo = st.cur;
                out.desiredMaxAmmo = cfg.maxAmmo;
            }
            else
            {
                out.desiredCurAmmo = stockCur_;
                out.desiredMaxAmmo = stockMax_;
            }

            out.desiredAmmoRatio = (out.desiredMaxAmmo > 0)
                ? (static_cast<float>(out.desiredCurAmmo) / static_cast<float>(out.desiredMaxAmmo))
                : 0.0f;
            out.activeSlotEmpty = (out.desiredMaxAmmo > 0 && out.desiredCurAmmo <= 0);
            out.writeNative = !hasProjection_ ||
                in.liveCurAmmo != out.desiredCurAmmo ||
                in.liveMaxAmmo != out.desiredMaxAmmo;

            lastProjectedCur_ = out.desiredCurAmmo;
            lastProjectedMax_ = out.desiredMaxAmmo;
            hasProjection_ = true;
            return out;
        }

    private:
        struct SlotState
        {
            int cur = 0;
            float regenAccum = 0.0f;
            bool reloading = false;
            float reloadTimer = 0.0f;
        };

        uint32_t ownerHandle_ = 0;
        int activeSlot_ = -1;
        int stockCur_ = 0;
        int stockMax_ = 0;
        int lastProjectedCur_ = 0;
        int lastProjectedMax_ = 0;
        bool hasProjection_ = false;
        std::array<SlotState, kPilotWeaponSlots> slots_{};
    };

    // ---- Pilot FP animation presentation controller (Phase 2 + 3) -----------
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
        bool reloading = false;
        bool reloadRestarted = false;
    };

    enum class ActiveChannel : uint8_t
    {
        None = 0,
        EmptyHold = 1,
        Inspect = 2,
        Draw = 3,
        Reload = 4,
    };

    // Pure controller for pilot FP presentation channels:
    //   Priority: Reload > Draw > Inspect > EmptyHold
    // Backend callback signature:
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

            const bool validSlot = input.activeSlot >= 0 &&
                input.activeSlot < static_cast<int>(kPilotWeaponSlots);
            const PilotWeaponSlotConfig* slotCfg = validSlot
                ? &config->slots[static_cast<size_t>(input.activeSlot)]
                : nullptr;

            // 1. Reload channel (highest priority while reloading).
            const bool wantReload = input.reloading && slotCfg && !slotCfg->reloadAnimation.empty();
            if (wantReload)
            {
                if (channel_ == ActiveChannel::Reload && activeClip_ == slotCfg->reloadAnimation)
                {
                    if (input.reloadRestarted)
                        clipTime_ = 0.0f;
                    else
                        clipTime_ = (std::min)(clipTime_ + dt, clipLength_);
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
                else
                {
                    RestoreActive(apply);
                    float length = 0.0f;
                    if (apply(ownerHandle_, slotCfg->reloadAnimation, 0, 0.0f, &length) != 0 &&
                        std::isfinite(length) && length > 0.0f &&
                        apply(ownerHandle_, slotCfg->reloadAnimation, 1, 0.0f, &length) != 0)
                    {
                        channel_ = ActiveChannel::Reload;
                        activeClip_ = slotCfg->reloadAnimation;
                        clipTime_ = 0.0f;
                        clipLength_ = length;
                        return;
                    }
                }
            }
            else if (channel_ == ActiveChannel::Reload)
            {
                RestoreActive(apply);
            }

            // 2. Draw channel (triggered on weapon slot switch).
            if (slotChanged && slotCfg && !slotCfg->drawAnimation.empty() && !input.shotFired)
            {
                float length = 0.0f;
                if (apply(ownerHandle_, slotCfg->drawAnimation, 0, 0.0f, &length) != 0 &&
                    std::isfinite(length) && length > 0.0f &&
                    apply(ownerHandle_, slotCfg->drawAnimation, 1, 0.0f, &length) != 0)
                {
                    channel_ = ActiveChannel::Draw;
                    activeClip_ = slotCfg->drawAnimation;
                    clipTime_ = 0.0f;
                    clipLength_ = length;
                    return;
                }
            }
            if (channel_ == ActiveChannel::Draw)
            {
                if (input.shotFired)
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

            const bool cancelInspect = !input.standingIdle || input.shotFired || ownerChanged || slotChanged || input.reloading;

            // 3. Update running inspect clip.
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

            // 4. Start inspect on explicit rising edge while standing idle.
            if (input.inspectPressed && !cancelInspect && !config->inspectAnimation.empty())
            {
                float length = 0.0f;
                if (apply(ownerHandle_, config->inspectAnimation, 0, 0.0f, &length) != 0 &&
                    std::isfinite(length) && length > 0.0f)
                {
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

            // 5. Drive emptyAnimation<N> additive hold when active slot is empty.
            const std::string* desiredEmpty = (slotCfg && input.slotEmpty)
                ? &slotCfg->emptyAnimation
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

    // ---- Pilot FP sound cues ------------------------------------------------
    // Client-local 2D sounds timed to the presentation. One action plays at a
    // time: a new one replaces the cues still waiting, and an action that is
    // cancelled (moved, fired, switched away) drops them.
    class PilotSoundCueController
    {
    public:
        void Clear() noexcept
        {
            action_ = Action::None;
            cues_ = nullptr;
            ownerHandle_ = 0;
            reloading_ = false;
            channel_ = ActiveChannel::None;
        }

        // `channel` is the FP controller's channel after its own Tick; `config`
        // must stay valid until the next Tick or Clear.
        template <class PlayFn>
        void Tick(const TickInput& in, const PilotPresentationConfig* config, ActiveChannel channel, PlayFn&& play)
        {
            if (in.ownerHandle == 0 || !in.cockpitView || !config || !config->HasAnySound())
            {
                Clear();
                return;
            }
            const auto* slot = in.activeSlot >= 0 && in.activeSlot < static_cast<int>(kPilotWeaponSlots)
                ? &config->slots[static_cast<size_t>(in.activeSlot)] : nullptr;

            if (in.ownerHandle != ownerHandle_ || config != config_)
            {
                Clear();
                ownerHandle_ = in.ownerHandle;
                config_ = config;
                slot_ = in.activeSlot;
            }
            const bool switched = in.activeSlot != slot_;
            slot_ = in.activeSlot;

            bool started = false;
            if (switched) started = Start(Action::Draw, slot ? &slot->drawSound : nullptr);
            if (action_ == Action::Reload && !in.reloading) Stop();
            if (action_ == Action::Inspect && channel != ActiveChannel::Inspect) Stop();
            if (channel == ActiveChannel::Inspect && channel_ != ActiveChannel::Inspect)
                started = Start(Action::Inspect, &config->inspectSound);
            if (in.reloading && (!reloading_ || in.reloadRestarted))
                started = Start(Action::Reload, slot ? &slot->reloadSound : nullptr);
            if (in.shotFired) started = Start(Action::Shot, slot ? &slot->recoilSound : nullptr);
            reloading_ = in.reloading;
            channel_ = channel;

            if (!cues_) return;
            if (!started && std::isfinite(in.dt) && in.dt > 0.0f)
                time_ += (std::min)(in.dt, kMaxStepDtSeconds);
            bool waiting = false;
            for (size_t i = 0; i < cues_->size() && i < kMaxSoundCues; ++i)
            {
                if (played_ & (1u << i)) continue;
                if (time_ < (*cues_)[i].delay) { waiting = true; continue; }
                played_ |= 1u << i;
                play((*cues_)[i].file);
            }
            if (!waiting) Stop();
        }

    private:
        enum class Action : uint8_t { None, Draw, Inspect, Reload, Shot };

        void Stop() noexcept { action_ = Action::None; cues_ = nullptr; }

        bool Start(Action action, const std::vector<SoundCue>* cues) noexcept
        {
            Stop();
            if (!cues || cues->empty()) return false;
            action_ = action;
            cues_ = cues;
            time_ = 0.0f;
            played_ = 0;
            return true;
        }

        Action action_ = Action::None;
        const std::vector<SoundCue>* cues_ = nullptr;
        const PilotPresentationConfig* config_ = nullptr;
        float time_ = 0.0f;
        uint32_t played_ = 0;
        uint32_t ownerHandle_ = 0;
        int slot_ = -1;
        bool reloading_ = false;
        ActiveChannel channel_ = ActiveChannel::None;
    };
}
