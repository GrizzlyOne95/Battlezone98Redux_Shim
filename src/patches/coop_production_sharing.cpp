// The feature stays fail-closed until resource-specific routing is validated.

#include "coop_production_sharing_policy.h"
#include "bzr_hooks_internal.h"
#include "game_state.h"
#include "shim_log.h"

#include <atomic>
#include <cstdarg>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = CoopProductionSharingPolicy;
        constexpr const char* kLogComponent = "coopprod";

        void LogCoop(const wchar_t* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVW(LogLevel::Info, kLogComponent, fmt, args);
            va_end(args);
        }

        std::atomic<bool> g_UnsupportedLogWritten{ false };
    }

    void TickCoopProductionSharing()
    {
    }

    bool SetCoopProductionSharingNetworkAllowed(bool allowed)
    {
        if (!allowed)
        {
            g_UnsupportedLogWritten.store(false, std::memory_order_release);
            return true;
        }

        constexpr bool kResourceRoutingVerified = false;
        const bool canActivate =
            Policy::CanActivate(true, !Hooks::IsSinglePlayerSession(), kResourceRoutingVerified);
        if (!canActivate && !g_UnsupportedLogWritten.exchange(true, std::memory_order_acq_rel))
            LogCoop(L"[COOPPROD] opt-in refused; shared resources are disabled until safe resource routing is validated\n");
        return canActivate;
    }

    void ResetCoopProductionSharing()
    {
        g_UnsupportedLogWritten.store(false, std::memory_order_release);
    }
}
