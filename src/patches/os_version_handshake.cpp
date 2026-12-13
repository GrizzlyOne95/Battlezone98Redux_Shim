// os_version_handshake.cpp -- every OpenShim peer announces its build, so
// all-OpenShim features can tell when every player in a network game runs the
// same OpenShim version.
//
// Wire: one 17-byte 'O','V' message (os_version_handshake_policy.h: the 8-byte
// base, the match-modifier field and the companion field) broadcast through
// Net::BroadcastSend(buf, 17, 1, 1), the reliable broadcast the Lua Send
// binding and mp_mission_end_sync.cpp use. Sent when this machine enters a
// network game and every 2 s for 30 s after any change in the session's player
// count (late joiners) or in the announced content, then not at all.
//
// Stock peers. Net::Receive 0x00570500 (decompile FUN_00570500-00570500.c)
// routes a message whose first byte is '_' to the Lua path (:80) and otherwise
// tests the little-endian tag against a fixed if/switch chain (:96-:299). 0x564F
// is above 0x5348 and above 0x5370, so it reaches the `uVar1 < 0x6f79` branch
// (:252), which only tests 0x6f78, 0x5450, 0x616c and 0x6f69; there is no
// default case and no log, so a stock peer drops it silently, exactly as it
// does the existing 'ME', 'SD', 'SK' and 'TY' tags (Net::Receive identity in
// scripts/patches.json; Docs/Archive/2026/MP_MISSION_END_SYNC_20261027.md:16).
//
// Players: Net::NextPlayer(0) walks the player map; Player+0x28 is the short
// net id (the same id Net::Receive's senderId carries: the ping check
// FUN_00576B70:50 compares it with the local id 0x009180D4 that Net::Receive
// compares senderId with at :81) and Player+0x8E is set on the local player
// (FUN_00578640:10). Same offsets as lobby_drop_keeps_match.cpp.
//
// Everything engine-facing runs on the game thread (Tick from the world
// render-queue hook, the handler from Net::Execute). The queries read atomics
// that Tick publishes, so net_optimizer's globals thread may call them.

#include "os_version_handshake.h"
#include "coop_gameplay_gate.h"
#include "os_version_handshake_policy.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "coop_map.h"
#include "env_switch_table.h"
#include "mp_loading_screen.h"
#include "hook_engine.h"
#include "lobby_team_commands.h"
#include "net_tag_dispatch.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace BZROpenShim
{
    namespace OsVersionHandshake
    {
        namespace
        {
            constexpr const char* kComponent = "OSVER";
            constexpr int kSessionInGame = 4;
            constexpr uintptr_t kSessionStateOffset = 8;
            constexpr uintptr_t kPlayerShortIdOffset = 0x28;
            constexpr uintptr_t kPlayerIsLocalOffset = 0x8E;
            constexpr int kMaxPlayerWalk = 64;
            constexpr ULONGLONG kTickIntervalMs = 200;

            using FnBroadcastSend = char(__cdecl*)(const void* buf, unsigned len, int p3, char p4);
            using FnIsHost = unsigned char(__cdecl*)();
            using FnIsPlayerHost = unsigned char(__cdecl*)(int playerId);
            using FnLocalPlayerId = uint16_t(__cdecl*)();
            using FnNextPlayer = uintptr_t(__cdecl*)(uintptr_t player);

            std::atomic<bool> g_Done{ false };
            bool g_Installed = false;
            FnBroadcastSend g_Send = nullptr;
            FnIsHost g_IsHost = nullptr;
            FnIsPlayerHost g_IsPlayerHost = nullptr;
            FnLocalPlayerId g_LocalPlayerId = nullptr;
            FnNextPlayer g_NextPlayer = nullptr;
            uintptr_t g_SessionPtrAddr = 0;
            uint32_t g_LocalHash = 0;

            SRWLOCK g_Lock = SRWLOCK_INIT;
            PeerTable g_Table; // under g_Lock
            ResendSchedule g_Schedule;
            ULONGLONG g_NextTick = 0;
            bool g_WasNetGame = false;
            bool g_IniLift = false;

            std::atomic<bool> g_AllMatch{ false };
            std::atomic<bool> g_GateLift{ false };
            std::atomic<bool> g_IsHostSnapshot{ false };

            // Match-modifier state to announce: (scrap << 16) | damage, 0 =
            // not active (a valid value is never 0).
            std::atomic<uint32_t> g_LocalMods{ 0 };
            // Companion (EXU) version hash to announce; 0 = none registered.
            std::atomic<uint32_t> g_LocalCompanion{ 0 };
            std::atomic<bool> g_AllCompanion{ false };
            std::atomic<int> g_PeerCount{ 0 };

            // 'T','B' co-op turbo broadcast (global_turbo.cpp): the host
            // sends its clamped effective mode (one byte); guests store
            // the last value from a verified host sender. -1 = none yet.
            constexpr uint16_t kTurboTag = static_cast<uint16_t>('T') |
                (static_cast<uint16_t>('B') << 8);
            std::atomic<int> g_HostTurboMode{ -1 };
            // Pending 'TB' from the receive thread: sender + mode, verified
            // and latched by Tick on the game thread (SafeIsPlayerHost is
            // an engine call; peers must not flip sim state mid-tick).
            std::atomic<int> g_TurboPendingMode{ -1 };
            std::atomic<unsigned> g_TurboPendingSender{ 0 };
            bool g_TurboLocked = false;      // Tick-owned
            int g_TurboLogged = -1;
            ULONGLONG g_TurboSessionStart = 0;
            ULONGLONG g_TurboLastSendTick = 0;
            int g_TurboLastSent = -1;
            int g_TurboLatchedMode = -1;     // host: first mode sent this session
            int g_TurboLastPeerCount = -1;
            // 'C','G' co-op gameplay mask (coop_gameplay_gate.cpp): the host's
            // latched feature mask, 8 bytes: tag, version 1, pad, mask (LE).
            // Same flow as 'TB': the receive thread queues, Tick verifies the
            // host sender and latches; the next MP-gate pass applies it.
            constexpr uint16_t kCoopGateTag = static_cast<uint16_t>('C') |
                (static_cast<uint16_t>('G') << 8);
            constexpr uint8_t kCoopGateVersion = 1;
            std::atomic<bool> g_CoopGatePending{ false };
            std::atomic<uint32_t> g_CoopGatePendingMask{ 0 };
            std::atomic<unsigned> g_CoopGatePendingSender{ 0 };
            bool g_CoopGateSent = false;
            ULONGLONG g_CoopGateLastSendTick = 0;
            ULONGLONG g_CoopGateFirstSendTick = 0;
            int g_CoopGateLastPeerCount = -1;
            uint8_t g_LastSent[kPacketLenWithCompanion] = {};
            bool g_HaveLastSent = false;

            // The remote ids of the last Tick, for QueryMatchMods (under
            // g_Lock), and the peer-set generation.
            uint16_t g_LastIds[kMaxPeers] = {};
            std::size_t g_LastCount = 0;
            bool g_LastNetGame = false;
            uint32_t g_PeerSetGen = 0;

            // Change-only log state.
            // Start at the out-of-game state so menus and single player stay
            // silent.
            unsigned g_LoggedPeers = 0;
            unsigned g_LoggedMatched = 0;
            int g_LoggedAll = 0;
            int g_LoggedLift = 0;
            bool g_LoggedCompanionValid = false;
            unsigned g_LoggedCompanionMatched = 0;
            int g_LoggedCompanionAll = 0;
            uint32_t g_LoggedCompanionLocal = 0;

            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_OS_VERSION_HANDSHAKE", "BZR_DISABLE_OS_VERSION_HANDSHAKE" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            bool SafeReadU32(uintptr_t address, uint32_t& out)
            {
                __try { out = *reinterpret_cast<const uint32_t*>(address); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool SessionInGame()
            {
                uint32_t session = 0;
                uint32_t state = 0;
                return SafeReadU32(g_SessionPtrAddr, session) && session != 0 &&
                       SafeReadU32(session + kSessionStateOffset, state) &&
                       static_cast<int>(state) == kSessionInGame;
            }

            uint16_t SafeLocalId()
            {
                __try { return g_LocalPlayerId(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
            }

            bool SafeIsHost()
            {
                __try { return g_IsHost() != 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool SafeIsPlayerHost(uint16_t id)
            {
                __try { return g_IsPlayerHost(static_cast<int>(static_cast<short>(id))) != 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            char SafeSend(const uint8_t* packet, unsigned len)
            {
                __try { return g_Send(packet, len, 1, 1); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
            }

            // Remote short ids now in the player map; -1 if the walk faulted
            // or found more than kMaxPeers remotes.
            // No C++ objects with destructors: __try cannot share their frame.
            int CollectRemoteIds(uint16_t localId, uint16_t (&ids)[kMaxPeers])
            {
                int n = 0;
                __try
                {
                    uintptr_t p = g_NextPlayer(0);
                    for (int i = 0; p && i < kMaxPlayerWalk; ++i, p = g_NextPlayer(p))
                    {
                        const uint8_t isLocal = *reinterpret_cast<const uint8_t*>(p + kPlayerIsLocalOffset);
                        const uint16_t id = *reinterpret_cast<const uint16_t*>(p + kPlayerShortIdOffset);
                        if (isLocal || id == 0 || id == localId)
                            continue;
                        if (n >= static_cast<int>(kMaxPeers))
                            return -1; // more remotes than we track: fail closed
                        ids[n++] = id;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return -1;
                }
                return n;
            }

            void Publish(const MatchResult& r, bool isHost, bool lift)
            {
                g_AllMatch.store(r.all, std::memory_order_release);
                g_GateLift.store(lift, std::memory_order_release);
                g_IsHostSnapshot.store(isHost, std::memory_order_release);
                if (r.peers != g_LoggedPeers || r.matched != g_LoggedMatched ||
                    static_cast<int>(r.all) != g_LoggedAll || static_cast<int>(lift) != g_LoggedLift)
                {
                    g_LoggedPeers = r.peers;
                    g_LoggedMatched = r.matched;
                    g_LoggedAll = r.all ? 1 : 0;
                    g_LoggedLift = lift ? 1 : 0;
                    LogShimA(LogLevel::Info, kComponent, "peers=%u matched=%u all=%d lift=%d host=%d",
                             r.peers, r.matched, g_LoggedAll, g_LoggedLift, isHost ? 1 : 0);
                }
            }

            // Change-only, and only inside a network game in which this
            // machine registered a companion, so builds without EXU and menus
            // log nothing new.
            void PublishCompanion(const CompanionMatch& c, bool netGame, uint32_t localCompanion)
            {
                g_AllCompanion.store(c.all, std::memory_order_release);
                if (!netGame || localCompanion == 0)
                {
                    g_LoggedCompanionValid = false;
                    return;
                }
                if (g_LoggedCompanionValid && c.matched == g_LoggedCompanionMatched &&
                    static_cast<int>(c.all) == g_LoggedCompanionAll && localCompanion == g_LoggedCompanionLocal)
                    return;
                g_LoggedCompanionValid = true;
                g_LoggedCompanionMatched = c.matched;
                g_LoggedCompanionAll = c.all ? 1 : 0;
                g_LoggedCompanionLocal = localCompanion;
                LogShimA(LogLevel::Info, kComponent, "companion peers=%u matched=%u all=%d local=%08X", c.peers,
                         c.matched, g_LoggedCompanionAll, localCompanion);
            }

            // Per-peer status for the log. state: 0 no OpenShim message,
            // 1 other build (hash kept), 2 matched.
            struct PeerStatus
            {
                uint16_t id = 0;
                uint8_t state = 0;
                uint32_t hash = 0;
                uint32_t companion = 0; // the peer's companion hash, 0 = none or no field
            };
            PeerStatus g_LoggedStatus[kMaxPeers];
            std::size_t g_LoggedStatusCount = 0;
            bool g_LoggedStatusValid = false;

            // Game thread, after Publish. Logs one line per remote peer, only
            // when any peer's id/status changed since the last such log.
            void LogPeerStatuses(const PeerStatus* st, std::size_t n)
            {
                bool same = g_LoggedStatusValid && n == g_LoggedStatusCount;
                for (std::size_t i = 0; same && i < n; ++i)
                    same = st[i].id == g_LoggedStatus[i].id && st[i].state == g_LoggedStatus[i].state &&
                           st[i].hash == g_LoggedStatus[i].hash && st[i].companion == g_LoggedStatus[i].companion;
                if (same)
                    return;
                g_LoggedStatusValid = true;
                g_LoggedStatusCount = n;
                for (std::size_t i = 0; i < n; ++i)
                    g_LoggedStatus[i] = st[i];
                for (std::size_t i = 0; i < n; ++i)
                {
                    char name[64] = {};
                    if (!LobbyNameForMiniId(st[i].id, name, sizeof(name)))
                        std::snprintf(name, sizeof(name), "?");
                    if (st[i].state == 2)
                        LogShimA(LogLevel::Info, kComponent,
                                 "peer id=%u name=\"%s\": matched (build %08X) companion %08X",
                                 static_cast<unsigned>(st[i].id), name, st[i].hash, st[i].companion);
                    else if (st[i].state == 1)
                        LogShimA(LogLevel::Info, kComponent,
                                 "peer id=%u name=\"%s\": OpenShim build %08X (mismatch, ours %08X) companion %08X",
                                 static_cast<unsigned>(st[i].id), name, st[i].hash, g_LocalHash, st[i].companion);
                    else
                        LogShimA(LogLevel::Info, kComponent,
                                 "peer id=%u name=\"%s\": no OpenShim message received (stock game or older OpenShim)",
                                 static_cast<unsigned>(st[i].id), name);
                }
            }

            bool SameIdSet(const uint16_t* a, std::size_t na, const uint16_t* b, std::size_t nb)
            {
                if (na != nb)
                    return false;
                for (std::size_t i = 0; i < na; ++i)
                {
                    bool found = false;
                    for (std::size_t j = 0; j < nb && !found; ++j)
                        found = a[i] == b[j];
                    if (!found)
                        return false;
                }
                return true;
            }

            // Under g_Lock. Bumps the generation when the remote set changes
            // or a network game starts.
            void StoreIds(bool netGame, const uint16_t* ids, std::size_t n)
            {
                if (netGame != g_LastNetGame || !SameIdSet(ids, n, g_LastIds, g_LastCount))
                    ++g_PeerSetGen;
                g_LastNetGame = netGame;
                g_LastCount = n;
                for (std::size_t i = 0; i < n; ++i)
                    g_LastIds[i] = ids[i];
            }

            // Registered with NetTagDispatch. Our tag is always consumed;
            // anything malformed is dropped (stock would drop it too).
            bool ReceiveHandler(unsigned senderId, const unsigned char* buf, unsigned len)
            {
                Announcement a;
                if (!DecodePacket(buf, len, a))
                    return true;
                const uint16_t id = static_cast<uint16_t>(senderId & 0xFFFF);
                if (id == 0 || id == SafeLocalId())
                    return true;
                AcquireSRWLockExclusive(&g_Lock);
                const bool stored = g_Table.Record(id, a);
                ReleaseSRWLockExclusive(&g_Lock);
                if (!stored)
                    LogShimA(LogLevel::Warn, kComponent, "peer table full; ignored announcement from %u", id);
                return true;
            }

            // 'TB' handler (Net::Execute thread): queue the mode only.
            // Verification (host sender) and latching happen in Tick on
            // the game thread, so no engine call runs here and peers
            // cannot flip sim state on packet-arrival timing.
            bool TurboReceiveHandler(unsigned senderId, const unsigned char* buf, unsigned len)
            {
                if (len < 4)
                    return true;
                const uint16_t id = static_cast<uint16_t>(senderId & 0xFFFF);
                if (id == 0 || id == SafeLocalId())
                    return true;
                const int mode = buf[2];
                if (mode > 3)
                    return true;
                g_TurboPendingSender.store(id, std::memory_order_release);
                g_TurboPendingMode.store(mode, std::memory_order_release);
                return true;
            }

            void ConsumePendingTurbo()
            {
                const int mode = g_TurboPendingMode.exchange(-1, std::memory_order_acq_rel);
                if (mode < 0 || g_TurboLocked)
                    return;
                const unsigned sender = g_TurboPendingSender.load(std::memory_order_acquire);
                if (sender == 0 || !SafeIsPlayerHost(static_cast<uint16_t>(sender & 0xFFFF)))
                    return;
                g_HostTurboMode.store(mode, std::memory_order_release);
                g_TurboLocked = true;
                // Re-cache now so this machine's units switch on this tick,
                // not at the next MP-gate refresh.
                ::BZROpenShim::Hooks::RefreshGlobalTurboPatchState();
                if (g_TurboLogged != mode)
                {
                    g_TurboLogged = mode;
                    LogShimA(LogLevel::Info, kComponent,
                             "host co-op turbo mode=%u (latched)", static_cast<unsigned>(mode));
                }
            }

            // 'CG' handler (Net::Execute thread): queue only.
            bool CoopGateReceiveHandler(unsigned senderId, const unsigned char* buf, unsigned len)
            {
                if (len < 8 || buf[2] != kCoopGateVersion)
                    return true;
                const uint16_t id = static_cast<uint16_t>(senderId & 0xFFFF);
                if (id == 0 || id == SafeLocalId())
                    return true;
                const uint32_t mask = static_cast<uint32_t>(buf[4]) | (static_cast<uint32_t>(buf[5]) << 8) |
                                      (static_cast<uint32_t>(buf[6]) << 16) | (static_cast<uint32_t>(buf[7]) << 24);
                g_CoopGatePendingMask.store(mask, std::memory_order_relaxed);
                g_CoopGatePendingSender.store(id, std::memory_order_relaxed);
                g_CoopGatePending.store(true, std::memory_order_release);
                return true;
            }

            void ConsumePendingCoopGate()
            {
                if (!g_CoopGatePending.exchange(false, std::memory_order_acq_rel))
                    return;
                const unsigned sender = g_CoopGatePendingSender.load(std::memory_order_relaxed);
                if (sender == 0 || !SafeIsPlayerHost(static_cast<uint16_t>(sender & 0xFFFF)))
                    return;
                // Applied by the next in-mission MP-gate pass (250 ms), never
                // here: some features write code bytes, which must not happen
                // in the lobby or while loading.
                CoopGameplay::LatchGuestMask(g_CoopGatePendingMask.load(std::memory_order_relaxed));
            }

            bool DoInstall()
            {
                // Literal names so patch_registration_tests can check them
                // against scripts/patches.json.
                const uint32_t sendAddr = HookEngine::ResolveNamedAddress("Net::BroadcastSend");
                const uint32_t sessionAddr = HookEngine::ResolveNamedAddress("Net::Session");
                const uint32_t isPlayerHostAddr = HookEngine::ResolveNamedAddress("Net::IsPlayerHost");
                const uint32_t localIdAddr = HookEngine::ResolveNamedAddress("GetLocalPlayerNetId");
                const uint32_t nextPlayerAddr = HookEngine::ResolveNamedAddress("Net::NextPlayer");
                uint32_t isHostAddr = 0;
                const HookEngine::EngineRow rows[] = {
                    { "IsHost", &isHostAddr },
                };
                if (!sendAddr || !sessionAddr || !isPlayerHostAddr || !localIdAddr || !nextPlayerAddr ||
                    !HookEngine::BindEngineRows("OsVersionHandshake", rows))
                {
                    LogShimA(LogLevel::Warn, kComponent, "an address did not resolve; version handshake not installed");
                    return false;
                }

                g_Send = reinterpret_cast<FnBroadcastSend>(sendAddr);
                g_IsHost = reinterpret_cast<FnIsHost>(isHostAddr);
                g_IsPlayerHost = reinterpret_cast<FnIsPlayerHost>(isPlayerHostAddr);
                g_LocalPlayerId = reinterpret_cast<FnLocalPlayerId>(localIdAddr);
                g_NextPlayer = reinterpret_cast<FnNextPlayer>(static_cast<uintptr_t>(nextPlayerAddr));
                g_SessionPtrAddr = sessionAddr;

                const char* version = GetOpenShimBuildVersionTag();
                g_LocalHash = HashVersionString(version);

                if (!NetTagDispatch::RegisterNetTagHandler(kTag, &ReceiveHandler))
                {
                    LogShimA(LogLevel::Warn, kComponent, "Net::Receive handler not registered; version handshake not installed");
                    return false;
                }
                if (!NetTagDispatch::RegisterNetTagHandler(kTurboTag, &TurboReceiveHandler))
                    LogShimA(LogLevel::Warn, kComponent, "co-op turbo ('TB') handler not registered; host turbo broadcast unavailable");
                if (!NetTagDispatch::RegisterNetTagHandler(kCoopGateTag, &CoopGateReceiveHandler))
                    LogShimA(LogLevel::Warn, kComponent,
                             "co-op gameplay ('CG') handler not registered; guests keep host-chosen features off");
                g_Installed = true;
                LogShimA(LogLevel::Info, kComponent, "installed: version \"%s\" hash 0x%08X", version, g_LocalHash);
                return true;
            }
        }

        void InstallOsVersionHandshakeIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled (OPENSHIM_DISABLE_OS_VERSION_HANDSHAKE)");
                return;
            }
            DoInstall();
        }

        void Tick()
        {
            if (!g_Installed)
                return;
            const ULONGLONG now = GetTickCount64();
            if (now < g_NextTick)
                return;
            g_NextTick = now + kTickIntervalMs;
            MpLoadingScreen::Tick();

            const uint16_t localId = SessionInGame() ? SafeLocalId() : 0;
            uint16_t ids[kMaxPeers] = {};
            const int n = localId != 0 ? CollectRemoteIds(localId, ids) : -1;
            if (n < 0)
            {
                // Not in a network game (or the walk faulted): forget peers.
                g_PeerCount.store(0, std::memory_order_release);
                // Turbo state resets only on a real session end, not on a
                // transient walk fault mid-session.
                g_Schedule.Tick(-1, now);
                if (!SessionInGame())
                {
                    g_HostTurboMode.store(-1);
                    g_TurboLocked = false;
                    g_TurboLastSent = -1;
                    g_TurboLatchedMode = -1;
                    g_TurboLastPeerCount = -1;
                    g_TurboSessionStart = 0;
                    // Cheap and idempotent: drop the cached co-op turbo mode and
                    // the weapon-aim opt-in so neither carries into the next game.
                    InvalidateCoopTurboCache();
                    ClearWeaponAimNetworkOptIn();
                    g_CoopGateSent = false;
                    g_CoopGateLastPeerCount = -1;
                    g_CoopGatePending.store(false, std::memory_order_relaxed);
                    CoopGameplay::ResetSession();
                }
                if (g_WasNetGame)
                {
                    g_WasNetGame = false;
                    AcquireSRWLockExclusive(&g_Lock);
                    g_Table.Clear();
                    StoreIds(false, nullptr, 0);
                    ReleaseSRWLockExclusive(&g_Lock);
                    g_HaveLastSent = false;
                    g_LoggedStatusValid = false;
                }
                Publish(MatchResult{}, false, false);
                PublishCompanion(CompanionMatch{}, false, 0);
                return;
            }

            if (!g_WasNetGame)
            {
                g_WasNetGame = true;
                g_TurboSessionStart = now;
                bool lift = false;
                TryGetUserConfigBool("Multiplayer", "LiftGatesWhenAllOpenShim", lift);
                g_IniLift = lift;
            }

            const bool isHost = SafeIsHost();
            uint16_t hostId = 0;
            if (!isHost)
            {
                for (int i = 0; i < n && hostId == 0; ++i)
                    if (SafeIsPlayerHost(ids[i]))
                        hostId = ids[i];
            }

            const uint32_t mods = g_LocalMods.load(std::memory_order_acquire);
            const uint32_t companion = g_LocalCompanion.load(std::memory_order_acquire);
            uint8_t packet[kPacketLenWithCompanion] = {};
            EncodePacketWithCompanion(g_LocalHash, LocalFlags(isHost, g_IniLift), mods != 0,
                                      static_cast<uint16_t>(mods >> 16), static_cast<uint16_t>(mods & 0xFFFF),
                                      companion, packet);
            if (g_HaveLastSent && std::memcmp(packet, g_LastSent, sizeof(packet)) != 0)
                g_Schedule.Restart(); // e.g. the match-modifier state or the companion changed
            if (g_Schedule.Tick(n, now))
            {
                SafeSend(packet, kPacketLenWithCompanion);
                std::memcpy(g_LastSent, packet, sizeof(packet));
                g_HaveLastSent = true;
            }

            g_PeerCount.store(n, std::memory_order_release);
            ConsumePendingTurbo();
            ConsumePendingCoopGate();

            // Host co-op gameplay mask: latched by the first in-mission
            // MP-gate pass, then sent first, every 2 s for 30 s, every 10 s
            // after that (a guest that lost the early packets still latches),
            // and on peer-count change. The broadcast's return value does not
            // mean "sent" (it reads 0 after a delivered send), so it is not
            // used as a gate.
            uint32_t coopMask = 0;
            if (isHost && CoopGameplay::HostMaskToSend(coopMask))
            {
                const ULONGLONG gap = now - g_CoopGateFirstSendTick < 30000 ? 2000 : 10000;
                const bool window = g_CoopGateSent && now - g_CoopGateLastSendTick >= gap;
                if (!g_CoopGateSent || window || n != g_CoopGateLastPeerCount)
                {
                    const uint8_t pkt[8] = {
                        static_cast<uint8_t>(kCoopGateTag & 0xFF),
                        static_cast<uint8_t>(kCoopGateTag >> 8),
                        kCoopGateVersion, 0,
                        static_cast<uint8_t>(coopMask), static_cast<uint8_t>(coopMask >> 8),
                        static_cast<uint8_t>(coopMask >> 16), static_cast<uint8_t>(coopMask >> 24) };
                    SafeSend(pkt, sizeof(pkt));
                    {
                        if (!g_CoopGateSent)
                        {
                            g_CoopGateFirstSendTick = now;
                            LogShimA(LogLevel::Info, kComponent, "host co-op gameplay mask 0x%08X sent", coopMask);
                        }
                        g_CoopGateSent = true;
                        g_CoopGateLastSendTick = now;
                        g_CoopGateLastPeerCount = n;
                    }
                }
            }

            // Host co-op turbo broadcast: the mode is latched at the first
            // send of the session and never changes after (a mid-mission
            // ini/EXU flip must not move peers on different sim ticks).
            // Sent on latch, every 2 s for the first 30 s, and whenever
            // the peer count changes (late joiners) -- the same latched
            // value every time. Guests apply it latched too (above).
            // GetHostCoopTurboModeValue is cached by the MP-gate tick and is
            // -1 outside co-op, so this per-tick path reads no map state.
            if (isHost)
            {
                if (g_TurboLatchedMode < 0)
                    g_TurboLatchedMode = GetHostCoopTurboModeValue();
                const int want = g_TurboLatchedMode;
                if (want >= 0)
                {
                    const bool first = g_TurboLastSent < 0;
                    const bool window = g_TurboSessionStart != 0 &&
                        now - g_TurboSessionStart < 30000 &&
                        now - g_TurboLastSendTick >= 2000;
                    const bool peerChange = n != g_TurboLastPeerCount;
                    if (first || window || peerChange)
                    {
                        const uint8_t pkt[4] = {
                            static_cast<uint8_t>(kTurboTag & 0xFF),
                            static_cast<uint8_t>(kTurboTag >> 8),
                            static_cast<uint8_t>(want), 0 };
                        // Not gated on the return value (see the mask send above).
                        SafeSend(pkt, sizeof(pkt));
                        {
                            if (first)
                                LogShimA(LogLevel::Info, kComponent,
                                         "host co-op turbo mode=%d (latched)", want);
                            g_TurboLastSent = want;
                            g_TurboLastSendTick = now;
                            g_TurboLastPeerCount = n;
                        }
                    }
                }
            }

            AcquireSRWLockExclusive(&g_Lock);
            g_Table.RetainOnly(ids, static_cast<std::size_t>(n));
            StoreIds(true, ids, static_cast<std::size_t>(n));
            const MatchResult r = g_Table.Evaluate(true, g_LocalHash, ids, static_cast<std::size_t>(n), hostId);
            const CompanionMatch c = g_Table.EvaluateCompanion(true, companion, ids, static_cast<std::size_t>(n));
            PeerStatus status[kMaxPeers];
            for (int i = 0; i < n; ++i)
            {
                const Announcement* a = g_Table.Find(ids[i]);
                status[i].id = ids[i];
                status[i].hash = a ? a->versionHash : 0;
                status[i].state = !a ? 0 : (a->versionHash == g_LocalHash ? 2 : 1);
                status[i].companion = (a && a->hasCompanion) ? a->companionHash : 0;
            }
            ReleaseSRWLockExclusive(&g_Lock);

            Publish(r, isHost, GateLiftActive(r.all, isHost, g_IniLift, r.hostLift));
            PublishCompanion(c, true, companion);
            LogPeerStatuses(status, static_cast<std::size_t>(n));
        }

        bool AllPeersMatchOpenShim()
        {
            return g_AllMatch.load(std::memory_order_acquire);
        }

        int HostTurboMode()
        {
            return g_HostTurboMode.load(std::memory_order_acquire);
        }

        void SetCompanionVersionHash(uint32_t hash)
        {
            const uint32_t previous = g_LocalCompanion.exchange(hash, std::memory_order_acq_rel);
            if (previous != hash)
                LogShimA(LogLevel::Info, kComponent, "companion version hash 0x%08X", hash);
        }

        bool AllPeersMatchCompanion()
        {
            return g_AllCompanion.load(std::memory_order_acquire);
        }

        bool MpGateLiftActive()
        {
            return g_GateLift.load(std::memory_order_acquire);
        }

        bool LocalIsSessionHost()
        {
            return g_IsHostSnapshot.load(std::memory_order_acquire);
        }

        int PeerCount()
        {
            return g_PeerCount.load(std::memory_order_acquire);
        }

        void SetLocalMatchMods(bool active, int scrapCenti, int damageCenti)
        {
            const bool valid = scrapCenti > 0 && scrapCenti <= 0xFFFF && damageCenti > 0 && damageCenti <= 0xFFFF;
            const uint32_t packed = (active && valid)
                ? (static_cast<uint32_t>(scrapCenti) << 16) | static_cast<uint32_t>(damageCenti)
                : 0u;
            g_LocalMods.store(packed, std::memory_order_release);
        }

        MatchModsView QueryMatchMods(int scrapCenti, int damageCenti)
        {
            MatchModsView v;
            if (!g_Installed)
                return v; // no handshake: never a confirmed network game
            const bool valid = scrapCenti > 0 && scrapCenti <= 0xFFFF && damageCenti > 0 && damageCenti <= 0xFFFF;
            AcquireSRWLockShared(&g_Lock);
            v.netGame = g_LastNetGame;
            v.peerSetGen = g_PeerSetGen;
            if (valid)
                v.agreement = g_Table.EvaluateMods(g_LastNetGame, g_LocalHash, g_LastIds, g_LastCount,
                                                   static_cast<uint16_t>(scrapCenti),
                                                   static_cast<uint16_t>(damageCenti));
            else
                v.agreement.reason = ModsReason::OtherValues;
            ReleaseSRWLockShared(&g_Lock);
            return v;
        }
    }
}
