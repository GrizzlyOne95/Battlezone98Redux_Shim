#pragma once

#include <cstdint>

namespace BZROpenShim
{
    enum class LegacyHudRadarRowStatus : uint8_t
    {
        Bound,
        Mismatch,
        PermanentFailure,
    };

    enum class LegacyHudRadarStepResult : uint8_t
    {
        NoOp,              // Already installed, permanently failed, or throttled
        Installed,         // Bound all radar rows and installed the backdrop hook
        DeferredFirstTime, // First retryable failure (Mismatch or redirect refusal)
        DeferredAgain,     // Subsequent retryable failure (caller stays quiet)
        PermanentFailure,  // Unrecoverable row failure (Missing / Unreadable / zero address)
    };

    struct LegacyHudRadarAddresses
    {
        uint32_t radarCall = 0;
        uint32_t radarBackdrop = 0;
        uint32_t radarRadius = 0;
        uint32_t radarCx = 0;
        uint32_t radarCy = 0;
    };

    // Binds and installs the Legacy 1.5 HUD radar backdrop independently of the
    // rest of the 1.5 HUD so an external owner of the radar backdrop call site
    // (such as EXU's exu.SetRadarPresentation NOPing LegacyHudRadarBackdropCall)
    // only defers the radar backdrop and recovers automatically once the site
    // returns to stock bytes.
    struct LegacyHudRadarBinder
    {
        static constexpr uint32_t kRetryIntervalMs = 500;

        enum class State : uint8_t
        {
            Untried,
            Deferred,
            Installed,
            Failed,
        };

        State state = State::Untried;
        uint32_t lastAttemptTick = 0;
        bool deferredLogged = false;
        LegacyHudRadarAddresses addresses{};

        bool Installed() const { return state == State::Installed; }
        bool PermanentlyFailed() const { return state == State::Failed; }

        template <typename ResolveFn, typename InstallFn>
        LegacyHudRadarStepResult TryBindAndInstall(
            uint32_t nowTick,
            ResolveFn&& resolveFn,
            InstallFn&& installFn,
            const char** outFailedRow = nullptr)
        {
            if (outFailedRow)
                *outFailedRow = nullptr;

            if (state == State::Installed || state == State::Failed)
                return LegacyHudRadarStepResult::NoOp;

            if (state == State::Deferred &&
                static_cast<uint32_t>(nowTick - lastAttemptTick) < kRetryIntervalMs)
            {
                return LegacyHudRadarStepResult::NoOp;
            }

            lastAttemptTick = nowTick;

            struct RowSpec
            {
                const char* name;
                uint32_t LegacyHudRadarAddresses::* field;
            };
            static constexpr RowSpec kRows[5] = {
                {"LegacyHudRadarBackdropCall", &LegacyHudRadarAddresses::radarCall},
                {"LegacyHudRadarBackdrop", &LegacyHudRadarAddresses::radarBackdrop},
                {"RadarProjRadius", &LegacyHudRadarAddresses::radarRadius},
                {"RadarProjCentreX", &LegacyHudRadarAddresses::radarCx},
                {"RadarProjCentreY", &LegacyHudRadarAddresses::radarCy},
            };

            LegacyHudRadarAddresses candidate{};
            const char* mismatchRow = nullptr;
            for (const RowSpec& row : kRows)
            {
                uint32_t addr = 0;
                const LegacyHudRadarRowStatus status = resolveFn(row.name, addr);
                if (status == LegacyHudRadarRowStatus::PermanentFailure ||
                    (status == LegacyHudRadarRowStatus::Bound && addr == 0))
                {
                    state = State::Failed;
                    addresses = {};
                    if (outFailedRow)
                        *outFailedRow = row.name;
                    return LegacyHudRadarStepResult::PermanentFailure;
                }
                if (status == LegacyHudRadarRowStatus::Mismatch)
                {
                    if (!mismatchRow)
                        mismatchRow = row.name;
                    continue;
                }
                candidate.*(row.field) = addr;
            }

            if (mismatchRow != nullptr)
            {
                state = State::Deferred;
                addresses = {};
                if (outFailedRow)
                    *outFailedRow = mismatchRow;
                if (!deferredLogged)
                {
                    deferredLogged = true;
                    return LegacyHudRadarStepResult::DeferredFirstTime;
                }
                return LegacyHudRadarStepResult::DeferredAgain;
            }

            addresses = candidate;
            if (!installFn(addresses))
            {
                state = State::Deferred;
                addresses = {};
                if (outFailedRow)
                    *outFailedRow = "LegacyHudRadarBackdropCall";
                if (!deferredLogged)
                {
                    deferredLogged = true;
                    return LegacyHudRadarStepResult::DeferredFirstTime;
                }
                return LegacyHudRadarStepResult::DeferredAgain;
            }

            state = State::Installed;
            return LegacyHudRadarStepResult::Installed;
        }
    };
}
