#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace BZROpenShim
{
    // Installs optional Winsock IAT hooks and socket mitigations.
    // Safe to call once from the shim worker thread after process attach.
    void InitializeNetworkOptimizer();

    // Detours Net::ApplySendInterval so a client under a stock host sends at
    // net.ini NetMinSendIntervalMs instead of that host's 50 ms floor. Needs
    // the patches.json resolves and the optimizer's config, so call after
    // RunPatcher and InitializeNetworkOptimizer. Byte-guarded, fail-closed.
    void InstallSendIntervalReclampIfPossible();

    // Flushes optional network diagnostics before the shim unloads.
    void ShutdownNetworkOptimizer();
    // Existing signature-qualified BZRNet route flag, shared with tunnel DNS guard.
    bool EnsureBzrNetTunnelRelay();

    // Drop the live BZRNet control WebSocket (TCP peer port 1337) so stock
    // reconnects and sends a fresh Authorization. Lounge nickname recycle
    // uses this; in-match callers must not. False if no such socket was open
    // or Winsock hooks are not installed.
    bool RecycleBzrNetWebSocket();

    // True once the getaddrinfo hook is live, so a tunnel switch can redirect
    // the next BZRNet lookup.
    bool BzrNetLookupHookInstalled();

    // BZRNet port classification shared with the instrumentation layer: the
    // official ports (WebSocket 1337, probe 1338, relay 1339) plus the
    // selected custom server's ports (the last non-official WebSocket port a
    // lookup resolved for, and its probe at +1).
    bool IsBzrNetWebSocketPort(uint16_t port);
    bool IsBzrNetProbePort(uint16_t port);
    bool IsBzrNetRelayPort(uint16_t port);

    // The host BZRNet matchmaking lookups are redirected to (net.ini
    // [OpenShimSocket] MatchmakingRedirectAddress or the BZ_/OPENSHIM_
    // environment override), as the socket layer actually applies it. False,
    // with out empty, when no redirect is active.
    bool GetMatchmakingRedirectTarget(char* out, size_t outSize);

    // Matchmaking server selection (pre-lobby Rebellion / Custom). Precedence,
    // highest first: the test redirect above, then this override, then the
    // /bzrserver= launch host, then the official host.
    //
    // The host the client connects to when nothing overrides it: /bzrserver=
    // from the command line if present, else the official host.
    bool GetLaunchServerHost(char* out, size_t outSize);
    // The live override host, applied to lookups of the launch host by the
    // getaddrinfo hook (not while a test redirect is set). Seeded at startup
    // from [Network] Server / CustomServer; empty or null clears it. Takes
    // effect on the next lookup, i.e. the next BZRNet reconnect; follow with
    // RecycleBzrNetWebSocket to reconnect now. Thread-safe.
    // LAN keeps retrying its selected host rather than switching to the public service.
    void SetMatchmakingServerOverride(const char* host, bool allowOfficialFallback = true);
    // False, with out empty, when no override is set.
    bool GetMatchmakingServerOverride(char* out, size_t outSize);

    // The server identity from the latest BZRNet lookup: resolved host:port,
    // or a tunnel's logical identity for per-server key isolation; includes
    // whether it is the official host. False until a BZRNet
    // lookup has happened, including when the resolver hook is not installed.
    bool GetBzrNetEffectiveEndpoint(std::string& hostPort, bool& official);
}
