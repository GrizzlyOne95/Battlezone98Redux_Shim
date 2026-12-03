// bzrnet_settings.cpp
// BZR Open Shim - BZRNet route preference, UDP port and nickname, split out
// of bzr_hooks.cpp. Configured from there and used by the lobby UI; shared
// helpers come from bzr_hooks_internal.h.
#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "bzrnet_nickname_policy.h"
#include "hook_engine.h"
#include "lan_no_auth.h"
#include "net_optimizer.h"
#include "socket_tunnel.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        // --- BZRNet route preference and UDP port ------------------------------
        // Redux has no LAN browser, offline lobby, or direct-IP join: peers meet
        // in a BZRNet lobby over an authenticated WebSocket, the service hands
        // each peer the others' LAN and WAN UDP endpoints, and only then do the
        // peers choose a gameplay path themselves (LAN UDP -> direct WAN UDP ->
        // relay). What IS genuinely user-controllable is which path they prefer
        // and which local UDP port they bind. Stock exposes both only as
        // command-line switches, so these two settings persist them instead.
        //
        // This changes route preference, NOT session discovery. Neither setting
        // creates a LAN or direct-IP mode; see
        // reverse_engineering/notes/redux_tcpip_lan_multiplayer_investigation_20260713.md.
        //
        // Both globals were confirmed against the shipped GOG image (sha256
        // 8d71f56c1314e69a8ad38f4eeaf20a8ff825965a84cf196e5f77ea4cc3377413,
        // byte-identical to the decompile corpus) from the instruction encodings
        // that reference them, not from the advisory PDB. Each has exactly four
        // .text references and no others.

        // dword. /iprelay writes 1 at 0x007D5CB9, /ipdirect writes 0 at
        // 0x007D5CE1. Read at 0x0075F09F (the per-peer connect decision in
        // FUN_0075EEA0) and 0x0075DDC6, both as `cmp dword ptr [addr], 0` -- so
        // it is consulted per connection attempt and may be changed live.
        //
        // The BzrNetForceRelayRead row is that `cmp dword ptr [flag],0`
        // instruction (83 3D disp32 00); the flag is its disp32 at +2.
        static uintptr_t g_BzrNetForceRelayFlagAddr = 0;

        // WORD, not dword: /bzrnetport= stores it with `mov word ptr` at
        // 0x007D5DB9. FUN_006BE750 reads it as the REQUESTED port at 0x006BE7B8
        // and then overwrites it at 0x006BE7FF with the port Winsock actually
        // bound. So it must be written before the socket opens -- and after the
        // socket opens it reads back as the true bound port, which is what the
        // lobby readout reports.
        // BzrNetUdpPortRead row: `movzx edx,word ptr [port]` (0F B7 15 disp32).
        static uintptr_t g_BzrNetUdpPortAddr = 0;

        // char[0x80] multiplayer name override, the /nickname= destination
        // (strncpy at 0x007D5947, terminator guard written at 0x007D5974).
        // FUN_006C6E60 consumes it when it builds the BZRNet identity message:
        // 0x006C7D87 tests byte 0 and falls back to the platform "realname"
        // when it is NUL, otherwise 0x006C7DA4 passes the buffer to a
        // std::string ctor. Because it is read at identity time rather than
        // latched at startup, an edit only reaches the service on the next
        // connect -- see the note on the lobby entry.
        // BzrNetNicknameRead row: `movsx edx,byte ptr [ecx+name]` (0F BE 91 disp32).
        static uintptr_t g_BzrNetNicknameAddr = 0;

        enum class BzrNetRoutePreference
        {
            Stock,   // leave the engine's own value alone
            Direct,  // /ipdirect  -- try LAN, then direct WAN, then relay
            Relay,   // /iprelay   -- skip both direct paths
        };

        static bool g_BzrNetConfigInitialized = false;
        static bool g_BzrNetGlobalsVerified = false;
        static bool g_BzrNetGlobalsChecked = false;
        static BzrNetRoutePreference g_BzrNetRoutePreference = BzrNetRoutePreference::Stock;
        static int g_BzrNetConfiguredUdpPort = -1; // <0 leaves the stock ephemeral bind

        // The three read sites are guarded rows, and each global is taken from
        // the operand of the instruction that reads it, so a build whose layout
        // moved either ports all three together or stands the feature down
        // rather than writing into whatever now lives at the old address.
        static bool VerifyBzrNetGlobals()
        {
            if (g_BzrNetGlobalsChecked)
                return g_BzrNetGlobalsVerified;
            g_BzrNetGlobalsChecked = true;

            uint32_t relaySite = 0, portSite = 0, nicknameSite = 0;
            const HookEngine::EngineRow rows[] = {
                { "BzrNetForceRelayRead", &relaySite },
                { "BzrNetUdpPortRead", &portSite },
                { "BzrNetNicknameRead", &nicknameSite },
            };
            if (!HookEngine::BindEngineRows("BZRNet settings", rows))
                return false;
            const auto* relay = reinterpret_cast<const uint8_t*>(relaySite);
            const auto* port = reinterpret_cast<const uint8_t*>(portSite);
            const auto* nickname = reinterpret_cast<const uint8_t*>(nicknameSite);
            const bool relayOk = relay[0] == 0x83 && relay[1] == 0x3D && relay[6] == 0x00;
            const bool portOk = port[0] == 0x0F && port[1] == 0xB7 && port[2] == 0x15;
            const bool nicknameOk = nickname[0] == 0x0F && nickname[1] == 0xBE && nickname[2] == 0x91;

            g_BzrNetGlobalsVerified = relayOk && portOk && nicknameOk;
            if (!g_BzrNetGlobalsVerified)
            {
                Log(L"[BZRNET] Globals failed opcode check (relay=%hs port=%hs nickname=%hs); "
                    L"settings stand down on this build\n",
                    relayOk ? "ok" : "mismatch",
                    portOk ? "ok" : "mismatch",
                    nicknameOk ? "ok" : "mismatch");
                return false;
            }
            g_BzrNetForceRelayFlagAddr = *reinterpret_cast<const uint32_t*>(relay + 2);
            g_BzrNetUdpPortAddr = *reinterpret_cast<const uint32_t*>(port + 3);
            g_BzrNetNicknameAddr = *reinterpret_cast<const uint32_t*>(nickname + 3);
            return true;
        }

        // Both sides of the nickname buffer, in functions free of unwindable
        // objects so they can use __try (C2712).
        bool ReadBzrNetNickname(char* out, size_t outSize)
        {
            if (!out || outSize == 0)
                return false;
            out[0] = '\0';
            if (!VerifyBzrNetGlobals())
                return false;
            __try
            {
                const char* const buffer = reinterpret_cast<const char*>(g_BzrNetNicknameAddr);
                size_t i = 0;
                for (; i + 1 < outSize && i < kBzrNetNicknameCapacity && buffer[i] != '\0'; ++i)
                    out[i] = buffer[i];
                out[i] = '\0';
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = '\0';
            }
            return false;
        }

        static bool WriteBzrNetNickname(const char* value)
        {
            if (!VerifyBzrNetGlobals())
                return false;
            __try
            {
                char* const buffer = reinterpret_cast<char*>(g_BzrNetNicknameAddr);
                size_t i = 0;
                if (value)
                {
                    for (; i + 1 < kBzrNetNicknameCapacity && value[i] != '\0'; ++i)
                        buffer[i] = value[i];
                }
                // Clear the tail so a shorter name cannot leave the previous
                // one's suffix behind, and keep the engine's own guard byte NUL.
                for (; i < kBzrNetNicknameCapacity; ++i)
                    buffer[i] = '\0';
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Log(L"[BZRNET] Failed to write nickname buffer\n");
            }
            return false;
        }

        // The service receives the nickname in Authorization. Recycling the
        // control connection lets Redux's qualified stock reconnect path build
        // and send that message; no private BZRNet send ABI is called here.
        // BZRNetLobby vtable (checked by RTTI name) and the GetLobby accessor
        // are rows; both bind together.
        static uint32_t g_BzrNetLobbyVftable = 0;
        static uint32_t g_BzrNetGetLobbyAddr = 0;

        static bool BzrNetLobbyAddressesBound()
        {
            static const bool bound = [] {
                const HookEngine::EngineRow rows[] = {
                    { "BzrNetLobbyVtable", &g_BzrNetLobbyVftable },
                    { "BzrNetGetLobby", &g_BzrNetGetLobbyAddr },
                };
                return HookEngine::BindEngineRows("BZRNet lobby access", rows) &&
                       VtableTypeNameMatches(g_BzrNetLobbyVftable, ".?AVBZRNetLobby@@");
            }();
            return bound;
        }
        constexpr size_t kBzrNetLobbyClientOffset = 0xC8;
        constexpr size_t kBzrNetNativeClientBackPointerOffset = 0xC38;

        // `mov eax,[lobby]; ret` -- the global the lobby is published to on
        // construction and zeroed on teardown. The row guards the whole body.
        static void* TryGetStockBzrNetLobby()
        {
            if (!BzrNetLobbyAddressesBound())
                return nullptr;
            return reinterpret_cast<void* (__cdecl*)()>(g_BzrNetGetLobbyAddr)();
        }

        static bool ValidateBzrNetLobbyState(void* lobby)
        {
            if (!lobby)
                return false;
            __try
            {
                if (!BzrNetLobbyAddressesBound() ||
                    *reinterpret_cast<uintptr_t*>(lobby) != g_BzrNetLobbyVftable)
                    return false;
                void* const client = *reinterpret_cast<void**>(
                    static_cast<uint8_t*>(lobby) + kBzrNetLobbyClientOffset);
                if (!client)
                    return false;
                // The native client owns a back-pointer to the lobby. Requiring
                // the pair to agree prevents calls through stale lobby memory.
                return *reinterpret_cast<void**>(
                    static_cast<uint8_t*>(client) + kBzrNetNativeClientBackPointerOffset) == lobby;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return false;
        }

        static_assert(NicknamePolicy::kCapacity == kBzrNetNicknameCapacity,
                      "nickname policy and native buffer capacity must agree");

        // The stock /nickname= launch argument, read from the wide command
        // line: stock strtok()s the ANSI buffer in place, but the wide copy
        // is a separate buffer and stays intact. Converted with CP_ACP, which
        // is what GetCommandLineA hands stock.
        bool TryGetLaunchOptionNickname(std::string& out)
        {
            out.clear();
            const wchar_t* const wide = GetCommandLineW();
            if (!wide || !*wide)
                return false;
            const int bytes = WideCharToMultiByte(CP_ACP, 0, wide, -1, nullptr, 0, nullptr, nullptr);
            if (bytes <= 1)
                return false;
            std::string narrow(static_cast<size_t>(bytes), '\0');
            if (WideCharToMultiByte(CP_ACP, 0, wide, -1, &narrow[0], bytes, nullptr, nullptr) <= 0)
                return false;
            return NicknamePolicy::FindLaunchNicknameOverride(narrow.c_str(), out);
        }

        const char* BzrNetNicknameResultName(BzrNetNicknameResult result)
        {
            switch (result)
            {
            case BzrNetNicknameResult::NativeSendCompleted: return "native-send-completed";
            case BzrNetNicknameResult::StoredForNextConnection: return "stored-next-connect";
            case BzrNetNicknameResult::InvalidNickname: return "invalid";
            case BzrNetNicknameResult::UnsupportedBuild: return "unsupported-build";
            case BzrNetNicknameResult::NativeStateInvalid: return "native-state-invalid";
            case BzrNetNicknameResult::PersistenceFailed: return "persistence-failed";
            case BzrNetNicknameResult::LiveSendUnavailable: return "live-send-unavailable";
            case BzrNetNicknameResult::ReauthQueued: return "reauth-queued";
            default: return "unknown";
            }
        }

        bool IsAcceptedBzrNetNicknameResult(BzrNetNicknameResult result)
        {
            return result == BzrNetNicknameResult::NativeSendCompleted ||
                   result == BzrNetNicknameResult::StoredForNextConnection ||
                   result == BzrNetNicknameResult::UnsupportedBuild ||
                   result == BzrNetNicknameResult::NativeStateInvalid ||
                   result == BzrNetNicknameResult::LiveSendUnavailable ||
                   result == BzrNetNicknameResult::ReauthQueued;
        }

        static const char* CurrentNicknameSessionState(void* lobby, bool lobbyValid)
        {
            if (lobby)
                return lobbyValid ? "bzrnet-connected" : "bzrnet-state-invalid";
            return ReadLocalPlayerNetIdValue() != 0 ? "match-connected" : "pre-connect";
        }

        static std::string CurrentNicknameStableIdentity()
        {
            if (g_IsSteamExe)
            {
                uint64_t steam64 = 0;
                if (TryReadSteam64Value(steam64))
                    return "S" + std::to_string(steam64);
                return "steam-unavailable";
            }
            return "gog-unavailable";
        }

        // Everything both nickname entry points do before they decide whether
        // a live reconnect is wanted: validate, remember the old value, write
        // the native buffer and persist openshim.ini.
        struct BzrNetNicknameStore
        {
            std::string nickname;
            char oldNickname[128] = {};
            bool oldNicknameReadable = false;
            void* lobby = nullptr;
            bool lobbyValid = false;
            const char* sessionState = "";
            const char* backend = "";
            std::string stableIdentity;
            const char* operationSource = "unknown";
            bool localUpdated = false;
            bool persisted = false;
            // An empty request drops the override so the next Authorization
            // carries the platform account name again (#1057).
            bool cleared = false;
        };

        // False when the nickname is invalid (nothing is written). An empty
        // value is valid and means "use the account name": the buffer is
        // zeroed and [Network] Nickname is written blank.
        static bool StoreBzrNetNickname(
            const char* requestedValue, const char* source, BzrNetNicknameStore& store)
        {
            store.nickname = TrimAsciiCopy(requestedValue ? requestedValue : "");
            const std::string& nickname = store.nickname;
            store.cleared = nickname.empty();
            if (!store.cleared && !NicknamePolicy::IsValidNickname(nickname))
            {
                Log(L"[BZRNET] Nickname rejected (source=%hs reason=invalid)\n",
                    source ? source : "unknown");
                return false;
            }

            char (&oldNickname)[128] = store.oldNickname;
            store.oldNicknameReadable = ReadBzrNetNickname(
                oldNickname, sizeof(oldNickname));
            const bool oldNicknameReadable = store.oldNicknameReadable;
            store.lobby = TryGetStockBzrNetLobby();
            store.lobbyValid = store.lobby && ValidateBzrNetLobbyState(store.lobby);
            store.sessionState = CurrentNicknameSessionState(store.lobby, store.lobbyValid);
            store.backend = g_IsSteamExe ? "steam" : "gog";
            store.stableIdentity = CurrentNicknameStableIdentity();
            store.operationSource = source ? source : "unknown";
            const char* const sessionState = store.sessionState;
            const char* const backend = store.backend;
            const std::string& stableIdentity = store.stableIdentity;
            const char* const operationSource = store.operationSource;

            Log(L"[BZRNET] NicknameCommandAccepted backend=%hs session=%hs stable=%hs "
                L"old=\"%hs\" requested=\"%hs\" source=%hs\n",
                backend,
                sessionState,
                stableIdentity.c_str(),
                oldNicknameReadable ? oldNickname : "<unavailable>",
                nickname.c_str(),
                operationSource);

            // 0x009453E0 is read when the next Authorization body is built. It
            // is process state, not a live remote-player record.
            const bool localUpdated = WriteBzrNetNickname(nickname.c_str());
            store.localUpdated = localUpdated;
            Log(L"[BZRNET] NicknameLocalStateUpdated backend=%hs session=%hs stable=%hs "
                L"success=%hs old=\"%hs\" requested=\"%hs\" source=%hs\n",
                backend,
                sessionState,
                stableIdentity.c_str(),
                localUpdated ? "yes" : "no",
                oldNicknameReadable ? oldNickname : "<unavailable>",
                nickname.c_str(),
                operationSource);

            const bool persisted = WriteShimUserConfigValue(
                kUserConfigNetworkSection, "Nickname", nickname.c_str());
            store.persisted = persisted;
            Log(L"[BZRNET] NicknamePersisted backend=%hs session=%hs stable=%hs "
                L"success=%hs old=\"%hs\" requested=\"%hs\" source=%hs\n",
                backend,
                sessionState,
                stableIdentity.c_str(),
                persisted ? "yes" : "no",
                oldNicknameReadable ? oldNickname : "<unavailable>",
                nickname.c_str(),
                operationSource);

            if (store.cleared)
            {
                // Clearing only lasts if nothing sets the buffer again. The
                // stock launch argument does, on every start (#1057).
                std::string launchNickname;
                if (TryGetLaunchOptionNickname(launchNickname) && !launchNickname.empty())
                {
                    Log(L"[BZRNET] NicknameCleared source=%hs launch-option=present: the "
                        L"/nickname= launch argument sets the name again on the next start; "
                        L"remove it from the launch options to keep the account name\n",
                        operationSource);
                }
                else
                {
                    Log(L"[BZRNET] NicknameCleared source=%hs: the next Authorization "
                        L"uses the platform account name\n",
                        operationSource);
                }
            }
            return true;
        }

        BzrNetNicknameResult ApplyBzrNetNicknameAuthoritative(
            const char* requestedValue, const char* source)
        {
            BzrNetNicknameStore store;
            if (!StoreBzrNetNickname(requestedValue, source, store))
                return BzrNetNicknameResult::InvalidNickname;
            void* const lobby = store.lobby;
            const char* const sessionState = store.sessionState;
            const char* const backend = store.backend;
            const std::string& stableIdentity = store.stableIdentity;
            const char* const operationSource = store.operationSource;
            const bool localUpdated = store.localUpdated;
            const bool persisted = store.persisted;

            if (!localUpdated)
            {
                Log(L"[BZRNET] NicknameNativeSendAttempt backend=%hs session=%hs stable=%hs "
                    L"attempted=no boundary=0x006C4F70 reason=local-state-update-failed\n",
                    backend, sessionState, stableIdentity.c_str());
                return persisted
                    ? BzrNetNicknameResult::UnsupportedBuild
                    : BzrNetNicknameResult::PersistenceFailed;
            }

            if (!persisted)
            {
                Log(L"[BZRNET] NicknameNativeSendAttempt backend=%hs session=%hs stable=%hs "
                    L"attempted=no boundary=0x006C4F70 reason=persistence-failed\n",
                    backend, sessionState, stableIdentity.c_str());
                return BzrNetNicknameResult::PersistenceFailed;
            }

            // A live session keeps its name: the MP setup screen
            // (ApplyBzrNetNicknameForPreLobby) is where a rename reaches the
            // lounge. The old [Network] ReauthOnNicknameChange experiment is
            // retired.
            if (lobby || ReadLocalPlayerNetIdValue() != 0)
            {
                Log(L"[BZRNET] NicknameNativeSendAttempt backend=%hs session=%hs stable=%hs "
                    L"attempted=no boundary=0x0074BF60 reason=runtime-name-mutation-unsupported\n",
                    backend, sessionState, stableIdentity.c_str());
                Log(L"[BZRNET] NicknameNativeSendCompleted backend=%hs session=%hs stable=%hs "
                    L"entered=no completed=no result=not-sent "
                    L"reason=runtime-name-mutation-unsupported\n",
                    backend, sessionState, stableIdentity.c_str());
                Log(L"[BZRNET] Nickname result=%hs (source=%hs)\n",
                    BzrNetNicknameResultName(BzrNetNicknameResult::LiveSendUnavailable),
                    operationSource);
                return BzrNetNicknameResult::LiveSendUnavailable;
            }

            Log(L"[BZRNET] NicknameNativeSendAttempt backend=%hs session=%hs stable=%hs "
                L"attempted=no boundary=0x006C4F70 reason=no-active-session\n",
                backend, sessionState, stableIdentity.c_str());
            Log(L"[BZRNET] NicknameNativeSendCompleted backend=%hs session=%hs stable=%hs "
                L"entered=no completed=no result=not-applicable reason=no-active-session\n",
                backend, sessionState, stableIdentity.c_str());
            Log(L"[BZRNET] Nickname result=%hs (source=%hs)\n",
                BzrNetNicknameResultName(BzrNetNicknameResult::StoredForNextConnection),
                operationSource);
            return BzrNetNicknameResult::StoredForNextConnection;
        }

        // Multiplayer pre-lobby apply. Same validation and persistence as the
        // authoritative path, no live-key traffic. Unlike it, an authorised
        // control connection outside a match is always recycled: the pre-lobby
        // is where the player picks the name the lounge will see, so the
        // ReauthOnNicknameChange experiment gate does not apply. Not yet
        // authorised means the pending first connect reads the buffer anyway.
        BzrNetNicknameResult ApplyBzrNetNicknameForPreLobby(const char* nickname)
        {
            BzrNetNicknameStore store;
            if (!StoreBzrNetNickname(nickname, "prelobby", store))
                return BzrNetNicknameResult::InvalidNickname;

            if (!store.localUpdated)
            {
                return store.persisted
                    ? BzrNetNicknameResult::UnsupportedBuild
                    : BzrNetNicknameResult::PersistenceFailed;
            }
            if (!store.persisted)
                return BzrNetNicknameResult::PersistenceFailed;

            const int networkInit = QueryStockIsNetworkInit();
            if (networkInit > 0 && ReadLocalPlayerNetIdValue() == 0)
            {
                const bool recycled = RecycleBzrNetWebSocket();
                Log(L"[BZRNET] NicknameNativeSendCompleted backend=%hs session=%hs stable=%hs "
                    L"entered=yes completed=%hs result=%hs reason=ws-recycle source=prelobby\n",
                    store.backend, store.sessionState, store.stableIdentity.c_str(),
                    recycled ? "yes" : "no",
                    recycled ? "reauth-queued" : "recycle-failed");
                const BzrNetNicknameResult result = recycled
                    ? BzrNetNicknameResult::ReauthQueued
                    : BzrNetNicknameResult::LiveSendUnavailable;
                Log(L"[BZRNET] Nickname result=%hs (source=prelobby)\n",
                    BzrNetNicknameResultName(result));
                return result;
            }

            Log(L"[BZRNET] Nickname result=%hs (source=prelobby network-init=%d)\n",
                BzrNetNicknameResultName(BzrNetNicknameResult::StoredForNextConnection),
                networkInit);
            return BzrNetNicknameResult::StoredForNextConnection;
        }

        static const char* BzrNetRoutePreferenceName(BzrNetRoutePreference value)
        {
            switch (value)
            {
            case BzrNetRoutePreference::Direct: return "direct";
            case BzrNetRoutePreference::Relay:  return "relay";
            default:                            return "stock";
            }
        }

        static bool ParseBzrNetRoutePreference(const std::string& raw,
                                               BzrNetRoutePreference& out)
        {
            std::string token;
            token.reserve(raw.size());
            for (const char ch : ToLowerAscii(TrimAsciiCopy(raw)))
            {
                if (ch != ' ' && ch != '_' && ch != '-')
                    token.push_back(ch);
            }

            if (token.empty() || token == "stock" || token == "auto" || token == "default")
            {
                out = BzrNetRoutePreference::Stock;
                return true;
            }
            if (token == "direct" || token == "preferdirect" || token == "ipdirect")
            {
                out = BzrNetRoutePreference::Direct;
                return true;
            }
            if (token == "relay" || token == "forcerelay" || token == "iprelay")
            {
                out = BzrNetRoutePreference::Relay;
                return true;
            }
            return false;
        }

        // Reads back as the requested port before the socket opens and as the
        // actually bound port afterwards.
        int GetBzrNetUdpPort()
        {
            if (!VerifyBzrNetGlobals())
                return -1;
            __try
            {
                return static_cast<int>(*reinterpret_cast<volatile uint16_t*>(g_BzrNetUdpPortAddr));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        bool IsBzrNetForceRelayActive()
        {
            if (!VerifyBzrNetGlobals())
                return false;
            __try
            {
                return *reinterpret_cast<volatile uint32_t*>(g_BzrNetForceRelayFlagAddr) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Set when the Steam bridge forced the relay flag on. With the route
        // preference at Stock nothing else writes the flag, so without this a
        // bridged game left every later game in the session on the relay.
        static bool g_TunnelForcedRelay = false;

        static void ApplyBzrNetRoutePreference()
        {
            if (!SocketTunnel::Requested() && g_BzrNetRoutePreference == BzrNetRoutePreference::Stock &&
                !g_TunnelForcedRelay)
                return;
            if (!VerifyBzrNetGlobals())
                return;
            if (!SocketTunnel::Requested())
                g_TunnelForcedRelay = false;

            const uint32_t value =
                (SocketTunnel::Requested() || g_BzrNetRoutePreference == BzrNetRoutePreference::Relay) ? 1u : 0u;
            __try
            {
                *reinterpret_cast<volatile uint32_t*>(g_BzrNetForceRelayFlagAddr) = value;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Log(L"[BZRNET] Failed to write route preference flag\n");
            }
        }

        // Split out so InitializeBzrNetConfig can hold std::string locals: a
        // function using __try must not also require object unwinding (C2712).
        static void WriteBzrNetUdpPort(uint16_t port)
        {
            if (!VerifyBzrNetGlobals())
                return;
            __try
            {
                *reinterpret_cast<volatile uint16_t*>(g_BzrNetUdpPortAddr) = port;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Log(L"[BZRNET] Failed to write requested UDP port\n");
            }
        }

        void InitializeBzrNetConfig()
        {
            const bool firstRun = !g_BzrNetConfigInitialized;
            g_BzrNetConfigInitialized = true;

            std::string value;
            g_BzrNetRoutePreference = BzrNetRoutePreference::Stock;
            if (TryGetUserConfigString(kUserConfigNetworkSection, "RoutePreference", value) &&
                !ParseBzrNetRoutePreference(value, g_BzrNetRoutePreference))
            {
                Log(L"[BZRNET] Ignoring invalid RoutePreference=%hs\n", value.c_str());
                g_BzrNetRoutePreference = BzrNetRoutePreference::Stock;
            }
            ApplyBzrNetRoutePreference();

            // Applied on every pass, unlike the port: the engine reads the
            // nickname at identity time rather than latching it at startup, so
            // a later edit is still meaningful. An absent or blank key leaves
            // the buffer alone so the platform account name keeps winning.
            bool iniNicknameSet = false;
            if (TryGetUserConfigString(kUserConfigNetworkSection, "Nickname", value))
            {
                const std::string nickname = TrimAsciiCopy(value);
                if (!nickname.empty())
                {
                    WriteBzrNetNickname(nickname.c_str());
                    iniNicknameSet = true;
                }
            }

            // Say once where the multiplayer name comes from. A Steam rename
            // that "does not stick" is almost always one of these two
            // overrides, and both outlive a reinstall (#1057).
            if (firstRun)
            {
                std::string launchNickname;
                const bool launchNicknameSet =
                    TryGetLaunchOptionNickname(launchNickname) && !launchNickname.empty();
                const char* const nameSource = iniNicknameSet
                    ? (launchNicknameSet ? "openshim.ini+launch-option" : "openshim.ini")
                    : (launchNicknameSet ? "launch-option" : "account");
                Log(L"[BZRNET] Multiplayer name source=%hs ([Network] Nickname %hs, "
                    L"/nickname= launch argument %hs)%hs\n",
                    nameSource,
                    iniNicknameSet ? "set" : "blank",
                    launchNicknameSet ? "present" : "absent",
                    (iniNicknameSet || launchNicknameSet)
                        ? "; Steam/GOG renames are ignored while an override is set - "
                          "/nickname clear or an empty name on the multiplayer setup screen removes it"
                        : "");
            }

            // The port is deliberately applied once, on the first pass. The
            // engine overwrites the same variable with the bound port, so a
            // later re-apply would either be ignored (socket already open) or
            // clobber the readout the lobby reports.
            if (!firstRun)
                return;

            g_BzrNetConfiguredUdpPort = -1;
            if (TryGetUserConfigString(kUserConfigNetworkSection, "UdpPort", value))
            {
                const std::string trimmed = TrimAsciiCopy(value);
                if (!trimmed.empty())
                {
                    char* end = nullptr;
                    const long parsed = std::strtol(trimmed.c_str(), &end, 10);
                    if (end && *end == '\0' && parsed >= 0 && parsed <= 65535)
                    {
                        g_BzrNetConfiguredUdpPort = static_cast<int>(parsed);
                    }
                    else
                    {
                        Log(L"[BZRNET] Ignoring invalid UdpPort=%hs (expected 0..65535)\n",
                            trimmed.c_str());
                    }
                }
            }

            if (g_BzrNetConfiguredUdpPort > 0)
                WriteBzrNetUdpPort(static_cast<uint16_t>(g_BzrNetConfiguredUdpPort));

            Log(L"[BZRNET] Route preference=%hs port=%hs guard=%hs "
                L"(preference only; Redux still has no LAN browser or direct-IP join)\n",
                BzrNetRoutePreferenceName(g_BzrNetRoutePreference),
                g_BzrNetConfiguredUdpPort > 0 ? std::to_string(g_BzrNetConfiguredUdpPort).c_str()
                                              : "ephemeral",
                VerifyBzrNetGlobals() ? "ok" : "failed");
        }
    }

    using namespace Hooks;

    bool EnsureBzrNetTunnelRelay()
    {
        if (!VerifyBzrNetGlobals()) return false;
        g_TunnelForcedRelay = true;
        __try
        {
            *reinterpret_cast<volatile uint32_t*>(g_BzrNetForceRelayFlagAddr) = 1;
            return *reinterpret_cast<volatile uint32_t*>(g_BzrNetForceRelayFlagAddr) == 1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // The stock readiness gate (0x00764870, int __cdecl(void)): the Steam or
    // Galaxy identity is up and the BZRNet client is authorised. -1 when the
    // site fails its byte guard, so callers can tell "unknown" from "no".
    // With Network/NoAuthLan the LAN module detours this gate, and its jump
    // fails the IsNetworkInit byte guard; the game then gets the detour's
    // answer (LAN admission, or the stock code when LAN is not requested),
    // so callers get the same.
    // Callers poll this gate every frame or tick, so readiness is logged once
    // per process, the first time it reports ready, with the path that
    // answered.
    static int QueryNetworkReadyGate(bool& viaLan);

    int QueryStockIsNetworkInit()
    {
        bool viaLan = false;
        const int ready = QueryNetworkReadyGate(viaLan);
        static std::atomic<bool> s_loggedReady{false};
        if (ready > 0 && !s_loggedReady.exchange(true))
        {
            Log(viaLan ? L"[BZRNET] network ready (LAN no-auth admission)\n"
                       : L"[BZRNET] network ready (stock IsNetworkInit)\n");
        }
        return ready;
    }

    static int QueryNetworkReadyGate(bool& viaLan)
    {
        const int detoured = LanNoAuth::DetouredPlatformReady();
        viaLan = detoured >= 0 && LanNoAuth::Requested();
        if (detoured >= 0)
            return detoured;
        static uint32_t s_address = 0;
        uint32_t address = s_address;
        if (address == 0 &&
            HookEngine::ResolveEngineAddress("IsNetworkInit", address) !=
                HookEngine::EngineAddressStatus::Bound)
        {
            static bool s_loggedUnbound = false;
            if (!s_loggedUnbound)
            {
                s_loggedUnbound = true;
                Log(L"[BZRNET] IsNetworkInit is not bound (engine_addresses row missing or "
                    L"bytes differ); readiness is unknown\n");
            }
            return -1;
        }
        s_address = address;
        __try
        {
            return reinterpret_cast<int(__cdecl*)()>(address)();
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }

    BzrNetNicknameResult SetBzrNetNicknameFromBridge(const char* nickname)
    {
        const BzrNetNicknameResult result = ApplyBzrNetNicknameAuthoritative(
            nickname, "external_bridge");
        if (IsAcceptedBzrNetNicknameResult(result))
        {
            const std::string normalized = TrimAsciiCopy(nickname ? nickname : "");
            SyncNicknameEntriesFromAuthoritativeValue(normalized.c_str());
            NetRouteRefreshHost();
            NetRouteRefreshClient();
        }
        return result;
    }
}

// Optional high-level bridge used by EXU and other companion DLLs. BZRNet/native
// details remain entirely inside OpenShim; callers receive only a stable status.
extern "C" DWORD WINAPI OpenShimImpl_SetBZRNetNickname(LPCSTR nickname)
{
    return static_cast<DWORD>(BZROpenShim::SetBzrNetNicknameFromBridge(nickname));
}
