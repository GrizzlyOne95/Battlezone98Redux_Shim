// coop_gameplay_gate.cpp -- see include/coop_gameplay_gate.h.
#include "coop_gameplay_gate.h"

#include "bzr_hooks_internal.h"
#include "coop_map.h"
#include "os_version_handshake.h"
#include "shim_log.h"

#include <atomic>

namespace BZROpenShim
{
    namespace CoopGameplay
    {
        namespace
        {
            constexpr const char* kComponent = "coopgate";

            // Classified once per MP-gate tick (game thread); read anywhere.
            std::atomic<bool> g_Coop{ false };
            std::atomic<bool> g_Host{ false };
            std::atomic<bool> g_Bzp{ false };
            // The mask every machine runs in this co-op session, once latched.
            std::atomic<uint32_t> g_Mask{ 0 };
            std::atomic<bool> g_Latched{ false };
            // Host only, before the latch: ini values seen this pass.
            uint32_t g_Recorded = 0;
            bool g_LoggedCoop = false;
        }

        void BeginRefreshPass()
        {
            const bool sp = Hooks::IsSinglePlayerSession();
            // The map INI is only read in a network game, and CoopMap caches
            // per map name.
            const bool coop = !sp && CoopMap::IsCurrentMapCoop();
            g_Coop.store(coop, std::memory_order_relaxed);
            g_Host.store(coop && OsVersionHandshake::LocalIsSessionHost(), std::memory_order_relaxed);
            const bool bzp = CoopMap::IsCurrentMapBzp();
            if (g_Bzp.exchange(bzp, std::memory_order_relaxed) != bzp)
                LogShimA(LogLevel::Info, kComponent,
                         bzp ? "[COOPGATE] BZP map: the RTS keys and Build at Nav are left to BZP"
                             : "[COOPGATE] left the BZP map");
            if (coop != g_LoggedCoop)
            {
                g_LoggedCoop = coop;
                LogShimA(LogLevel::Info, kComponent,
                         coop ? "[COOPGATE] co-op session: local features follow each player's ini, "
                                "simulation features follow the host"
                              : "[COOPGATE] left the co-op session");
            }
            g_Recorded = 0;
        }

        void EndRefreshPass()
        {
            if (!g_Coop.load(std::memory_order_relaxed) || !g_Host.load(std::memory_order_relaxed) ||
                g_Latched.load(std::memory_order_acquire))
                return;
            g_Mask.store(g_Recorded, std::memory_order_relaxed);
            g_Latched.store(true, std::memory_order_release);
            LogShimA(LogLevel::Info, kComponent, "[COOPGATE] host latched co-op feature mask 0x%08X",
                     g_Recorded);
        }

        // Live (a few memory reads, as before this gate existed): a cached
        // value would read single player in a network mission's first frame.
        bool SinglePlayer() { return Hooks::IsSinglePlayerSession(); }
        // Cached: false until the first MP-gate tick of a co-op mission.
        bool CoopSession() { return g_Coop.load(std::memory_order_relaxed); }

        bool LocalAllowed() { return CoopSession() || SinglePlayer(); }
        bool BzpMap() { return g_Bzp.load(std::memory_order_relaxed); }
        bool RtsKeysAllowed() { return !BzpMap() && LocalAllowed(); }
        bool MissionAllowed() { return CoopSession() || SinglePlayer(); }

        bool Sim(bool localEnabled, Bit bit)
        {
            if (SinglePlayer())
                return localEnabled;
            if (!CoopSession())
                return false;
            if (g_Latched.load(std::memory_order_acquire))
                return (g_Mask.load(std::memory_order_relaxed) & bit) != 0;
            if (!g_Host.load(std::memory_order_relaxed))
                return false; // guest: the host's mask has not arrived yet
            if (localEnabled)
                g_Recorded |= bit;
            return localEnabled;
        }

        bool SessionAllows(Bit bit)
        {
            if (SinglePlayer())
                return true;
            return CoopSession() && g_Latched.load(std::memory_order_acquire) &&
                   (g_Mask.load(std::memory_order_relaxed) & bit) != 0;
        }

        bool HostMaskToSend(uint32_t& mask)
        {
            if (!g_Host.load(std::memory_order_relaxed) || !g_Latched.load(std::memory_order_acquire))
                return false;
            mask = g_Mask.load(std::memory_order_relaxed);
            return true;
        }

        bool LatchGuestMask(uint32_t mask)
        {
            if (g_Host.load(std::memory_order_relaxed) || g_Latched.load(std::memory_order_acquire))
                return false;
            g_Mask.store(mask, std::memory_order_relaxed);
            g_Latched.store(true, std::memory_order_release);
            LogShimA(LogLevel::Info, kComponent, "[COOPGATE] host co-op feature mask 0x%08X latched", mask);
            return true;
        }

        void ResetSession()
        {
            if (!g_Latched.exchange(false, std::memory_order_acq_rel) && !g_Coop.load(std::memory_order_relaxed))
                return;
            g_Mask.store(0, std::memory_order_relaxed);
            g_Coop.store(false, std::memory_order_relaxed);
            g_Host.store(false, std::memory_order_relaxed);
            g_Recorded = 0;
        }
    }
}
