#include "bzrnet_instrumentation.h"
#include "bzr_hooks.h"
#include "d3d11_buffer_restore.h"
#include "iat_patch.h"
#include "json_escape.h"
#include "bool_token.h"
#include "bzrnet_protocol.h"
#include "bzrnet_trace.h"
#include "net_optimizer.h"
#include "shim_log.h"
#include "network_traffic.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include "win32_last_error_scope.h"
#include "odf_unused_labels.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <intrin.h>
#include <iterator>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace BZROpenShim
{
namespace
{
    // Port classification comes from net_optimizer (official + selected
    // custom server ports); hardcoding 1337/1338/1339 here silently broke
    // observation on custom-port servers (#1438).
    constexpr size_t kMaxWsBytes = 1024 * 1024;
    constexpr size_t kWirePrefixBytes = 96;
    constexpr uint32_t kFullCaptureQueueRecords = 32768;
    constexpr uint32_t kMaxUdpPayloadBytes = 65507;

    struct Config
    {
        bool enabled = false;
        bool fullNetworkCapture = false;
        bool privateForensic = false;
        bool allUdp = false;
        uint32_t queueRecords = 4096;
    };

    using WsDirection = WebSocketStreamState;

    struct WsState
    {
        WsDirection outbound;
        WsDirection inbound;
    };

    enum class PendingKind : uint8_t { Stream, Datagram, ConnectedDatagram };
    struct PendingIo
    {
        PendingKind kind = PendingKind::Stream;
        SOCKET socket = INVALID_SOCKET;
        std::vector<WSABUF> buffers;
        sockaddr* from = nullptr;
        LPINT fromLen = nullptr;
        sockaddr_storage connectedPeer = {};
        int connectedPeerLen = 0;
        LPWSAOVERLAPPED_COMPLETION_ROUTINE originalCompletion = nullptr;
        bool capturedImmediate = false;
        uint64_t registeredMs = 0;
    };

    constexpr size_t kMaxPendingIo = 4096;

    struct SocketIdentity
    {
        uint32_t id = 0;
        uint32_t generation = 0;
    };

    using SendFn = int (WSAAPI*)(SOCKET, const char*, int, int);
    using RecvFn = int (WSAAPI*)(SOCKET, char*, int, int);
    using SendToFn = int (WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
    using RecvFromFn = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
    using WSASendFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSARecvFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSASendToFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSARecvFromFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, sockaddr*, LPINT, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using CloseSocketFn = int (WSAAPI*)(SOCKET);
    using GqcsFn = BOOL (WINAPI*)(HANDLE, LPDWORD, PULONG_PTR, LPOVERLAPPED*, DWORD);
    using ExitFn = void (__cdecl*)(int);

    Config g_Config;
    INIT_ONCE g_InitOnce = INIT_ONCE_STATIC_INIT;
    volatile LONG g_Shutdown = 0;
    SRWLOCK g_TrafficLock = SRWLOCK_INIT;
    NetworkTrafficWindow g_Traffic;
    bool g_TrafficReady = false;
    uint32_t g_TrafficLimited = 0;
    // Private routing evidence only: never copied to the SDK or Lua.
    std::string g_ServerHost;
    std::array<uint16_t, 32> g_RelayPorts{};
    size_t g_RelayPortCount = 0;

    void TrafficLimit()
    {
        AcquireSRWLockExclusive(&g_TrafficLock);
        g_TrafficLimited = 1;
        ReleaseSRWLockExclusive(&g_TrafficLock);
    }

    SendFn g_Send = nullptr;
    RecvFn g_Recv = nullptr;
    SendToFn g_SendTo = nullptr;
    RecvFromFn g_RecvFrom = nullptr;
    WSASendFn g_WSASend = nullptr;
    WSARecvFn g_WSARecv = nullptr;
    WSASendToFn g_WSASendTo = nullptr;
    WSARecvFromFn g_WSARecvFrom = nullptr;
    CloseSocketFn g_CloseSocket = nullptr;
    GqcsFn g_Gqcs = nullptr;
    ExitFn g_Exit = nullptr;
    volatile LONG g_ProcessExitShutdown = 0;

    SRWLOCK g_WsLock = SRWLOCK_INIT;
    SRWLOCK g_AuthRefusalLock = SRWLOCK_INIT;
    std::string g_AuthRefusalReason; // guarded by g_AuthRefusalLock

    // OnAuthorization success:false + "reason" -> remembered for the title
    // screen; success:true clears it. Logged once per change, since a refused
    // client retries every 5 s.
    void ObserveAuthorization(std::string_view json)
    {
        bool success = true;
        if (!TryExtractBzrNetJsonBool(json, "success", success)) return;
        std::string reason;
        if (!success && TryExtractBzrNetJsonString(json, "reason", reason))
            reason = SanitizeBzrNetAuthRefusalReason(reason);
        AcquireSRWLockExclusive(&g_AuthRefusalLock);
        const bool changed = reason != g_AuthRefusalReason;
        if (changed) g_AuthRefusalReason = reason;
        ReleaseSRWLockExclusive(&g_AuthRefusalLock);
        if (!changed) return;
        if (reason.empty())
            LogShimA(LogLevel::Info, "bzrnet", "Lobby login accepted; refusal notice cleared");
        else
            LogShimA(LogLevel::Warn, "bzrnet", "Lobby server refused the login: %s", reason.c_str());
    }
    std::unordered_map<SOCKET, WsState> g_Ws;
    SRWLOCK g_PendingLock = SRWLOCK_INIT;
    std::unordered_map<LPWSAOVERLAPPED, PendingIo> g_Pending;
    SRWLOCK g_SocketLock = SRWLOCK_INIT;
    std::unordered_map<SOCKET, SocketIdentity> g_Sockets;
    volatile LONG g_NextSocketId = 0;

    std::string GameDir()
    {
        char path[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameA(nullptr, path, static_cast<DWORD>(sizeof(path)));
        if (!n || n >= sizeof(path)) return ".";
        std::string value(path, n);
        const size_t slash = value.find_last_of("\\/");
        return slash == std::string::npos ? "." : value.substr(0, slash);
    }

    bool EnvBool(const char* name)
    {
        char value[32] = {};
        const DWORD n = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
        if (!n || n >= sizeof(value)) return false;
        // Read like net_optimizer reads the same variables: set and not a false
        // word. BZ_RELAY_CAPTURE=2 used to start the relay capture there but not
        // the structured trace here.
        return BoolToken::IsTruthy(value, n);
    }

    uint32_t EnvUint(const char* name, uint32_t fallback)
    {
        char value[64] = {};
        const DWORD n = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
        if (!n || n >= sizeof(value)) return fallback;
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(value, &end, 10);
        return end && *end == '\0' ? static_cast<uint32_t>(parsed) : fallback;
    }

    Config LoadConfig()
    {
        Config cfg;
        const std::string ini = GameDir() + "\\net.ini";
        cfg.enabled = GetPrivateProfileIntA("OpenShimSocket", "EnableBZRNetTrace", 0, ini.c_str()) != 0;
        cfg.privateForensic = GetPrivateProfileIntA("OpenShimSocket", "BZRNetTracePrivate", 0, ini.c_str()) != 0;
        cfg.allUdp = GetPrivateProfileIntA("OpenShimSocket", "BZRNetTraceAllUdp", 0, ini.c_str()) != 0;
        cfg.queueRecords = static_cast<uint32_t>(GetPrivateProfileIntA("OpenShimSocket", "BZRNetTraceQueueRecords", 4096, ini.c_str()));
        cfg.enabled = cfg.enabled || EnvBool("BZ_BZRNET_TRACE") || EnvBool("OPENSHIM_BZRNET_TRACE");
        cfg.fullNetworkCapture = EnvBool("BZ_RELAY_CAPTURE") || EnvBool("OPENSHIM_RELAY_CAPTURE");
        cfg.enabled = cfg.enabled || cfg.fullNetworkCapture;
        cfg.privateForensic = cfg.privateForensic || EnvBool("BZ_BZRNET_TRACE_PRIVATE") || EnvBool("OPENSHIM_BZRNET_TRACE_PRIVATE");
        cfg.allUdp = cfg.allUdp || EnvBool("BZ_BZRNET_TRACE_ALL_UDP") || EnvBool("OPENSHIM_BZRNET_TRACE_ALL_UDP");
        cfg.queueRecords = EnvUint("BZ_BZRNET_TRACE_QUEUE", cfg.queueRecords);
        cfg.queueRecords = EnvUint("OPENSHIM_BZRNET_TRACE_QUEUE", cfg.queueRecords);
        if (cfg.fullNetworkCapture)
        {
            // The user-facing RelayLogging switch is the evidence-collection
            // profile, not merely an alias for the basic structured trace.
            // Preserve secrets redaction, but retain every endpoint/identity
            // and every UDP path needed to correlate two clients with PCAPs.
            cfg.privateForensic = true;
            cfg.allUdp = true;
            cfg.queueRecords = (std::max)(cfg.queueRecords, kFullCaptureQueueRecords);
        }
        cfg.queueRecords = (std::max)(256u, (std::min)(cfg.queueRecords, 65536u));
        return cfg;
    }

    SocketIdentity RememberSocket(SOCKET s)
    {
        if (s == INVALID_SOCKET) return {};
        AcquireSRWLockExclusive(&g_SocketLock);
        SocketIdentity& state = g_Sockets[s];
        if (!state.id)
        {
            state.id = static_cast<uint32_t>(InterlockedIncrement(&g_NextSocketId));
            state.generation = BzrNetTraceRememberSocket(static_cast<uintptr_t>(s));
        }
        const SocketIdentity copy = state;
        ReleaseSRWLockExclusive(&g_SocketLock);
        return copy;
    }

    SocketIdentity SocketFor(SOCKET s)
    {
        AcquireSRWLockShared(&g_SocketLock);
        const auto it = g_Sockets.find(s);
        const SocketIdentity copy = it == g_Sockets.end() ? SocketIdentity{} : it->second;
        ReleaseSRWLockShared(&g_SocketLock);
        return copy.id ? copy : RememberSocket(s);
    }

    void ForgetSocket(SOCKET s)
    {
        BzrNetTraceForgetSocket(static_cast<uintptr_t>(s));
        AcquireSRWLockExclusive(&g_SocketLock);
        g_Sockets.erase(s);
        ReleaseSRWLockExclusive(&g_SocketLock);
        AcquireSRWLockExclusive(&g_WsLock);
        g_Ws.erase(s);
        ReleaseSRWLockExclusive(&g_WsLock);
    }

    uint16_t PortOf(const sockaddr* address, int length)
    {
        if (!address || length <= 0) return 0;
        if (address->sa_family == AF_INET && length >= static_cast<int>(sizeof(sockaddr_in)))
            return ntohs(reinterpret_cast<const sockaddr_in*>(address)->sin_port);
        if (address->sa_family == AF_INET6 && length >= static_cast<int>(sizeof(sockaddr_in6)))
            return ntohs(reinterpret_cast<const sockaddr_in6*>(address)->sin6_port);
        return 0;
    }

    std::string EndpointOf(const sockaddr* address, int length)
    {
        if (!address || length <= 0) return {};
        char host[INET6_ADDRSTRLEN] = {};
        uint16_t port = PortOf(address, length);
        if (address->sa_family == AF_INET && length >= static_cast<int>(sizeof(sockaddr_in)))
        {
            const auto* a = reinterpret_cast<const sockaddr_in*>(address);
            InetNtopA(AF_INET, &a->sin_addr, host, static_cast<DWORD>(sizeof(host)));
        }
        else if (address->sa_family == AF_INET6 && length >= static_cast<int>(sizeof(sockaddr_in6)))
        {
            const auto* a = reinterpret_cast<const sockaddr_in6*>(address);
            InetNtopA(AF_INET6, &a->sin6_addr, host, static_cast<DWORD>(sizeof(host)));
        }
        else return {};
        char out[128] = {};
        _snprintf_s(out, _TRUNCATE, "%s:%u", host, static_cast<unsigned>(port));
        return out;
    }

    bool IsWsSocket(SOCKET s)
    {
        Win32LastErrorScope diagnosticsError;
        sockaddr_storage peer = {};
        int length = static_cast<int>(sizeof(peer));
        if (getpeername(s, reinterpret_cast<sockaddr*>(&peer), &length) != 0) return false;
        return IsBzrNetWebSocketPort(PortOf(reinterpret_cast<const sockaddr*>(&peer), length));
    }

    bool IsUdpSocket(SOCKET s)
    {
        Win32LastErrorScope diagnosticsError;
        int type = 0;
        int length = static_cast<int>(sizeof(type));
        return getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &length) == 0 &&
            type == SOCK_DGRAM;
    }

    bool TryGetConnectedPeer(SOCKET s, sockaddr_storage& peer, int& peerLen)
    {
        Win32LastErrorScope diagnosticsError;
        peer = {};
        peerLen = static_cast<int>(sizeof(peer));
        return getpeername(s, reinterpret_cast<sockaddr*>(&peer), &peerLen) == 0;
    }

    uint64_t Fnv1a64(const uint8_t* data, size_t length)
    {
        uint64_t hash = 1469598103934665603ull;
        for (size_t i = 0; i < length; ++i) { hash ^= data[i]; hash *= 1099511628211ull; }
        return hash;
    }

    size_t WireCaptureBytes(size_t length)
    {
        const size_t limit = g_Config.fullNetworkCapture ? kMaxUdpPayloadBytes : kWirePrefixBytes;
        return (std::min)(length, limit);
    }

    std::string HexPrefix(const uint8_t* data, size_t length)
    {
        static const char hex[] = "0123456789abcdef";
        const size_t count = WireCaptureBytes(length);
        std::string out(count * 2, '0');
        for (size_t i = 0; i < count; ++i)
        {
            out[i * 2] = hex[data[i] >> 4];
            out[i * 2 + 1] = hex[data[i] & 0x0f];
        }
        return out;
    }

    uint32_t Gather(LPWSABUF buffers, DWORD count, uint8_t* output, uint32_t capacity)
    {
        if (!buffers || !output || !capacity) return 0;
        uint32_t copied = 0;
        for (DWORD i = 0; i < count && copied < capacity; ++i)
        {
            if (!buffers[i].buf || !buffers[i].len) continue;
            const uint32_t chunk = (std::min)(static_cast<uint32_t>(buffers[i].len), capacity - copied);
            std::memcpy(output + copied, buffers[i].buf, chunk);
            copied += chunk;
        }
        return copied;
    }

    uint32_t Requested(LPWSABUF buffers, DWORD count)
    {
        uint32_t total = 0;
        if (!buffers) return 0;
        for (DWORD i = 0; i < count; ++i) total += static_cast<uint32_t>(buffers[i].len);
        return total;
    }

    void TraceWire(SOCKET s, bool outbound, const sockaddr* endpoint, int endpointLen, const uint8_t* data, size_t length, bool pending, size_t wireLength = 0)
    {
        if (!data || !length) return;
        if (!wireLength) wireLength = length;
        const uint16_t port = PortOf(endpoint, endpointLen);
        // Count recognizable BZR game/control datagrams, never discovery,
        // matchmaking TCP, arbitrary UDP, or truncated capture-prefix lengths.
        if (length >= 18 && !IsBzrNetProbePort(port) && data[1] <= 7 && data[1] != 1 && data[1] != 2 &&
            (data[0] & 0x3f) == 0 && endpoint && endpointLen > 0)
        {
            const std::string address = EndpointOf(endpoint, endpointLen);
            const auto split = address.rfind(':');
            const std::string host = split == std::string::npos ? "" : address.substr(0, split);
            AcquireSRWLockExclusive(&g_TrafficLock);
            uint32_t route = 4; // no qualified route evidence
            if (!g_ServerHost.empty())
            {
                if (host != g_ServerHost) route = 2;
                else for (size_t i = 0; i < g_RelayPortCount; ++i) if (g_RelayPorts[i] == port) route = 1;
            }
            g_Traffic.Observe(GetTickCount64(), outbound, static_cast<uint32_t>(wireLength), route);
            ReleaseSRWLockExclusive(&g_TrafficLock);
        }
        if (!IsBzrNetTraceEnabled()) return;
        if (!g_Config.allUdp && !IsBzrNetProbePort(port) && !IsBzrNetRelayPort(port)) return;
        const SocketIdentity socket = SocketFor(s);
        const std::string endpointText = SanitizeBzrNetEndpoint(EndpointOf(endpoint, endpointLen), g_Config.privateForensic);
        char hash[32] = {};
        _snprintf_s(hash, _TRUNCATE, "%016llx", static_cast<unsigned long long>(Fnv1a64(data, length)));
        BzrUdpControlInfo control = DecodeBzrUdpControl(data, length);
        if (!control.recognized && length >= 20) control = DecodeBzrUdpControl(data + 18, length - 18);
        const size_t capturedLength = WireCaptureBytes(length);
        std::string details = "{\"transport\":\"udp\",\"port\":" + std::to_string(port) +
            ",\"endpoint\":\"" + EscapeJsonString(endpointText) + "\",\"payloadLength\":" + std::to_string(length) +
            ",\"capturedPayloadLength\":" + std::to_string(capturedLength) +
            ",\"payloadTruncated\":" + (capturedLength < length ? "true" : "false") +
            ",\"fnv1a64\":\"" + hash + "\",\"payloadPrefixHex\":\"" + HexPrefix(data, length) + "\",\"pending\":" +
            (pending ? "true" : "false");
        if (length >= 18) details += ",\"commonKind\":" + std::to_string(data[1] & 0x0f);
        if (control.recognized)
        {
            details += ",\"controlMarker\":\"" + EscapeJsonString(control.marker) + "\",\"controlMeaning\":\"" +
                EscapeJsonString(control.likelyMeaning) + "\",\"controlEvidence\":\"" + BzrNetEvidenceName(control.evidence) + "\"";
            if (control.fieldCount)
            {
                const uint32_t fields[5] = {control.field0, control.field1, control.field2, control.field3, control.field4};
                details += ",\"controlFields\":[";
                for (uint32_t i = 0; i < control.fieldCount; ++i) { if (i) details += ','; details += std::to_string(fields[i]); }
                details += ']';
            }
        }
        details += '}';
        EmitBzrNetTrace("wire", outbound ? "UDP_WIRE_TX" : "UDP_WIRE_RX", outbound ? "outbound" : "inbound",
            socket.id, socket.generation, "", details);
    }

    void ProcessWsMessage(SOCKET s, bool outbound, uint8_t opcode, const std::vector<uint8_t>& payload)
    {
        if (opcode != 0x1 || payload.empty()) return;
        const std::string json(payload.begin(), payload.end());
        std::string type;
        const bool hasType = ExtractBzrNetMessageType(json, type);
        if (hasType && !outbound && type == "OnAuthorization")
            ObserveAuthorization(json);
        if (hasType && !outbound)
        {
            sockaddr_storage server = {}; int serverLen = 0;
            if (TryGetConnectedPeer(s, server, serverLen))
            {
                const auto address = EndpointOf(reinterpret_cast<const sockaddr*>(&server), serverLen);
                const auto split = address.rfind(':');
                AcquireSRWLockExclusive(&g_TrafficLock);
                if (split != std::string::npos) g_ServerHost = address.substr(0, split);
                int64_t port = 0; bool success = true;
                const bool succeeded = !TryExtractBzrNetJsonBool(json, "success", success) || success;
                if (type == "OnP2PRoute" && succeeded && TryExtractBzrNetJsonInt(json, "port", port) && port > 0 && port <= 65535)
                {
                    bool found = false;
                    for (size_t i = 0; i < g_RelayPortCount; ++i) found |= g_RelayPorts[i] == port;
                    if (!found && g_RelayPortCount < g_RelayPorts.size()) g_RelayPorts[g_RelayPortCount++] = static_cast<uint16_t>(port);
                    else if (!found) g_TrafficLimited = 1;
                }
                if (type == "OnLobbyJoined" || type == "OnDoExitLobby" || type == "OnDoExitLounge")
                {
                    g_RelayPortCount = 0;
                    g_Traffic.Reset(GetTickCount64());
                }
                ReleaseSRWLockExclusive(&g_TrafficLock);
            }
        }
        if (!IsBzrNetTraceEnabled()) return;
        const BzrNetMessageInfo* info = hasType ? LookupBzrNetMessage(type) : nullptr;
        const BzrNetSanitizedMessage safe = SanitizeBzrNetJson(json, g_Config.privateForensic);
        int64_t reasonCode = 0;
        bool success = false;
        const bool hasReason = TryExtractBzrNetJsonInt(json, "reasonCode", reasonCode);
        const bool hasSuccess = TryExtractBzrNetJsonBool(json, "success", success);
        std::string details = "{\"knownMessage\":" + std::string(info ? "true" : "false") +
            ",\"protocolEvidence\":\"" + BzrNetEvidenceName(info ? info->evidence : BzrNetEvidence::Unknown) + "\"";
        if (info && info->envelope) details += ",\"envelope\":\"" + std::string(info->envelope) + "\"";
        if (safe.authTicketRedacted) details += ",\"authTicket\":{\"redacted\":true,\"length\":" + std::to_string(safe.authTicketLength) + '}';
        if (safe.passwordRedacted) details += ",\"password\":{\"redacted\":true,\"length\":" + std::to_string(safe.passwordLength) + '}';
        if (hasReason) details += ",\"reasonCode\":" + std::to_string(reasonCode);
        if (hasSuccess) details += ",\"success\":" + std::string(success ? "true" : "false");
        details += ",\"messageJson\":\"" + EscapeJsonString(safe.json) + "\"}";
        const SocketIdentity socket = SocketFor(s);
        EmitBzrNetTrace("websocket", outbound ? "BZR_WS_TX" : "BZR_WS_RX", outbound ? "outbound" : "inbound",
            socket.id, socket.generation, hasType ? type.c_str() : "<unknown>", details);
    }

    void ProcessWsDirection(SOCKET s, bool outbound, WsDirection& state, const uint8_t* bytes, size_t length)
    {
        std::vector<WebSocketMessage> messages;
        FeedWebSocketStream(state, bytes, length, kMaxWsBytes, messages);
        for (const WebSocketMessage& message : messages)
            ProcessWsMessage(s, outbound, message.opcode, message.payload);
    }

    void FeedWs(SOCKET s, bool outbound, const uint8_t* data, size_t length)
    {
        if (!data || !length || !IsWsSocket(s)) return;
        RememberSocket(s);
        AcquireSRWLockExclusive(&g_WsLock);
        WsState& state = g_Ws[s];
        ProcessWsDirection(s, outbound, outbound ? state.outbound : state.inbound, data, length);
        ReleaseSRWLockExclusive(&g_WsLock);
    }

    bool RegisterPending(LPWSAOVERLAPPED overlapped, PendingKind kind, SOCKET s, LPWSABUF buffers, DWORD count,
        sockaddr* from, LPINT fromLen, LPWSAOVERLAPPED_COMPLETION_ROUTINE completion)
    {
        if (!overlapped || !buffers || !count) return false;
        if (kind == PendingKind::Stream && !IsWsSocket(s)) return false;
        if (kind == PendingKind::ConnectedDatagram &&
            !IsUdpSocket(s)) return false;
        PendingIo io;
        io.kind = kind; io.socket = s; io.buffers.assign(buffers, buffers + count); io.from = from; io.fromLen = fromLen; io.originalCompletion = completion;
        if (kind == PendingKind::ConnectedDatagram &&
            !TryGetConnectedPeer(s, io.connectedPeer, io.connectedPeerLen)) return false;
        io.registeredMs = GetTickCount64();
        AcquireSRWLockExclusive(&g_PendingLock);
        // Completions that arrive by a route the hooks do not see
        // (WSAGetOverlappedResult, event waits, GetQueuedCompletionStatusEx)
        // leave their entry behind, holding the game's WSABUF pointers. Bound
        // the map: at the cap, the oldest registration goes first. No age
        // limit on lookup, since a receive can legitimately pend for minutes.
        if (g_Pending.size() >= kMaxPendingIo && g_Pending.find(overlapped) == g_Pending.end())
        {
            TrafficLimit();
            auto oldest = g_Pending.begin();
            for (auto it = g_Pending.begin(); it != g_Pending.end(); ++it)
            {
                if (it->second.registeredMs < oldest->second.registeredMs)
                    oldest = it;
            }
            g_Pending.erase(oldest);
        }
        g_Pending[overlapped] = std::move(io);
        ReleaseSRWLockExclusive(&g_PendingLock);
        return true;
    }

    bool TakePending(LPWSAOVERLAPPED overlapped, PendingIo& out, bool remove)
    {
        if (!overlapped) return false;
        AcquireSRWLockExclusive(&g_PendingLock);
        const auto it = g_Pending.find(overlapped);
        if (it == g_Pending.end()) { ReleaseSRWLockExclusive(&g_PendingLock); return false; }
        out = it->second; if (remove) g_Pending.erase(it);
        ReleaseSRWLockExclusive(&g_PendingLock);
        return true;
    }

    bool ClaimImmediate(LPWSAOVERLAPPED overlapped)
    {
        AcquireSRWLockExclusive(&g_PendingLock);
        const auto it = g_Pending.find(overlapped);
        const bool claim = it != g_Pending.end() && !it->second.capturedImmediate;
        if (claim) it->second.capturedImmediate = true;
        ReleaseSRWLockExclusive(&g_PendingLock);
        return claim;
    }

    void CapturePending(const PendingIo& io, DWORD transferred)
    {
        if (!transferred || io.buffers.empty()) return;
        const uint32_t limit = io.kind == PendingKind::Stream
            ? static_cast<uint32_t>(kMaxWsBytes)
            : static_cast<uint32_t>(WireCaptureBytes(transferred));
        const uint32_t capacity = (std::min)(static_cast<uint32_t>(transferred), limit);
        std::vector<uint8_t> data(capacity);
        const uint32_t copied = Gather(const_cast<WSABUF*>(io.buffers.data()), static_cast<DWORD>(io.buffers.size()), data.data(), capacity);
        if (!copied) return;
        if (io.kind == PendingKind::Stream)
        {
            FeedWs(io.socket, false, data.data(), copied);
        }
        else if (io.kind == PendingKind::ConnectedDatagram)
        {
            TraceWire(io.socket, false, reinterpret_cast<const sockaddr*>(&io.connectedPeer),
                io.connectedPeerLen, data.data(), copied, false, transferred);
        }
        else
        {
            TraceWire(io.socket, false, io.from, io.fromLen ? *io.fromLen : 0, data.data(), copied, false, transferred);
        }
    }

    void CALLBACK CompletionThunk(DWORD error, DWORD transferred, LPWSAOVERLAPPED overlapped, DWORD flags)
    {
        PendingIo io;
        {
            Win32LastErrorScope diagnosticsError;
            if (!TakePending(overlapped, io, true)) return;
            if (!error && !io.capturedImmediate) CapturePending(io, transferred);
        }
        if (io.originalCompletion) io.originalCompletion(error, transferred, overlapped, flags);
    }

    int WSAAPI HookSend(SOCKET s, const char* buffer, int length, int flags)
    {
        const int rc = g_Send ? g_Send(s, buffer, length, flags) : SOCKET_ERROR;
        Win32LastErrorScope diagnosticsError;
        if (rc > 0 && buffer)
        {
            if (IsWsSocket(s))
            {
                FeedWs(s, true, reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc));
            }
            else if (IsUdpSocket(s))
            {
                sockaddr_storage peer = {};
                int peerLen = 0;
                if (TryGetConnectedPeer(s, peer, peerLen))
                    TraceWire(s, true, reinterpret_cast<const sockaddr*>(&peer), peerLen,
                        reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc), false);
            }
        }
        return rc;
    }

    int WSAAPI HookRecv(SOCKET s, char* buffer, int length, int flags)
    {
        const int rc = g_Recv ? g_Recv(s, buffer, length, flags) : SOCKET_ERROR;
        Win32LastErrorScope diagnosticsError;
        if (rc > 0 && buffer)
        {
            if (IsWsSocket(s))
            {
                FeedWs(s, false, reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc));
            }
            else if (IsUdpSocket(s))
            {
                sockaddr_storage peer = {};
                int peerLen = 0;
                if (TryGetConnectedPeer(s, peer, peerLen))
                    TraceWire(s, false, reinterpret_cast<const sockaddr*>(&peer), peerLen,
                        reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc), false);
            }
        }
        return rc;
    }

    int WSAAPI HookSendTo(SOCKET s, const char* buffer, int length, int flags, const sockaddr* to, int toLen)
    {
        const int rc = g_SendTo ? g_SendTo(s, buffer, length, flags, to, toLen) : SOCKET_ERROR;
        Win32LastErrorScope diagnosticsError;
        if (rc > 0 && buffer) TraceWire(s, true, to, toLen, reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc), false);
        return rc;
    }

    int WSAAPI HookRecvFrom(SOCKET s, char* buffer, int length, int flags, sockaddr* from, int* fromLen)
    {
        const int rc = g_RecvFrom ? g_RecvFrom(s, buffer, length, flags, from, fromLen) : SOCKET_ERROR;
        Win32LastErrorScope diagnosticsError;
        if (rc > 0 && buffer) TraceWire(s, false, from, fromLen ? *fromLen : 0, reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc), false);
        return rc;
    }

    int WSAAPI HookWSASend(SOCKET s, LPWSABUF buffers, DWORD count, LPDWORD bytesSent, DWORD flags,
        LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completion)
    {
        const int rc = g_WSASend ? g_WSASend(s, buffers, count, bytesSent, flags, overlapped, completion) : SOCKET_ERROR;
        Win32LastErrorScope diagnosticsError;
        const int err = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
        if (rc == 0 || err == WSA_IO_PENDING)
        {
            const uint32_t bytes = rc == 0 && bytesSent ? *bytesSent : Requested(buffers, count);
            const uint32_t capacity = (std::min)(bytes, static_cast<uint32_t>(kMaxWsBytes));
            std::vector<uint8_t> data(capacity);
            const uint32_t copied = capacity ? Gather(buffers, count, data.data(), capacity) : 0;
            if (copied)
            {
                if (IsWsSocket(s))
                {
                    FeedWs(s, true, data.data(), copied);
                }
                else if (IsUdpSocket(s))
                {
                    sockaddr_storage peer = {};
                    int peerLen = 0;
                    if (TryGetConnectedPeer(s, peer, peerLen))
                        TraceWire(s, true, reinterpret_cast<const sockaddr*>(&peer), peerLen,
                            data.data(), copied, err == WSA_IO_PENDING, bytes);
                }
            }
        }
        if (rc == SOCKET_ERROR) WSASetLastError(err);
        return rc;
    }

    int WSAAPI HookWSARecv(SOCKET s, LPWSABUF buffers, DWORD count, LPDWORD bytesRecv, LPDWORD flags,
        LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completion)
    {
        Win32LastErrorScope diagnosticsError;
        const PendingKind kind = IsWsSocket(s) ? PendingKind::Stream : PendingKind::ConnectedDatagram;
        const bool registered = RegisterPending(overlapped, kind, s, buffers, count, nullptr, nullptr, completion);
        const auto effective = registered && completion ? CompletionThunk : completion;
        diagnosticsError.Restore();
        const int rc = g_WSARecv ? g_WSARecv(s, buffers, count, bytesRecv, flags, overlapped, effective) : SOCKET_ERROR;
        diagnosticsError.Capture();
        const int err = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
        if (rc == 0 && bytesRecv && *bytesRecv && (!registered || ClaimImmediate(overlapped)))
        {
            const uint32_t capacity = (std::min)(*bytesRecv, static_cast<DWORD>(kMaxWsBytes));
            std::vector<uint8_t> data(capacity);
            const uint32_t copied = Gather(buffers, count, data.data(), capacity);
            if (copied)
            {
                if (kind == PendingKind::Stream)
                {
                    FeedWs(s, false, data.data(), copied);
                }
                else if (IsUdpSocket(s))
                {
                    sockaddr_storage peer = {};
                    int peerLen = 0;
                    if (TryGetConnectedPeer(s, peer, peerLen))
                        TraceWire(s, false, reinterpret_cast<const sockaddr*>(&peer), peerLen,
                            data.data(), copied, false, *bytesRecv);
                }
            }
        }
        else if (registered && err != WSA_IO_PENDING) { PendingIo ignored; TakePending(overlapped, ignored, true); }
        if (rc == SOCKET_ERROR) WSASetLastError(err);
        return rc;
    }

    int WSAAPI HookWSASendTo(SOCKET s, LPWSABUF buffers, DWORD count, LPDWORD bytesSent, DWORD flags,
        const sockaddr* to, int toLen, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completion)
    {
        const int rc = g_WSASendTo ? g_WSASendTo(s, buffers, count, bytesSent, flags, to, toLen, overlapped, completion) : SOCKET_ERROR;
        Win32LastErrorScope diagnosticsError;
        const int err = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
        if (rc == 0 || err == WSA_IO_PENDING)
        {
            const uint32_t bytes = rc == 0 && bytesSent ? *bytesSent : Requested(buffers, count);
            const uint32_t capacity = static_cast<uint32_t>(WireCaptureBytes(bytes));
            std::vector<uint8_t> data(capacity);
            const uint32_t copied = capacity ? Gather(buffers, count, data.data(), capacity) : 0;
            if (copied) TraceWire(s, true, to, toLen, data.data(), copied, err == WSA_IO_PENDING, bytes);
        }
        if (rc == SOCKET_ERROR) WSASetLastError(err);
        return rc;
    }

    int WSAAPI HookWSARecvFrom(SOCKET s, LPWSABUF buffers, DWORD count, LPDWORD bytesRecv, LPDWORD flags,
        sockaddr* from, LPINT fromLen, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completion)
    {
        Win32LastErrorScope diagnosticsError;
        const bool registered = RegisterPending(overlapped, PendingKind::Datagram, s, buffers, count, from, fromLen, completion);
        const auto effective = registered && completion ? CompletionThunk : completion;
        diagnosticsError.Restore();
        const int rc = g_WSARecvFrom ? g_WSARecvFrom(s, buffers, count, bytesRecv, flags, from, fromLen, overlapped, effective) : SOCKET_ERROR;
        diagnosticsError.Capture();
        const int err = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
        if (rc == 0 && bytesRecv && *bytesRecv && (!registered || ClaimImmediate(overlapped)))
        {
            const uint32_t capacity = static_cast<uint32_t>(WireCaptureBytes(*bytesRecv));
            std::vector<uint8_t> data(capacity);
            const uint32_t copied = Gather(buffers, count, data.data(), capacity);
            if (copied) TraceWire(s, false, from, fromLen ? *fromLen : 0, data.data(), copied, false, *bytesRecv);
        }
        else if (registered && err != WSA_IO_PENDING) { PendingIo ignored; TakePending(overlapped, ignored, true); }
        if (rc == SOCKET_ERROR) WSASetLastError(err);
        return rc;
    }

    int WSAAPI HookCloseSocket(SOCKET s)
    {
        Win32LastErrorScope diagnosticsError;
        const SocketIdentity socket = SocketFor(s);
        diagnosticsError.Restore();
        const int rc = g_CloseSocket ? g_CloseSocket(s) : SOCKET_ERROR;
        diagnosticsError.Capture();
        if (rc == 0)
        {
            EmitBzrNetTrace("socket", "SOCKET_CLOSED", "internal", socket.id, socket.generation, "", "{}");
            ForgetSocket(s);
        }
        return rc;
    }

    BOOL WINAPI HookGqcs(HANDLE port, LPDWORD bytes, PULONG_PTR key, LPOVERLAPPED* overlapped, DWORD timeout)
    {
        const BOOL ok = g_Gqcs ? g_Gqcs(port, bytes, key, overlapped, timeout) : FALSE;
        Win32LastErrorScope diagnosticsError;
        if (overlapped && *overlapped)
        {
            PendingIo io;
            if (TakePending(*overlapped, io, true) && ok && bytes && !io.capturedImmediate) CapturePending(io, *bytes);
        }
        return ok;
    }

    [[noreturn]] void __cdecl HookExit(int exitCode)
    {
        // Redux's normal CRT exit becomes DLL_PROCESS_DETACH with a non-null
        // reserved value, where Windows has already killed worker threads and
        // loader-lock rules prohibit joins or file flushing. Intercept exit in
        // normal execution context so both capture writers can finish first.
        if (InterlockedCompareExchange(&g_ProcessExitShutdown, 1, 0) == 0)
        {
            // Who ended the process: a player bundle with no clean-exit marker and no
            // crash record otherwise says nothing (0x71 = engine error alert quit).
            LogShimA(LogLevel::Info, "exit", "[EXIT] exit(%d) called from 0x%08X", exitCode,
                     static_cast<unsigned>(reinterpret_cast<uintptr_t>(_ReturnAddress())));
            // The plugin shutdown never runs on a normal exit, and SimSessionEnded
            // is delivered only when the next world starts, so the last mission is
            // reported here.
            OdfUnusedLabels::FlushOdfUnusedLabelDiag("game exit");
            // A cut killed while it holds a CRT lock could hang the exit.
            Hooks::IsFractureCutRunning(3000);
            Hooks::StopChunkPieceWarm(3000);
            ShutdownD3D11BufferRestore();
            ShutdownBzrNetInstrumentation();
            ShutdownNetworkOptimizer();
        }
        if (g_Exit)
            g_Exit(exitCode);
        ExitProcess(static_cast<UINT>(exitCode));
    }

    struct HookSpec { const char* name; WORD ordinal; FARPROC replacement; FARPROC* previous; };

    int PatchImports(HMODULE module, const char* moduleLabel, const char* dllName, HookSpec* specs, size_t count)
    {
        if (!module) return 0;
        auto* base = reinterpret_cast<uint8_t*>(module);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return 0;
        auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
        for (; desc->Name; ++desc)
        {
            const char* importedDll = reinterpret_cast<const char*>(base + desc->Name);
            if (_stricmp(importedDll, dllName) != 0) continue;
            if (!desc->OriginalFirstThunk)
            {
                LogShimA(LogLevel::Warn, "bzrnet", "[BZRNetTrace] %s %s lacks OriginalFirstThunk; observational hook skipped", moduleLabel, dllName);
                return 0;
            }
            auto* original = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
            int patched = 0;
            for (size_t specIndex = 0; specIndex < count; ++specIndex)
            {
                auto* o = original;
                auto* t = thunk;
                for (; t->u1.Function; ++t, ++o)
                {
                    bool match = false;
                    if (IMAGE_SNAP_BY_ORDINAL(o->u1.Ordinal))
                        match = specs[specIndex].ordinal && IMAGE_ORDINAL(o->u1.Ordinal) == specs[specIndex].ordinal;
                    else
                    {
                        auto* import = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + o->u1.AddressOfData);
                        match = import && _stricmp(reinterpret_cast<const char*>(import->Name), specs[specIndex].name) == 0;
                    }
                    if (!match) continue;
                    const FARPROC prior = reinterpret_cast<FARPROC>(t->u1.Function);
                    if (prior == specs[specIndex].replacement) break;
                    if (specs[specIndex].previous && *specs[specIndex].previous && *specs[specIndex].previous != prior)
                    {
                        LogShimA(LogLevel::Warn, "bzrnet",
                            "[BZRNetTrace] %s %s prior target differs for %s; hook skipped to preserve chaining",
                            moduleLabel, dllName, specs[specIndex].name);
                        break;
                    }
                    // Set before the swap: the hook calls through it once the slot is live.
                    const bool publish = specs[specIndex].previous && !*specs[specIndex].previous;
                    if (publish) *specs[specIndex].previous = prior;
                    if (IatPatch::SwapSlot(reinterpret_cast<void**>(&t->u1.Function), reinterpret_cast<void*>(prior),
                                           reinterpret_cast<void*>(specs[specIndex].replacement)) != IatPatch::SwapResult::Swapped)
                    {
                        if (publish) *specs[specIndex].previous = nullptr;
                        LogShimA(LogLevel::Warn, "bzrnet", "[BZRNetTrace] %s %s could not write the import slot for %s; hook skipped",
                                 moduleLabel, dllName, specs[specIndex].name);
                        break;
                    }
                    ++patched;
                    break;
                }
            }
            if (patched) LogShimA(LogLevel::Info, "bzrnet", "[BZRNetTrace] %s %s observational hooks installed=%d", moduleLabel, dllName, patched);
            return patched;
        }
        return 0;
    }

    void InstallFor(HMODULE module, const char* label)
    {
        HookSpec winsock[] = {
            {"closesocket", 3, reinterpret_cast<FARPROC>(HookCloseSocket), reinterpret_cast<FARPROC*>(&g_CloseSocket)},
            {"send", 19, reinterpret_cast<FARPROC>(HookSend), reinterpret_cast<FARPROC*>(&g_Send)},
            {"recv", 16, reinterpret_cast<FARPROC>(HookRecv), reinterpret_cast<FARPROC*>(&g_Recv)},
            {"sendto", 20, reinterpret_cast<FARPROC>(HookSendTo), reinterpret_cast<FARPROC*>(&g_SendTo)},
            {"recvfrom", 17, reinterpret_cast<FARPROC>(HookRecvFrom), reinterpret_cast<FARPROC*>(&g_RecvFrom)},
            {"WSASend", 0, reinterpret_cast<FARPROC>(HookWSASend), reinterpret_cast<FARPROC*>(&g_WSASend)},
            {"WSARecv", 0, reinterpret_cast<FARPROC>(HookWSARecv), reinterpret_cast<FARPROC*>(&g_WSARecv)},
            {"WSASendTo", 0, reinterpret_cast<FARPROC>(HookWSASendTo), reinterpret_cast<FARPROC*>(&g_WSASendTo)},
            {"WSARecvFrom", 0, reinterpret_cast<FARPROC>(HookWSARecvFrom), reinterpret_cast<FARPROC*>(&g_WSARecvFrom)},
        };
        PatchImports(module, label, "ws2_32.dll", winsock, std::size(winsock));
        HookSpec kernel[] = {{"GetQueuedCompletionStatus", 0, reinterpret_cast<FARPROC>(HookGqcs), reinterpret_cast<FARPROC*>(&g_Gqcs)}};
        PatchImports(module, label, "kernel32.dll", kernel, std::size(kernel));
        if (module == GetModuleHandleA(nullptr))
        {
            HookSpec runtime[] = {
                {"exit", 0, reinterpret_cast<FARPROC>(HookExit), reinterpret_cast<FARPROC*>(&g_Exit)},
            };
            PatchImports(module, label, "msvcr120.dll", runtime, std::size(runtime));
        }
    }

    BOOL CALLBACK InitializeOnce(PINIT_ONCE, PVOID, PVOID*)
    {
        g_Config = LoadConfig();
        // Say so either way. A trace that never started and a trace that started
        // and captured nothing are indistinguishable in a bug report otherwise.
        LogShimA(LogLevel::Info, "bzrnet",
            "[BZRNetTrace] relay logging %s (openshim.ini [Diagnostics] RelayLogging); "
            "profile=%s privateForensic=%d allUdp=%d queueRecords=%u",
            g_Config.enabled ? "enabled" : "disabled",
            g_Config.fullNetworkCapture ? "full" : "custom",
            g_Config.privateForensic ? 1 : 0,
            g_Config.allUdp ? 1 : 0,
            g_Config.queueRecords);

        BzrNetTraceConfig trace;
        trace.enabled = g_Config.enabled;
        trace.fullNetworkCapture = g_Config.fullNetworkCapture;
        trace.privateForensic = g_Config.privateForensic;
        trace.queueCapacity = g_Config.queueRecords;
        if (g_Config.enabled) InitializeBzrNetTrace(trace);

        // net_optimizer runs first. Capturing the current IAT target here means
        // every hook chains through the optimizer (or the original Winsock
        // export) exactly once; this layer only observes the buffers/results.
        InstallFor(GetModuleHandleA(nullptr), "battlezone98redux.exe");
        InstallFor(GetModuleHandleA("Galaxy.dll"), "Galaxy.dll");
        InstallFor(GetModuleHandleA("GalaxyPeer.dll"), "GalaxyPeer.dll");
        InstallFor(GetModuleHandleA("steam_api.dll"), "steam_api.dll");
        AcquireSRWLockExclusive(&g_TrafficLock);
        g_Traffic.Reset(GetTickCount64());
        g_TrafficReady = g_SendTo && g_RecvFrom && g_WSASendTo && g_WSARecvFrom && g_Gqcs;
        ReleaseSRWLockExclusive(&g_TrafficLock);
        InterlockedExchange(&g_Shutdown, 0);
        EmitBzrNetTrace("config", "BZR_TRACE_READY", "internal", 0, 0, "",
            std::string("{\"fullNetworkCapture\":") + (g_Config.fullNetworkCapture ? "true" : "false") +
            ",\"privateForensic\":" + (g_Config.privateForensic ? "true" : "false") +
            ",\"allUdp\":" + (g_Config.allUdp ? "true" : "false") + ",\"queueRecords\":" + std::to_string(g_Config.queueRecords) + '}');
        return TRUE;
    }
}

bool GetBzrNetAuthRefusalReason(std::string& reason)
{
    AcquireSRWLockShared(&g_AuthRefusalLock);
    reason = g_AuthRefusalReason;
    ReleaseSRWLockShared(&g_AuthRefusalLock);
    return !reason.empty();
}

void InitializeBzrNetInstrumentation()
{
    InitOnceExecuteOnce(&g_InitOnce, InitializeOnce, nullptr, nullptr);
}

void ShutdownBzrNetInstrumentation()
{
    if (InterlockedExchange(&g_Shutdown, 1) != 0) return;
    AcquireSRWLockExclusive(&g_TrafficLock);
    g_TrafficReady = false;
    ReleaseSRWLockExclusive(&g_TrafficLock);
    AcquireSRWLockExclusive(&g_PendingLock); g_Pending.clear(); ReleaseSRWLockExclusive(&g_PendingLock);
    AcquireSRWLockExclusive(&g_WsLock); g_Ws.clear(); ReleaseSRWLockExclusive(&g_WsLock);
    AcquireSRWLockExclusive(&g_SocketLock); g_Sockets.clear(); ReleaseSRWLockExclusive(&g_SocketLock);
    ShutdownBzrNetTrace();
}
}

extern "C" BOOL WINAPI OpenShimImpl_GetNetworkTrafficSnapshot(void* output, DWORD size)
{
    using namespace BZROpenShim;
    if (!output || size != sizeof(NetworkTrafficSnapshot)) return FALSE;
    NetworkTrafficSnapshot snapshot;
    AcquireSRWLockShared(&g_TrafficLock);
    snapshot = g_Traffic.Snapshot(GetTickCount64());
    snapshot.available = g_TrafficReady ? 1u : 0u;
    snapshot.coverageLimited = g_TrafficLimited;
    ReleaseSRWLockShared(&g_TrafficLock);
    if (!snapshot.available) return FALSE;
    std::memcpy(output, &snapshot, sizeof(snapshot));
    return TRUE;
}
