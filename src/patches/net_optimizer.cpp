#include "net_optimizer.h"
#include "lan_no_auth.h"
#include "socket_tunnel.h"
#include "bool_token.h"
#include "netcode_hooks.h"
#include "bzrnet_protocol.h"
#include "net_reorder_core.h"
#include "shim_log.h"
#include "log_rate_limit.h"
#include "engine_globals.h"
#include "bzr_options_ui.h"
#include "matchmaking_server.h"
#include "hook_engine.h"
#include "iat_patch.h"
#include "dns_family_policy.h"
#include "net_send_interval_policy.h"
#include "os_version_handshake.h"
#include "os_version_handshake_policy.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <Windows.h>
#include "win32_last_error_scope.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BZROpenShim
{
namespace
{
    constexpr DWORD kSioUdpConnReset = _WSAIOW(IOC_VENDOR, 12);
    constexpr uint32_t kDefaultPacketLogLimit = 16;
    constexpr uint32_t kDefaultPacketLogInterval = 128;
    constexpr uint32_t kDefaultReorderWindowMs = 100;
    constexpr uint32_t kDefaultReorderMinWindowMs = 5;
    constexpr uint32_t kMinReorderWindowMs = 5;
    constexpr uint32_t kMaxReorderWindowMs = 200;
    constexpr uint32_t kReorderGrowPadMs = 5;
    constexpr uint32_t kReorderDecayMs = 2000;
    constexpr uint32_t kReorderDecayStepMs = 5;
    constexpr uint32_t kDefaultReorderDepth = 8;
    constexpr uint32_t kMinReorderDepth = 1;
    constexpr uint32_t kDefaultReorderPeers = 32;
    constexpr uint32_t kMinReorderPeers = 1;
    constexpr uint32_t kDefaultReorderDrainCap = 32;
    constexpr uint32_t kMinReorderDrainCap = 1;
    constexpr uint32_t kMaxReorderDrainCap = 128;
    constexpr uint32_t kReorderSlotCount = 8;
    constexpr uint32_t kReorderMaxPeers = 32;
    // Bytes one reorder slot (and one send-dup entry) holds. Larger datagrams
    // bypass both: see NetReorder::ClassifyDatagram and DupEnqueue.
    constexpr uint32_t kReorderMaxPacketBytes = NetReorder::kSlotBytes;
    constexpr uint32_t kBufferLogMagic = 0x474C5A42u; // 'BZLG'
    constexpr uint32_t kBufferLogVersion = 2;
    constexpr uint32_t kDefaultBufferLogPayloadBytes = 32;
    constexpr uint32_t kMinBufferLogPayloadBytes = 8;
    constexpr uint32_t kMaxBufferLogPayloadBytes = 2048;
    constexpr uint32_t kRelayCapturePayloadBytes = 2048;
    constexpr uint32_t kRelayCaptureRingRecords = 32768;
    constexpr uint32_t kRelayCaptureMaxWebSocketBytes = 1024 * 1024;
    constexpr uint32_t kDefaultBufferLogRingRecords = 65536;
    constexpr uint32_t kMinBufferLogRingRecords = 1024;
    constexpr uint32_t kMaxBufferLogRingRecords = 1000000;
    constexpr const char* kBufferLogBinName = "bz_buffer_log.bin";
    constexpr const char* kBufferLogMetaName = "bz_buffer_log.meta.txt";
    constexpr const char* kRelayControlLogName = "bz_relay_control.jsonl";
    constexpr uint16_t kBzrNetWebSocketPort = 1337;
    constexpr uint16_t kBzrNetProbePort = 1338;
    constexpr uint16_t kBzrNetRelayPort = 1339;
    constexpr const char* kBzrNetMatchmakingHost = "battlezone98mp.webdev.rebellion.co.uk";
    constexpr uint32_t kDefaultDscp = 46;
    constexpr uint32_t kDupQueueSlots = 128;
    constexpr uint32_t kDupTickMs = 5;
    constexpr uint32_t kDefaultDupDelayMs = 25;
    constexpr uint32_t kDefaultDupMaxPps = 40;
    constexpr uint32_t kReorderWakeTickMs = 10;
    constexpr uint32_t kReorderWakeIdleMs = 10;
    constexpr uint32_t kReorderWakeBurstCap = 8;
    constexpr uint8_t kWakeMagic[8] = { 'B', 'Z', 'W', 'K', 'P', 'K', 'T', '1' };
    // A window carrying more than this many datagrams counts as a burst second.
    // The game's steady outbound rate is roughly 30 packets/sec, so 100 is well
    // clear of normal play and still catches the onset of a retransmit storm.
    constexpr uint32_t kBurstThresholdPps = 100;
    constexpr uint64_t kBurstReportMs = 30000;
    constexpr DWORD kGovPollMs = 100;
    constexpr DWORD kGovObservationLogMs = 10000;
    constexpr uint32_t kGovColdStart = 4000;
    constexpr uint32_t kGovStartMax = 200000;
    constexpr uint32_t kAutokickMsMax = 600000;
    constexpr uint32_t kAutokickPingMax = 60000;
    constexpr uint32_t kAutokickLossMax = 100000;
    // The governor's current rate (0x008E8D14 on GOG) resolves through
    // patches.json "Net::GovernorRate"; kGovSig below still gates the build.
    constexpr uint8_t kGovSig[15] =
    {
        0x68, 0xA0, 0x0F, 0x00, 0x00,
        0x68, 0xE8, 0x03, 0x00, 0x00,
        0x68, 0x48, 0xF4, 0xFF, 0xFF,
    };

    // The 2026-08-12 xxMonke1.bzn match disproved the assumption the cold-start
    // watcher was built on. The comment justifying "a read of exactly 4000 is a
    // match start" claimed the ramp moves off 4000 immediately and never returns
    // to it exactly. It does return: four runaway repair-kit objects flooded the
    // reliable channel, ping went past MaxPing, and the governor took 54
    // consecutive DownCount steps over 107 seconds -- 25,900 -> 4,150 -> the
    // floor -- with no up-step in between. Thirteen minutes into the match the
    // governor walked DOWN onto the sentinel and the watcher read it as a match
    // start, jumping the rate 10x mid-fight with nobody asking.
    //
    // So classify the sentinel by how it was ARRIVED AT. A match start writes
    // 4000 over a value that has been sitting still (the lobby's, or the previous
    // match's parting rate, held for as long as the lobby lasted). A collapse
    // arrives from just above 4000, off a value that itself lasted one governor
    // step. A sentinel read reached from within kGovDescentBand bytes above it,
    // off a value held for less than kGovDescentMs, is a floor rescue: we still
    // write the target, because the alternative is a match that spends the rest
    // of its life at 4 kB/s, but it is named and counted apart from real match
    // starts so a sample set stays scoreable.
    //
    // Note it is the PREVIOUS value's lifetime that decides, not the age of the
    // change into the sentinel. That change is always "just now" whichever thing
    // happened, so its own age tells you nothing.
    //
    // The widest single step the governor can be seen to take between two 100 ms
    // polls: the collapse above stepped 400 B/s every 2 s at DownCount=200, so
    // 2000 is an order of magnitude of headroom and still less than half the
    // sentinel. A match start writes 4000 over a value nowhere near this close.
    constexpr uint32_t kGovDescentBand = 2000;
    // A collapse steps every couple of seconds; a lobby sits unchanged for
    // minutes. Doubles as the rescue cooldown so a governor parked on the floor
    // reports once rather than ten times a second.
    constexpr uint32_t kGovDescentMs = 30000;

    // ---- The game's [Net] tunables, written directly in .data ---------------
    //
    // Battlezone reads its whole [Net] block out of net.ini at match start into
    // a set of fixed .data globals. That path is not reliable: BZLogger reports
    // `MOD FOUND net.ini` while the values in the file are demonstrably not
    // applied, because only the session's active mod is parsed. Shipping tuning
    // through net.ini therefore does not work, and a copy in the game folder
    // root is ignored outright.
    //
    // So write the globals. This is the same DRM-safe mechanism the governor
    // cold-start fix uses and for the same reason: rewriting .text applies
    // cleanly and then trips SteamStub's code-integrity check about twelve
    // seconds later, while .data carries no integrity check. Aligned 32-bit
    // stores are atomic on x86. The session parser rewrites these at every match
    // start, so the poll loop re-asserts: within one tick of any match starting,
    // our value wins over both net.ini and the stock default.
    //
    // Addresses are only trusted after the unique 15-byte governor signature has
    // confirmed the build, and each entry is additionally sanity-gated on first
    // contact: if the value the game currently holds is outside a plausible
    // range, the address is not what we think it is for this build and the entry
    // is vetoed permanently rather than written blind.
    //
    // Ranges credit the PiercingXX/battlezone-netcode-patch field measurements;
    // the `stock` column there is phase-dependent (menu reads differ from
    // in-match reads for MinBandwidth, MaxBandwidth, MaxPing and the auto-kick
    // trio), so each range is wide enough to admit every value the entry has
    // legitimately been observed holding and narrow enough to reject a pointer,
    // a zero, or garbage.
    // Addresses resolve through patches.json ("Net::<name>", read out of the
    // net.ini parser); the GOG values are in the comments.
    struct NetGlobalDef
    {
        EngineGlobals::NetTunable id;
        const char* name;
        uint32_t plausibleMin;
        uint32_t plausibleMax;
    };

    constexpr NetGlobalDef kNetGlobals[] =
    {
        { EngineGlobals::NetTunable::MinBandwidth,  "MinBandwidth",  500,  100000 }, // 0x008e8cf4
        { EngineGlobals::NetTunable::MaxBandwidth,  "MaxBandwidth", 1000, 4000000 }, // 0x008e8d08
        { EngineGlobals::NetTunable::UpCount,       "UpCount",         1,  100000 }, // 0x008e8cf0
        { EngineGlobals::NetTunable::DownCount,     "DownCount",       1,  100000 }, // 0x008e8d10
        { EngineGlobals::NetTunable::MaxPing,       "MaxPing",        50,   60000 }, // 0x008e8cec
        { EngineGlobals::NetTunable::MaxPingsLost,  "MaxPingsLost",    1,  100000 }, // 0x008e8cfc
        { EngineGlobals::NetTunable::AutoKickStart, "AutoKickStart", 1000,  600000 }, // 0x008e8d0c
        { EngineGlobals::NetTunable::AutoKickPing,  "AutoKickPing",    50,   60000 }, // 0x008e8cf8
        { EngineGlobals::NetTunable::AutoKickLoss,  "AutoKickLoss",     1,  100000 }, // 0x008e8bfc
        { EngineGlobals::NetTunable::AutoKickTime,  "AutoKickTime", 1000,  600000 }, // 0x008e8ce4
        // Send-interval floor (stock 50) and the two divisors (stock 3). The
        // engine divides by both divisors, so 0 is never plausible.
        { EngineGlobals::NetTunable::LimitLowNPPI,     "LimitLowNPPI",     4, 333 }, // 0x008e8c00
        { EngineGlobals::NetTunable::DivisorPing2NPPI, "DivisorPing2NPPI", 1,  64 }, // 0x008e8d00
        { EngineGlobals::NetTunable::DivisorMPPI2NPPI, "DivisorMPPI2NPPI", 1,  64 }, // 0x008e8c08
    };

    // The MinBandwidth NetGlobalsPatchThread is actually writing: 0 until its
    // slot passes the plausibility gate, and forever 0 if the config value was
    // ignored or the slot vetoed. GovernorPatchThread seeds from it, so a
    // vetoed floor never raises the cold-start poke.
    std::atomic<uint32_t> g_MinBandwidthFloorApplied{0};

    enum NetGlobalIndex : size_t
    {
        kNgMinBandwidth = 0,
        kNgMaxBandwidth,
        kNgUpCount,
        kNgDownCount,
        kNgMaxPing,
        kNgMaxPingsLost,
        kNgAutoKickStart,
        kNgAutoKickPing,
        kNgAutoKickLoss,
        kNgAutoKickTime,
        kNgLimitLowNPPI,
        kNgDivisorPing2NPPI,
        kNgDivisorMPPI2NPPI,
        kNgCount,
    };

    static_assert(std::size(kNetGlobals) == kNgCount, "net global table/index drift");

    enum BufferLogEventType : uint32_t
    {
        kBufferLogEventRecvFrom = 1,
        kBufferLogEventWSARecvFrom = 2,
        kBufferLogEventIoctlSocket = 3,
        kBufferLogEventWSAIoctl = 4,
        kBufferLogEventSendTo = 5,
        kBufferLogEventWSASendTo = 6,
        kBufferLogEventWSARecvCompletion = 7,
        kBufferLogEventWSARecvFromCompletion = 8,
    };

#pragma pack(push, 1)
    struct BufferLogRecordHeader
    {
        uint32_t magic = kBufferLogMagic;
        uint32_t version = kBufferLogVersion;
        uint32_t eventType = 0;
        uint32_t socketId = 0;
        uint64_t tickMs = 0;
        uint32_t sequence = 0;
        uint32_t requestedLength = 0;
        uint32_t transferredLength = 0;
        uint32_t wsaError = 0;
        uint32_t srcIpv4 = 0;
        uint16_t srcPort = 0;
        uint16_t flags = 0;
        uint16_t payloadLength = 0;
        uint16_t reserved = 0;
    };
#pragma pack(pop)

    struct NetConfig
    {
        bool enabled = true;
        bool logging = true;
        bool tcpNoDelay = true;
        bool keepAlive = true;
        bool disableUdpConnReset = true;
        bool logSocketErrors = true;
        bool logSocketLifecycle = true;
        bool logSocketPackets = true;
        bool logSockOptCalls = true;
        bool logPacketReorder = true;
        bool applySocketBuffers = true;
        bool enablePacketReorder = false;
        bool adaptivePacketReorder = true;
        bool enableReorderWake = true;
        bool enableBufferLog = false;
        bool enableRelayCapture = false;
        bool relayLogAllControl = false;
        bool relayLogDatagrams = false;
        bool sendDup = false;
        bool govScan = false;
        uint32_t sendBufferSize = DEFAULT_SEND_BUFFER;
        uint32_t recvBufferSize = DEFAULT_RECV_BUFFER;
        uint32_t dscp = kDefaultDscp;
        uint32_t dupDelayMs = kDefaultDupDelayMs;
        uint32_t dupMaxPps = kDefaultDupMaxPps;
        uint32_t govStart = 0;
        uint32_t autoKickStart = 60000;
        uint32_t autoKickPing = 2000;
        uint32_t autoKickLoss = 200;
        uint32_t autoKickTime = 60000;
        uint32_t netMinBandwidth = 48000;
        uint32_t netMaxBandwidth = 320000;
        uint32_t netUpCount = 100;
        uint32_t netDownCount = 50;
        uint32_t netMaxPing = 450;
        uint32_t netMaxPingsLost = 0;
        uint32_t netMinSendIntervalMs = 32;
        uint32_t netPingDivisor = 0;
        // NetPingDivisor absent from net.ini: use the handshake's automatic
        // divisor while hosting a session where every peer runs this build.
        bool netPingDivisorAuto = false;
        uint32_t packetLogLimit = kDefaultPacketLogLimit;
        uint32_t packetLogInterval = kDefaultPacketLogInterval;
        uint32_t reorderWindowMs = kDefaultReorderWindowMs;
        uint32_t reorderMinWindowMs = kDefaultReorderMinWindowMs;
        uint32_t reorderDepth = kDefaultReorderDepth;
        uint32_t reorderPeers = kDefaultReorderPeers;
        uint32_t reorderDrainCap = kDefaultReorderDrainCap;
        uint32_t bufferLogPayloadBytes = kDefaultBufferLogPayloadBytes;
        uint32_t bufferLogRingRecords = kDefaultBufferLogRingRecords;
        uint32_t bufferLogSocketId = 0;
        uint32_t bufferLogPeerIpv4 = 0;
        uint16_t bufferLogPeerPort = 0;
        bool bufferLogSocketFilterEnabled = false;
        bool bufferLogPeerFilterEnabled = false;
        std::string bufferLogPeerText;
        std::string matchmakingRedirectAddress;
        // openshim.ini [Network] ForceIPv4Matchmaking (default on).
        bool forceIPv4Matchmaking = true;
        // OPENSHIM_TEST_DNS_STALL_MS: test-only delay before an AF_UNSPEC
        // BZRNet lookup, imitating a stalled AAAA query. 0 = off.
        uint32_t testDnsStallMs = 0;
    };

    struct SocketState
    {
        uint32_t socketId = 0;
        int af = AF_UNSPEC;
        int type = 0;
        int protocol = 0;
        bool optimized = false;
        bool recycled = false;
        std::string localAddress;
        std::string remoteAddress;
        uint64_t bytesSent = 0;
        uint64_t bytesRecv = 0;
        uint32_t packetsSent = 0;
        uint32_t packetsRecv = 0;
        int lastSendError = 0;
        int lastRecvError = 0;
        int lastSendToError = 0;
        int lastRecvFromError = 0;
        std::string lastRouteKey;
        uint32_t reorderBypassLogMask = 0;
        // Raw peer memos behind remoteAddress and lastRouteKey, so neither is
        // rebuilt for a datagram that names the same peer as the last one
        // (see RememberDatagramPeerLocked and RouteMayHaveChanged).
        uint8_t lastPeerRaw[sizeof(SOCKADDR_STORAGE)] = {};
        size_t lastPeerSpan = 0;
        uint8_t lastRouteRaw[sizeof(SOCKADDR_STORAGE)] = {};
        size_t lastRouteSpan = 0;
        int lastRouteType = 0;
        int lastRouteProtocol = 0;
        char lastRouteApi[16] = {};
    };

    using SocketFn = SOCKET (WSAAPI*)(int, int, int);
    using WSASocketWFn = SOCKET (WSAAPI*)(int, int, int, LPWSAPROTOCOL_INFOW, GROUP, DWORD);
    using WSASendFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSARecvFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSASendToFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSARecvFromFn = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, sockaddr*, LPINT, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using WSAIoctlFn = int (WSAAPI*)(SOCKET, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
    using SendFn = int (WSAAPI*)(SOCKET, const char*, int, int);
    using RecvFn = int (WSAAPI*)(SOCKET, char*, int, int);
    using SendToFn = int (WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
    using RecvFromFn = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
    using IoctlSocketFn = int (WSAAPI*)(SOCKET, long, u_long*);
    using BindFn = int (WSAAPI*)(SOCKET, const sockaddr*, int);
    using ConnectFn = int (WSAAPI*)(SOCKET, const sockaddr*, int);
    using WSAConnectFn = int (WSAAPI*)(SOCKET, const sockaddr*, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);
    using CloseSocketFn = int (WSAAPI*)(SOCKET);
    using ShutdownFn = int (WSAAPI*)(SOCKET, int);
    using SetSockOptFn = int (WSAAPI*)(SOCKET, int, int, const char*, int);
    using GetSockOptFn = int (WSAAPI*)(SOCKET, int, int, char*, int*);
    using GetSockNameFn = int (WSAAPI*)(SOCKET, sockaddr*, int*);
    using GetPeerNameFn = int (WSAAPI*)(SOCKET, sockaddr*, int*);
    using WSAGetLastErrorFn = int (WSAAPI*)();
    using WSASetLastErrorFn = void (WSAAPI*)(int);
    using GetAddrInfoAFn = INT (WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
    using FreeAddrInfoAFn = VOID (WSAAPI*)(PADDRINFOA);
    using GetQueuedCompletionStatusFn = BOOL (WINAPI*)(HANDLE, LPDWORD, PULONG_PTR, LPOVERLAPPED*, DWORD);

    NetConfig g_Config;
    std::string g_NetIniPath;
    INIT_ONCE g_NetworkInitOnce = INIT_ONCE_STATIC_INIT;
    // NetMinSendIntervalMs as finally applied: 0 while the optimizer is off,
    // observation-only, or the key is 0. Read by the send-interval re-clamp.
    std::atomic<uint32_t> g_SendIntervalFloorMs{ 0 };

    SRWLOCK g_SocketLock = SRWLOCK_INIT;
    std::unordered_map<SOCKET, SocketState> g_Sockets;
    volatile LONG g_NextSocketId = 0;

    HMODULE g_Ws2Module = nullptr;
    SocketFn g_RealSocket = nullptr;
    SocketFn g_DispatchSocket = nullptr;
    WSASocketWFn g_RealWSASocketW = nullptr;
    WSASocketWFn g_DispatchWSASocketW = nullptr;
    WSASendFn g_RealWSASend = nullptr;
    WSARecvFn g_RealWSARecv = nullptr;
    WSASendToFn g_RealWSASendTo = nullptr;
    WSARecvFromFn g_RealWSARecvFrom = nullptr;
    WSAIoctlFn g_RealWSAIoctl = nullptr;
    SendFn g_RealSend = nullptr;
    RecvFn g_RealRecv = nullptr;
    SendToFn g_RealSendTo = nullptr;
    RecvFromFn g_RealRecvFrom = nullptr;
    IoctlSocketFn g_RealIoctlSocket = nullptr;
    BindFn g_RealBind = nullptr;
    ConnectFn g_RealConnect = nullptr;
    WSAConnectFn g_RealWSAConnect = nullptr;
    CloseSocketFn g_RealCloseSocket = nullptr;
    ShutdownFn g_RealShutdown = nullptr;
    SetSockOptFn g_RealSetSockOpt = nullptr;
    GetSockOptFn g_RealGetSockOpt = nullptr;
    GetSockNameFn g_RealGetSockName = nullptr;
    GetPeerNameFn g_RealGetPeerName = nullptr;
    WSAGetLastErrorFn g_RealWSAGetLastError = nullptr;
    WSASetLastErrorFn g_RealWSASetLastError = nullptr;
    GetAddrInfoAFn g_RealGetAddrInfoA = nullptr;
    FreeAddrInfoAFn g_RealFreeAddrInfoA = nullptr;

    // Live matchmaking-server override (the pre-lobby's Rebellion / Custom
    // choice). A canonical "host" or "host:port"; empty means no override.
    // Applied to lookups of the launch-server host only, and never while a
    // test redirect is set.
    SRWLOCK g_ServerOverrideLock = SRWLOCK_INIT;
    bool CopyServerOverrideHost(std::string& out);
    std::string g_ServerOverrideHost;
    std::atomic<bool> g_OverrideAllowOfficialFallback{true};

    // The last non-1337 port a BZRNet lookup resolved for (a selected port or
    // a /bzrserver= one; 0: none). Never cleared, so a socket still on that
    // port is recognised after the selection moves on (the recycle runs
    // before the next lookup). The
    // game probes UDP on the connected websocket port + 1.
    std::atomic<uint16_t> g_SelectedWebSocketPort{ 0 };

    // IsBzrNetWebSocketPort/IsBzrNetProbePort/IsBzrNetRelayPort are defined
    // at BZROpenShim scope after this anonymous namespace (declared in
    // net_optimizer.h) so bzrnet_instrumentation can classify custom ports.

    // A custom host that never answers strands multiplayer: the engine retries
    // the same lookup every 30 s with no limit (FUN_006bef70 re-arms the timer
    // from DAT_0260b0a0 = 30 s). Each redirected lookup arms an attempt; a
    // connection that reaches the custom host marks it reached
    // (NoteWithholdArmed). A redirected lookup that finds the previous attempt
    // unreached drops the override for the session; the saved choice stays.
    std::atomic<bool> g_OverrideAttemptPending{ false };
    std::atomic<bool> g_OverrideReached{ false };
    GetQueuedCompletionStatusFn g_RealGetQueuedCompletionStatus = nullptr;

    enum class PendingIoKind : uint8_t
    {
        WSARecv,
        WSARecvFrom,
    };

    struct PendingCaptureIo
    {
        PendingIoKind kind = PendingIoKind::WSARecv;
        SOCKET socket = INVALID_SOCKET;
        std::vector<WSABUF> buffers;
        sockaddr* from = nullptr;
        LPINT fromLen = nullptr;
        LPWSAOVERLAPPED_COMPLETION_ROUTINE originalCompletionRoutine = nullptr;
        uint32_t requestedLength = 0;
        bool capturedImmediate = false;
        uint64_t registeredMs = 0;
    };

    constexpr size_t kMaxPendingCaptureIo = 4096;

    using WebSocketDirectionState = WebSocketStreamState;

    struct WebSocketCaptureState
    {
        WebSocketDirectionState outbound;
        WebSocketDirectionState inbound;
    };

    struct ReorderSlot
    {
        uint64_t timestampMs = 0;
        uint32_t sequence = 0;
        uint32_t length = 0;
        uint32_t used = 0;
        uint32_t reserved = 0;
        sockaddr_in from = {};
        uint8_t data[kReorderMaxPacketBytes] = {};
    };

    struct PeerBuf
    {
        SOCKET socket = INVALID_SOCKET;
        uint64_t peerKey = 0;
        uint32_t seqInitialized = 0;
        uint32_t lastSequence = 0;
        uint32_t filled = 0;
        uint32_t windowMs = kDefaultReorderMinWindowMs;
        uint64_t lastAdjustMs = 0;
        ReorderSlot slots[kReorderSlotCount] = {};
    };

    struct DupEntry
    {
        SOCKET socket = INVALID_SOCKET;
        uint64_t dueMs = 0;
        int toLen = 0;
        uint32_t length = 0;
        sockaddr_storage to = {};
        uint8_t data[kReorderMaxPacketBytes] = {};
    };

    SRWLOCK g_ReorderLock = SRWLOCK_INIT;
    PeerBuf g_ReorderPeers[kReorderMaxPeers] = {};
    volatile LONG g_WakeStop = 0;
    HANDLE g_WakeThread = nullptr;
    SOCKET g_WakeSender = INVALID_SOCKET;
    SOCKET g_ReorderSocket = INVALID_SOCKET;
    uint64_t g_LastRecvCallMs = 0;
    bool g_WakeLogged = false;

    SRWLOCK g_DupLock = SRWLOCK_INIT;
    DupEntry g_DupQueue[kDupQueueSlots] = {};
    uint32_t g_DupHead = 0;
    uint32_t g_DupCount = 0;
    volatile LONG g_DupStop = 0;
    HANDLE g_DupThread = nullptr;
    uint64_t g_DupBucketStartMs = 0;
    uint32_t g_DupBucketSent = 0;

    volatile LONG g_GovStop = 0;
    HANDLE g_GovScanThread = nullptr;
    HANDLE g_GovPatchThread = nullptr;
    volatile LONG g_GovLastObserved = 0;
    volatile LONG g_GovObservationValid = 0;
    volatile LONG g_GovBumps = 0;
    volatile LONG g_AutoKickStop = 0;
    HANDLE g_AutoKickThread = nullptr;

    // Outbound burst measurement. The failure that actually ends matches is not
    // receive-side reordering: it is a peer's reliable-send queue backing up and
    // then burst-retransmitting. One measured case pushed 1,179 datagrams
    // carrying a single reliable message in 13.4 seconds and drowned the ping
    // exchange badly enough that the host's auto-kick fired ten seconds after
    // the flood ended. Receive-side buffering cannot help with that, and until
    // the local machine measures its own outbound behaviour there is no evidence
    // about whether it produces these floods at all. So this measures and does
    // not act: a one-second window, its peaks, and how many windows ran above
    // the burst threshold. Session peaks separate a healthy evening (175-442
    // packets/sec, 3-10 burst seconds) from a storm (1,646-4,186 packets/sec,
    // 283-1,914 burst seconds) at a glance.
    SRWLOCK g_BurstLock = SRWLOCK_INIT;
    uint64_t g_BurstWindowStartMs = 0;
    uint32_t g_BurstWindowPackets = 0;
    uint32_t g_BurstWindowBytes = 0;
    uint32_t g_BurstPeakPps = 0;
    uint32_t g_BurstPeakBps = 0;
    uint64_t g_BurstSeconds = 0;
    uint64_t g_BurstTotalPackets = 0;
    uint64_t g_BurstTotalBytes = 0;
    uint64_t g_BurstLastReportMs = 0;

    SRWLOCK g_BufferLogLock = SRWLOCK_INIT;
    uint8_t* g_BufferLogRing = nullptr;
    uint32_t g_BufferLogStride = 0;
    uint32_t g_BufferLogHead = 0;
    uint32_t g_BufferLogCount = 0;
    uint32_t g_BufferLogSequence = 0;
    uint64_t g_BufferLogTotalEvents = 0;
    bool g_BufferLogInitialized = false;
    bool g_BufferLogEnabled = false;
    std::string g_BufferLogBinPath;
    std::string g_BufferLogMetaPath;
    SRWLOCK g_PendingCaptureLock = SRWLOCK_INIT;
    std::unordered_map<LPWSAOVERLAPPED, PendingCaptureIo> g_PendingCaptureIo;
    SRWLOCK g_WebSocketCaptureLock = SRWLOCK_INIT;
    std::unordered_map<SOCKET, WebSocketCaptureState> g_WebSocketCapture;
    SRWLOCK g_RelayControlLogLock = SRWLOCK_INIT;
    FILE* g_RelayControlLog = nullptr;
    std::string g_RelayControlLogPath;

    uint32_t GetSocketId(SOCKET s);
    bool TryGetSockaddrPort(const sockaddr* addr, int addrLen, uint16_t* outPort);
    bool TryGetSockaddrIpv4HostOrder(const sockaddr* addr, int addrLen, uint32_t* outIpv4);
    void HandleCompletedCaptureIo(LPWSAOVERLAPPED overlapped, DWORD transferredLength, DWORD completionError);
    uint32_t GetRequestedWsabufBytes(LPWSABUF buffers, DWORD bufferCount);
    void CaptureRecvPathEvent(
        BufferLogEventType eventType,
        SOCKET s,
        const sockaddr* from,
        uint16_t flags,
        uint32_t requestedLength,
        uint32_t transferredLength,
        uint32_t wsaError,
        const uint8_t* payload);

    void LogfUnchecked(const char* fmt, ...)
    {
        if (!g_Config.logging)
            return;

        va_list args;
        va_start(args, fmt);
        LogShimVA(LogLevel::Info, "net", fmt, args);
        va_end(args);
    }

    void LogReorderfUnchecked(const char* fmt, ...)
    {
        if (!g_Config.logging || !g_Config.logPacketReorder)
            return;

        va_list args;
        va_start(args, fmt);
        LogShimVA(LogLevel::Info, "net", fmt, args);
        va_end(args);
    }

    // MSVC checks format strings only on CRT calls, so each call is also seen by
    // a never-evaluated printf. A mismatched argument is then a build error
    // instead of a wild pointer read at run time (#1951).
#pragma warning(error : 4473 4474 4475 4476 4477 4478)
#define Logf(...) (static_cast<void>(sizeof(std::printf(__VA_ARGS__))), LogfUnchecked(__VA_ARGS__))
#define LogReorderf(...) (static_cast<void>(sizeof(std::printf(__VA_ARGS__))), LogReorderfUnchecked(__VA_ARGS__))

    std::string GetGameDir()
    {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, path, MAX_PATH);
        char* lastSlash = std::strrchr(path, '\\');
        if (!lastSlash)
            return {};

        *lastSlash = '\0';
        return path;
    }

    std::string JoinPath(const std::string& dir, const char* leaf)
    {
        if (dir.empty())
            return leaf ? leaf : "";

        std::string path = dir;
        path.push_back('\\');
        path += leaf;
        return path;
    }

    bool FileExists(const std::string& path)
    {
        const DWORD attrs = GetFileAttributesA(path.c_str());
        return (attrs != INVALID_FILE_ATTRIBUTES) && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
    }

    bool TryReadEnvValue(const char* name, char* buffer, DWORD bufferSize)
    {
        if (!name || !*name || !buffer || bufferSize == 0)
            return false;

        const DWORD len = GetEnvironmentVariableA(name, buffer, bufferSize);
        return len > 0 && len < bufferSize;
    }

    bool EnvValueEnabled(const char* value)
    {
        // A set value turns the switch on unless it is a false word; see
        // BoolToken::IsTruthy. The BZRNet trace reads the same variables the
        // same way.
        return BoolToken::IsTruthy(value);
    }

    std::string TrimString(const std::string& value)
    {
        const char* whitespace = " \t\r\n";
        const size_t first = value.find_first_not_of(whitespace);
        if (first == std::string::npos)
            return {};

        const size_t last = value.find_last_not_of(whitespace);
        return value.substr(first, last - first + 1);
    }

    uint32_t ClampUint(uint32_t value, uint32_t minValue, uint32_t maxValue)
    {
        return (std::max)(minValue, (std::min)(value, maxValue));
    }

    bool ReadIniBool(const char* section, const char* key, bool fallback)
    {
        if (g_NetIniPath.empty())
            return fallback;

        char buf[32] = {};
        GetPrivateProfileStringA(section, key, "", buf, static_cast<DWORD>(sizeof(buf)), g_NetIniPath.c_str());
        if (buf[0] == '\0')
            return fallback;

        const int value = std::atoi(buf);
        return value != 0;
    }

    uint32_t ReadIniUint(const char* section, const char* key, uint32_t fallback)
    {
        if (g_NetIniPath.empty())
            return fallback;

        char buf[64] = {};
        GetPrivateProfileStringA(section, key, "", buf, static_cast<DWORD>(sizeof(buf)), g_NetIniPath.c_str());
        if (buf[0] == '\0')
            return fallback;

        const unsigned long value = std::strtoul(buf, nullptr, 10);
        return static_cast<uint32_t>(value);
    }

    std::string ReadIniString(const char* section, const char* key)
    {
        if (g_NetIniPath.empty())
            return {};

        char buf[256] = {};
        GetPrivateProfileStringA(section, key, "", buf, static_cast<DWORD>(sizeof(buf)), g_NetIniPath.c_str());
        return TrimString(buf);
    }

    // An absent key reads as fallback; a present, empty key reads as "".
    std::string ReadIniStringOr(const char* section, const char* key, const char* fallback)
    {
        if (g_NetIniPath.empty())
            return fallback;

        char buf[256] = {};
        GetPrivateProfileStringA(section, key, fallback, buf, static_cast<DWORD>(sizeof(buf)), g_NetIniPath.c_str());
        return TrimString(buf);
    }

    int ReadIniInt(const char* section, const char* key, int fallback)
    {
        if (g_NetIniPath.empty())
            return fallback;

        char buf[64] = {};
        GetPrivateProfileStringA(section, key, "", buf, static_cast<DWORD>(sizeof(buf)), g_NetIniPath.c_str());
        if (buf[0] == '\0')
            return fallback;

        return std::atoi(buf);
    }

    uint32_t ClampReorderWindow(uint32_t value)
    {
        return (std::max)(kMinReorderWindowMs, (std::min)(value, kMaxReorderWindowMs));
    }

    uint32_t ClampReorderMinWindow(uint32_t value, uint32_t maxWindow)
    {
        return ClampUint(value, 0, maxWindow);
    }

    uint32_t ClampReorderDepth(uint32_t value)
    {
        return ClampUint(value, kMinReorderDepth, kReorderSlotCount);
    }

    uint32_t ClampReorderPeerCount(uint32_t value)
    {
        return ClampUint(value, kMinReorderPeers, kReorderMaxPeers);
    }

    uint32_t ClampReorderDrainCap(uint32_t value)
    {
        return ClampUint(value, kMinReorderDrainCap, kMaxReorderDrainCap);
    }

    uint32_t ClampBufferLogPayloadBytes(uint32_t value)
    {
        return ClampUint(value, kMinBufferLogPayloadBytes, kMaxBufferLogPayloadBytes);
    }

    uint32_t ClampBufferLogRingRecords(uint32_t value)
    {
        return ClampUint(value, kMinBufferLogRingRecords, kMaxBufferLogRingRecords);
    }

    bool ParseBufferLogPeerFilter(const std::string& text, uint32_t* outIpv4, uint16_t* outPort, std::string* outNormalized)
    {
        if (!outIpv4 || !outPort)
            return false;

        const std::string trimmed = TrimString(text);
        if (trimmed.empty())
            return false;

        std::string ipPart = trimmed;
        std::string portPart;
        const size_t colon = trimmed.rfind(':');
        if (colon != std::string::npos)
        {
            ipPart = TrimString(trimmed.substr(0, colon));
            portPart = TrimString(trimmed.substr(colon + 1));
        }

        if (ipPart.empty())
            return false;

        IN_ADDR addr4 = {};
        if (InetPtonA(AF_INET, ipPart.c_str(), &addr4) != 1)
            return false;

        uint16_t port = 0;
        if (!portPart.empty())
        {
            char* end = nullptr;
            const unsigned long parsedPort = std::strtoul(portPart.c_str(), &end, 10);
            if (!end || *end != '\0' || parsedPort > 65535ul)
                return false;
            port = static_cast<uint16_t>(parsedPort);
        }

        char normalized[64] = {};
        if (port != 0)
            _snprintf_s(normalized, _TRUNCATE, "%s:%u", ipPart.c_str(), static_cast<unsigned>(port));
        else
            _snprintf_s(normalized, _TRUNCATE, "%s", ipPart.c_str());

        *outIpv4 = ntohl(addr4.S_un.S_addr);
        *outPort = port;
        if (outNormalized)
            *outNormalized = normalized;
        return true;
    }

    bool LoadManifestProfile(const std::string& manifestPath, uint32_t& outSend, uint32_t& outRecv)
    {
        FILE* file = nullptr;
        fopen_s(&file, manifestPath.c_str(), "rb");
        if (!file)
            return false;

        if (fseek(file, 0, SEEK_END) != 0)
        {
            fclose(file);
            return false;
        }

        const long size = ftell(file);
        if (size <= 0 || size > 64 * 1024 || fseek(file, 0, SEEK_SET) != 0)
        {
            fclose(file);
            return false;
        }

        std::string buffer(static_cast<size_t>(size), '\0');
        const size_t bytesRead = fread(buffer.data(), 1, buffer.size(), file);
        fclose(file);
        buffer.resize(bytesRead);

        const char* profileStart = std::strstr(buffer.c_str(), "\"profile\"");
        if (!profileStart)
            return false;

        auto extractUint = [](const char* start, const char* key) -> uint32_t
        {
            const char* pos = std::strstr(start, key);
            if (!pos)
                return 0;

            pos += std::strlen(key);
            while (*pos && (*pos == ':' || *pos == ' ' || *pos == '\t' || *pos == '\n' || *pos == '\r' || *pos == '"'))
                ++pos;

            return static_cast<uint32_t>(std::strtoul(pos, nullptr, 10));
        };

        bool found = false;
        const uint32_t send = extractUint(profileStart, "\"send_buffer_bytes\"");
        const uint32_t recv = extractUint(profileStart, "\"receive_buffer_bytes\"");
        if (send > 0)
        {
            outSend = send;
            found = true;
        }
        if (recv > 0)
        {
            outRecv = recv;
            found = true;
        }
        return found;
    }

    void LoadConfig()
    {
        const std::string netIni = JoinPath(GetGameDir(), "net.ini");
        if (FileExists(netIni))
            g_NetIniPath = netIni;

        // openshim.ini [Network] GovernorTuning. The bandwidth governor and the
        // auto-kick trio are the shim's largest multiplayer-visible defaults --
        // a tuned client is a heavier sender than a stock peer on the same link,
        // and a tuned host almost never ejects anyone -- yet until now they were
        // reachable only from net.ini, a file most players never create. This
        // surfaces the choice in the file they do have.
        //
        // Deliberately ONE switch rather than ten. The individual values are
        // measured and interlocking (see the NetTune block below: a "safe"
        // MaxBandwidth of 64000 sat below real traffic and made the governor
        // throttle all match), so mirroring them into openshim.ini would invite
        // a plausible-looking number that is worse than either coherent set.
        //
        // Precedence, loosest to tightest: this key -> net.ini NetTune /
        // AutoKickRelax -> net.ini per-value keys -> environment. It only
        // supplies the DEFAULT for the two master switches, so net.ini remains
        // the granular override exactly as before.
        bool governorTuning = true;
        const char* governorTuningSource = "default";
        {
            char envValue[32] = {};
            if (TryReadEnvValue("OPENSHIM_GOVERNOR_TUNING", envValue, static_cast<DWORD>(sizeof(envValue))) ||
                TryReadEnvValue("BZ_GOVERNOR_TUNING", envValue, static_cast<DWORD>(sizeof(envValue))))
            {
                governorTuning = EnvValueEnabled(envValue);
                governorTuningSource = "openshim.ini/env";
            }
        }

        // openshim.ini [Network] NetImprovements. Same precedence contract as
        // GovernorTuning above: it only supplies the DEFAULT, so an explicit
        // net.ini EnableSocketOptimizer still wins and every granular key is
        // untouched. Off makes InitializeNetworkOptimizerOnce install the
        // observational/routing hooks with all socket and governor mutations
        // stood down. It is the switch for OpenShim's socket tuning, not for
        // the hooks: server choice, ticket withholding and tunnel joins keep
        // working so it never locks a player out (#1431, owner decision
        // 2026-12-14).
        bool netImprovements = true;
        {
            char envValue[32] = {};
            if (TryReadEnvValue("OPENSHIM_NET_IMPROVEMENTS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
                TryReadEnvValue("BZ_NET_IMPROVEMENTS", envValue, static_cast<DWORD>(sizeof(envValue))))
            {
                netImprovements = EnvValueEnabled(envValue);
            }
        }

        g_Config.enabled = ReadIniBool("OpenShimSocket", "EnableSocketOptimizer", netImprovements);
        g_Config.logging = ReadIniBool("OpenShimSocket", "EnableLogging", true);
        g_Config.tcpNoDelay = ReadIniBool("OpenShimSocket", "EnableTcpNoDelay", true);
        g_Config.keepAlive = ReadIniBool("OpenShimSocket", "EnableKeepAlive", true);
        g_Config.disableUdpConnReset = ReadIniBool("OpenShimSocket", "DisableUdpConnReset", true);
        g_Config.logSocketErrors = ReadIniBool("OpenShimSocket", "LogSocketErrors", true);
        g_Config.logSocketLifecycle = ReadIniBool("OpenShimSocket", "LogSocketLifecycle", true);
        g_Config.logSocketPackets = ReadIniBool("OpenShimSocket", "LogSocketPackets", true);
        g_Config.logSockOptCalls = ReadIniBool("OpenShimSocket", "LogSockOptCalls", true);
        g_Config.logPacketReorder = ReadIniBool("OpenShimSocket", "LogPacketReorder", true);
        g_Config.applySocketBuffers = ReadIniBool("OpenShimSocket", "ApplySocketBuffers", true);
        g_Config.dscp = ClampUint(ReadIniUint("OpenShimSocket", "Dscp", kDefaultDscp), 0, 63);
        const uint32_t legacySocketBufferSize = ReadIniUint("OpenShimSocket", "SocketBufferSize", 0);
        g_Config.sendBufferSize = ReadIniUint(
            "OpenShimSocket",
            "SendBufferSize",
            legacySocketBufferSize ? legacySocketBufferSize : DEFAULT_SEND_BUFFER);
        g_Config.recvBufferSize = ReadIniUint(
            "OpenShimSocket",
            "ReceiveBufferSize",
            legacySocketBufferSize ? legacySocketBufferSize : DEFAULT_RECV_BUFFER);
        g_Config.sendBufferSize = std::max<uint32_t>(g_Config.sendBufferSize, 32 * 1024);
        g_Config.recvBufferSize = std::max<uint32_t>(g_Config.recvBufferSize, 32 * 1024);
        g_Config.packetLogLimit = std::max<uint32_t>(ReadIniUint("OpenShimSocket", "PacketLogLimit", kDefaultPacketLogLimit), 1);
        g_Config.packetLogInterval = ReadIniUint("OpenShimSocket", "PacketLogInterval", kDefaultPacketLogInterval);
        g_Config.enablePacketReorder = ReadIniBool("OpenShimSocket", "EnablePacketReorder", false);
        g_Config.reorderWindowMs = ClampReorderWindow(ReadIniUint("OpenShimSocket", "PacketReorderWindowMs", kDefaultReorderWindowMs));
        g_Config.reorderMinWindowMs = ClampReorderMinWindow(ReadIniUint("OpenShimSocket", "PacketReorderMinWindowMs", kDefaultReorderMinWindowMs), g_Config.reorderWindowMs);
        g_Config.adaptivePacketReorder = ReadIniBool("OpenShimSocket", "EnableAdaptivePacketReorder", true);
        g_Config.enableReorderWake = ReadIniBool("OpenShimSocket", "EnablePacketReorderWake", true);
        g_Config.reorderDepth = ClampReorderDepth(ReadIniUint("OpenShimSocket", "PacketReorderDepth", kDefaultReorderDepth));
        g_Config.reorderPeers = ClampReorderPeerCount(ReadIniUint("OpenShimSocket", "PacketReorderPeers", kDefaultReorderPeers));
        g_Config.reorderDrainCap = ClampReorderDrainCap(ReadIniUint("OpenShimSocket", "PacketReorderDrainCap", kDefaultReorderDrainCap));
        g_Config.sendDup = ReadIniBool("OpenShimSocket", "SendDup", false);
        g_Config.dupDelayMs = ClampUint(ReadIniUint("OpenShimSocket", "DupDelayMs", kDefaultDupDelayMs), 0, 500);
        g_Config.dupMaxPps = ClampUint(ReadIniUint("OpenShimSocket", "DupMaxPps", kDefaultDupMaxPps), 0, 2000);
        // V5.3 netcode patch defaults BZ_GOV_START to 40000 when tuning is on;
        // ours is 48000 to match NetMinBandwidth, so the cold-start poke never
        // lands below the floor (GovernorPatchThread also seeds max of both).
        g_Config.govStart = ClampUint(
            ReadIniUint("OpenShimSocket", "GovernorStart", governorTuning ? 48000 : 0),
            0,
            kGovStartMax);
        g_Config.govScan = ReadIniBool("OpenShimSocket", "GovernorScan", false);
        const bool autoKickRelax = ReadIniBool("OpenShimSocket", "AutoKickRelax", governorTuning);
        g_Config.autoKickStart = ClampUint(ReadIniUint("OpenShimSocket", "AutoKickStart", autoKickRelax ? 60000 : 0), 0, kAutokickMsMax);
        g_Config.autoKickPing = ClampUint(ReadIniUint("OpenShimSocket", "AutoKickPing", autoKickRelax ? 2000 : 0), 0, kAutokickPingMax);
        g_Config.autoKickLoss = ClampUint(ReadIniUint("OpenShimSocket", "AutoKickLoss", autoKickRelax ? 200 : 0), 0, kAutokickLossMax);
        g_Config.autoKickTime = ClampUint(ReadIniUint("OpenShimSocket", "AutoKickTime", autoKickRelax ? 60000 : 0), 0, kAutokickMsMax);

        // The governor/bandwidth half of the [Net] block, on the same "0 leaves
        // the game's own value alone" convention as the auto-kick keys above.
        //
        // MinBandwidth is the collapse floor. The 2026-08-12 session took 54
        // consecutive DownCount steps and bottomed out at 4,150 -> 4,000 B/s --
        // the stock floor, not net.ini's documented 16000, which is how we know
        // the file was not being applied. 16000 made that collapse survivable
        // and, as a bonus, lifts the floor out of the cold-start sentinel's
        // reach, which is the structural fix for the misfire rather than the
        // defensive one. It is now 48000: with NetMinSendIntervalMs at 32 a
        // peer sends about 1.5x as often, and the send tick (FUN_004b9da0) is
        // skipped whole while measured bytes/s exceed the cap, which the
        // governor only raises while usage is above 0.8 x cap.
        //
        // MaxBandwidth at 320000 effectively removes the cap. A lower "safe"
        // ceiling is a regression: sessions have been measured ramping to 79,600
        // B/s, and the 2026-08-15/16 storms sustained peaks of 86k-224k B/s. A
        // 64000 ceiling tried in the upstream V5.0 sat BELOW real traffic, so
        // the governor spent whole matches throttling against it. The governor
        // is closed-loop -- it only climbs while ping < MaxPing -- so a high
        // ceiling is not itself a risk.
        //
        // UpCount/DownCount at 100/50 restores stock's 2:1 up-bias while keeping
        // the 10x scale-up that is the point of tuning them. Measured at the old
        // 50/200 the governor fell -203 B/s per second and climbed +40.5: five
        // to one, so a two-minute collapse needed nine minutes to undo and in a
        // real fight it never recovered before the next spike.
        //
        // MaxPing 450 gives a jittery link headroom before the governor bites;
        // stock 300 turns a jitter spike into a rate cut into fewer state
        // updates into more warping, and the cut itself keeps ping high.
        //
        // MaxPingsLost is left alone by default: no evidence a change helps.
        const bool netTune = ReadIniBool("OpenShimSocket", "NetTune", governorTuning);
        g_Config.netMinBandwidth = ReadIniUint("OpenShimSocket", "NetMinBandwidth", netTune ? 48000 : 0);
        g_Config.netMaxBandwidth = ReadIniUint("OpenShimSocket", "NetMaxBandwidth", netTune ? 320000 : 0);
        g_Config.netUpCount = ReadIniUint("OpenShimSocket", "NetUpCount", netTune ? 100 : 0);
        g_Config.netDownCount = ReadIniUint("OpenShimSocket", "NetDownCount", netTune ? 50 : 0);
        g_Config.netMaxPing = ReadIniUint("OpenShimSocket", "NetMaxPing", netTune ? 450 : 0);
        g_Config.netMaxPingsLost = ReadIniUint("OpenShimSocket", "NetMaxPingsLost", 0);

        // Send interval. The host sets every peer's interval to its worst
        // peer ping / DivisorPing2NPPI, clamped to [LimitLowNPPI, 333]; stock
        // is ping / 3 floored at 50 ms. NetMinSendIntervalMs becomes this
        // machine's LimitLowNPPI (clamped to 16..50, rounded down to the
        // engine's 4 ms step). Mixed-lobby safe: a stock client clamps the
        // host's broadcast to its own 50 ms floor, and under a stock host
        // Net::ApplySendInterval's re-clamp lowers our interval only while the
        // host broadcasts the stock floor value
        // (NetSendInterval::ReclampClientSendInterval).
        //
        // Its default needs room in the bandwidth cap: an existing net.ini
        // still says NetMinBandwidth=16000, and a faster send under that cap
        // just skips send ticks. Below 48000 the absent key means stock; an
        // explicit key always wins. The user's file is never rewritten.
        // This gate only matters when hosting: the host's 0x4250 broadcast
        // replaces every client's cap, so as a client the host's cap decides.
        {
            constexpr uint32_t kAbsent = 0xFFFFFFFFu;
            const uint32_t configured = ReadIniUint("OpenShimSocket", "NetMinSendIntervalMs", kAbsent);
            uint32_t intervalMs = configured;
            if (configured == kAbsent)
            {
                intervalMs = netTune
                    ? NetSendInterval::DefaultIntervalForBandwidth(32, g_Config.netMinBandwidth)
                    : 0;
                if (netTune && intervalMs == 0)
                {
                    Logf("[OpenShimNet] send_interval: NetMinBandwidth=%u is below %u; "
                         "keeping the stock interval (set NetMinSendIntervalMs to override)",
                        g_Config.netMinBandwidth,
                        NetSendInterval::kMinBandwidthForFastSend);
                }
            }
            g_Config.netMinSendIntervalMs = NetSendInterval::ClampConfiguredIntervalMs(intervalMs);
        }
        // NetPingDivisor is never on by NetTune: as host it sets
        // DivisorPing2NPPI, which shortens the interval it broadcasts to stock
        // clients too (ping / 6 sends twice as often as ping / 3 on a high-ping
        // link), so it is not mixed-lobby neutral. An explicit key always wins
        // (0 = leave the stock divisor alone). With the key absent, the divisor
        // is automatic: 6 only while this machine hosts a network game in
        // which every remote player announced this OpenShim build (OV
        // handshake, os_version_handshake.cpp), back to the game's own value
        // as soon as that stops holding.
        {
            constexpr uint32_t kAbsent = 0xFFFFFFFFu;
            const uint32_t configured = ReadIniUint("OpenShimSocket", "NetPingDivisor", kAbsent);
            g_Config.netPingDivisorAuto = configured == kAbsent;
            g_Config.netPingDivisor = g_Config.netPingDivisorAuto
                ? 0
                : NetSendInterval::ClampPingDivisor(configured);
        }

        // Report the two halves separately, because they affect different
        // people: the governor half changes how much this client sends, and is
        // what a stock peer on the other end of the link notices; the auto-kick
        // half only does anything when this machine is the host. A parity
        // question is nearly always about one or the other, not both.
        Logf("[OpenShimNet] governor tuning: %s (source=%s) | client/governor=%s "
             "(MinBandwidth=%u MaxBandwidth=%u UpCount=%u DownCount=%u MaxPing=%u "
             "MinSendIntervalMs=%u PingDivisor=%u%s) | "
             "host/autokick=%s (Start=%u Ping=%u Loss=%u Time=%u) | 0 = leave the game's own value alone",
            governorTuning ? "OpenShim" : "Stock",
            governorTuningSource,
            netTune ? "OpenShim" : "stock",
            g_Config.netMinBandwidth,
            g_Config.netMaxBandwidth,
            g_Config.netUpCount,
            g_Config.netDownCount,
            g_Config.netMaxPing,
            g_Config.netMinSendIntervalMs,
            g_Config.netPingDivisor,
            g_Config.netPingDivisorAuto ? " (auto when all peers match)" : "",
            autoKickRelax ? "relaxed" : "stock",
            g_Config.autoKickStart,
            g_Config.autoKickPing,
            g_Config.autoKickLoss,
            g_Config.autoKickTime);

        g_Config.enableBufferLog = ReadIniBool("OpenShimSocket", "EnableBufferLog", false);
        g_Config.enableRelayCapture = ReadIniBool("OpenShimSocket", "EnableRelayCapture", false);
        g_Config.relayLogAllControl = ReadIniBool("OpenShimSocket", "RelayLogAllControl", false);
        g_Config.relayLogDatagrams = ReadIniBool("OpenShimSocket", "RelayLogDatagrams", false);
        g_Config.bufferLogPayloadBytes = ClampBufferLogPayloadBytes(ReadIniUint("OpenShimSocket", "BufferLogPayloadBytes", kDefaultBufferLogPayloadBytes));
        g_Config.bufferLogRingRecords = ClampBufferLogRingRecords(ReadIniUint("OpenShimSocket", "BufferLogRingRecords", kDefaultBufferLogRingRecords));
        g_Config.bufferLogSocketId = ReadIniUint("OpenShimSocket", "BufferLogSocketId", 0);
        g_Config.bufferLogSocketFilterEnabled = g_Config.bufferLogSocketId != 0;
        g_Config.bufferLogPeerText = ReadIniString("OpenShimSocket", "BufferLogPeer");
        g_Config.matchmakingRedirectAddress = ReadIniString("OpenShimSocket", "MatchmakingRedirectAddress");
        if (!g_Config.bufferLogPeerText.empty())
        {
            std::string normalizedPeer;
            if (ParseBufferLogPeerFilter(g_Config.bufferLogPeerText, &g_Config.bufferLogPeerIpv4, &g_Config.bufferLogPeerPort, &normalizedPeer))
            {
                g_Config.bufferLogPeerFilterEnabled = true;
                g_Config.bufferLogPeerText = normalizedPeer;
            }
            else
            {
                g_Config.bufferLogPeerText.clear();
            }
        }

        char envValue[256] = {};
        if (TryReadEnvValue("BZ_MATCHMAKING_ADDRESS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_MATCHMAKING_ADDRESS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.matchmakingRedirectAddress = envValue;
        }

        if (g_Config.matchmakingRedirectAddress.find('/') != std::string::npos)
        {
            Logf("[OpenShimNet] Ignoring MatchmakingRedirectAddress containing a URL/path; use a hostname or IP only");
            g_Config.matchmakingRedirectAddress.clear();
        }

        SocketTunnel::Configure(ReadIniString("OpenShimSocket", "SteamTunnelHost"),
                                ReadIniString("OpenShimSocket", "TunnelUdpBridge"),
                                ReadIniStringOr("OpenShimSocket", "SteamTunnelBridge", "auto"),
                                &CopyServerOverrideHost);
        if (SocketTunnel::Requested())
            g_Config.matchmakingRedirectAddress = "127.0.0.1";

        if (!g_Config.matchmakingRedirectAddress.empty())
        {
            Logf("[OpenShimNet] BZRNet matchmaking DNS redirect enabled: %s -> %s",
                kBzrNetMatchmakingHost,
                g_Config.matchmakingRedirectAddress.c_str());
        }

        // openshim.ini [Network] ForceIPv4Matchmaking: resolve the BZRNet
        // matchmaking host as AF_INET only (see Hook_getaddrinfo).
        g_Config.forceIPv4Matchmaking = true;
        TryGetUserConfigBool("Network", "ForceIPv4Matchmaking", g_Config.forceIPv4Matchmaking);
        if (TryReadEnvValue("OPENSHIM_TEST_DNS_STALL_MS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            const long stallValue = std::strtol(envValue, nullptr, 10);
            g_Config.testDnsStallMs = DnsFamilyPolicy::ClampTestStallMs(
                stallValue > 0 ? static_cast<uint32_t>(stallValue) : 0u);
            if (g_Config.testDnsStallMs > 0)
            {
                LogShimA(LogLevel::Warn, "net",
                    "[OpenShimNet] TEST ONLY: OPENSHIM_TEST_DNS_STALL_MS=%u delays AF_UNSPEC BZRNet lookups "
                    "(ForceIPv4Matchmaking=%d)",
                    g_Config.testDnsStallMs,
                    g_Config.forceIPv4Matchmaking ? 1 : 0);
            }
        }

        if (TryReadEnvValue("BZ_REORDER", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.enablePacketReorder = EnvValueEnabled(envValue);
        }

        if (TryReadEnvValue("BZ_REORDER_WINDOW_MS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_WINDOW_MS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.reorderWindowMs = ClampReorderWindow(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)));
            g_Config.reorderMinWindowMs = ClampReorderMinWindow(g_Config.reorderMinWindowMs, g_Config.reorderWindowMs);
        }

        if (TryReadEnvValue("BZ_REORDER_MIN_MS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_MIN_MS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.reorderMinWindowMs = ClampReorderMinWindow(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), g_Config.reorderWindowMs);
        }

        if (TryReadEnvValue("BZ_REORDER_ADAPT", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_ADAPT", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.adaptivePacketReorder = EnvValueEnabled(envValue);
        }

        if (TryReadEnvValue("BZ_REORDER_WAKE", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_WAKE", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.enableReorderWake = EnvValueEnabled(envValue);
        }

        if (TryReadEnvValue("BZ_REORDER_DEPTH", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_DEPTH", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.reorderDepth = ClampReorderDepth(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)));
        }

        if (TryReadEnvValue("BZ_REORDER_PEERS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_PEERS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.reorderPeers = ClampReorderPeerCount(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)));
        }

        if (TryReadEnvValue("BZ_REORDER_DRAIN", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_REORDER_DRAIN", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.reorderDrainCap = ClampReorderDrainCap(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)));
        }

        if (TryReadEnvValue("BZ_BUFFER_LOG", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_BUFFER_LOG", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.enableBufferLog = EnvValueEnabled(envValue);
        }

        if (TryReadEnvValue("BZ_DSCP", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_DSCP", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.dscp = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, 63);
        }

        if (TryReadEnvValue("BZ_SEND_DUP", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_SEND_DUP", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.sendDup = EnvValueEnabled(envValue);
        }

        if (TryReadEnvValue("BZ_DUP_DELAY_MS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_DUP_DELAY_MS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.dupDelayMs = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, 500);
        }

        if (TryReadEnvValue("BZ_DUP_MAX_PPS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_DUP_MAX_PPS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.dupMaxPps = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, 2000);
        }

        if (TryReadEnvValue("BZ_GOV_SCAN", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_GOV_SCAN", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.govScan = EnvValueEnabled(envValue);
        }

        if (TryReadEnvValue("BZ_GOV_START", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_GOV_START", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.govStart = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, kGovStartMax);
        }

        if (TryReadEnvValue("BZ_AUTOKICK_RELAX", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_AUTOKICK_RELAX", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            if (!EnvValueEnabled(envValue))
            {
                g_Config.autoKickStart = 0;
                g_Config.autoKickPing = 0;
                g_Config.autoKickLoss = 0;
                g_Config.autoKickTime = 0;
            }
            else
            {
                // Relaxed defaults for any field still at 0 (GovernorTuning=0
                // or AutoKickRelax=0 above); explicit non-zero values and the
                // per-value env overrides below still win (#1447).
                if (g_Config.autoKickStart == 0)
                    g_Config.autoKickStart = 60000;
                if (g_Config.autoKickPing == 0)
                    g_Config.autoKickPing = 2000;
                if (g_Config.autoKickLoss == 0)
                    g_Config.autoKickLoss = 200;
                if (g_Config.autoKickTime == 0)
                    g_Config.autoKickTime = 60000;
            }
        }

        if (TryReadEnvValue("BZ_AUTOKICK_START", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_AUTOKICK_START", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.autoKickStart = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, kAutokickMsMax);
        }

        if (TryReadEnvValue("BZ_AUTOKICK_PING", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_AUTOKICK_PING", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.autoKickPing = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, kAutokickPingMax);
        }

        if (TryReadEnvValue("BZ_AUTOKICK_LOSS", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_AUTOKICK_LOSS", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.autoKickLoss = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, kAutokickLossMax);
        }

        if (TryReadEnvValue("BZ_AUTOKICK_TIME", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_AUTOKICK_TIME", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.autoKickTime = ClampUint(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)), 0, kAutokickMsMax);
        }

        if (TryReadEnvValue("BZ_BUFFER_LOG_BYTES", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_BUFFER_LOG_BYTES", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.bufferLogPayloadBytes = ClampBufferLogPayloadBytes(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)));
        }

        if (TryReadEnvValue("BZ_BUFFER_LOG_RING", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_BUFFER_LOG_RING", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.bufferLogRingRecords = ClampBufferLogRingRecords(static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10)));
        }

        if (TryReadEnvValue("BZ_BUFFER_LOG_SOCKET", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_BUFFER_LOG_SOCKET", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.bufferLogSocketId = static_cast<uint32_t>(std::strtoul(envValue, nullptr, 10));
            g_Config.bufferLogSocketFilterEnabled = g_Config.bufferLogSocketId != 0;
        }

        if (TryReadEnvValue("BZ_BUFFER_LOG_PEER", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_BUFFER_LOG_PEER", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            g_Config.bufferLogPeerFilterEnabled = false;
            g_Config.bufferLogPeerText.clear();
            g_Config.bufferLogPeerIpv4 = 0;
            g_Config.bufferLogPeerPort = 0;

            std::string normalizedPeer;
            if (ParseBufferLogPeerFilter(envValue, &g_Config.bufferLogPeerIpv4, &g_Config.bufferLogPeerPort, &normalizedPeer))
            {
                g_Config.bufferLogPeerFilterEnabled = true;
                g_Config.bufferLogPeerText = normalizedPeer;
            }
        }

        // openshim.ini [Diagnostics] RelayLogging maps onto OPENSHIM_RELAY_CAPTURE
        // through the friendly-key redirect in openshim_env_config.cpp, so the
        // one toggle a tester is told about reaches every part of this: the
        // relay-control JSONL, the WebSocket control-plane capture, and the raw
        // buffer ring the two are carried on.
        bool fullNetworkCapture = false;
        if (TryReadEnvValue("BZ_RELAY_CAPTURE", envValue, static_cast<DWORD>(sizeof(envValue))) ||
            TryReadEnvValue("OPENSHIM_RELAY_CAPTURE", envValue, static_cast<DWORD>(sizeof(envValue))))
        {
            fullNetworkCapture = EnvValueEnabled(envValue);
            g_Config.enableRelayCapture = fullNetworkCapture;
        }

        if (TryReadEnvValue("OPENSHIM_RELAY_LOG_ALL_CONTROL", envValue, static_cast<DWORD>(sizeof(envValue))))
            g_Config.relayLogAllControl = EnvValueEnabled(envValue);
        if (TryReadEnvValue("OPENSHIM_RELAY_LOG_DATAGRAMS", envValue, static_cast<DWORD>(sizeof(envValue))))
            g_Config.relayLogDatagrams = EnvValueEnabled(envValue);

        // Both detail switches imply the capture they add detail to: a tester who
        // sets one and not the master toggle would otherwise get silence.
        if (g_Config.relayLogAllControl || g_Config.relayLogDatagrams)
            g_Config.enableRelayCapture = true;

        if (fullNetworkCapture)
        {
            // RelayLogging is the one-switch forensic profile. The narrower
            // net.ini switches remain available for custom low-volume runs,
            // but the user-facing master must not silently omit the messages
            // or sparse datagrams needed by a two-client relay capture.
            g_Config.relayLogAllControl = true;
            g_Config.relayLogDatagrams = true;
            g_Config.logging = true;
            g_Config.logSocketErrors = true;
            g_Config.logSocketLifecycle = true;
            g_Config.logSocketPackets = true;
            g_Config.logSockOptCalls = true;
        }

        if (g_Config.enableRelayCapture)
        {
            g_Config.enableBufferLog = true;
            g_Config.bufferLogPayloadBytes = kRelayCapturePayloadBytes;
            if (g_Config.bufferLogRingRecords == kDefaultBufferLogRingRecords)
                g_Config.bufferLogRingRecords = kRelayCaptureRingRecords;
            g_Config.bufferLogSocketFilterEnabled = false;
            g_Config.bufferLogPeerFilterEnabled = false;
            g_Config.bufferLogSocketId = 0;
            g_Config.bufferLogPeerText.clear();
        }

        const std::string manifestPath = JoinPath(GetGameDir(), "netcode_manifest.json");
        if (FileExists(manifestPath))
        {
            uint32_t manifestSend = DEFAULT_SEND_BUFFER;
            uint32_t manifestRecv = DEFAULT_RECV_BUFFER;
            if (LoadManifestProfile(manifestPath, manifestSend, manifestRecv))
            {
                // Keep manifest targets as runtime minimums so the optimizer and
                // startup hook stay aligned on the authoritative buffer values.
                g_Config.sendBufferSize = (std::max)(g_Config.sendBufferSize, manifestSend);
                g_Config.recvBufferSize = (std::max)(g_Config.recvBufferSize, manifestRecv);
            }
        }

        if (ReadIniString("OpenShimSocket", "BufferLogPeer").size() > 0 &&
            !g_Config.bufferLogPeerFilterEnabled &&
            g_Config.bufferLogPeerText.empty())
        {
            Logf("[OpenShimNet] buffer_log peer filter ignored: invalid BufferLogPeer value");
        }

        // State what relay logging is actually doing, always. "Relay logging was
        // on but produced nothing" and "relay logging was never on" look the same
        // in a bug report otherwise, and both have happened.
        Logf("[OpenShimNet] relay_logging: capture=%s allControl=%s datagrams=%s "
            "matchmakingRedirect=%s controlPorts=ws:%u,probe:%u,relay:%u",
            g_Config.enableRelayCapture ? "on" : "off",
            g_Config.relayLogAllControl ? "on" : "off",
            g_Config.relayLogDatagrams ? "on" : "off",
            g_Config.matchmakingRedirectAddress.empty() ? "<stock>" : g_Config.matchmakingRedirectAddress.c_str(),
            static_cast<unsigned>(kBzrNetWebSocketPort),
            static_cast<unsigned>(kBzrNetProbePort),
            static_cast<unsigned>(kBzrNetRelayPort));
    }

    void LogNetIniValues()
    {
        if (g_NetIniPath.empty())
        {
            Logf("[OpenShimNet] net.ini not found next to the game executable");
            return;
        }

        Logf("[OpenShimNet] net.ini path: %s", g_NetIniPath.c_str());
        Logf("[OpenShimNet] [Net] MaxPing=%d UpCount=%d DownCount=%d MinBandwidth=%d MaxBandwidth=%d MaxPingsLost=%d AutoKickStart=%d AutoKickPing=%d AutoKickLoss=%d AutoKickTime=%d UseCompression=%d",
            ReadIniInt("Net", "MaxPing", -1),
            ReadIniInt("Net", "UpCount", -1),
            ReadIniInt("Net", "DownCount", -1),
            ReadIniInt("Net", "MinBandwidth", -1),
            ReadIniInt("Net", "MaxBandwidth", -1),
            ReadIniInt("Net", "MaxPingsLost", -1),
            ReadIniInt("Net", "AutoKickStart", -1),
            ReadIniInt("Net", "AutoKickPing", -1),
            ReadIniInt("Net", "AutoKickLoss", -1),
            ReadIniInt("Net", "AutoKickTime", -1),
            ReadIniInt("Net", "UseCompression", -1));
    }

    bool LoadWinsockExports()
    {
        g_Ws2Module = GetModuleHandleA("ws2_32.dll");
        if (!g_Ws2Module)
            g_Ws2Module = LoadLibraryA("ws2_32.dll");
        if (!g_Ws2Module)
        {
            LogShimA(LogLevel::Error, "net", "[OpenShimNet] Failed to load ws2_32.dll");
            return false;
        }

        g_RealSocket = reinterpret_cast<SocketFn>(GetProcAddress(g_Ws2Module, "socket"));
        g_RealWSASocketW = reinterpret_cast<WSASocketWFn>(GetProcAddress(g_Ws2Module, "WSASocketW"));
        g_RealWSASend = reinterpret_cast<WSASendFn>(GetProcAddress(g_Ws2Module, "WSASend"));
        g_RealWSARecv = reinterpret_cast<WSARecvFn>(GetProcAddress(g_Ws2Module, "WSARecv"));
        g_RealWSASendTo = reinterpret_cast<WSASendToFn>(GetProcAddress(g_Ws2Module, "WSASendTo"));
        g_RealWSARecvFrom = reinterpret_cast<WSARecvFromFn>(GetProcAddress(g_Ws2Module, "WSARecvFrom"));
        g_RealWSAIoctl = reinterpret_cast<WSAIoctlFn>(GetProcAddress(g_Ws2Module, "WSAIoctl"));
        g_RealSend = reinterpret_cast<SendFn>(GetProcAddress(g_Ws2Module, "send"));
        g_RealRecv = reinterpret_cast<RecvFn>(GetProcAddress(g_Ws2Module, "recv"));
        g_RealSendTo = reinterpret_cast<SendToFn>(GetProcAddress(g_Ws2Module, "sendto"));
        g_RealRecvFrom = reinterpret_cast<RecvFromFn>(GetProcAddress(g_Ws2Module, "recvfrom"));
        g_RealIoctlSocket = reinterpret_cast<IoctlSocketFn>(GetProcAddress(g_Ws2Module, "ioctlsocket"));
        g_RealBind = reinterpret_cast<BindFn>(GetProcAddress(g_Ws2Module, "bind"));
        g_RealConnect = reinterpret_cast<ConnectFn>(GetProcAddress(g_Ws2Module, "connect"));
        g_RealWSAConnect = reinterpret_cast<WSAConnectFn>(GetProcAddress(g_Ws2Module, "WSAConnect"));
        g_RealCloseSocket = reinterpret_cast<CloseSocketFn>(GetProcAddress(g_Ws2Module, "closesocket"));
        g_RealShutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(g_Ws2Module, "shutdown"));
        g_RealSetSockOpt = reinterpret_cast<SetSockOptFn>(GetProcAddress(g_Ws2Module, "setsockopt"));
        g_RealGetSockOpt = reinterpret_cast<GetSockOptFn>(GetProcAddress(g_Ws2Module, "getsockopt"));
        g_RealGetSockName = reinterpret_cast<GetSockNameFn>(GetProcAddress(g_Ws2Module, "getsockname"));
        g_RealGetPeerName = reinterpret_cast<GetPeerNameFn>(GetProcAddress(g_Ws2Module, "getpeername"));
        g_RealWSAGetLastError = reinterpret_cast<WSAGetLastErrorFn>(GetProcAddress(g_Ws2Module, "WSAGetLastError"));
        g_RealWSASetLastError = reinterpret_cast<WSASetLastErrorFn>(GetProcAddress(g_Ws2Module, "WSASetLastError"));
        g_RealGetAddrInfoA = reinterpret_cast<GetAddrInfoAFn>(GetProcAddress(g_Ws2Module, "getaddrinfo"));
        g_RealFreeAddrInfoA = reinterpret_cast<FreeAddrInfoAFn>(GetProcAddress(g_Ws2Module, "freeaddrinfo"));
        HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
        if (kernel32)
        {
            g_RealGetQueuedCompletionStatus = reinterpret_cast<GetQueuedCompletionStatusFn>(
                GetProcAddress(kernel32, "GetQueuedCompletionStatus"));
        }

        const bool ok =
            g_RealSocket &&
            g_RealWSASocketW &&
            g_RealWSASend &&
            g_RealWSARecv &&
            g_RealWSASendTo &&
            g_RealWSARecvFrom &&
            g_RealWSAIoctl &&
            g_RealSend &&
            g_RealRecv &&
            g_RealSendTo &&
            g_RealRecvFrom &&
            g_RealIoctlSocket &&
            g_RealBind &&
            g_RealConnect &&
            g_RealWSAConnect &&
            g_RealCloseSocket &&
            g_RealShutdown &&
            g_RealSetSockOpt &&
            g_RealGetSockOpt &&
            g_RealGetSockName &&
            g_RealGetPeerName &&
            g_RealWSAGetLastError &&
            g_RealWSASetLastError &&
            g_RealGetAddrInfoA;

        if (!ok)
            LogShimA(LogLevel::Error, "net", "[OpenShimNet] Missing one or more required Winsock exports");
        if (g_Config.enableRelayCapture && !g_RealGetQueuedCompletionStatus)
            LogShimA(LogLevel::Error, "net", "[OpenShimNet] relay_capture cannot hook IOCP completions: GetQueuedCompletionStatus missing");

        g_DispatchSocket = g_RealSocket;
        g_DispatchWSASocketW = g_RealWSASocketW;

        return ok;
    }

    void InitializeRelayControlLog()
    {
        if (!g_Config.enableRelayCapture || g_RelayControlLog)
            return;

        g_RelayControlLogPath = GetGameLogPath(kRelayControlLogName);
        fopen_s(&g_RelayControlLog, g_RelayControlLogPath.c_str(), "wb");
        if (!g_RelayControlLog)
        {
            Logf("[OpenShimNet] relay_capture failed to open control log %s", g_RelayControlLogPath.c_str());
            return;
        }

        Logf("[OpenShimNet] relay_capture control log enabled path=%s", g_RelayControlLogPath.c_str());
    }

    void InitializeBufferLog()
    {
        if (g_BufferLogInitialized)
            return;

        g_BufferLogInitialized = true;
        if (!g_Config.enableBufferLog)
        {
            Logf("[OpenShimNet] buffer_log disabled");
            return;
        }

        g_BufferLogBinPath = GetGameLogPath(kBufferLogBinName);
        g_BufferLogMetaPath = GetGameLogPath(kBufferLogMetaName);
        g_BufferLogStride = static_cast<uint32_t>(sizeof(BufferLogRecordHeader) + g_Config.bufferLogPayloadBytes);

        const size_t totalBytes =
            static_cast<size_t>(g_BufferLogStride) * static_cast<size_t>(g_Config.bufferLogRingRecords);
        g_BufferLogRing = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, totalBytes));
        if (!g_BufferLogRing)
        {
            Logf("[OpenShimNet] buffer_log allocation failed bytes=%llu",
                static_cast<unsigned long long>(totalBytes));
            return;
        }

        g_BufferLogEnabled = true;
        Logf("[OpenShimNet] buffer_log enabled payload=%u ring=%u stride=%u socketFilter=%u peerFilter=%s bin=%s",
            g_Config.bufferLogPayloadBytes,
            g_Config.bufferLogRingRecords,
            g_BufferLogStride,
            g_Config.bufferLogSocketFilterEnabled ? g_Config.bufferLogSocketId : 0,
            g_Config.bufferLogPeerFilterEnabled ? g_Config.bufferLogPeerText.c_str() : "<off>",
            g_BufferLogBinPath.c_str());
    }

    bool BufferLogPeerMatches(const sockaddr* source)
    {
        if (!g_Config.bufferLogPeerFilterEnabled)
            return true;

        uint32_t ipv4 = 0;
        uint16_t port = 0;
        if (!source ||
            !TryGetSockaddrIpv4HostOrder(source, static_cast<int>(sizeof(sockaddr_in)), &ipv4) ||
            !TryGetSockaddrPort(source, static_cast<int>(sizeof(sockaddr_in)), &port))
        {
            return false;
        }

        if (ipv4 != g_Config.bufferLogPeerIpv4)
            return false;

        return g_Config.bufferLogPeerPort == 0 || port == g_Config.bufferLogPeerPort;
    }

    bool ShouldCaptureBufferLogEvent(SOCKET s, const sockaddr* source)
    {
        if (g_Config.bufferLogSocketFilterEnabled && GetSocketId(s) != g_Config.bufferLogSocketId)
            return false;

        if (!BufferLogPeerMatches(source))
            return false;

        return true;
    }

    void BufferLogEvent(
        BufferLogEventType eventType,
        SOCKET s,
        const sockaddr* source,
        uint16_t flags,
        uint32_t requestedLength,
        uint32_t transferredLength,
        uint32_t wsaError,
        const uint8_t* payload,
        uint16_t payloadLength)
    {
        if (!g_BufferLogEnabled || !g_BufferLogRing)
            return;
        if (!ShouldCaptureBufferLogEvent(s, source))
            return;

        if (payloadLength > g_Config.bufferLogPayloadBytes)
            payloadLength = static_cast<uint16_t>(g_Config.bufferLogPayloadBytes);

        BufferLogRecordHeader record = {};
        record.eventType = static_cast<uint32_t>(eventType);
        record.socketId = GetSocketId(s);
        record.tickMs = GetTickCount64();

        AcquireSRWLockExclusive(&g_BufferLogLock);
        // Shutdown frees the ring under this lock; the unlocked check above
        // raced it, so re-check before touching g_BufferLogRing (#1405).
        if (!g_BufferLogEnabled || !g_BufferLogRing)
        {
            ReleaseSRWLockExclusive(&g_BufferLogLock);
            return;
        }
        record.sequence = g_BufferLogSequence++;

        if (source && source->sa_family == AF_INET)
        {
            const auto* addr4 = reinterpret_cast<const sockaddr_in*>(source);
            record.srcIpv4 = static_cast<uint32_t>(addr4->sin_addr.S_un.S_addr);
            record.srcPort = ntohs(addr4->sin_port);
        }

        record.requestedLength = requestedLength;
        record.transferredLength = transferredLength;
        record.wsaError = wsaError;
        record.flags = flags;
        record.payloadLength = payloadLength;

        uint8_t* slot = g_BufferLogRing +
            (static_cast<size_t>(g_BufferLogHead) * static_cast<size_t>(g_BufferLogStride));
        std::memcpy(slot, &record, sizeof(record));

        uint8_t* payloadDst = slot + sizeof(record);
        if (payloadLength > 0 && payload)
            std::memcpy(payloadDst, payload, payloadLength);
        if (payloadLength < g_Config.bufferLogPayloadBytes)
            std::memset(payloadDst + payloadLength, 0, g_Config.bufferLogPayloadBytes - payloadLength);

        g_BufferLogHead = (g_BufferLogHead + 1) % g_Config.bufferLogRingRecords;
        if (g_BufferLogCount < g_Config.bufferLogRingRecords)
            ++g_BufferLogCount;
        ++g_BufferLogTotalEvents;

        ReleaseSRWLockExclusive(&g_BufferLogLock);
    }

    void FlushBufferLog()
    {
        if (!g_BufferLogEnabled || !g_BufferLogRing)
            return;

        FILE* binFile = nullptr;
        fopen_s(&binFile, g_BufferLogBinPath.c_str(), "wb");
        if (binFile)
        {
            AcquireSRWLockShared(&g_BufferLogLock);
            // Re-check under the lock: shutdown may have freed the ring
            // between the unlocked check above and acquiring it (#1405).
            if (!g_BufferLogEnabled || !g_BufferLogRing)
            {
                ReleaseSRWLockShared(&g_BufferLogLock);
                fclose(binFile);
                return;
            }
            const uint32_t start =
                (g_BufferLogHead + g_Config.bufferLogRingRecords - g_BufferLogCount) % g_Config.bufferLogRingRecords;
            for (uint32_t i = 0; i < g_BufferLogCount; ++i)
            {
                const uint32_t index = (start + i) % g_Config.bufferLogRingRecords;
                const uint8_t* slot = g_BufferLogRing +
                    (static_cast<size_t>(index) * static_cast<size_t>(g_BufferLogStride));
                fwrite(slot, 1, g_BufferLogStride, binFile);
            }
            ReleaseSRWLockShared(&g_BufferLogLock);
            fclose(binFile);
        }
        else
        {
            Logf("[OpenShimNet] buffer_log failed to open %s for write", g_BufferLogBinPath.c_str());
        }

        FILE* metaFile = nullptr;
        fopen_s(&metaFile, g_BufferLogMetaPath.c_str(), "wb");
        if (metaFile)
        {
            std::fprintf(metaFile,
                "format=buffer_log_v2\r\nrecord_header_size=%u\r\npayload_bytes=%u\r\nrecord_stride=%u\r\nring_records=%u\r\nrecords_written=%u\r\ntotal_events_seen=%llu\r\nsocket_filter=%u\r\npeer_filter=%s\r\nrelay_capture=%u\r\nrelay_control_log=%s\r\nevent_types=1:recvfrom,2:WSARecvFrom,3:ioctlsocket,4:WSAIoctl,5:sendto,6:WSASendTo,7:WSARecv_completion,8:WSARecvFrom_completion\r\n",
                static_cast<unsigned>(sizeof(BufferLogRecordHeader)),
                static_cast<unsigned>(g_Config.bufferLogPayloadBytes),
                static_cast<unsigned>(g_BufferLogStride),
                static_cast<unsigned>(g_Config.bufferLogRingRecords),
                static_cast<unsigned>(g_BufferLogCount),
                static_cast<unsigned long long>(g_BufferLogTotalEvents),
                g_Config.bufferLogSocketFilterEnabled ? g_Config.bufferLogSocketId : 0,
                g_Config.bufferLogPeerFilterEnabled ? g_Config.bufferLogPeerText.c_str() : "<off>",
                g_Config.enableRelayCapture ? 1u : 0u,
                g_Config.enableRelayCapture ? g_RelayControlLogPath.c_str() : "<off>");
            fclose(metaFile);
        }
        else
        {
            Logf("[OpenShimNet] buffer_log failed to open %s for write", g_BufferLogMetaPath.c_str());
        }

        Logf("[OpenShimNet] buffer_log flushed records=%u totalEvents=%llu",
            g_BufferLogCount,
            static_cast<unsigned long long>(g_BufferLogTotalEvents));
    }

    template <typename T>
    void AdoptChainedImportTarget(const char* name, T candidate, T realProc, T& dispatchProc)
    {
        if (!candidate || candidate == realProc || candidate == dispatchProc)
            return;

        if (!dispatchProc || dispatchProc == realProc)
        {
            dispatchProc = candidate;
            Logf("[OpenShimNet] Preserving pre-existing %s import chain", name);
            return;
        }

        Logf("[OpenShimNet] Multiple pre-existing %s import targets detected; keeping first chained target", name);
    }

    void RememberPatchedImport(const char* name, FARPROC previousTarget)
    {
        if (!name || !previousTarget)
            return;

        if (std::strcmp(name, "socket") == 0)
        {
            AdoptChainedImportTarget("socket", reinterpret_cast<SocketFn>(previousTarget), g_RealSocket, g_DispatchSocket);
        }
        else if (std::strcmp(name, "WSASocketW") == 0)
        {
            AdoptChainedImportTarget("WSASocketW", reinterpret_cast<WSASocketWFn>(previousTarget), g_RealWSASocketW, g_DispatchWSASocketW);
        }
    }

    const char* SocketTypeLabel(int type, int protocol)
    {
        if (type == SOCK_DGRAM || protocol == IPPROTO_UDP)
            return "udp";
        if (type == SOCK_STREAM || protocol == IPPROTO_TCP)
            return "tcp";
        return "other";
    }

    std::string FormatSockaddr(const sockaddr* addr, int addrLen)
    {
        if (!addr || addrLen <= 0)
            return "";

        char host[INET6_ADDRSTRLEN] = {};
        uint16_t port = 0;
        if (addr->sa_family == AF_INET && addrLen >= static_cast<int>(sizeof(sockaddr_in)))
        {
            const auto* addr4 = reinterpret_cast<const sockaddr_in*>(addr);
            InetNtopA(AF_INET, &addr4->sin_addr, host, static_cast<DWORD>(sizeof(host)));
            port = ntohs(addr4->sin_port);
        }
        else if (addr->sa_family == AF_INET6 && addrLen >= static_cast<int>(sizeof(sockaddr_in6)))
        {
            const auto* addr6 = reinterpret_cast<const sockaddr_in6*>(addr);
            InetNtopA(AF_INET6, &addr6->sin6_addr, host, static_cast<DWORD>(sizeof(host)));
            port = ntohs(addr6->sin6_port);
        }
        else
        {
            char buffer[64] = {};
            _snprintf_s(buffer, _TRUNCATE, "af=%d len=%d", static_cast<int>(addr->sa_family), addrLen);
            return buffer;
        }

        char buffer[128] = {};
        if (port != 0)
            _snprintf_s(buffer, _TRUNCATE, "%s:%u", host, static_cast<unsigned>(port));
        else
            _snprintf_s(buffer, _TRUNCATE, "%s", host);
        return buffer;
    }

    std::string QuerySocketAddress(SOCKET s, bool peer)
    {
        sockaddr_storage addr = {};
        int len = sizeof(addr);
        const int rc = peer
            ? g_RealGetPeerName(s, reinterpret_cast<sockaddr*>(&addr), &len)
            : g_RealGetSockName(s, reinterpret_cast<sockaddr*>(&addr), &len);
        if (rc != 0)
            return {};
        return FormatSockaddr(reinterpret_cast<const sockaddr*>(&addr), len);
    }

    void RefreshSocketAddresses(SOCKET s)
    {
        const std::string local = QuerySocketAddress(s, false);
        const std::string remote = QuerySocketAddress(s, true);

        AcquireSRWLockExclusive(&g_SocketLock);
        const auto it = g_Sockets.find(s);
        if (it != g_Sockets.end())
        {
            if (!local.empty())
                it->second.localAddress = local;
            if (!remote.empty())
                it->second.remoteAddress = remote;
        }
        ReleaseSRWLockExclusive(&g_SocketLock);
    }

    uint32_t RememberSocket(SOCKET s, int af, int type, int protocol)
    {
        AcquireSRWLockExclusive(&g_SocketLock);
        SocketState& state = g_Sockets[s];
        if (state.socketId == 0)
            state.socketId = static_cast<uint32_t>(InterlockedIncrement(&g_NextSocketId));
        if (af != AF_UNSPEC)
            state.af = af;
        if (type != 0)
            state.type = type;
        if (protocol != 0)
            state.protocol = protocol;
        const uint32_t socketId = state.socketId;
        ReleaseSRWLockExclusive(&g_SocketLock);
        return socketId;
    }

    bool LookupSocket(SOCKET s, SocketState& outState)
    {
        AcquireSRWLockShared(&g_SocketLock);
        const auto it = g_Sockets.find(s);
        if (it == g_Sockets.end())
        {
            ReleaseSRWLockShared(&g_SocketLock);
            return false;
        }

        outState = it->second;
        ReleaseSRWLockShared(&g_SocketLock);
        return true;
    }

    void MarkSocketOptimized(SOCKET s)
    {
        AcquireSRWLockExclusive(&g_SocketLock);
        g_Sockets[s].optimized = true;
        ReleaseSRWLockExclusive(&g_SocketLock);
    }

    int QuerySocketInt(SOCKET s, int level, int optName)
    {
        int value = 0;
        int len = sizeof(value);
        if (!g_RealGetSockOpt || g_RealGetSockOpt(s, level, optName, reinterpret_cast<char*>(&value), &len) != 0 || len != sizeof(value))
            return -1;
        return value;
    }

    bool IsUdpSocket(SOCKET s)
    {
        SocketState state = {};
        if (LookupSocket(s, state))
            return state.type == SOCK_DGRAM || state.protocol == IPPROTO_UDP;

        return QuerySocketInt(s, SOL_SOCKET, SO_TYPE) == SOCK_DGRAM;
    }

    bool TryGetSockaddrPort(const sockaddr* addr, int addrLen, uint16_t* outPort)
    {
        if (!addr || !outPort || addrLen <= 0)
            return false;

        if (addr->sa_family == AF_INET && addrLen >= static_cast<int>(sizeof(sockaddr_in)))
        {
            const auto* addr4 = reinterpret_cast<const sockaddr_in*>(addr);
            *outPort = ntohs(addr4->sin_port);
            return true;
        }

        if (addr->sa_family == AF_INET6 && addrLen >= static_cast<int>(sizeof(sockaddr_in6)))
        {
            const auto* addr6 = reinterpret_cast<const sockaddr_in6*>(addr);
            *outPort = ntohs(addr6->sin6_port);
            return true;
        }

        return false;
    }

    bool TryGetSockaddrIpv4HostOrder(const sockaddr* addr, int addrLen, uint32_t* outIpv4)
    {
        if (!addr || !outIpv4 || addrLen < static_cast<int>(sizeof(sockaddr_in)) || addr->sa_family != AF_INET)
            return false;

        const auto* addr4 = reinterpret_cast<const sockaddr_in*>(addr);
        *outIpv4 = ntohl(addr4->sin_addr.S_un.S_addr);
        return true;
    }

    bool IsPrivateOrLocalIpv4(uint32_t ipv4)
    {
        const uint8_t a = static_cast<uint8_t>((ipv4 >> 24) & 0xFF);
        const uint8_t b = static_cast<uint8_t>((ipv4 >> 16) & 0xFF);

        if (a == 10 || a == 127)
            return true;
        if (a == 192 && b == 168)
            return true;
        if (a == 172 && b >= 16 && b <= 31)
            return true;
        if (a == 169 && b == 254)
            return true;

        return false;
    }

    bool IsPendingConnectError(int err)
    {
        return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
    }

    const char* ClassifyEndpoint(const sockaddr* addr, int addrLen, int type, int protocol)
    {
        if (!addr || addrLen <= 0)
            return "connected_peer";

        uint16_t port = 0;
        if (TryGetSockaddrPort(addr, addrLen, &port))
        {
            if (IsBzrNetWebSocketPort(port))
                return "bzrnet_ws";
            if (IsBzrNetProbePort(port))
                return "bzrnet_probe";
            if (port == kBzrNetRelayPort)
                return "bzrnet_relay";
        }

        const bool isUdp = type == SOCK_DGRAM || protocol == IPPROTO_UDP;
        const bool isTcp = type == SOCK_STREAM || protocol == IPPROTO_TCP;

        if (isUdp)
        {
            uint32_t ipv4 = 0;
            if (TryGetSockaddrIpv4HostOrder(addr, addrLen, &ipv4))
                return IsPrivateOrLocalIpv4(ipv4) ? "p2p_lan" : "p2p_candidate";
            return "udp_peer";
        }

        if (isTcp)
            return "tcp_peer";

        return "endpoint";
    }

    bool IsWebSocketControlSocket(SOCKET s)
    {
        if (!g_Config.enableRelayCapture || !g_RealGetPeerName)
            return false;

        sockaddr_storage peer = {};
        int peerLen = static_cast<int>(sizeof(peer));
        if (g_RealGetPeerName(s, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0)
            return false;

        uint16_t port = 0;
        return TryGetSockaddrPort(reinterpret_cast<const sockaddr*>(&peer), peerLen, &port) &&
            IsBzrNetWebSocketPort(port);
    }

    // The eight message types that decide the gameplay route: endpoint exchange
    // and the two connect/route handoffs. These are what an /iprelay vs /ipdirect
    // investigation needs and nothing else, so they are what the default capture
    // records.
    //
    // RelayLogAllControl widens this to every control-plane message the service
    // exchanges -- Authorization, DoEnterLounge, DoJoinLobby, SetPlayerData,
    // game creation, chat, member joins and leaves. That is the traffic a
    // replacement/dedicated matchmaking service has to reproduce, so growing one
    // needs the whole conversation rather than the routing slice of it. It is
    // off by default because the wider capture carries account identity and
    // lobby metadata; see the privacy note in openshim.ini.
    bool IsRelayControlMessageType(const std::string& type)
    {
        if (g_Config.relayLogAllControl)
            return !type.empty();

        return type == "DoUpdateLAN" ||
            type == "DoUpdateWAN" ||
            type == "OnLANUpdated" ||
            type == "OnWANUpdated" ||
            type == "DoP2PConnect" ||
            type == "OnLobbyMemberP2PConnect" ||
            type == "DoP2PRoute" ||
            type == "OnP2PRoute";
    }

    bool ExtractJsonMessageType(const std::string& json, std::string& outType)
    {
        const size_t key = json.find("\"type\"");
        if (key == std::string::npos)
            return false;

        const size_t colon = json.find(':', key + 6);
        if (colon == std::string::npos)
            return false;

        size_t quote = json.find('"', colon + 1);
        if (quote == std::string::npos)
            return false;
        const size_t end = json.find('"', quote + 1);
        if (end == std::string::npos || end == quote + 1 || end - quote > 128)
            return false;

        outType.assign(json, quote + 1, end - quote - 1);
        return true;
    }

    void WriteRelayControlMessage(SOCKET s, bool outbound, const std::string& type, const std::string& message)
    {
        if (!g_RelayControlLog || !IsRelayControlMessageType(type))
            return;

        // Authorization messages carry the Steam/GOG app ticket and the lobby
        // password verbatim. The structured BZRNet trace already strips them
        // through SanitizeBzrNetJson; the raw relay capture must not be the
        // one place they still land on disk. privateForensic keeps identities
        // and endpoints intact, which is what a two-client relay capture needs.
        std::string compact = SanitizeBzrNetJson(message, true).json;
        std::replace(compact.begin(), compact.end(), '\r', ' ');
        std::replace(compact.begin(), compact.end(), '\n', ' ');

        AcquireSRWLockExclusive(&g_RelayControlLogLock);
        // Shutdown closes and nulls the log under this lock; the unlocked
        // check above raced it into a null FILE* fprintf (#1405).
        if (!g_RelayControlLog)
        {
            ReleaseSRWLockExclusive(&g_RelayControlLogLock);
            return;
        }
        std::fprintf(
            g_RelayControlLog,
            "{\"tickMs\":%llu,\"direction\":\"%s\",\"socketId\":%u,\"type\":\"%s\",\"message\":%s}\n",
            static_cast<unsigned long long>(GetTickCount64()),
            outbound ? "outbound" : "inbound",
            GetSocketId(s),
            type.c_str(),
            compact.c_str());
        std::fflush(g_RelayControlLog);
        ReleaseSRWLockExclusive(&g_RelayControlLogLock);

        Logf("[OpenShimNet] relay_capture ws direction=%s sid=%u type=%s bytes=%u",
            outbound ? "outbound" : "inbound",
            GetSocketId(s),
            type.c_str(),
            static_cast<unsigned>(message.size()));
    }

    void ProcessWebSocketMessage(SOCKET s, bool outbound, uint8_t opcode, const std::vector<uint8_t>& payload)
    {
        if (opcode != 0x1 || payload.empty())
            return;

        const std::string json(payload.begin(), payload.end());
        std::string type;
        if (ExtractJsonMessageType(json, type))
            WriteRelayControlMessage(s, outbound, type, json);
    }

    void ProcessWebSocketDirection(
        SOCKET s,
        bool outbound,
        WebSocketDirectionState& state,
        const uint8_t* bytes,
        size_t length)
    {
        std::vector<WebSocketMessage> messages;
        FeedWebSocketStream(state, bytes, length, kRelayCaptureMaxWebSocketBytes, messages);
        for (const WebSocketMessage& message : messages)
            ProcessWebSocketMessage(s, outbound, message.opcode, message.payload);
    }

    void FeedWebSocketCapture(SOCKET s, bool outbound, const uint8_t* bytes, size_t length)
    {
        if (!g_Config.enableRelayCapture || !IsWebSocketControlSocket(s) || !bytes || length == 0)
            return;

        AcquireSRWLockExclusive(&g_WebSocketCaptureLock);
        WebSocketCaptureState& state = g_WebSocketCapture[s];
        ProcessWebSocketDirection(s, outbound, outbound ? state.outbound : state.inbound, bytes, length);
        ReleaseSRWLockExclusive(&g_WebSocketCaptureLock);
    }

    uint32_t GetSocketId(SOCKET s)
    {
        AcquireSRWLockShared(&g_SocketLock);
        const auto it = g_Sockets.find(s);
        const uint32_t socketId = (it != g_Sockets.end()) ? it->second.socketId : 0;
        ReleaseSRWLockShared(&g_SocketLock);
        return socketId;
    }

    const char* SockOptName(int level, int optName)
    {
        if (level == SOL_SOCKET)
        {
            switch (optName)
            {
            case SO_SNDBUF: return "SO_SNDBUF";
            case SO_RCVBUF: return "SO_RCVBUF";
            case SO_KEEPALIVE: return "SO_KEEPALIVE";
            case SO_REUSEADDR: return "SO_REUSEADDR";
            case SO_BROADCAST: return "SO_BROADCAST";
            case SO_LINGER: return "SO_LINGER";
            case SO_TYPE: return "SO_TYPE";
            default: break;
            }
        }
        else if (level == IPPROTO_TCP && optName == TCP_NODELAY)
        {
            return "TCP_NODELAY";
        }
        else if (level == IPPROTO_IP && optName == IP_TOS)
        {
            return "IP_TOS";
        }
        return "opt";
    }

    bool IsPacketLogSample(uint32_t packetCount)
    {
        return packetCount <= g_Config.packetLogLimit ||
            (g_Config.packetLogInterval > 0 && (packetCount % g_Config.packetLogInterval) == 0);
    }

    bool ShouldLogPacket(uint32_t packetCount)
    {
        if (!g_Config.logSocketPackets)
            return false;
        return IsPacketLogSample(packetCount);
    }

    // Every datagram on the BZRNet endpoint-probe (1338) and UDP relay (1339)
    // ports, unsampled. LogPacketActivity below samples by packet count, which
    // is right for gameplay traffic and wrong here: relay and probe exchanges
    // are sparse and each one is a decision point, so a sampled view can miss
    // the entire negotiation. Off by default because it is per-packet.
    void LogRelayDatagram(const char* api, SOCKET s, bool outbound, int bytes, const sockaddr* addr, int addrLen)
    {
        if (!g_Config.relayLogDatagrams || !addr || addrLen <= 0)
            return;

        uint16_t port = 0;
        if (!TryGetSockaddrPort(addr, addrLen, &port))
            return;
        if (!IsBzrNetProbePort(port) && port != kBzrNetRelayPort)
            return;

        Logf("[OpenShimNet] relay_datagram sid=%u api=%s direction=%s bytes=%d port=%u peer=%s",
            GetSocketId(s),
            api,
            outbound ? "outbound" : "inbound",
            bytes,
            static_cast<unsigned>(port),
            FormatSockaddr(addr, addrLen).c_str());
    }

    // The bytes of a sockaddr that its formatted text depends on: family, port
    // and address (IPv4: 8 bytes; IPv6: the whole sockaddr_in6). Anything past
    // that (sin_zero, caller padding) may differ between calls that name the
    // same peer.
    size_t SockaddrCompareSpan(const sockaddr* addr, int addrLen)
    {
        if (!addr || addrLen <= 0)
            return 0;
        const size_t len = static_cast<size_t>(addrLen);
        if (addr->sa_family == AF_INET)
            return std::min<size_t>(len, 8);
        if (addr->sa_family == AF_INET6)
            return std::min<size_t>(len, sizeof(sockaddr_in6));
        return std::min<size_t>(len, sizeof(SOCKADDR_STORAGE));
    }

    // Called with g_SocketLock held exclusively. Re-formats remoteAddress only
    // when the datagram names a different peer from the last one; the
    // formatting cost two allocations on every send and receive before.
    void RememberDatagramPeerLocked(SocketState& state, const sockaddr* addr, int addrLen)
    {
        const size_t span = SockaddrCompareSpan(addr, addrLen);
        if (span == 0)
            return;
        if (state.lastPeerSpan == span && std::memcmp(state.lastPeerRaw, addr, span) == 0)
            return;
        std::memcpy(state.lastPeerRaw, addr, span);
        state.lastPeerSpan = span;
        std::string formatted = FormatSockaddr(addr, addrLen);
        if (!formatted.empty())
            state.remoteAddress = formatted;
    }

    // The cheap half of LogRouteEvent's change detection for its per-datagram
    // callers. The route key is api|class|endpoint: the class depends on the
    // peer and the socket's type and protocol, the endpoint on the peer alone.
    // The same api, peer bytes, type and protocol as the last call on this
    // socket cannot have produced a different key, so those calls return
    // here, ahead of the two socket calls, the snapshot (four string copies)
    // and the key building that used to run for every datagram. Returns true
    // when the key may differ and the full comparison must run.
    bool RouteMayHaveChanged(SOCKET s, const char* api, const sockaddr* addr, int addrLen)
    {
        const size_t span = SockaddrCompareSpan(addr, addrLen);
        if (span == 0 || !api)
            return true;
        bool changed = true;
        AcquireSRWLockExclusive(&g_SocketLock);
        auto it = g_Sockets.find(s);
        if (it != g_Sockets.end())
        {
            SocketState& state = it->second;
            changed = state.lastRouteSpan != span ||
                      state.lastRouteType != state.type ||
                      state.lastRouteProtocol != state.protocol ||
                      std::memcmp(state.lastRouteRaw, addr, span) != 0 ||
                      std::strncmp(state.lastRouteApi, api, sizeof(state.lastRouteApi)) != 0;
            if (changed)
            {
                std::memcpy(state.lastRouteRaw, addr, span);
                state.lastRouteSpan = span;
                state.lastRouteType = state.type;
                state.lastRouteProtocol = state.protocol;
                strncpy_s(state.lastRouteApi, api, _TRUNCATE);
            }
        }
        ReleaseSRWLockExclusive(&g_SocketLock);
        return changed;
    }

    void LogPacketActivity(const char* api, SOCKET s, bool outbound, int bytes, const sockaddr* addr, int addrLen)
    {
        // Ahead of the sampling and the socket-table lookup below, both of which
        // can return early.
        LogRelayDatagram(api, s, outbound, bytes, addr, addrLen);

        // Under the lock: the counters and the peer memo. Nothing here
        // allocates unless the peer changed.
        uint32_t packetCount = 0;
        uint64_t byteCount = 0;
        bool found = false;

        AcquireSRWLockExclusive(&g_SocketLock);
        auto it = g_Sockets.find(s);
        if (it != g_Sockets.end())
        {
            SocketState& state = it->second;
            RememberDatagramPeerLocked(state, addr, addrLen);
            if (outbound)
            {
                state.bytesSent += static_cast<uint64_t>(bytes);
                ++state.packetsSent;
                packetCount = state.packetsSent;
                byteCount = state.bytesSent;
            }
            else
            {
                state.bytesRecv += static_cast<uint64_t>(bytes);
                ++state.packetsRecv;
                packetCount = state.packetsRecv;
                byteCount = state.bytesRecv;
            }
            found = true;
        }
        ReleaseSRWLockExclusive(&g_SocketLock);

        if (!found)
            return;

        // Everything from here only produces one log line. The sampling
        // decision needs nothing but the count taken above, so it now comes
        // before the two socket calls, the snapshot (four string copies) and
        // the formatting that used to run for every datagram, sampled or not.
        if (!g_Config.logging || !ShouldLogPacket(packetCount))
            return;

        RefreshSocketAddresses(s);
        SocketState snapshot = {};
        if (!LookupSocket(s, snapshot))
            return;

        const std::string endpoint = addr ? FormatSockaddr(addr, addrLen) : snapshot.remoteAddress;
        const char* routeClass = ClassifyEndpoint(addr, addrLen, snapshot.type, snapshot.protocol);
        Logf("[OpenShimNet] sid=%u sock=0x%08X %s %s bytes=%d packet=%u totalBytes=%llu route=%s local=%s remote=%s",
            snapshot.socketId,
            static_cast<unsigned>(s),
            SocketTypeLabel(snapshot.type, snapshot.protocol),
            api,
            bytes,
            packetCount,
            static_cast<unsigned long long>(byteCount),
            routeClass,
            snapshot.localAddress.empty() ? "<unbound>" : snapshot.localAddress.c_str(),
            endpoint.empty() ? (snapshot.remoteAddress.empty() ? "<unknown>" : snapshot.remoteAddress.c_str()) : endpoint.c_str());
    }

    void LogSocketLifecycleEvent(const char* action, SOCKET s, const sockaddr* addr, int addrLen)
    {
        if (!g_Config.logSocketLifecycle)
            return;

        RefreshSocketAddresses(s);
        SocketState snapshot = {};
        if (!LookupSocket(s, snapshot))
            return;

        const std::string endpoint = addr ? FormatSockaddr(addr, addrLen) : snapshot.remoteAddress;
        const char* routeClass = ClassifyEndpoint(addr, addrLen, snapshot.type, snapshot.protocol);
        Logf("[OpenShimNet] sid=%u sock=0x%08X %s %s af=%d type=%d proto=%d route=%s local=%s remote=%s",
            snapshot.socketId,
            static_cast<unsigned>(s),
            SocketTypeLabel(snapshot.type, snapshot.protocol),
            action,
            snapshot.af,
            snapshot.type,
            snapshot.protocol,
            routeClass,
            snapshot.localAddress.empty() ? "<unbound>" : snapshot.localAddress.c_str(),
            endpoint.empty() ? (snapshot.remoteAddress.empty() ? "<unknown>" : snapshot.remoteAddress.c_str()) : endpoint.c_str());
    }

    bool RememberRouteKey(SOCKET s, const std::string& routeKey, SocketState* outSnapshot)
    {
        bool changed = false;

        AcquireSRWLockExclusive(&g_SocketLock);
        SocketState& state = g_Sockets[s];
        if (state.socketId == 0)
            state.socketId = static_cast<uint32_t>(InterlockedIncrement(&g_NextSocketId));
        if (state.lastRouteKey != routeKey)
        {
            state.lastRouteKey = routeKey;
            changed = true;
        }
        if (outSnapshot)
            *outSnapshot = state;
        ReleaseSRWLockExclusive(&g_SocketLock);

        return changed;
    }

    void LogRouteEvent(const char* api, SOCKET s, const sockaddr* addr, int addrLen, bool success, int err, bool onlyOnChange)
    {
        if (!g_Config.logging)
            return;

        // A per-datagram caller whose route cannot have changed returns here;
        // the full key comparison below would have said "unchanged" too.
        if (onlyOnChange && !RouteMayHaveChanged(s, api, addr, addrLen))
            return;

        RefreshSocketAddresses(s);

        SocketState snapshot = {};
        if (!LookupSocket(s, snapshot))
            RememberSocket(s, AF_UNSPEC, 0, 0);
        if (!LookupSocket(s, snapshot))
            return;

        const std::string endpoint = addr ? FormatSockaddr(addr, addrLen) : snapshot.remoteAddress;
        const char* routeClass = ClassifyEndpoint(addr, addrLen, snapshot.type, snapshot.protocol);

        std::string routeKey = api;
        routeKey.push_back('|');
        routeKey += routeClass;
        routeKey.push_back('|');
        routeKey += endpoint;

        const bool changed = RememberRouteKey(s, routeKey, &snapshot);
        if (onlyOnChange && !changed)
            return;

        // A UDP socket rotates among several peer candidates. Comparing only
        // with the immediately previous route therefore treated every packet
        // in an A/B/A/B sequence as a route change and bypassed packet-log
        // sampling. Retain early visibility, then use the configured interval.
        if (onlyOnChange && success && !IsPacketLogSample(snapshot.packetsSent))
            return;

        RefreshSocketAddresses(s);
        if (!LookupSocket(s, snapshot))
            return;

        const char* status = success ? "ok" : (IsPendingConnectError(err) ? "pending" : "failed");
        Logf("[OpenShimNet] sid=%u route api=%s status=%s sock=0x%08X %s class=%s endpoint=%s local=%s remote=%s err=%d",
            snapshot.socketId,
            api,
            status,
            static_cast<unsigned>(s),
            SocketTypeLabel(snapshot.type, snapshot.protocol),
            routeClass,
            endpoint.empty() ? "<unknown>" : endpoint.c_str(),
            snapshot.localAddress.empty() ? "<unbound>" : snapshot.localAddress.c_str(),
            snapshot.remoteAddress.empty() ? "<unknown>" : snapshot.remoteAddress.c_str(),
            err);
    }

    void LogSocketSummary(SOCKET s, const SocketState& snapshot)
    {
        if (!g_Config.logSocketLifecycle)
            return;

        Logf("[OpenShimNet] sid=%u sock=0x%08X %s close sentPackets=%u sentBytes=%llu recvPackets=%u recvBytes=%llu local=%s remote=%s",
            snapshot.socketId,
            static_cast<unsigned>(s),
            SocketTypeLabel(snapshot.type, snapshot.protocol),
            snapshot.packetsSent,
            static_cast<unsigned long long>(snapshot.bytesSent),
            snapshot.packetsRecv,
            static_cast<unsigned long long>(snapshot.bytesRecv),
            snapshot.localAddress.empty() ? "<unbound>" : snapshot.localAddress.c_str(),
            snapshot.remoteAddress.empty() ? "<unknown>" : snapshot.remoteAddress.c_str());
    }

    void LogSocketSummaryAndForget(SOCKET s)
    {
        SocketState snapshot = {};
        bool found = false;
        AcquireSRWLockExclusive(&g_SocketLock);
        const auto it = g_Sockets.find(s);
        if (it != g_Sockets.end())
        {
            snapshot = it->second;
            g_Sockets.erase(it);
            found = true;
        }
        ReleaseSRWLockExclusive(&g_SocketLock);

        if (!found)
            return;
        LogSocketSummary(s, snapshot);
    }

    void ResetPeerBuf(PeerBuf& peer)
    {
        std::memset(&peer, 0, sizeof(peer));
        peer.socket = INVALID_SOCKET;
        peer.windowMs = g_Config.adaptivePacketReorder ? g_Config.reorderMinWindowMs : g_Config.reorderWindowMs;
    }

    uint64_t MakePeerKey(const sockaddr_in& addr)
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(addr.sin_addr.S_un.S_addr)) << 16) |
            static_cast<uint64_t>(ntohs(addr.sin_port));
    }

    std::string FormatIpv4Peer(const sockaddr_in& addr)
    {
        return FormatSockaddr(reinterpret_cast<const sockaddr*>(&addr), static_cast<int>(sizeof(addr)));
    }

    // One datagram handed to the game by the reorder path. `truncated` means
    // the caller's buffers were smaller than the datagram: the hook then
    // reports WSAEMSGSIZE, as Winsock itself does for a short UDP receive,
    // instead of returning the cut-down datagram as a success.
    struct ReorderDelivery
    {
        uint32_t delivered = 0;
        uint32_t datagramBytes = 0;
        uint32_t capacity = 0;
        bool truncated = false;
        sockaddr_in source = {};
    };

    ReorderDelivery CopyPacketToCaller(
        LPWSABUF buffers,
        DWORD bufferCount,
        LPDWORD bytesRecv,
        LPDWORD flags,
        sockaddr* from,
        LPINT fromLen,
        const uint8_t* data,
        uint32_t dataLength,
        const sockaddr_in& source)
    {
        const NetReorder::ScatterResult scatter = NetReorder::ScatterDatagram(
            buffers, static_cast<uint32_t>(bufferCount), data, dataLength);
        if (bytesRecv)
            *bytesRecv = scatter.copied;
        if (flags)
            *flags = 0;
        if (from && fromLen)
        {
            const int copyBytes = (std::min)(*fromLen, static_cast<int>(sizeof(source)));
            if (copyBytes > 0)
                std::memcpy(from, &source, static_cast<size_t>(copyBytes));
            *fromLen = static_cast<int>(sizeof(source));
        }

        ReorderDelivery delivery;
        delivery.delivered = scatter.copied;
        delivery.datagramBytes = dataLength;
        delivery.capacity = scatter.capacity;
        delivery.truncated = scatter.truncated;
        delivery.source = source;
        return delivery;
    }

    PeerBuf* FindOrCreatePeerBufLocked(SOCKET s, const sockaddr_in& from)
    {
        const uint64_t peerKey = MakePeerKey(from);
        for (uint32_t i = 0; i < g_Config.reorderPeers; ++i)
        {
            PeerBuf& peer = g_ReorderPeers[i];
            if (peer.peerKey == peerKey && peer.socket == s)
                return &peer;
        }

        for (uint32_t i = 0; i < g_Config.reorderPeers; ++i)
        {
            PeerBuf& peer = g_ReorderPeers[i];
            if (peer.peerKey == 0)
            {
                ResetPeerBuf(peer);
                peer.socket = s;
                peer.peerKey = peerKey;
                LogReorderf("[OpenShimNet] sid=%u reorder peer created sock=0x%08X peer=%s key=0x%llX",
                    GetSocketId(s),
                    static_cast<unsigned>(s),
                    FormatIpv4Peer(from).c_str(),
                    static_cast<unsigned long long>(peerKey));
                return &peer;
            }
        }

        LogReorderf("[OpenShimNet] sid=%u reorder peer table full sock=0x%08X peer=%s key=0x%llX",
            GetSocketId(s),
            static_cast<unsigned>(s),
            FormatIpv4Peer(from).c_str(),
            static_cast<unsigned long long>(peerKey));
        return nullptr;
    }

    void AdaptReorderWindowOnArrival(PeerBuf& peer, uint32_t sequence, uint64_t nowMs)
    {
        if (!g_Config.adaptivePacketReorder || !peer.seqInitialized)
            return;

        const uint32_t expected = peer.lastSequence + 1;
        if (sequence <= peer.lastSequence)
            return;

        if (sequence > expected)
        {
            const uint32_t grown = peer.windowMs * 2 + kReorderGrowPadMs;
            peer.windowMs = (std::min)(grown, g_Config.reorderWindowMs);
            peer.lastAdjustMs = nowMs;
            LogReorderf("[OpenShimNet] sid=%u reorder adapt grow sock=0x%08X seq=%u expected=%u windowMs=%u",
                GetSocketId(peer.socket),
                static_cast<unsigned>(peer.socket),
                sequence,
                expected,
                peer.windowMs);
        }
    }

    void DecayReorderWindow(PeerBuf& peer, uint64_t nowMs)
    {
        if (!g_Config.adaptivePacketReorder || peer.windowMs <= g_Config.reorderMinWindowMs)
            return;
        if (nowMs - peer.lastAdjustMs < kReorderDecayMs)
            return;

        peer.windowMs = (peer.windowMs > g_Config.reorderMinWindowMs + kReorderDecayStepMs)
            ? peer.windowMs - kReorderDecayStepMs
            : g_Config.reorderMinWindowMs;
        peer.lastAdjustMs = nowMs;
    }

    // Returns false when the datagram was not taken into the ring; the caller
    // then delivers it immediately. ProcessReceivedDatagram only offers
    // datagrams that fit a slot, so the size check is a last line of defence
    // against cutting one down, never the normal path.
    bool InsertPacketLocked(PeerBuf& peer, uint32_t sequence, uint64_t timestampMs, const sockaddr_in& from, const uint8_t* data, uint32_t dataLength)
    {
        if (dataLength > sizeof(peer.slots[0].data))
            return false;

        const NetReorder::InsertPlan plan =
            NetReorder::PlanInsert(peer.slots, g_Config.reorderDepth, sequence);
        switch (plan.kind)
        {
        case NetReorder::InsertKind::Rejected:
            return false;

        case NetReorder::InsertKind::Duplicate:
            LogReorderf("[OpenShimNet] sid=%u reorder duplicate dropped sock=0x%08X peer=%s seq=%u filled=%u",
                GetSocketId(peer.socket),
                static_cast<unsigned>(peer.socket),
                FormatIpv4Peer(from).c_str(),
                sequence,
                peer.filled);
            return true;

        case NetReorder::InsertKind::Free:
        case NetReorder::InsertKind::EvictOldest:
            break;
        }

        const bool evicting = plan.kind == NetReorder::InsertKind::EvictOldest;
        ReorderSlot& slot = peer.slots[plan.index];
        slot.used = 1;
        slot.sequence = sequence;
        slot.timestampMs = timestampMs;
        slot.from = from;
        slot.length = dataLength;
        std::memcpy(slot.data, data, dataLength);
        if (!evicting)
            ++peer.filled;
        LogReorderf(evicting
                ? "[OpenShimNet] sid=%u reorder evicted oldest sock=0x%08X peer=%s newSeq=%u bytes=%u filled=%u"
                : "[OpenShimNet] sid=%u reorder buffered sock=0x%08X peer=%s seq=%u bytes=%u filled=%u",
            GetSocketId(peer.socket),
            static_cast<unsigned>(peer.socket),
            FormatIpv4Peer(from).c_str(),
            sequence,
            slot.length,
            peer.filled);
        return true;
    }

    int PickReadySlotLocked(PeerBuf& peer, uint64_t nowMs)
    {
        if (peer.filled == 0)
            return -1;

        DecayReorderWindow(peer, nowMs);
        return NetReorder::PickReadySlot(
            peer.slots,
            g_Config.reorderDepth,
            peer.seqInitialized != 0,
            peer.lastSequence,
            peer.windowMs,
            nowMs);
    }

    bool TryDeliverBufferedPacket(
        SOCKET s,
        LPWSABUF buffers,
        DWORD bufferCount,
        LPDWORD bytesRecv,
        LPDWORD flags,
        sockaddr* from,
        LPINT fromLen,
        ReorderDelivery& outDelivery)
    {
        outDelivery = ReorderDelivery{};

        AcquireSRWLockExclusive(&g_ReorderLock);

        const uint64_t nowMs = GetTickCount64();
        PeerBuf* selectedPeer = nullptr;
        ReorderSlot* selectedSlot = nullptr;
        for (uint32_t i = 0; i < g_Config.reorderPeers; ++i)
        {
            PeerBuf& peer = g_ReorderPeers[i];
            if (peer.peerKey == 0 || peer.socket != s)
                continue;

            const int slotIndex = PickReadySlotLocked(peer, nowMs);
            if (slotIndex >= 0)
            {
                selectedPeer = &peer;
                selectedSlot = &peer.slots[slotIndex];
                break;
            }
        }

        if (!selectedPeer || !selectedSlot)
        {
            ReleaseSRWLockExclusive(&g_ReorderLock);
            return false;
        }

        outDelivery = CopyPacketToCaller(buffers, bufferCount, bytesRecv, flags, from, fromLen, selectedSlot->data, selectedSlot->length, selectedSlot->from);
        selectedPeer->lastSequence = selectedSlot->sequence;
        selectedPeer->seqInitialized = 1;
        selectedSlot->used = 0;
        if (selectedPeer->filled > 0)
            --selectedPeer->filled;

        LogReorderf("[OpenShimNet] sid=%u reorder delivered sock=0x%08X peer=%s seq=%u bytes=%u remaining=%u windowMs=%u",
            GetSocketId(s),
            static_cast<unsigned>(s),
            FormatIpv4Peer(outDelivery.source).c_str(),
            selectedPeer->lastSequence,
            outDelivery.delivered,
            selectedPeer->filled,
            selectedPeer->windowMs);

        ReleaseSRWLockExclusive(&g_ReorderLock);
        return true;
    }

    void ClearReorderStateForSocket(SOCKET s)
    {
        AcquireSRWLockExclusive(&g_ReorderLock);
        uint32_t clearedPeers = 0;
        for (uint32_t i = 0; i < g_Config.reorderPeers; ++i)
        {
            PeerBuf& peer = g_ReorderPeers[i];
            if (peer.peerKey != 0 && peer.socket == s)
            {
                ResetPeerBuf(peer);
                ++clearedPeers;
            }
        }
        ReleaseSRWLockExclusive(&g_ReorderLock);

        if (clearedPeers > 0)
        {
            LogReorderf("[OpenShimNet] sid=%u reorder cleared sock=0x%08X peers=%u",
                GetSocketId(s),
                static_cast<unsigned>(s),
                clearedPeers);
        }
    }

    bool SocketHasQueuedReceiveData(SOCKET s)
    {
        if (!g_RealIoctlSocket)
            return false;

        u_long queuedBytes = 0;
        const int rc = g_RealIoctlSocket(s, FIONREAD, &queuedBytes);
        if (rc != 0)
        {
            const int err = g_RealWSAGetLastError ? g_RealWSAGetLastError() : WSAGetLastError();
            LogReorderf("[OpenShimNet] sid=%u reorder FIONREAD failed sock=0x%08X err=%d",
                GetSocketId(s),
                static_cast<unsigned>(s),
                err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
            return false;
        }

        LogReorderf("[OpenShimNet] sid=%u reorder FIONREAD sock=0x%08X queuedBytes=%lu",
            GetSocketId(s),
            static_cast<unsigned>(s),
            static_cast<unsigned long>(queuedBytes));
        return queuedBytes > 0;
    }

    bool HasBufferedReorderPackets(SOCKET s)
    {
        bool hasPackets = false;
        AcquireSRWLockShared(&g_ReorderLock);
        for (uint32_t i = 0; i < g_Config.reorderPeers; ++i)
        {
            const PeerBuf& peer = g_ReorderPeers[i];
            if (peer.peerKey != 0 && peer.socket == s && peer.filled > 0)
            {
                hasPackets = true;
                break;
            }
        }
        ReleaseSRWLockShared(&g_ReorderLock);
        return hasPackets;
    }

    bool IsWakePacket(const uint8_t* data, uint32_t length, const sockaddr_in& source)
    {
        return length == sizeof(kWakeMagic) &&
            source.sin_family == AF_INET &&
            ntohl(source.sin_addr.S_un.S_addr) == 0x7f000001u &&
            std::memcmp(data, kWakeMagic, sizeof(kWakeMagic)) == 0;
    }

    DWORD WINAPI ReorderWakeThread(LPVOID)
    {
        uint32_t burst = 0;
        while (InterlockedCompareExchange(&g_WakeStop, 0, 0) == 0)
        {
            Sleep(kReorderWakeTickMs);
            const SOCKET target = g_ReorderSocket;
            if (target == INVALID_SOCKET || !HasBufferedReorderPackets(target) || !g_RealGetSockName || !g_RealSendTo)
            {
                burst = 0;
                continue;
            }

            const uint64_t now = GetTickCount64();
            if (now - g_LastRecvCallMs < kReorderWakeIdleMs)
            {
                burst = 0;
                continue;
            }
            if (burst >= kReorderWakeBurstCap)
                continue;

            sockaddr_in local = {};
            int localLen = sizeof(local);
            if (g_RealGetSockName(target, reinterpret_cast<sockaddr*>(&local), &localLen) != 0 ||
                local.sin_family != AF_INET || local.sin_port == 0)
            {
                continue;
            }

            if (g_WakeSender == INVALID_SOCKET)
            {
                g_WakeSender = g_RealSocket ? g_RealSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : INVALID_SOCKET;
                if (g_WakeSender == INVALID_SOCKET)
                    continue;
            }

            sockaddr_in wakeTo = {};
            wakeTo.sin_family = AF_INET;
            wakeTo.sin_addr.S_un.S_addr = htonl(0x7f000001u);
            wakeTo.sin_port = local.sin_port;
            g_RealSendTo(g_WakeSender, reinterpret_cast<const char*>(kWakeMagic),
                static_cast<int>(sizeof(kWakeMagic)), 0,
                reinterpret_cast<const sockaddr*>(&wakeTo), sizeof(wakeTo));
            ++burst;
            if (!g_WakeLogged)
            {
                g_WakeLogged = true;
                Logf("[OpenShimNet] reorder wake thread nudging socket 0x%08X on loopback port %u",
                    static_cast<unsigned>(target),
                    ntohs(local.sin_port));
            }
        }
        return 0;
    }

    bool IsLoopbackDestination(const sockaddr* to)
    {
        if (!to || to->sa_family != AF_INET)
            return false;

        const auto* addr4 = reinterpret_cast<const sockaddr_in*>(to);
        return (ntohl(addr4->sin_addr.S_un.S_addr) >> 24) == 127;
    }

    uint32_t GatherWsabufPayload(LPWSABUF buffers, DWORD bufferCount, uint8_t* outData, uint32_t outCapacity)
    {
        if (!buffers || !outData || outCapacity == 0)
            return 0;

        uint32_t copied = 0;
        for (DWORD i = 0; i < bufferCount && copied < outCapacity; ++i)
        {
            if (!buffers[i].buf || buffers[i].len == 0)
                continue;

            const uint32_t chunk = (std::min)(static_cast<uint32_t>(buffers[i].len), outCapacity - copied);
            std::memcpy(outData + copied, buffers[i].buf, chunk);
            copied += chunk;
        }
        return copied;
    }

    bool RegisterPendingCaptureIo(
        LPWSAOVERLAPPED overlapped,
        PendingIoKind kind,
        SOCKET s,
        LPWSABUF buffers,
        DWORD bufferCount,
        sockaddr* from,
        LPINT fromLen,
        LPWSAOVERLAPPED_COMPLETION_ROUTINE originalCompletionRoutine)
    {
        if (!g_Config.enableRelayCapture || !overlapped || !buffers || bufferCount == 0)
            return false;

        PendingCaptureIo pending = {};
        pending.kind = kind;
        pending.socket = s;
        pending.buffers.assign(buffers, buffers + bufferCount);
        pending.from = from;
        pending.fromLen = fromLen;
        pending.originalCompletionRoutine = originalCompletionRoutine;
        pending.requestedLength = GetRequestedWsabufBytes(buffers, bufferCount);
        pending.registeredMs = GetTickCount64();

        AcquireSRWLockExclusive(&g_PendingCaptureLock);
        // Completions that arrive by a route the hooks do not see
        // (WSAGetOverlappedResult, event waits, GetQueuedCompletionStatusEx)
        // leave their entry behind, holding the game's WSABUF pointers. Bound
        // the map: at the cap, the oldest registration goes first. No age
        // limit on lookup, since a receive can legitimately pend for minutes.
        if (g_PendingCaptureIo.size() >= kMaxPendingCaptureIo &&
            g_PendingCaptureIo.find(overlapped) == g_PendingCaptureIo.end())
        {
            auto oldest = g_PendingCaptureIo.begin();
            for (auto it = g_PendingCaptureIo.begin(); it != g_PendingCaptureIo.end(); ++it)
            {
                if (it->second.registeredMs < oldest->second.registeredMs)
                    oldest = it;
            }
            g_PendingCaptureIo.erase(oldest);
        }
        g_PendingCaptureIo[overlapped] = std::move(pending);
        ReleaseSRWLockExclusive(&g_PendingCaptureLock);
        return true;
    }

    bool TakePendingCaptureIo(LPWSAOVERLAPPED overlapped, PendingCaptureIo& outPending)
    {
        if (!overlapped)
            return false;

        AcquireSRWLockExclusive(&g_PendingCaptureLock);
        const auto it = g_PendingCaptureIo.find(overlapped);
        if (it == g_PendingCaptureIo.end())
        {
            ReleaseSRWLockExclusive(&g_PendingCaptureLock);
            return false;
        }
        outPending = std::move(it->second);
        g_PendingCaptureIo.erase(it);
        ReleaseSRWLockExclusive(&g_PendingCaptureLock);
        return true;
    }

    void MarkPendingCaptureImmediate(LPWSAOVERLAPPED overlapped)
    {
        if (!overlapped)
            return;
        AcquireSRWLockExclusive(&g_PendingCaptureLock);
        const auto it = g_PendingCaptureIo.find(overlapped);
        if (it != g_PendingCaptureIo.end())
            it->second.capturedImmediate = true;
        ReleaseSRWLockExclusive(&g_PendingCaptureLock);
    }

    void CancelPendingCaptureIo(LPWSAOVERLAPPED overlapped)
    {
        if (!overlapped)
            return;
        AcquireSRWLockExclusive(&g_PendingCaptureLock);
        g_PendingCaptureIo.erase(overlapped);
        ReleaseSRWLockExclusive(&g_PendingCaptureLock);
    }

    void PurgeWebSocketCaptureForSocket(SOCKET s)
    {
        AcquireSRWLockExclusive(&g_WebSocketCaptureLock);
        g_WebSocketCapture.erase(s);
        ReleaseSRWLockExclusive(&g_WebSocketCaptureLock);
    }

    void CaptureCompletedIo(const PendingCaptureIo& pending, DWORD transferredLength, DWORD completionError)
    {
        if (pending.capturedImmediate)
            return;

        const uint32_t captureLength = (std::min)(
            static_cast<uint32_t>(transferredLength),
            kRelayCaptureMaxWebSocketBytes);
        std::vector<uint8_t> payload(captureLength);
        const uint32_t copied = captureLength > 0
            ? GatherWsabufPayload(
                const_cast<LPWSABUF>(pending.buffers.data()),
                static_cast<DWORD>(pending.buffers.size()),
                payload.data(),
                captureLength)
            : 0;
        payload.resize(copied);

        sockaddr_storage peer = {};
        int peerLen = 0;
        const sockaddr* endpoint = nullptr;
        if (pending.kind == PendingIoKind::WSARecvFrom && pending.from)
        {
            endpoint = pending.from;
            peerLen = pending.fromLen ? *pending.fromLen : static_cast<int>(sizeof(sockaddr_in));
        }
        else if (g_RealGetPeerName)
        {
            peerLen = static_cast<int>(sizeof(peer));
            if (g_RealGetPeerName(pending.socket, reinterpret_cast<sockaddr*>(&peer), &peerLen) == 0)
                endpoint = reinterpret_cast<const sockaddr*>(&peer);
            else
                peerLen = 0;
        }

        if (pending.kind == PendingIoKind::WSARecvFrom && IsUdpSocket(pending.socket))
        {
            CaptureRecvPathEvent(
                kBufferLogEventWSARecvFromCompletion,
                pending.socket,
                endpoint,
                0,
                pending.requestedLength,
                transferredLength,
                completionError,
                payload.empty() ? nullptr : payload.data());
        }

        if (!payload.empty())
            FeedWebSocketCapture(pending.socket, false, payload.data(), payload.size());
        if (completionError == 0)
            LogPacketActivity(
                pending.kind == PendingIoKind::WSARecvFrom ? "WSARecvFrom/IOCP" : "WSARecv/IOCP",
                pending.socket,
                false,
                static_cast<int>(transferredLength),
                endpoint,
                peerLen);
    }

    void HandleCompletedCaptureIo(LPWSAOVERLAPPED overlapped, DWORD transferredLength, DWORD completionError)
    {
        PendingCaptureIo pending = {};
        if (TakePendingCaptureIo(overlapped, pending))
            CaptureCompletedIo(pending, transferredLength, completionError);
    }

    // Count one outbound datagram, closing the one-second window when it expires.
    // Called from every UDP send path, including failed sends: sendto promises
    // handoff rather than delivery, and a send that errors still consumed the
    // queue slot and the CPU that produced it.
    void MeasureOutboundBurst(uint32_t bytes)
    {
        uint32_t closedPackets = 0;
        uint32_t closedBytes = 0;
        bool report = false;
        uint32_t peakPps = 0;
        uint32_t peakBps = 0;
        uint64_t burstSeconds = 0;
        uint64_t totalPackets = 0;
        uint64_t totalBytes = 0;

        const uint64_t nowMs = GetTickCount64();
        AcquireSRWLockExclusive(&g_BurstLock);
        if (g_BurstWindowStartMs == 0)
        {
            g_BurstWindowStartMs = nowMs;
            g_BurstLastReportMs = nowMs;
        }
        if (nowMs - g_BurstWindowStartMs >= 1000)
        {
            closedPackets = g_BurstWindowPackets;
            closedBytes = g_BurstWindowBytes;
            if (closedPackets > g_BurstPeakPps)
                g_BurstPeakPps = closedPackets;
            if (closedBytes > g_BurstPeakBps)
                g_BurstPeakBps = closedBytes;
            if (closedPackets > kBurstThresholdPps)
                ++g_BurstSeconds;
            g_BurstWindowStartMs = nowMs;
            g_BurstWindowPackets = 0;
            g_BurstWindowBytes = 0;
        }
        ++g_BurstWindowPackets;
        g_BurstWindowBytes += bytes;
        ++g_BurstTotalPackets;
        g_BurstTotalBytes += bytes;

        if (nowMs - g_BurstLastReportMs >= kBurstReportMs)
        {
            g_BurstLastReportMs = nowMs;
            report = true;
            peakPps = g_BurstPeakPps;
            peakBps = g_BurstPeakBps;
            burstSeconds = g_BurstSeconds;
            totalPackets = g_BurstTotalPackets;
            totalBytes = g_BurstTotalBytes;
        }
        ReleaseSRWLockExclusive(&g_BurstLock);

        if (report)
        {
            Logf("[OpenShimNet] send_burst: packets=%llu bytes=%llu peakPps=%u peakBps=%u burstSeconds=%llu threshold=%u",
                static_cast<unsigned long long>(totalPackets),
                static_cast<unsigned long long>(totalBytes),
                peakPps,
                peakBps,
                static_cast<unsigned long long>(burstSeconds),
                kBurstThresholdPps);
        }
    }

    // Close the trailing window and emit the session totals. A burst that ends
    // the traffic -- exactly the case worth catching -- would otherwise never
    // have its window accounted, and the peak would read low or zero.
    void LogOutboundBurstSummary()
    {
        AcquireSRWLockExclusive(&g_BurstLock);
        if (g_BurstWindowPackets > g_BurstPeakPps)
            g_BurstPeakPps = g_BurstWindowPackets;
        if (g_BurstWindowBytes > g_BurstPeakBps)
            g_BurstPeakBps = g_BurstWindowBytes;
        if (g_BurstWindowPackets > kBurstThresholdPps)
            ++g_BurstSeconds;
        g_BurstWindowPackets = 0;
        g_BurstWindowBytes = 0;
        const uint32_t peakPps = g_BurstPeakPps;
        const uint32_t peakBps = g_BurstPeakBps;
        const uint64_t burstSeconds = g_BurstSeconds;
        const uint64_t totalPackets = g_BurstTotalPackets;
        const uint64_t totalBytes = g_BurstTotalBytes;
        ReleaseSRWLockExclusive(&g_BurstLock);

        if (totalPackets == 0)
            return;

        Logf("[OpenShimNet] send_burst session: packets=%llu bytes=%llu peakPps=%u peakBps=%u burstSeconds=%llu",
            static_cast<unsigned long long>(totalPackets),
            static_cast<unsigned long long>(totalBytes),
            peakPps,
            peakBps,
            static_cast<unsigned long long>(burstSeconds));
    }

    void CALLBACK RelayCaptureCompletionRoutine(
        DWORD error,
        DWORD transferredLength,
        LPWSAOVERLAPPED overlapped,
        DWORD flags)
    {
        PendingCaptureIo pending = {};
        LPWSAOVERLAPPED_COMPLETION_ROUTINE original = nullptr;
        {
            Win32LastErrorScope diagnosticsError;
            if (TakePendingCaptureIo(overlapped, pending))
            {
                original = pending.originalCompletionRoutine;
                CaptureCompletedIo(pending, transferredLength, error);
            }
        }
        if (original)
            original(error, transferredLength, overlapped, flags);
    }

    BOOL WINAPI Hook_GetQueuedCompletionStatus(
        HANDLE completionPort,
        LPDWORD transferredLength,
        PULONG_PTR completionKey,
        LPOVERLAPPED* overlapped,
        DWORD milliseconds)
    {
        const BOOL rc = g_RealGetQueuedCompletionStatus(
            completionPort,
            transferredLength,
            completionKey,
            overlapped,
            milliseconds);
        Win32LastErrorScope diagnosticsError;
        const DWORD error = rc ? ERROR_SUCCESS : GetLastError();
        if (overlapped && *overlapped)
        {
            HandleCompletedCaptureIo(
                *overlapped,
                transferredLength ? *transferredLength : 0,
                error);
        }
        if (!rc)
            SetLastError(error);
        return rc;
    }

    void DupPurgeSocket(SOCKET s)
    {
        AcquireSRWLockExclusive(&g_DupLock);
        uint32_t kept = 0;
        for (uint32_t i = 0; i < g_DupCount; ++i)
        {
            const uint32_t idx = (g_DupHead + i) % kDupQueueSlots;
            if (g_DupQueue[idx].socket == s)
                continue;
            if (kept != i)
                g_DupQueue[(g_DupHead + kept) % kDupQueueSlots] = g_DupQueue[idx];
            ++kept;
        }
        g_DupCount = kept;
        ReleaseSRWLockExclusive(&g_DupLock);
    }

    void DupEnqueue(SOCKET s, const uint8_t* data, uint32_t length, const sockaddr* to, int toLen)
    {
        if (!g_Config.sendDup || !data || length == 0 || length > kReorderMaxPacketBytes ||
            !to || toLen <= 0 || static_cast<size_t>(toLen) > sizeof(sockaddr_storage) ||
            IsLoopbackDestination(to))
        {
            return;
        }

        // DupMaxPps caps duplicates per second on BOTH paths: the immediate
        // send (delay 0, also the pacer-thread failure fallback) must draw
        // from the same bucket as the queued path (#1448).
        const uint64_t now = GetTickCount64();
        AcquireSRWLockExclusive(&g_DupLock);
        if (now - g_DupBucketStartMs >= 1000)
        {
            g_DupBucketStartMs = now;
            g_DupBucketSent = 0;
        }

        if (g_Config.dupMaxPps != 0 && g_DupBucketSent >= g_Config.dupMaxPps)
        {
            ReleaseSRWLockExclusive(&g_DupLock);
            return;
        }

        if (g_Config.dupDelayMs == 0)
        {
            ++g_DupBucketSent;
            ReleaseSRWLockExclusive(&g_DupLock);
            if (g_RealSendTo)
                g_RealSendTo(s, reinterpret_cast<const char*>(data), static_cast<int>(length), 0, to, toLen);
            return;
        }

        if (g_DupCount >= kDupQueueSlots)
        {
            ReleaseSRWLockExclusive(&g_DupLock);
            return;
        }

        DupEntry& entry = g_DupQueue[(g_DupHead + g_DupCount) % kDupQueueSlots];
        entry.socket = s;
        entry.dueMs = now + g_Config.dupDelayMs;
        entry.toLen = toLen;
        entry.length = length;
        std::memcpy(&entry.to, to, static_cast<size_t>(toLen));
        std::memcpy(entry.data, data, length);
        ++g_DupCount;
        ++g_DupBucketSent;
        ReleaseSRWLockExclusive(&g_DupLock);
    }

    DWORD WINAPI DupPacerThread(LPVOID)
    {
        while (InterlockedCompareExchange(&g_DupStop, 0, 0) == 0)
        {
            Sleep(kDupTickMs);
            if (!g_RealSendTo)
                continue;

            for (;;)
            {
                DupEntry local = {};
                AcquireSRWLockExclusive(&g_DupLock);
                if (g_DupCount == 0 || g_DupQueue[g_DupHead].dueMs > GetTickCount64())
                {
                    ReleaseSRWLockExclusive(&g_DupLock);
                    break;
                }

                local = g_DupQueue[g_DupHead];
                g_DupHead = (g_DupHead + 1) % kDupQueueSlots;
                --g_DupCount;
                ReleaseSRWLockExclusive(&g_DupLock);

                g_RealSendTo(local.socket, reinterpret_cast<const char*>(local.data),
                    static_cast<int>(local.length), 0,
                    reinterpret_cast<const sockaddr*>(&local.to), local.toLen);
            }
        }
        return 0;
    }

    bool FindExeSection(const char* sectionName, uint8_t** outBase, size_t* outSize)
    {
        if (!sectionName || !outBase || !outSize)
            return false;

        HMODULE exe = GetModuleHandleA(nullptr);
        auto* base = reinterpret_cast<uint8_t*>(exe);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;

        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;

        auto* section = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        {
            char name[9] = {};
            std::memcpy(name, section->Name, 8);
            if (std::strcmp(name, sectionName) == 0)
            {
                *outBase = base + section->VirtualAddress;
                *outSize = section->Misc.VirtualSize ? section->Misc.VirtualSize : section->SizeOfRawData;
                return true;
            }
        }
        return false;
    }

    int CountGovernorSignatureMatches()
    {
        uint8_t* text = nullptr;
        size_t textSize = 0;
        if (!FindExeSection(".text", &text, &textSize))
            return -1;

        int matches = 0;
        for (size_t i = 0; i + sizeof(kGovSig) <= textSize; ++i)
        {
            if (std::memcmp(text + i, kGovSig, sizeof(kGovSig)) == 0)
            {
                ++matches;
                if (matches > 1)
                    break;
            }
        }
        return matches;
    }

    DWORD WINAPI GovernorScanThread(LPVOID)
    {
        Sleep(15000);

        uint8_t* text = nullptr;
        size_t textSize = 0;
        if (!FindExeSection(".text", &text, &textSize))
        {
            Logf("[OpenShimNet] governor_scan: .text section not found");
            return 0;
        }

        Logf("[OpenShimNet] governor_scan: scanning .text base=%p size=%u for 0x00000FA0",
            text,
            static_cast<unsigned>(textSize));

        const uint8_t pat[4] = { 0xA0, 0x0F, 0x00, 0x00 };
        int hits = 0;
        constexpr int kMaxHits = 48;
        for (size_t i = 0; i + sizeof(pat) <= textSize && hits < kMaxHits; ++i)
        {
            if (std::memcmp(text + i, pat, sizeof(pat)) != 0)
                continue;

            char ctx[64] = {};
            int written = 0;
            const size_t start = (i >= 3) ? i - 3 : 0;
            const size_t end = (std::min)(i + 8, textSize);
            for (size_t k = start; k < end && written < static_cast<int>(sizeof(ctx)) - 4; ++k)
                written += _snprintf_s(ctx + written, sizeof(ctx) - static_cast<size_t>(written), _TRUNCATE, "%02x ", text[k]);

            Logf("[OpenShimNet] governor_scan: hit #%d va=0x%08lX bytes[%s]",
                hits + 1,
                static_cast<unsigned long>(reinterpret_cast<uintptr_t>(text + i)),
                ctx);
            ++hits;
        }
        Logf("[OpenShimNet] governor_scan: done hits=%d%s", hits, hits >= kMaxHits ? " capped" : "");
        return 0;
    }

    DWORD WINAPI GovernorPatchThread(LPVOID)
    {
        if (g_Config.govStart == 0)
            return 0;

        // Never poke the cold start below the floor NetGlobalsPatchThread
        // writes; the engine would only clamp it back up a tick later. Only a
        // floor that passed its gate counts, and the result stays within
        // GovernorStart's own limit. Re-read every poll: both threads start
        // after the same 15 s wait.
        const auto currentGovTarget = []() {
            return ClampUint(
                std::max(g_Config.govStart, g_MinBandwidthFloorApplied.load()),
                0,
                kGovStartMax);
        };
        uint32_t govTarget = currentGovTarget();

        Sleep(15000);
        if (InterlockedCompareExchange(&g_GovStop, 0, 0) != 0)
            return 0;

        const int matches = CountGovernorSignatureMatches();
        if (matches != 1)
        {
            Logf("[OpenShimNet] governor_patch: %d signature matches; disabled", matches);
            return 0;
        }

        uint32_t* const govRate = reinterpret_cast<uint32_t*>(
            EngineGlobals::NetTunableAddress(EngineGlobals::NetTunable::GovernorRate));
        if (!govRate)
        {
            Logf("[OpenShimNet] governor_patch: Net::GovernorRate unresolved; disabled");
            return 0;
        }

        Logf("[OpenShimNet] governor_patch: version confirmed; watching 0x%08lX coldStart=%u target=%u",
            static_cast<unsigned long>(reinterpret_cast<uintptr_t>(govRate)),
            kGovColdStart,
            govTarget);

        uint32_t bumps = 0;
        uint32_t rescues = 0;
        uint32_t peak = 0;
        uint32_t windowMin = 0xFFFFFFFFu;
        uint32_t windowMax = 0;
        uint32_t windowSamples = 0;
        uint32_t lastObserved = *govRate;
        // The value held before the most recent change, and how long it was held
        // for. The poll runs ~20x faster than the governor adjusts, so comparing
        // against the previous poll alone would see "unchanged" almost every time
        // and lose the arrival that classifies a sentinel read.
        uint32_t previousDistinct = lastObserved;
        uint64_t lastChangeMs = GetTickCount64();
        uint64_t previousHoldMs = 0;
        uint64_t lastRescueMs = 0;
        uint64_t lastObservationLogMs = GetTickCount64();
        InterlockedExchange(&g_GovLastObserved, static_cast<LONG>(lastObserved));
        InterlockedExchange(&g_GovObservationValid, 1);
        InterlockedExchange(&g_GovBumps, 0);
        Logf("[OpenShimNet] governor_patch: initial observed=%u target=%u descentBand=%u descentMs=%u",
            lastObserved,
            govTarget,
            kGovDescentBand,
            kGovDescentMs);

        while (InterlockedCompareExchange(&g_GovStop, 0, 0) == 0)
        {
            govTarget = currentGovTarget();
            const uint64_t nowMs = GetTickCount64();
            const uint32_t observed = *govRate;
            const uint32_t previousPoll = lastObserved;

            if (observed != previousPoll)
            {
                previousDistinct = previousPoll;
                previousHoldMs = nowMs - lastChangeMs;
                lastChangeMs = nowMs;
            }
            if (observed > peak)
                peak = observed;
            if (observed < windowMin)
                windowMin = observed;
            if (observed > windowMax)
                windowMax = observed;
            ++windowSamples;

            // Was the sentinel WRITTEN here (a match start) or WALKED onto (the
            // governor collapsing to its floor mid-match)? `arrivedFrom` is the
            // value immediately before this one: the previous poll if it
            // differed, otherwise the value held before the most recent change,
            // which is what a run of identical polls sitting on the floor sees.
            bool descentArrival = false;
            if (observed == kGovColdStart)
            {
                const uint32_t arrivedFrom = (observed != previousPoll) ? previousPoll : previousDistinct;
                descentArrival = arrivedFrom > kGovColdStart &&
                    (arrivedFrom - kGovColdStart) <= kGovDescentBand &&
                    previousHoldMs <= kGovDescentMs;
            }

            if (observed != previousPoll)
            {
                const char* reason = observed == kGovColdStart
                    ? (descentArrival ? "governor collapsed onto its floor" : "cold-start trigger")
                    : (observed == govTarget ? "target restored" : "game overwrite or clamp");
                static LogRateLimit s_TransitionLog;
                unsigned dropped = 0;
                if (s_TransitionLog.Allow(GetTickCount64(), 10000, dropped))
                    Logf("[OpenShimNet] governor_patch: observed transition %u -> %u reason=%s heldMs=%llu (%u transitions suppressed since last line)",
                        previousPoll,
                        observed,
                        reason,
                        static_cast<unsigned long long>(previousHoldMs),
                        dropped);
                lastObserved = observed;
                InterlockedExchange(&g_GovLastObserved, static_cast<LONG>(observed));
            }

            // A floor rescue still writes the target -- with the game's own floor
            // at 4000 the alternative is a match that spends the rest of its life
            // at 4 kB/s -- but it is rate-limited and counted apart from real
            // match starts, because counting them together is what put 32
            // "matches" into an evening that had three.
            const bool rescueDue = descentArrival &&
                (rescues == 0 || (nowMs - lastRescueMs) >= kGovDescentMs);

            if (observed == kGovColdStart && (!descentArrival || rescueDue))
            {
                *govRate = govTarget;
                const uint32_t readback = *govRate;
                if (descentArrival)
                {
                    ++rescues;
                    lastRescueMs = nowMs;
                }
                else
                {
                    ++bumps;
                    InterlockedExchange(&g_GovBumps, static_cast<LONG>(bumps));
                }
                lastObserved = readback;
                previousDistinct = kGovColdStart;
                previousHoldMs = 0;
                lastChangeMs = nowMs;
                lastObservationLogMs = nowMs;
                InterlockedExchange(&g_GovLastObserved, static_cast<LONG>(readback));
                Logf("[OpenShimNet] governor_patch: applied %s previous=%u requested=%u readback=%u bumps=%u rescues=%u",
                    descentArrival ? "floor-rescue" : "cold-start",
                    observed,
                    govTarget,
                    readback,
                    bumps,
                    rescues);
            }
            else if (nowMs - lastObservationLogMs >= kGovObservationLogMs)
            {
                Logf("[OpenShimNet] governor_trace: observed=%u target=%u windowMin=%u windowMax=%u samples=%u peak=%u bumps=%u rescues=%u",
                    observed,
                    govTarget,
                    windowSamples ? windowMin : 0u,
                    windowMax,
                    windowSamples,
                    peak,
                    bumps,
                    rescues);
                lastObservationLogMs = nowMs;
                windowMin = 0xFFFFFFFFu;
                windowMax = 0;
                windowSamples = 0;
            }

            Sleep(kGovPollMs);
        }

        const LONG finalObserved = InterlockedCompareExchange(&g_GovLastObserved, 0, 0);
        Logf("[OpenShimNet] governor_patch: thread exit bumps=%u rescues=%u peak=%u finalObserved=%ld target=%u",
            bumps,
            rescues,
            peak,
            static_cast<long>(finalObserved),
            govTarget);
        return 0;
    }

    // Re-asserts the [Net] tunables the game parses out of net.ini at every match
    // start. Named for what it now covers: it began as the auto-kick-only patch
    // and the four auto-kick INI keys are unchanged.
    DWORD WINAPI NetGlobalsPatchThread(LPVOID)
    {
        struct Slot
        {
            const NetGlobalDef* def;
            uint32_t want;
            uint32_t* address;
            uint32_t seen;
            bool gated;
            bool vetoed;
        };

        Slot slots[kNgCount] =
        {
            { &kNetGlobals[kNgMinBandwidth], g_Config.netMinBandwidth, nullptr, 0, false, false },
            { &kNetGlobals[kNgMaxBandwidth], g_Config.netMaxBandwidth, nullptr, 0, false, false },
            { &kNetGlobals[kNgUpCount],      g_Config.netUpCount, nullptr, 0, false, false },
            { &kNetGlobals[kNgDownCount],    g_Config.netDownCount, nullptr, 0, false, false },
            { &kNetGlobals[kNgMaxPing],      g_Config.netMaxPing, nullptr, 0, false, false },
            { &kNetGlobals[kNgMaxPingsLost], g_Config.netMaxPingsLost, nullptr, 0, false, false },
            { &kNetGlobals[kNgAutoKickStart], g_Config.autoKickStart, nullptr, 0, false, false },
            { &kNetGlobals[kNgAutoKickPing],  g_Config.autoKickPing, nullptr, 0, false, false },
            { &kNetGlobals[kNgAutoKickLoss],  g_Config.autoKickLoss, nullptr, 0, false, false },
            { &kNetGlobals[kNgAutoKickTime],  g_Config.autoKickTime, nullptr, 0, false, false },
            { &kNetGlobals[kNgLimitLowNPPI],     g_Config.netMinSendIntervalMs, nullptr, 0, false, false },
            { &kNetGlobals[kNgDivisorPing2NPPI], g_Config.netPingDivisor, nullptr, 0, false, false },
            { &kNetGlobals[kNgDivisorMPPI2NPPI], g_Config.netPingDivisor, nullptr, 0, false, false },
        };

        // Never write something the sanity gate would reject on read-back anyway:
        // a configured value outside the plausible range would veto the entry on
        // the very next poll and produce a confusing pair of log lines.
        bool anyWanted = false;
        for (Slot& slot : slots)
        {
            if (slot.want == 0)
                continue;
            if (slot.want < slot.def->plausibleMin || slot.want > slot.def->plausibleMax)
            {
                Logf("[OpenShimNet] net_globals: %s=%u outside the plausible range %u..%u; ignoring",
                    slot.def->name,
                    slot.want,
                    slot.def->plausibleMin,
                    slot.def->plausibleMax);
                slot.want = 0;
                continue;
            }
            anyWanted = true;
        }
        // Automatic NetPingDivisor (key absent): the two divisor slots stay at
        // want=0, so the generic loop below leaves them alone; the auto block
        // at the end of each poll drives them instead.
        const bool divisorAuto = g_Config.netPingDivisorAuto &&
            slots[kNgDivisorPing2NPPI].want == 0 && slots[kNgDivisorMPPI2NPPI].want == 0;
        if (!anyWanted && !divisorAuto)
            return 0;

        Sleep(15000);
        const int matches = CountGovernorSignatureMatches();
        if (matches != 1)
        {
            Logf("[OpenShimNet] net_globals: %d signature matches; disabled", matches);
            return 0;
        }

        for (Slot& slot : slots)
        {
            if (slot.want == 0)
                continue;
            slot.address = reinterpret_cast<uint32_t*>(
                EngineGlobals::NetTunableAddress(slot.def->id));
            if (!slot.address)
            {
                Logf("[OpenShimNet] net_globals: Net::%s unresolved; leaving it alone", slot.def->name);
                slot.want = 0;
            }
        }

        // Auto divisor state. autoRestore holds what the game had in each slot
        // when the auto divisor engaged (stock 3 unless net.ini [Net] set it).
        const NetGlobalDef* const autoDefs[2] =
            { slots[kNgDivisorPing2NPPI].def, slots[kNgDivisorMPPI2NPPI].def };
        uint32_t* autoAddress[2] = {};
        uint32_t autoRestore[2] = {};
        bool autoUsable = false;
        bool autoEngaged = false;
        if (divisorAuto)
        {
            autoUsable = true;
            for (int i = 0; i < 2; ++i)
            {
                autoAddress[i] = reinterpret_cast<uint32_t*>(
                    EngineGlobals::NetTunableAddress(autoDefs[i]->id));
                if (!autoAddress[i])
                    autoUsable = false;
            }
            if (!autoUsable)
                Logf("[OpenShimNet] net_globals: auto NetPingDivisor off; divisor addresses unresolved");
            else
                Logf("[OpenShimNet] net_globals: NetPingDivisor auto (%u while hosting a session where "
                     "every peer runs this OpenShim build, else the game's value)",
                    OsVersionHandshake::kAutoPingDivisor);
        }

        Logf("[OpenShimNet] net_globals: version confirmed; asserting "
            "MinBandwidth=%u MaxBandwidth=%u UpCount=%u DownCount=%u MaxPing=%u MaxPingsLost=%u "
            "AutoKickStart=%u AutoKickPing=%u AutoKickLoss=%u AutoKickTime=%u "
            "LimitLowNPPI=%u DivisorPing2NPPI=%u DivisorMPPI2NPPI=%u (0 = leave alone)",
            slots[kNgMinBandwidth].want,
            slots[kNgMaxBandwidth].want,
            slots[kNgUpCount].want,
            slots[kNgDownCount].want,
            slots[kNgMaxPing].want,
            slots[kNgMaxPingsLost].want,
            slots[kNgAutoKickStart].want,
            slots[kNgAutoKickPing].want,
            slots[kNgAutoKickLoss].want,
            slots[kNgAutoKickTime].want,
            slots[kNgLimitLowNPPI].want,
            slots[kNgDivisorPing2NPPI].want,
            slots[kNgDivisorMPPI2NPPI].want);

        while (InterlockedCompareExchange(&g_AutoKickStop, 0, 0) == 0)
        {
            for (Slot& slot : slots)
            {
                if (slot.want == 0 || slot.vetoed)
                    continue;

                uint32_t* const address = slot.address;
                const uint32_t live = *address;

                if (!slot.gated)
                {
                    // First contact. If the game is not holding a plausible value
                    // for this tunable, the address is not what we think it is on
                    // this build -- refuse to write rather than corrupt whatever
                    // it really is.
                    slot.gated = true;
                    slot.seen = live;
                    if (live < slot.def->plausibleMin || live > slot.def->plausibleMax)
                    {
                        slot.vetoed = true;
                        Logf("[OpenShimNet] net_globals: %s vetoed; 0x%08lX holds %u, outside %u..%u",
                            slot.def->name,
                            static_cast<unsigned long>(reinterpret_cast<uintptr_t>(address)),
                            live,
                            slot.def->plausibleMin,
                            slot.def->plausibleMax);
                        continue;
                    }
                    Logf("[OpenShimNet] net_globals: %s %u -> %u (as found at 0x%08lX)",
                        slot.def->name,
                        live,
                        slot.want,
                        static_cast<unsigned long>(reinterpret_cast<uintptr_t>(address)));
                    if (&slot == &slots[kNgMinBandwidth])
                        g_MinBandwidthFloorApplied.store(slot.want);
                }

                if (live != slot.want)
                    *address = slot.want;
            }

            if (autoUsable)
            {
                const uint32_t autoWant = OsVersionHandshake::AutoPingDivisor(
                    false,
                    OsVersionHandshake::LocalIsSessionHost(),
                    OsVersionHandshake::AllPeersMatchOpenShim());
                if (autoWant && !autoEngaged)
                {
                    // Same first-contact sanity gate as above: refuse to write
                    // when either slot holds an implausible value.
                    const uint32_t live0 = *autoAddress[0];
                    const uint32_t live1 = *autoAddress[1];
                    if (live0 < autoDefs[0]->plausibleMin || live0 > autoDefs[0]->plausibleMax ||
                        live1 < autoDefs[1]->plausibleMin || live1 > autoDefs[1]->plausibleMax)
                    {
                        autoUsable = false;
                        Logf("[OpenShimNet] net_globals: auto NetPingDivisor vetoed; %s=%u %s=%u",
                            autoDefs[0]->name, live0, autoDefs[1]->name, live1);
                    }
                    else
                    {
                        autoRestore[0] = live0;
                        autoRestore[1] = live1;
                        autoEngaged = true;
                        Logf("[OpenShimNet] net_globals: hosting with all peers on this OpenShim build; "
                             "auto NetPingDivisor %s %u -> %u, %s %u -> %u",
                            autoDefs[0]->name, live0, autoWant, autoDefs[1]->name, live1, autoWant);
                    }
                }
                else if (!autoWant && autoEngaged)
                {
                    autoEngaged = false;
                    for (int i = 0; i < 2; ++i)
                        *autoAddress[i] = autoRestore[i];
                    Logf("[OpenShimNet] net_globals: peer match or host role lost; "
                         "auto NetPingDivisor restored %s=%u %s=%u",
                        autoDefs[0]->name, autoRestore[0], autoDefs[1]->name, autoRestore[1]);
                }
                if (autoEngaged)
                {
                    for (int i = 0; i < 2; ++i)
                    {
                        if (*autoAddress[i] != autoWant)
                            *autoAddress[i] = autoWant;
                    }
                }
            }
            Sleep(kGovPollMs);
        }

        Logf("[OpenShimNet] net_globals: stopping");
        return 0;
    }

    bool ProcessReceivedDatagram(
        SOCKET s,
        LPWSABUF buffers,
        DWORD bufferCount,
        LPDWORD bytesRecv,
        LPDWORD flags,
        sockaddr* from,
        LPINT fromLen,
        const sockaddr_in& packetSource,
        const uint8_t* packetData,
        uint32_t packetLength,
        ReorderDelivery& outDelivery)
    {
        outDelivery = ReorderDelivery{};

        // A datagram that is not a reliable BZRNet data packet, or that is
        // larger than a reorder slot, is handed over at once in arrival order.
        // Oversized datagrams used to be cut to the slot size; they are now
        // never buffered, so nothing is truncated on the game's behalf.
        const NetReorder::Admission admission = NetReorder::ClassifyTransportDatagram(
            packetSource.sin_family == AF_INET,
            packetData,
            packetLength,
            kReorderMaxPacketBytes);
        if (admission != NetReorder::Admission::Reorder)
        {
            outDelivery = CopyPacketToCaller(buffers, bufferCount, bytesRecv, flags, from, fromLen, packetData, packetLength, packetSource);
            LogReorderf("[OpenShimNet] sid=%u reorder bypass immediate sock=0x%08X peer=%s family=%d bytes=%u reason=%s",
                GetSocketId(s),
                static_cast<unsigned>(s),
                FormatIpv4Peer(packetSource).c_str(),
                static_cast<int>(packetSource.sin_family),
                packetLength,
                NetReorder::AdmissionReason(admission));
            return true;
        }

        const uint32_t sequence = NetReorder::ReadTransportSequence(packetData);

        AcquireSRWLockExclusive(&g_ReorderLock);
        PeerBuf* peer = FindOrCreatePeerBufLocked(s, packetSource);
        bool buffered = false;
        if (peer)
        {
            const uint64_t arrivalMs = GetTickCount64();
            AdaptReorderWindowOnArrival(*peer, sequence, arrivalMs);
            buffered = InsertPacketLocked(*peer, sequence, arrivalMs, packetSource, packetData, packetLength);
        }
        ReleaseSRWLockExclusive(&g_ReorderLock);

        if (buffered)
            return false;

        outDelivery = CopyPacketToCaller(buffers, bufferCount, bytesRecv, flags, from, fromLen, packetData, packetLength, packetSource);
        LogReorderf("[OpenShimNet] sid=%u reorder fallback immediate sock=0x%08X peer=%s seq=%u bytes=%u reason=%s",
            GetSocketId(s),
            static_cast<unsigned>(s),
            FormatIpv4Peer(packetSource).c_str(),
            sequence,
            packetLength,
            peer ? "slot_rejected" : "peer_table_full");
        return true;
    }

    void SetSocketIntOption(SOCKET s, int level, int optName, int value, const char* optLabel)
    {
        const int current = QuerySocketInt(s, level, optName);
        if (current >= value)
            return;

        const int rc = g_RealSetSockOpt(s, level, optName, reinterpret_cast<const char*>(&value), sizeof(value));
        if (rc == 0)
        {
            const int readback = QuerySocketInt(s, level, optName);
            Logf("[OpenShimNet] Socket 0x%08X %s %d -> %d", static_cast<unsigned>(s), optLabel, current, readback);
            return;
        }

        const int err = g_RealWSAGetLastError ? g_RealWSAGetLastError() : 0;
        Logf("[OpenShimNet] Failed to set %s on socket 0x%08X (err=%d)", optLabel, static_cast<unsigned>(s), err);
        if (g_RealWSASetLastError)
            g_RealWSASetLastError(err);
    }

    int ConfiguredSocketBufferFloor(int level, int optName)
    {
        if (!g_Config.applySocketBuffers || level != SOL_SOCKET)
            return 0;

        if (optName == SO_SNDBUF)
            return static_cast<int>(g_Config.sendBufferSize);
        if (optName == SO_RCVBUF)
            return static_cast<int>(g_Config.recvBufferSize);
        return 0;
    }

    int ReassertSocketBufferFloor(SOCKET s, int level, int optName, int requested, int readback)
    {
        const int floor = ConfiguredSocketBufferFloor(level, optName);
        if (floor <= 0)
            return readback;

        const bool belowFloor = (readback >= 0 && readback < floor) ||
            (requested > 0 && requested < floor);
        if (!belowFloor)
            return readback;

        const int savedErr = g_RealWSAGetLastError ? g_RealWSAGetLastError() : 0;
        SetSocketIntOption(s, level, optName, floor, SockOptName(level, optName));
        const int finalReadback = QuerySocketInt(s, level, optName);
        Logf("[OpenShimNet] sid=%u reasserted %s floor on sock=0x%08X requested=%d initialReadback=%d floor=%d finalReadback=%d",
            GetSocketId(s),
            SockOptName(level, optName),
            static_cast<unsigned>(s),
            requested,
            readback,
            floor,
            finalReadback);
        if (g_RealWSASetLastError)
            g_RealWSASetLastError(savedErr);
        return finalReadback;
    }

    int ApplyDscpToSocket(SOCKET s)
    {
        if (g_Config.dscp == 0 || !g_RealSetSockOpt || !IsUdpSocket(s))
            return 0;

        const int tos = static_cast<int>((g_Config.dscp & 0x3Fu) << 2);
        const int rc = g_RealSetSockOpt(s, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        Logf("[OpenShimNet] sid=%u DSCP=%u IP_TOS=%d sock=0x%08X rc=%d err=%d",
            GetSocketId(s),
            g_Config.dscp,
            tos,
            static_cast<unsigned>(s),
            rc,
            err);
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    void MaybeDisableUdpConnReset(SOCKET s, const SocketState& state)
    {
        if (!g_Config.disableUdpConnReset)
            return;

        const bool isUdp = (state.type == SOCK_DGRAM) || (state.protocol == IPPROTO_UDP);
        if (!isUdp || state.af != AF_INET)
            return;

        BOOL newBehavior = FALSE;
        DWORD bytesReturned = 0;
        const int rc = g_RealWSAIoctl(
            s,
            kSioUdpConnReset,
            &newBehavior,
            sizeof(newBehavior),
            nullptr,
            0,
            &bytesReturned,
            nullptr,
            nullptr);

        if (rc == 0)
            Logf("[OpenShimNet] Disabled SIO_UDP_CONNRESET on socket 0x%08X", static_cast<unsigned>(s));
    }

    void EnsureSocketOptions(SOCKET s)
    {
        if (!g_Config.enabled)
            return;

        SocketState state = {};
        if (LookupSocket(s, state) && state.optimized)
            return;

        if (!LookupSocket(s, state))
        {
            state.type = QuerySocketInt(s, SOL_SOCKET, SO_TYPE);
            RememberSocket(s, AF_UNSPEC, state.type, 0);
        }

        if (g_Config.applySocketBuffers)
        {
            SetSocketIntOption(s, SOL_SOCKET, SO_SNDBUF, static_cast<int>(g_Config.sendBufferSize), "SO_SNDBUF");
            SetSocketIntOption(s, SOL_SOCKET, SO_RCVBUF, static_cast<int>(g_Config.recvBufferSize), "SO_RCVBUF");
        }

        if ((state.type == SOCK_DGRAM || state.protocol == IPPROTO_UDP) && state.af == AF_INET)
            ApplyDscpToSocket(s);

        if ((state.type == SOCK_STREAM || state.protocol == IPPROTO_TCP) && g_Config.tcpNoDelay)
            SetSocketIntOption(s, IPPROTO_TCP, TCP_NODELAY, 1, "TCP_NODELAY");

        if ((state.type == SOCK_STREAM || state.protocol == IPPROTO_TCP) && g_Config.keepAlive)
            SetSocketIntOption(s, SOL_SOCKET, SO_KEEPALIVE, 1, "SO_KEEPALIVE");

        MaybeDisableUdpConnReset(s, state);
        RefreshSocketAddresses(s);
        MarkSocketOptimized(s);
    }

    void LogSocketError(const char* api, SOCKET s, int rc, int SocketState::*lastErrorField)
    {
        if (rc != SOCKET_ERROR || !g_Config.logSocketErrors || !g_RealWSAGetLastError)
            return;

        const int err = g_RealWSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSA_IO_PENDING || err == ERROR_IO_PENDING)
            return;

        bool shouldLog = true;

        AcquireSRWLockExclusive(&g_SocketLock);
        SocketState& state = g_Sockets[s];
        // RecycleBzrNetWebSocket() intentionally calls shutdown(SD_BOTH) on
        // the BZRNet socket so Boost.Asio closes it cleanly; WSAESHUTDOWN on
        // that socket is the expected recycle signal, not an error.
        if (state.recycled && err == WSAESHUTDOWN)
            shouldLog = false;
        else if (state.*lastErrorField == err)
            shouldLog = false;
        else
            state.*lastErrorField = err;
        ReleaseSRWLockExclusive(&g_SocketLock);

        if (shouldLog)
            Logf("[OpenShimNet] sid=%u %s failed on socket 0x%08X (err=%d)",
                GetSocketId(s),
                api,
                static_cast<unsigned>(s),
                err);

        if (g_RealWSASetLastError)
            g_RealWSASetLastError(err);
    }

    // The host the client connects to without an override: the /bzrserver=
    // launch switch if present, else the official host.
    struct LaunchServer
    {
        std::string host;
        unsigned port = MatchmakingServer::kPort;  // the service the game resolves it on
    };

    const LaunchServer& GetLaunchServerCached()
    {
        static const LaunchServer launchServerCache = []
        {
            LaunchServer server;
            if (!MatchmakingServer::ExtractLaunchServer(GetCommandLineW(), server.host, server.port))
            {
                server.host = MatchmakingServer::kRebellionHost;
                server.port = MatchmakingServer::kPort;
            }
            return server;
        }();
        return launchServerCache;
    }

    const std::string& GetLaunchServerHostCached()
    {
        return GetLaunchServerCached().host;
    }

    bool CopyServerOverrideHost(std::string& out)
    {
        AcquireSRWLockShared(&g_ServerOverrideLock);
        out = g_ServerOverrideHost;
        ReleaseSRWLockShared(&g_ServerOverrideLock);
        return !out.empty();
    }

    // Seeds the override from the saved [Network] Server / CustomServer so the
    // first connection (and invites) already use the saved choice. A
    // /bzrserver= launch switch is a one-session choice and wins: the saved
    // selection is left unapplied (and unchanged) for that session, except a
    // saved LAN entry for the same host, which still selects no-auth LAN.
    void LoadSavedServerOverride()
    {
        std::string modeText;
        std::string customText;
        TryGetUserConfigString("Network", "Server", modeText);
        TryGetUserConfigString("Network", "CustomServer", customText);

        MatchmakingServer::Mode mode = MatchmakingServer::Mode::None;
        if (!MatchmakingServer::ParseMode(modeText, mode))
        {
            Logf("[OpenShimNet] Ignoring [Network] Server=%s (expected Rebellion, Custom, Local or LAN)",
                modeText.c_str());
            return;
        }
        const std::string host = MatchmakingServer::ResolveSavedHost(mode, customText);  // host[:port]
        if ((mode == MatchmakingServer::Mode::Custom || mode == MatchmakingServer::Mode::Lan) && host.empty())
        {
            Logf("[OpenShimNet] [Network] Server=Custom ignored: CustomServer is empty or invalid");
            return;
        }
        if (host.empty())
            return;
        std::string launchHost;
        if (MatchmakingServer::ExtractLaunchHost(GetCommandLineW(), launchHost) &&
            !(mode == MatchmakingServer::Mode::Lan && MatchmakingServer::EqualsNoCase(host, launchHost)))
        {
            Logf("[OpenShimNet] /bzrserver=%s given: saved [Network] Server not applied this session",
                launchHost.c_str());
            return;
        }
        AcquireSRWLockExclusive(&g_ServerOverrideLock);
        g_ServerOverrideHost = host;
        g_OverrideAllowOfficialFallback.store(mode != MatchmakingServer::Mode::Lan);
        ReleaseSRWLockExclusive(&g_ServerOverrideLock);
        LanNoAuth::SelectEndpoint(host.c_str(),mode == MatchmakingServer::Mode::Lan);
        Logf("[OpenShimNet] Saved server selection: %s -> %s",
            MatchmakingServer::ModeName(mode), host.c_str());
    }

    // ---- Platform-ticket withholding ----------------------------------------
    //
    // The Authorization message carries the Steam/GOG app ticket. It must only
    // ever reach the official host. A socket withholds when its connected peer
    // (port 1337, or a selected server's port) is an address a BZRNet lookup
    // resolved from a NON-official host
    // (test redirect, saved server selection, or /bzrserver=). Each outbound call
    // is then scrubbed by ScrubWebSocketTicketsPerCall (frame-aligned, in place)
    // before it reaches ws2_32, and fails closed when it cannot be. Traffic to
    // the official host is never inspected or altered. Independent of
    // RelayCapture.

    struct WithholdSocket
    {
        std::string key;        // peer the socket was last armed for (log-once only)
        bool abortLogged = false;
    };

    SRWLOCK g_WithholdLock = SRWLOCK_INIT;
    std::unordered_set<std::string> g_WithholdAddresses;   // resolved from non-official hosts
    std::unordered_set<std::string> g_OfficialAddresses;   // resolved from the official host
    std::unordered_map<SOCKET, WithholdSocket> g_WithholdSockets;
    std::atomic<int> g_WithholdAddressCount{ 0 };   // non-official addresses known

    // Address-family-normalised key; IPv4-mapped IPv6 collapses to IPv4.
    bool MakeAddressKey(const sockaddr* addr, int addrLen, std::string& key)
    {
        if (!addr)
            return false;
        if (addr->sa_family == AF_INET && addrLen >= static_cast<int>(sizeof(sockaddr_in)))
        {
            key.assign("4");
            key.append(reinterpret_cast<const char*>(&reinterpret_cast<const sockaddr_in*>(addr)->sin_addr), 4);
            return true;
        }
        if (addr->sa_family == AF_INET6 && addrLen >= static_cast<int>(sizeof(sockaddr_in6)))
        {
            const uint8_t* b = reinterpret_cast<const sockaddr_in6*>(addr)->sin6_addr.s6_addr;
            static const uint8_t mappedPrefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
            if (std::memcmp(b, mappedPrefix, sizeof(mappedPrefix)) == 0)
            {
                key.assign("4");
                key.append(reinterpret_cast<const char*>(b + 12), 4);
            }
            else
            {
                key.assign("6");
                key.append(reinterpret_cast<const char*>(b), 16);
            }
            return true;
        }
        return false;
    }

    // A lookup for the endpoint the game itself would use, judged on the
    // original (pre-override) name AND service: the official host on 1337, or
    // the /bzrserver= host on its URL port. Another service on the same host
    // is not ours: GOG Galaxy resolves its peer as 127.0.0.1:9977, which
    // matched by host alone under /bzrserver=ws://127.0.0.1 and got its port
    // selected, its socket ticket-withheld and closed (preinit hang).
    bool IsBzrNetLookup(PCSTR nodeName, PCSTR serviceName)
    {
        const LaunchServer& launch = GetLaunchServerCached();
        return MatchmakingServer::IsGameServerLookup(
            nodeName, serviceName, kBzrNetMatchmakingHost, launch.host, launch.port);
    }

    // Host-only match (official or /bzrserver= host, any service). Used only
    // to record withhold addresses: withholding also needs a BZRNet port
    // (1337 or a selected one), so recording Galaxy's 127.0.0.1 is harmless,
    // while a launch URL whose port no lookup matches still fails closed.
    bool IsBzrNetLookupHost(PCSTR nodeName)
    {
        return nodeName &&
               (MatchmakingServer::EqualsNoCase(nodeName, kBzrNetMatchmakingHost) ||
                MatchmakingServer::EqualsNoCase(nodeName, GetLaunchServerHostCached()));
    }

    // Called with the result of a lookup of the official or launch host, or
    // of any tunnelled lookup. `effectiveHost` is the name actually resolved
    // after any override.
    void RecordLookupAddresses(PCSTR nodeName, PCSTR effectiveHost, const ADDRINFOA* result, bool tunnelled)
    {
        if (!effectiveHost || !result || !(tunnelled || IsBzrNetLookupHost(nodeName)))
            return;

        const bool official = MatchmakingServer::EqualsNoCase(effectiveHost, kBzrNetMatchmakingHost);
        AcquireSRWLockExclusive(&g_WithholdLock);
        for (const ADDRINFOA* ai = result; ai; ai = ai->ai_next)
        {
            std::string key;
            if (ai->ai_addr && MakeAddressKey(ai->ai_addr, static_cast<int>(ai->ai_addrlen), key))
                (official ? g_OfficialAddresses : g_WithholdAddresses).insert(key);
        }
        g_WithholdAddressCount.store(static_cast<int>(g_WithholdAddresses.size()));
        ReleaseSRWLockExclusive(&g_WithholdLock);
    }

    // True for an address any BZRNet-endpoint lookup resolved (official or not).
    bool IsRecordedLookupAddress(const sockaddr* addr, int addrLen)
    {
        std::string key;
        if (!MakeAddressKey(addr, addrLen, key))
            return false;
        AcquireSRWLockShared(&g_WithholdLock);
        const bool recorded = g_WithholdAddresses.count(key) || g_OfficialAddresses.count(key);
        ReleaseSRWLockShared(&g_WithholdLock);
        return recorded;
    }

    // The verdict is NOT cached per socket: handle values are reused, and the
    // game's IOCP library closes its sockets through imports we do not patch,
    // so a cached "clear" (or "withhold") could outlive the socket it described.
    // It is recomputed from the live peer address, which costs nothing unless a
    // non-official address has been resolved (g_WithholdAddressCount > 0).
    bool WithholdAddressMatch(const sockaddr* addr, int addrLen, std::string* keyOut = nullptr)
    {
        uint16_t port = 0;
        std::string key;
        if (!TryGetSockaddrPort(addr, addrLen, &port) || !IsBzrNetWebSocketPort(port) ||
            !MakeAddressKey(addr, addrLen, key))
            return false;

        AcquireSRWLockShared(&g_WithholdLock);
        const bool match = g_WithholdAddresses.count(key) && !g_OfficialAddresses.count(key);
        ReleaseSRWLockShared(&g_WithholdLock);
        if (match && keyOut)
            *keyOut = key;
        return match;
    }

    // Log-once bookkeeping per socket handle (re-armed if the peer changes).
    void NoteWithholdArmed(SOCKET s, const std::string& key, const char* how, const sockaddr* peer, int peerLen)
    {
        g_OverrideReached.store(true);
        bool log = false;
        AcquireSRWLockExclusive(&g_WithholdLock);
        WithholdSocket& entry = g_WithholdSockets[s];
        if (entry.key != key)
        {
            entry.key = key;
            entry.abortLogged = false;
            log = true;
        }
        ReleaseSRWLockExclusive(&g_WithholdLock);
        if (log)
            Logf("[OpenShimNet] sid=%u ticket withholding armed (%s, peer %s)",
                GetSocketId(s), how, FormatSockaddr(peer, peerLen).c_str());
    }

    void TagWithholdSocketIfNeeded(SOCKET s, const sockaddr* name, int namelen)
    {
        if (g_WithholdAddressCount.load() == 0)
            return;
        std::string key;
        if (!WithholdAddressMatch(name, namelen, &key))
            return;
        AcquireSRWLockShared(&g_SocketLock);
        const auto sit = g_Sockets.find(s);
        const bool stream = sit != g_Sockets.end() && sit->second.type == SOCK_STREAM;
        ReleaseSRWLockShared(&g_SocketLock);
        if (stream)
            NoteWithholdArmed(s, key, "connect", name, namelen);
    }

    void ForgetWithholdSocket(SOCKET s)
    {
        AcquireSRWLockExclusive(&g_WithholdLock);
        g_WithholdSockets.erase(s);
        ReleaseSRWLockExclusive(&g_WithholdLock);
    }

    // True when `s` is a connected TCP socket whose peer is a non-official
    // BZRNet ws endpoint. Covers sockets created and connected outside our
    // socket()/connect() hooks (IOCP/ConnectEx), which is the game's ws socket.
    bool ShouldWithholdSocket(SOCKET s)
    {
        if (g_WithholdAddressCount.load() == 0 || !g_RealGetPeerName)
            return false;

        int type = 0;
        int typeLen = static_cast<int>(sizeof(type));
        if (::getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &typeLen) == 0 &&
            type != SOCK_STREAM)
            return false;

        sockaddr_storage peer = {};
        int peerLen = static_cast<int>(sizeof(peer));
        if (g_RealGetPeerName(s, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0)
            return false;

        std::string key;
        if (!WithholdAddressMatch(reinterpret_cast<const sockaddr*>(&peer), peerLen, &key))
            return false;
        NoteWithholdArmed(s, key, "lazy", reinterpret_cast<const sockaddr*>(&peer), peerLen);
        return true;
    }

    // Scrubs one outbound call on a withholding socket in place. Rejected = the
    // caller must not send and should fail with WSAECONNABORTED.
    WebSocketScrubStatus ScrubTaggedCall(SOCKET s, const ByteSpan* spans, size_t count)
    {
        std::vector<WebSocketTicketRewrite> rewrites;
        const char* reason = nullptr;
        const WebSocketScrubStatus status = ScrubWebSocketTicketsPerCall(spans, count, rewrites, &reason);

        bool logAbort = false;
        if (status == WebSocketScrubStatus::Rejected)
        {
            AcquireSRWLockExclusive(&g_WithholdLock);
            WithholdSocket& entry = g_WithholdSockets[s];
            logAbort = !entry.abortLogged;
            entry.abortLogged = true;
            ReleaseSRWLockExclusive(&g_WithholdLock);
        }

        const uint32_t sid = GetSocketId(s);
        for (const WebSocketTicketRewrite& r : rewrites)
            Logf("[OpenShimNet] ticket_withheld sid=%u key=%s length=%zu", sid, r.key, r.length);
        if (logAbort)
            Logf("[OpenShimNet] sid=%u ticket withholding refused a send: %s",
                sid, reason ? reason : "unknown");
        return status;
    }

    // 1 = written, 0 = stored value is not the stock 30 s, -1 = fault. Kept
    // free of C++ objects for __try.
    int WriteReconnectDelay(uint32_t init, int seconds, LONGLONG& stock)
    {
        __try
        {
            auto* const duration = *reinterpret_cast<volatile LONGLONG**>(init + 6);
            stock = *duration;
            LONGLONG unitsPerSecond = 0;
            if (stock == 30LL * 1000000LL)
                unitsPerSecond = 1000000LL;          // microsecond ticks (boost default)
            else if (stock == 30LL * 1000000000LL)
                unitsPerSecond = 1000000000LL;       // nanosecond ticks
            if (unitsPerSecond == 0)
                return 0;
            InterlockedExchange64(duration, seconds * unitsPerSecond);
            return 1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }

    // The engine waits DAT_0260b0a0 between BZRNet connect retries: a boost
    // time_duration static-initialised to 30 s by FUN_0040f310 (push 0x1E;
    // mov ecx,0x0260B0A0; call). After a failed connect, a server switch or a
    // retry on the multiplayer setup screen waits that long, so
    // [Network] ReconnectDelaySeconds (default 5, 0 = stock) shortens it. Runs
    // at the first BZRNet lookup, after static init and before any retry is
    // armed. Fails closed unless the initialiser bytes and the stored 30 s match.
    void ApplyReconnectDelayOnce()
    {
        static std::atomic<bool> s_done{ false };
        if (s_done.exchange(true))
            return;

        int seconds = 5;
        std::string text;
        if (TryGetUserConfigString("Network", "ReconnectDelaySeconds", text) && !text.empty())
            seconds = std::atoi(text.c_str());
        if (seconds <= 0 || seconds >= 30)
        {
            Logf("[OpenShimNet] BZRNet reconnect delay left at stock 30 s");
            return;
        }

        uint32_t init = 0;
        if (HookEngine::ResolveEngineAddress("BzrNetRetryDelayInit", init) !=
            HookEngine::EngineAddressStatus::Bound)
        {
            Logf("[OpenShimNet] BZRNet reconnect delay: initialiser not bound; left at stock");
            return;
        }

        LONGLONG stock = 0;
        switch (WriteReconnectDelay(init, seconds, stock))
        {
        case 1:
            Logf("[OpenShimNet] BZRNet reconnect delay 30 s -> %d s", seconds);
            break;
        case 0:
            Logf("[OpenShimNet] BZRNet reconnect delay: unexpected stored value %lld; left at stock",
                static_cast<long long>(stock));
            break;
        default:
            Logf("[OpenShimNet] BZRNet reconnect delay: read faulted; left at stock");
            break;
        }
    }

    // The BZRNet endpoint the latest lookup resolved (after any override), for
    // the community identity key. Empty until the first BZRNet lookup.
    SRWLOCK g_EffectiveEndpointLock = SRWLOCK_INIT;
    std::string g_EffectiveEndpoint;
    bool g_EffectiveEndpointOfficial = false;

    bool EqualsHostNoCase(std::string host, const char* other)
    {
        while (!host.empty() && host.back() == '.')
            host.pop_back();
        return MatchmakingServer::EqualsNoCase(host, other);
    }

    // Official unless proven otherwise: the official name (any trailing dot),
    // the test redirect of it, or any address an official lookup resolved.
    // A failed lookup clears the endpoint, so no key goes out on stale state.
    void RecordEffectiveEndpoint(PCSTR nodeName, PCSTR resolvedNode, PCSTR resolvedService, const ADDRINFOA* result)
    {
        std::string endpoint;
        bool official = true;
        if (result && resolvedNode && *resolvedNode)
        {
            unsigned port = MatchmakingServer::kPort;
            std::string scratch;
            if (!resolvedService ||
                !MatchmakingServer::SplitServer(std::string("x:") + resolvedService, scratch, port))
                port = MatchmakingServer::kPort;
            const std::string host(resolvedNode);
            const bool ipv6 = host.find(':') != std::string::npos && host.front() != '[';
            endpoint = (ipv6 ? "[" + host + "]" : host) + ":" + std::to_string(port);

            official = EqualsHostNoCase(host, kBzrNetMatchmakingHost) ||
                       (!SocketTunnel::Requested() && !g_Config.matchmakingRedirectAddress.empty() &&
                        EqualsHostNoCase(nodeName ? nodeName : "", kBzrNetMatchmakingHost));
            AcquireSRWLockShared(&g_WithholdLock);
            for (const ADDRINFOA* ai = result; ai && !official; ai = ai->ai_next)
            {
                std::string key;
                if (ai->ai_addr && MakeAddressKey(ai->ai_addr, static_cast<int>(ai->ai_addrlen), key))
                    official = g_OfficialAddresses.count(key) != 0;
            }
            ReleaseSRWLockShared(&g_WithholdLock);
        }
        if (result && SocketTunnel::Requested())
        {
            // Separate tunnel hosts must not receive the same per-server key
            // merely because their physical local endpoint is 127.0.0.1.
            endpoint = SocketTunnel::CommunityEndpoint();
            official = endpoint.empty();
        }
        AcquireSRWLockExclusive(&g_EffectiveEndpointLock);
        g_EffectiveEndpoint = endpoint;
        g_EffectiveEndpointOfficial = official;
        ReleaseSRWLockExclusive(&g_EffectiveEndpointLock);
    }

    static_assert(DnsFamilyPolicy::kAfUnspec == AF_UNSPEC, "AF_UNSPEC mirror");
    static_assert(DnsFamilyPolicy::kAfInet == AF_INET, "AF_INET mirror");
    static_assert(DnsFamilyPolicy::kEaiNoName == EAI_NONAME, "EAI_NONAME mirror");
    static_assert(DnsFamilyPolicy::kEaiNoName == WSAHOST_NOT_FOUND, "WSAHOST_NOT_FOUND mirror");
    static_assert(DnsFamilyPolicy::kEaiNoData == WSANO_DATA, "WSANO_DATA mirror");

    // Change-only budget for the per-lookup [OpenShimNet] lookup line.
    SRWLOCK g_LookupLogLock = SRWLOCK_INIT;
    DnsFamilyPolicy::LookupLogBudget g_LookupLogBudget;
    std::string g_LastLookupVerdict;   // under g_LookupLogLock
    unsigned g_LookupVerdictLines = 0; // under g_LookupLogLock
    constexpr unsigned kMaxLookupVerdictLines = 32;

    // Change-only decision line for lookups of the official or launch host:
    // which (host, service) pairs count as the game's own BZRNet lookup.
    void LogBzrNetLookupVerdict(PCSTR nodeName, PCSTR serviceName, bool bzrNet)
    {
        std::string verdict(nodeName ? nodeName : "-");
        verdict += ':';
        verdict += serviceName ? serviceName : "-";
        verdict += bzrNet ? " yes" : " no";
        AcquireSRWLockExclusive(&g_LookupLogLock);
        const bool changed = verdict != g_LastLookupVerdict &&
                             g_LookupVerdictLines <= kMaxLookupVerdictLines;
        unsigned line = 0;
        if (changed)
        {
            g_LastLookupVerdict = verdict;
            line = ++g_LookupVerdictLines;
        }
        ReleaseSRWLockExclusive(&g_LookupLogLock);
        if (changed && line > kMaxLookupVerdictLines)
            Logf("[OpenShimNet] lookup verdict lines capped at %u; further changes not logged",
                kMaxLookupVerdictLines);
        else if (changed)
            Logf("[OpenShimNet] lookup %s:%s bzrnet=%s (launch server %s:%u)",
                nodeName ? nodeName : "-",
                serviceName ? serviceName : "-",
                bzrNet ? "yes" : "no",
                GetLaunchServerHostCached().c_str(),
                GetLaunchServerCached().port);
    }

    INT WSAAPI Hook_getaddrinfo(
        PCSTR nodeName,
        PCSTR serviceName,
        const ADDRINFOA* hints,
        PADDRINFOA* result)
    {
        PCSTR resolvedNode = nodeName;
        PCSTR resolvedService = serviceName;
        std::string overrideServer;
        std::string overrideHost;
        unsigned overridePort = MatchmakingServer::kPort;
        char overridePortText[8] = {};
        // Judged on the caller's own name and service, before any override.
        const bool bzrNetLookup = IsBzrNetLookup(nodeName, serviceName);
        const bool officialName = nodeName && MatchmakingServer::EqualsNoCase(nodeName, kBzrNetMatchmakingHost);
        if (nodeName && (officialName || MatchmakingServer::EqualsNoCase(nodeName, GetLaunchServerHostCached())))
            LogBzrNetLookupVerdict(nodeName, serviceName, bzrNetLookup);
        if (bzrNetLookup)
            ApplyReconnectDelayOnce();
        // The tunnel keeps failing closed for any lookup of the official name.
        bool tunnelled = false;
        if (nodeName && SocketTunnel::Requested() && (bzrNetLookup || officialName))
        {
            tunnelled = true;
            // Wins over environment/test redirects, saved server choices and
            // /bzrserver=. Bind/route qualification failure never reaches an
            // unrelated local service or falls back to official matchmaking.
            if (!SocketTunnel::WaitReady() || !EnsureBzrNetTunnelRelay())
            {
                if (result) *result = nullptr;
                return EAI_FAIL;
            }
            resolvedNode = "127.0.0.1";
            resolvedService = "1337";
        }
        else if (nodeName &&
            !g_Config.matchmakingRedirectAddress.empty() &&
            _stricmp(nodeName, kBzrNetMatchmakingHost) == 0)
        {
            // The test redirect is a fail-closed guard and always wins.
            resolvedNode = g_Config.matchmakingRedirectAddress.c_str();
            Logf("[OpenShimNet] Redirecting BZRNet lookup %s -> %s",
                nodeName,
                resolvedNode);
        }
        else if (bzrNetLookup &&
                 g_Config.matchmakingRedirectAddress.empty() &&
                 MatchmakingServer::EqualsNoCase(nodeName, GetLaunchServerHostCached()) &&
                 CopyServerOverrideHost(overrideServer) &&
                 MatchmakingServer::SplitServer(overrideServer, overrideHost, overridePort))
        {
            const bool custom =
                !MatchmakingServer::EqualsNoCase(overrideHost, kBzrNetMatchmakingHost) &&
                !MatchmakingServer::EqualsNoCase(overrideHost, GetLaunchServerHostCached());
            if (custom && g_OverrideAllowOfficialFallback.load() &&
                g_OverrideAttemptPending.load() && !g_OverrideReached.load())
            {
                SetMatchmakingServerOverride(nullptr);
                Logf("[OpenShimNet] Custom server %s did not answer; using %s for this session "
                     "(saved choice kept; pick it again on the multiplayer screen to retry)",
                    overrideHost.c_str(),
                    nodeName);
            }
            else
            {
                if (custom)
                {
                    g_OverrideReached.store(false);
                    g_OverrideAttemptPending.store(true);
                }
                resolvedNode = overrideHost.c_str();
                // asio resolves (host, URL port). Swapping the port here moves the
                // websocket; the game then probes UDP on the connected port + 1.
                // A service other than the official port is the user's own
                // /bzrserver= port and is left alone.
                if (overridePort != MatchmakingServer::kPort &&
                    (!serviceName || std::strcmp(serviceName, "1337") == 0))
                {
                    std::snprintf(overridePortText, sizeof(overridePortText), "%u", overridePort);
                    resolvedService = overridePortText;
                }
                Logf("[OpenShimNet] Redirecting BZRNet lookup %s:%s -> %s:%s (server selection)",
                    nodeName,
                    serviceName ? serviceName : "-",
                    resolvedNode,
                    resolvedService ? resolvedService : "-");
            }
        }

        // Whatever port the websocket ends up on (a selected one, or a
        // /bzrserver= one), ticket withholding and the recycle must know it.
        unsigned lookupPort = 0;
        std::string scratchHost;
        if (bzrNetLookup && resolvedService &&
            MatchmakingServer::SplitServer(std::string("x:") + resolvedService, scratchHost, lookupPort) &&
            lookupPort != MatchmakingServer::kPort)
        {
            g_SelectedWebSocketPort.store(static_cast<uint16_t>(lookupPort), std::memory_order_relaxed);
        }

        // [Network] ForceIPv4Matchmaking. asio asks for AF_UNSPEC with
        // AI_ADDRCONFIG under a hard 5 s resolve timer (GOG 0x006D057F); with
        // IPv6 on, a stalled AAAA query fails every attempt, and the host has
        // only an A record. A BZRNet lookup that would ask for AF_UNSPEC asks
        // for AF_INET instead, and falls back once to the caller's hints when
        // that finds nothing.
        // No freeaddrinfo means no safe fallback, so no force either.
        const bool forceIPv4 = g_RealFreeAddrInfoA != nullptr && DnsFamilyPolicy::ShouldForceIPv4(
            g_Config.forceIPv4Matchmaking,
            bzrNetLookup,
            !hints || hints->ai_family == AF_UNSPEC,
            DnsFamilyPolicy::IsIPv6Literal(resolvedNode));
        ADDRINFOA ipv4Hints = {};
        if (hints)
            ipv4Hints = *hints;
        ipv4Hints.ai_family = AF_INET;

        const auto callReal = [&](const ADDRINFOA* lookupHints) -> INT
        {
            const uint32_t stallMs = g_Config.testDnsStallMs;
            if (DnsFamilyPolicy::TestStallApplies(stallMs, bzrNetLookup,
                    lookupHints ? lookupHints->ai_family : AF_UNSPEC))
                Sleep(stallMs);
            return g_RealGetAddrInfoA(resolvedNode, resolvedService, lookupHints, result);
        };

        const ULONGLONG lookupStart = GetTickCount64();
        INT rc = callReal(forceIPv4 ? &ipv4Hints : hints);
        bool fallback = false;
        if (forceIPv4 && result)
        {
            unsigned count = 0;
            if (rc == 0)
            {
                for (const ADDRINFOA* ai = *result; ai; ai = ai->ai_next)
                    ++count;
            }
            if (DnsFamilyPolicy::ShouldRetryWithOriginal(rc, count))
            {
                if (rc == 0 && *result)
                    g_RealFreeAddrInfoA(*result);
                *result = nullptr;
                fallback = true;
                rc = callReal(hints);
            }
        }

        // Observation only: keep the lookup's last-error for the caller.
        Win32LastErrorScope lookupError;
        if (bzrNetLookup)
        {
            unsigned v4 = 0;
            unsigned v6 = 0;
            if (rc == 0 && result)
            {
                for (const ADDRINFOA* ai = *result; ai; ai = ai->ai_next)
                {
                    if (ai->ai_family == AF_INET)
                        ++v4;
                    else if (ai->ai_family == AF_INET6)
                        ++v6;
                }
            }
            AcquireSRWLockExclusive(&g_LookupLogLock);
            const bool log = g_LookupLogBudget.ShouldLog(rc, v4, v6);
            ReleaseSRWLockExclusive(&g_LookupLogLock);
            if (log)
            {
                Logf("[OpenShimNet] lookup %s forced_ipv4=%d fallback=%d rc=%d ms=%llu families=%u/%u",
                    resolvedNode ? resolvedNode : "-",
                    forceIPv4 ? 1 : 0,
                    fallback ? 1 : 0,
                    rc,
                    static_cast<unsigned long long>(GetTickCount64() - lookupStart),
                    v4,
                    v6);
            }
        }

        if (rc == 0 && result)
            RecordLookupAddresses(nodeName, resolvedNode, *result, tunnelled);
        if (bzrNetLookup || tunnelled)
            RecordEffectiveEndpoint(nodeName, resolvedNode, resolvedService, rc == 0 && result ? *result : nullptr);
        return rc;
    }

    SOCKET WSAAPI Hook_socket(int af, int type, int protocol)
    {
        const SocketFn dispatch = g_DispatchSocket ? g_DispatchSocket : g_RealSocket;
        const SOCKET s = dispatch(af, type, protocol);
        if (s == INVALID_SOCKET)
        {
            const int err = g_RealWSAGetLastError ? g_RealWSAGetLastError() : 0;
            Logf("[OpenShimNet] socket failed (af=%d type=%d proto=%d err=%d)", af, type, protocol, err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
            return s;
        }

        const uint32_t socketId = RememberSocket(s, af, type, protocol);
        Logf("[OpenShimNet] sid=%u socket created socket=0x%08X af=%d type=%d proto=%d", socketId, static_cast<unsigned>(s), af, type, protocol);
        EnsureSocketOptions(s);
        return s;
    }

    SOCKET WSAAPI Hook_WSASocketW(int af, int type, int protocol, LPWSAPROTOCOL_INFOW protocolInfo, GROUP group, DWORD flags)
    {
        const WSASocketWFn dispatch = g_DispatchWSASocketW ? g_DispatchWSASocketW : g_RealWSASocketW;
        const SOCKET s = dispatch(af, type, protocol, protocolInfo, group, flags);
        if (s == INVALID_SOCKET)
        {
            const int err = g_RealWSAGetLastError ? g_RealWSAGetLastError() : 0;
            Logf("[OpenShimNet] WSASocketW failed (af=%d type=%d proto=%d err=%d)", af, type, protocol, err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
            return s;
        }

        const uint32_t socketId = RememberSocket(s, af, type, protocol);
        Logf("[OpenShimNet] sid=%u WSASocketW created socket 0x%08X (af=%d type=%d proto=%d flags=0x%08X)",
            socketId, static_cast<unsigned>(s), af, type, protocol, static_cast<unsigned>(flags));
        EnsureSocketOptions(s);
        return s;
    }

    int WSAAPI Hook_bind(SOCKET s, const sockaddr* name, int namelen)
    {
        const int rc = g_RealBind(s, name, namelen);
        if (rc == 0)
        {
            LogSocketLifecycleEvent("bind", s, name, namelen);
        }
        else if (g_Config.logSocketErrors && g_RealWSAGetLastError)
        {
            const int err = g_RealWSAGetLastError();
            Logf("[OpenShimNet] sid=%u bind failed sock=0x%08X addr=%s err=%d",
                GetSocketId(s),
                static_cast<unsigned>(s),
                FormatSockaddr(name, namelen).c_str(),
                err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
        }
        return rc;
    }

    int WSAAPI Hook_connect(SOCKET s, const sockaddr* name, int namelen)
    {
        TagWithholdSocketIfNeeded(s, name, namelen);
        const int rc = g_RealConnect(s, name, namelen);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (rc == 0)
        {
            LogSocketLifecycleEvent("connect", s, name, namelen);
            LogRouteEvent("connect", s, name, namelen, true, 0, false);
        }
        else if (g_Config.logSocketErrors && g_RealWSAGetLastError)
        {
            LogRouteEvent("connect", s, name, namelen, false, err, false);
            Logf("[OpenShimNet] sid=%u connect %s sock=0x%08X addr=%s err=%d",
                GetSocketId(s),
                IsPendingConnectError(err) ? "pending" : "failed",
                static_cast<unsigned>(s),
                FormatSockaddr(name, namelen).c_str(),
                err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
        }
        return rc;
    }

    int WSAAPI Hook_WSAConnect(SOCKET s, const sockaddr* name, int namelen, LPWSABUF callerData, LPWSABUF calleeData, LPQOS sqos, LPQOS gqos)
    {
        TagWithholdSocketIfNeeded(s, name, namelen);
        const int rc = g_RealWSAConnect(s, name, namelen, callerData, calleeData, sqos, gqos);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (rc == 0)
        {
            LogSocketLifecycleEvent("WSAConnect", s, name, namelen);
            LogRouteEvent("WSAConnect", s, name, namelen, true, 0, false);
        }
        else if (g_Config.logSocketErrors && g_RealWSAGetLastError)
        {
            LogRouteEvent("WSAConnect", s, name, namelen, false, err, false);
            Logf("[OpenShimNet] sid=%u WSAConnect %s sock=0x%08X addr=%s err=%d",
                GetSocketId(s),
                IsPendingConnectError(err) ? "pending" : "failed",
                static_cast<unsigned>(s),
                FormatSockaddr(name, namelen).c_str(),
                err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
        }
        return rc;
    }

    int WSAAPI Hook_closesocket(SOCKET s)
    {
        const int rc = g_RealCloseSocket(s);
        if (rc == 0)
        {
            PurgeWebSocketCaptureForSocket(s);
            ForgetWithholdSocket(s);
            ClearReorderStateForSocket(s);
            DupPurgeSocket(s);
            LogSocketSummaryAndForget(s);
        }
        else if (g_Config.logSocketErrors && g_RealWSAGetLastError)
        {
            const int err = g_RealWSAGetLastError();
            Logf("[OpenShimNet] sid=%u closesocket failed sock=0x%08X err=%d", GetSocketId(s), static_cast<unsigned>(s), err);
            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
        }
        return rc;
    }

    int WSAAPI Hook_WSASend(SOCKET s, LPWSABUF buffers, DWORD bufferCount, LPDWORD bytesSent, DWORD flags, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completionRoutine)
    {
        EnsureSocketOptions(s);
        if (buffers && bufferCount > 0 && ShouldWithholdSocket(s))
        {
            // Non-official server: scrub this call's buffers in place. The
            // game's IOCP library keeps them alive until completion and the
            // length never changes, so the real call can use them as they are.
            std::vector<ByteSpan> spans;
            spans.reserve(bufferCount);
            for (DWORD i = 0; i < bufferCount; ++i)
            {
                ByteSpan span;
                span.data = reinterpret_cast<uint8_t*>(buffers[i].buf);
                span.length = buffers[i].len;
                spans.push_back(span);
            }
            if (ScrubTaggedCall(s, spans.data(), spans.size()) == WebSocketScrubStatus::Rejected)
            {
                if (g_RealWSASetLastError)
                    g_RealWSASetLastError(WSAECONNABORTED);
                return SOCKET_ERROR;
            }
        }
        const int rc = g_RealWSASend(s, buffers, bufferCount, bytesSent, flags, overlapped, completionRoutine);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (g_Config.enableRelayCapture &&
            (rc == 0 || err == WSA_IO_PENDING) &&
            IsWebSocketControlSocket(s))
        {
            const uint32_t requested = GetRequestedWsabufBytes(buffers, bufferCount);
            const uint32_t accepted = (rc == 0 && bytesSent && *bytesSent > 0) ? *bytesSent : requested;
            std::vector<uint8_t> payload((std::min)(accepted, kRelayCaptureMaxWebSocketBytes));
            const uint32_t copied = payload.empty()
                ? 0
                : GatherWsabufPayload(buffers, bufferCount, payload.data(), static_cast<uint32_t>(payload.size()));
            if (copied > 0)
                FeedWebSocketCapture(s, true, payload.data(), copied);
        }
        if (rc == 0 && bytesSent)
            LogPacketActivity("WSASend", s, true, static_cast<int>(*bytesSent), nullptr, 0);
        LogSocketError("WSASend", s, rc, &SocketState::lastSendError);
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_WSARecv(SOCKET s, LPWSABUF buffers, DWORD bufferCount, LPDWORD bytesRecv, LPDWORD flags, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completionRoutine)
    {
        EnsureSocketOptions(s);
        const bool pendingRegistered = RegisterPendingCaptureIo(
            overlapped,
            PendingIoKind::WSARecv,
            s,
            buffers,
            bufferCount,
            nullptr,
            nullptr,
            completionRoutine);
        const auto effectiveCompletion = pendingRegistered && completionRoutine
            ? RelayCaptureCompletionRoutine
            : completionRoutine;
        const int rc = g_RealWSARecv(s, buffers, bufferCount, bytesRecv, flags, overlapped, effectiveCompletion);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (rc == 0 && bytesRecv && *bytesRecv > 0)
        {
            std::vector<uint8_t> payload((std::min)(static_cast<uint32_t>(*bytesRecv), kRelayCaptureMaxWebSocketBytes));
            const uint32_t copied = GatherWsabufPayload(
                buffers,
                bufferCount,
                payload.data(),
                static_cast<uint32_t>(payload.size()));
            if (copied > 0)
                FeedWebSocketCapture(s, false, payload.data(), copied);
            if (pendingRegistered)
                MarkPendingCaptureImmediate(overlapped);
        }
        else if (pendingRegistered && err != WSA_IO_PENDING)
        {
            CancelPendingCaptureIo(overlapped);
        }
        if (rc == 0 && bytesRecv)
            LogPacketActivity("WSARecv", s, false, static_cast<int>(*bytesRecv), nullptr, 0);
        LogSocketError("WSARecv", s, rc, &SocketState::lastRecvError);
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_WSASendTo(SOCKET s, LPWSABUF buffers, DWORD bufferCount, LPDWORD bytesSent, DWORD flags, const sockaddr* to, int toLen, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completionRoutine)
    {
        EnsureSocketOptions(s);
        const int rc = g_RealWSASendTo(s, buffers, bufferCount, bytesSent, flags, to, toLen, overlapped, completionRoutine);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (IsUdpSocket(s) && !IsLoopbackDestination(to))
            MeasureOutboundBurst(GetRequestedWsabufBytes(buffers, bufferCount));
        if (g_BufferLogEnabled && IsUdpSocket(s) && (rc == 0 || err == WSA_IO_PENDING))
        {
            uint8_t capture[kRelayCapturePayloadBytes] = {};
            const uint32_t requested = GetRequestedWsabufBytes(buffers, bufferCount);
            const uint32_t copied = GatherWsabufPayload(buffers, bufferCount, capture, g_Config.bufferLogPayloadBytes);
            BufferLogEvent(
                kBufferLogEventWSASendTo,
                s,
                to,
                static_cast<uint16_t>(flags & 0xFFFFu),
                requested,
                rc == 0 && bytesSent ? *bytesSent : requested,
                static_cast<uint32_t>(err),
                copied > 0 ? capture : nullptr,
                static_cast<uint16_t>(copied));
        }
        if (rc == 0 && bytesSent)
        {
            LogPacketActivity("WSASendTo", s, true, static_cast<int>(*bytesSent), to, toLen);
            LogRouteEvent("WSASendTo", s, to, toLen, true, 0, true);
            // A duplicate is only ever the whole datagram. One larger than a
            // dup slot is not duplicated at all (gathering the first
            // kReorderMaxPacketBytes would send the peer a truncated copy).
            if (g_Config.sendDup && *bytesSent > 0 && *bytesSent <= kReorderMaxPacketBytes)
            {
                uint8_t dupData[kReorderMaxPacketBytes] = {};
                const uint32_t dupLength = GatherWsabufPayload(buffers, bufferCount, dupData, static_cast<uint32_t>(*bytesSent));
                if (dupLength == *bytesSent)
                    DupEnqueue(s, dupData, dupLength, to, toLen);
            }
        }
        else if (rc == SOCKET_ERROR)
        {
            LogRouteEvent("WSASendTo", s, to, toLen, false, err, true);
        }
        LogSocketError("WSASendTo", s, rc, &SocketState::lastSendToError);
        // The logging above calls getpeername/getsockname, which overwrite the
        // thread's last WSA error (WSAENOTCONN on an unconnected UDP socket);
        // hand the game the error the real call produced, as Hook_WSASend does.
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_send(SOCKET s, const char* buffer, int length, int flags)
    {
        EnsureSocketOptions(s);
        const char* sendBuffer = buffer;
        std::vector<uint8_t> scrubbed;
        if (buffer && length > 0 && ShouldWithholdSocket(s))
        {
            // Non-official server: scrub a private copy of this call and send
            // that. A partial send leaves a tail the game re-sends from its own
            // buffer; that tail is not frame-aligned, so it is refused.
            scrubbed.assign(reinterpret_cast<const uint8_t*>(buffer), reinterpret_cast<const uint8_t*>(buffer) + length);
            ByteSpan span;
            span.data = scrubbed.data();
            span.length = scrubbed.size();
            if (ScrubTaggedCall(s, &span, 1) == WebSocketScrubStatus::Rejected)
            {
                if (g_RealWSASetLastError)
                    g_RealWSASetLastError(WSAECONNABORTED);
                return SOCKET_ERROR;
            }
            sendBuffer = reinterpret_cast<const char*>(scrubbed.data());
        }
        const int rc = g_RealSend(s, sendBuffer, length, flags);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (rc > 0 && buffer)
            FeedWebSocketCapture(s, true, reinterpret_cast<const uint8_t*>(sendBuffer), static_cast<size_t>(rc));
        if (rc >= 0)
            LogPacketActivity("send", s, true, rc, nullptr, 0);
        LogSocketError("send", s, rc == SOCKET_ERROR ? SOCKET_ERROR : 0, &SocketState::lastSendError);
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_recv(SOCKET s, char* buffer, int length, int flags)
    {
        EnsureSocketOptions(s);
        const int rc = g_RealRecv(s, buffer, length, flags);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (rc > 0 && buffer)
            FeedWebSocketCapture(s, false, reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(rc));
        if (rc >= 0)
            LogPacketActivity("recv", s, false, rc, nullptr, 0);
        LogSocketError("recv", s, rc == SOCKET_ERROR ? SOCKET_ERROR : 0, &SocketState::lastRecvError);
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_sendto(SOCKET s, const char* buffer, int length, int flags, const sockaddr* to, int toLen)
    {
        EnsureSocketOptions(s);
        const int rc = g_RealSendTo(s, buffer, length, flags, to, toLen);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (IsUdpSocket(s) && !IsLoopbackDestination(to))
            MeasureOutboundBurst(length > 0 ? static_cast<uint32_t>(length) : 0);
        if (g_BufferLogEnabled && IsUdpSocket(s) && buffer && rc > 0)
        {
            const uint16_t captured = static_cast<uint16_t>((std::min)(
                static_cast<uint32_t>(rc),
                g_Config.bufferLogPayloadBytes));
            BufferLogEvent(
                kBufferLogEventSendTo,
                s,
                to,
                static_cast<uint16_t>(flags & 0xFFFFu),
                length > 0 ? static_cast<uint32_t>(length) : 0,
                static_cast<uint32_t>(rc),
                0,
                reinterpret_cast<const uint8_t*>(buffer),
                captured);
        }
        if (rc != SOCKET_ERROR)
        {
            LogPacketActivity("sendto", s, true, rc, to, toLen);
            LogRouteEvent("sendto", s, to, toLen, true, 0, true);
            if (buffer && rc > 0)
                DupEnqueue(s, reinterpret_cast<const uint8_t*>(buffer), static_cast<uint32_t>(rc), to, toLen);
        }
        else
        {
            LogRouteEvent("sendto", s, to, toLen, false, err, true);
        }
        LogSocketError("sendto", s, rc, &SocketState::lastSendToError);
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    uint32_t GetRequestedWsabufBytes(LPWSABUF buffers, DWORD bufferCount)
    {
        uint32_t total = 0;
        if (!buffers)
            return 0;

        for (DWORD i = 0; i < bufferCount; ++i)
            total += buffers[i].len;
        return total;
    }

    void CaptureRecvPathEvent(
        BufferLogEventType eventType,
        SOCKET s,
        const sockaddr* from,
        uint16_t flags,
        uint32_t requestedLength,
        uint32_t transferredLength,
        uint32_t wsaError,
        const uint8_t* payload)
    {
        if (!g_BufferLogEnabled)
            return;

        const uint16_t payloadLength = static_cast<uint16_t>((std::min)(
            transferredLength,
            g_Config.bufferLogPayloadBytes));
        BufferLogEvent(
            eventType,
            s,
            from,
            flags,
            requestedLength,
            transferredLength,
            wsaError,
            payloadLength > 0 ? payload : nullptr,
            payloadLength);
    }

    // Private per-thread receive buffer for the reorder path, large enough for
    // any IPv4 UDP datagram. Heap-allocated once per receiving thread rather
    // than taking 64 KiB of the game thread's stack. nullptr only when the
    // allocation failed; the hook then stands down for that call.
    uint8_t* AcquireReorderReceiveBuffer()
    {
        thread_local std::unique_ptr<uint8_t[]> buffer;
        if (!buffer)
            buffer.reset(new (std::nothrow) uint8_t[NetReorder::kReceiveBufferBytes]);
        return buffer.get();
    }

    // Finishes a WSARecvFrom the reorder path satisfied itself. A datagram
    // larger than the caller's buffers is reported the way Winsock reports it
    // for UDP: the buffers hold the leading bytes, *bytesRecv says how many,
    // and the call fails with WSAEMSGSIZE. The buffer-log payload is gathered
    // across every WSABUF the datagram was scattered into, not read from
    // buffers[0] alone.
    int CompleteReorderDelivery(SOCKET s, LPWSABUF buffers, DWORD bufferCount, const ReorderDelivery& delivery)
    {
        const int err = delivery.truncated ? WSAEMSGSIZE : 0;
        if (delivery.truncated)
        {
            LogReorderf("[OpenShimNet] sid=%u reorder delivery truncated sock=0x%08X peer=%s datagram=%u capacity=%u delivered=%u result=WSAEMSGSIZE",
                GetSocketId(s),
                static_cast<unsigned>(s),
                FormatIpv4Peer(delivery.source).c_str(),
                delivery.datagramBytes,
                delivery.capacity,
                delivery.delivered);
        }

        if (g_BufferLogEnabled)
        {
            uint8_t capture[kRelayCapturePayloadBytes] = {};
            const uint32_t captured = GatherWsabufPayload(
                buffers,
                bufferCount,
                capture,
                (std::min)(delivery.delivered, static_cast<uint32_t>(sizeof(capture))));
            CaptureRecvPathEvent(
                kBufferLogEventWSARecvFrom,
                s,
                reinterpret_cast<const sockaddr*>(&delivery.source),
                0,
                GetRequestedWsabufBytes(buffers, bufferCount),
                delivery.delivered,
                static_cast<uint32_t>(err),
                captured > 0 ? capture : nullptr);
        }
        LogPacketActivity("WSARecvFrom", s, false, static_cast<int>(delivery.delivered), reinterpret_cast<const sockaddr*>(&delivery.source), static_cast<int>(sizeof(delivery.source)));

        // The logging above may call getpeername/getsockname, which overwrite
        // the thread's WSA error; set the result last.
        if (g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        if (!delivery.truncated)
            return 0;
        LogSocketError("WSARecvFrom", s, SOCKET_ERROR, &SocketState::lastRecvFromError);
        return SOCKET_ERROR;
    }

    bool MarkReorderBypassReasonForLog(SOCKET s, uint32_t reasonBit)
    {
        bool first = false;
        AcquireSRWLockExclusive(&g_SocketLock);
        SocketState& state = g_Sockets[s];
        if (state.socketId == 0)
            state.socketId = static_cast<uint32_t>(InterlockedIncrement(&g_NextSocketId));
        if ((state.reorderBypassLogMask & reasonBit) == 0)
        {
            state.reorderBypassLogMask |= reasonBit;
            first = true;
        }
        ReleaseSRWLockExclusive(&g_SocketLock);
        return first;
    }

    int WSAAPI Hook_WSARecvFrom(SOCKET s, LPWSABUF buffers, DWORD bufferCount, LPDWORD bytesRecv, LPDWORD flags, sockaddr* from, LPINT fromLen, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completionRoutine)
    {
        EnsureSocketOptions(s);
        const bool reorderArgsOk =
            g_Config.enablePacketReorder &&
            IsUdpSocket(s) &&
            overlapped == nullptr &&
            completionRoutine == nullptr &&
            buffers != nullptr &&
            bufferCount > 0;
        uint8_t* const reorderBuffer = reorderArgsOk ? AcquireReorderReceiveBuffer() : nullptr;
        const bool canReorder = reorderBuffer != nullptr;

        if (!canReorder)
        {
            if (g_Config.logPacketReorder)
            {
                const char* reason = "unknown";
                uint32_t reasonBit = 1u << 0;
                if (!g_Config.enablePacketReorder)
                {
                    reason = "disabled";
                    reasonBit = 1u << 1;
                }
                else if (!IsUdpSocket(s))
                {
                    reason = "not_udp";
                    reasonBit = 1u << 2;
                }
                else if (overlapped != nullptr || completionRoutine != nullptr)
                {
                    reason = "async";
                    reasonBit = 1u << 3;
                }
                else if (buffers == nullptr || bufferCount == 0)
                {
                    reason = "bad_args";
                    reasonBit = 1u << 4;
                }
                else
                {
                    reason = "no_receive_buffer";
                    reasonBit = 1u << 5;
                }

                // A disabled reorder path is the normal default and can run
                // hundreds of thousands of times per match. One line per
                // socket/reason is enough to explain why it stood down.
                if (MarkReorderBypassReasonForLog(s, reasonBit))
                {
                    LogReorderf("[OpenShimNet] sid=%u reorder bypass sock=0x%08X reason=%s",
                        GetSocketId(s),
                        static_cast<unsigned>(s),
                        reason);
                }
            }

            const bool pendingRegistered = RegisterPendingCaptureIo(
                overlapped,
                PendingIoKind::WSARecvFrom,
                s,
                buffers,
                bufferCount,
                from,
                fromLen,
                completionRoutine);
            const auto effectiveCompletion = pendingRegistered && completionRoutine
                ? RelayCaptureCompletionRoutine
                : completionRoutine;
            const int rc = g_RealWSARecvFrom(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, overlapped, effectiveCompletion);
            const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
            std::vector<uint8_t> capture;
            if (rc == 0 && bytesRecv && *bytesRecv > 0)
            {
                capture.resize((std::min)(static_cast<uint32_t>(*bytesRecv), g_Config.bufferLogPayloadBytes));
                const uint32_t copied = GatherWsabufPayload(
                    buffers,
                    bufferCount,
                    capture.data(),
                    static_cast<uint32_t>(capture.size()));
                capture.resize(copied);
                if (pendingRegistered)
                    MarkPendingCaptureImmediate(overlapped);
            }
            else if (pendingRegistered && err != WSA_IO_PENDING)
            {
                CancelPendingCaptureIo(overlapped);
            }
            CaptureRecvPathEvent(
                kBufferLogEventWSARecvFrom,
                s,
                from,
                flags ? static_cast<uint16_t>(*flags & 0xFFFFu) : 0,
                GetRequestedWsabufBytes(buffers, bufferCount),
                (rc == 0 && bytesRecv) ? *bytesRecv : 0,
                static_cast<uint32_t>(err),
                capture.empty() ? nullptr : capture.data());
            if (rc == 0 && bytesRecv)
                LogPacketActivity("WSARecvFrom", s, false, static_cast<int>(*bytesRecv), from, fromLen ? *fromLen : 0);
            LogSocketError("WSARecvFrom", s, rc, &SocketState::lastRecvFromError);
            return rc;
        }

        g_ReorderSocket = s;
        g_LastRecvCallMs = GetTickCount64();
        ReorderDelivery delivery;
        if (TryDeliverBufferedPacket(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, delivery))
        {
            LogReorderf("[OpenShimNet] sid=%u reorder satisfied from buffer before recv sock=0x%08X bytes=%u peer=%s",
                GetSocketId(s),
                static_cast<unsigned>(s),
                delivery.delivered,
                FormatIpv4Peer(delivery.source).c_str());
            return CompleteReorderDelivery(s, buffers, bufferCount, delivery);
        }

        // The hook's own receive buffer holds any IPv4 UDP datagram, so the
        // kernel never cuts one short here; whether it fits the game's buffers
        // is decided when it is handed over (CopyPacketToCaller).
        WSABUF packetWsabuf = {};
        packetWsabuf.buf = reinterpret_cast<char*>(reorderBuffer);
        packetWsabuf.len = NetReorder::kReceiveBufferBytes;
        const uint8_t* const packetBuffer = reorderBuffer;

        DWORD firstBytes = 0;
        DWORD firstFlags = 0;
        sockaddr_in firstSource = {};
        int firstSourceLen = sizeof(firstSource);
        int rc = g_RealWSARecvFrom(
            s,
            &packetWsabuf,
            1,
            &firstBytes,
            &firstFlags,
            reinterpret_cast<sockaddr*>(&firstSource),
            &firstSourceLen,
            nullptr,
            nullptr);
        if (rc != 0)
        {
            const int err = g_RealWSAGetLastError ? g_RealWSAGetLastError() : WSAGetLastError();
            LogReorderf("[OpenShimNet] sid=%u reorder initial recv failed sock=0x%08X rc=%d err=%d",
                GetSocketId(s),
                static_cast<unsigned>(s),
                rc,
                err);
            if (err == WSAEWOULDBLOCK &&
                TryDeliverBufferedPacket(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, delivery))
            {
                LogReorderf("[OpenShimNet] sid=%u reorder late buffer deliver after wouldblock sock=0x%08X bytes=%u peer=%s",
                    GetSocketId(s),
                    static_cast<unsigned>(s),
                    delivery.delivered,
                    FormatIpv4Peer(delivery.source).c_str());
                return CompleteReorderDelivery(s, buffers, bufferCount, delivery);
            }

            if (g_RealWSASetLastError)
                g_RealWSASetLastError(err);
            LogSocketError("WSARecvFrom", s, rc, &SocketState::lastRecvFromError);
            return rc;
        }

        if (IsWakePacket(packetBuffer, firstBytes, firstSource))
        {
            LogReorderf("[OpenShimNet] sid=%u reorder wake packet consumed sock=0x%08X",
                GetSocketId(s),
                static_cast<unsigned>(s));
            if (TryDeliverBufferedPacket(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, delivery))
                return CompleteReorderDelivery(s, buffers, bufferCount, delivery);

            if (g_RealWSASetLastError)
                g_RealWSASetLastError(WSAEWOULDBLOCK);
            return SOCKET_ERROR;
        }

        LogReorderf("[OpenShimNet] sid=%u reorder initial recv sock=0x%08X peer=%s bytes=%lu flags=0x%08lX",
            GetSocketId(s),
            static_cast<unsigned>(s),
            FormatIpv4Peer(firstSource).c_str(),
            static_cast<unsigned long>(firstBytes),
            static_cast<unsigned long>(firstFlags));

        if (ProcessReceivedDatagram(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, firstSource, packetBuffer, firstBytes, delivery))
        {
            LogReorderf("[OpenShimNet] sid=%u reorder delivered immediate after first recv sock=0x%08X bytes=%u peer=%s",
                GetSocketId(s),
                static_cast<unsigned>(s),
                delivery.delivered,
                FormatIpv4Peer(delivery.source).c_str());
            return CompleteReorderDelivery(s, buffers, bufferCount, delivery);
        }

        uint32_t drainedPackets = 1;
        for (uint32_t drainCount = 1; drainCount < g_Config.reorderDrainCap && SocketHasQueuedReceiveData(s); ++drainCount)
        {
            DWORD drainBytes = 0;
            DWORD drainFlags = 0;
            sockaddr_in drainSource = {};
            int drainSourceLen = sizeof(drainSource);
            rc = g_RealWSARecvFrom(
                s,
                &packetWsabuf,
                1,
                &drainBytes,
                &drainFlags,
                reinterpret_cast<sockaddr*>(&drainSource),
                &drainSourceLen,
                nullptr,
                nullptr);
            if (rc != 0 || drainBytes == 0)
            {
                const int err = (rc != 0 && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
                LogReorderf("[OpenShimNet] sid=%u reorder drain stopped sock=0x%08X iteration=%u rc=%d err=%d bytes=%lu",
                    GetSocketId(s),
                    static_cast<unsigned>(s),
                    drainCount,
                    rc,
                    err,
                    static_cast<unsigned long>(drainBytes));
                break;
            }

            ++drainedPackets;
            if (IsWakePacket(packetBuffer, drainBytes, drainSource))
            {
                LogReorderf("[OpenShimNet] sid=%u reorder wake packet consumed during drain sock=0x%08X",
                    GetSocketId(s),
                    static_cast<unsigned>(s));
                continue;
            }
            LogReorderf("[OpenShimNet] sid=%u reorder drain recv sock=0x%08X iteration=%u peer=%s bytes=%lu flags=0x%08lX",
                GetSocketId(s),
                static_cast<unsigned>(s),
                drainCount,
                FormatIpv4Peer(drainSource).c_str(),
                static_cast<unsigned long>(drainBytes),
                static_cast<unsigned long>(drainFlags));

            if (ProcessReceivedDatagram(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, drainSource, packetBuffer, drainBytes, delivery))
            {
                LogReorderf("[OpenShimNet] sid=%u reorder delivered during drain sock=0x%08X drained=%u bytes=%u peer=%s",
                    GetSocketId(s),
                    static_cast<unsigned>(s),
                    drainedPackets,
                    delivery.delivered,
                    FormatIpv4Peer(delivery.source).c_str());
                return CompleteReorderDelivery(s, buffers, bufferCount, delivery);
            }
        }

        if (TryDeliverBufferedPacket(s, buffers, bufferCount, bytesRecv, flags, from, fromLen, delivery))
        {
            LogReorderf("[OpenShimNet] sid=%u reorder delivered after drain sock=0x%08X drained=%u bytes=%u peer=%s",
                GetSocketId(s),
                static_cast<unsigned>(s),
                drainedPackets,
                delivery.delivered,
                FormatIpv4Peer(delivery.source).c_str());
            return CompleteReorderDelivery(s, buffers, bufferCount, delivery);
        }

        if (g_RealWSASetLastError)
            g_RealWSASetLastError(WSAEWOULDBLOCK);
        LogReorderf("[OpenShimNet] sid=%u reorder defer sock=0x%08X drained=%u result=WSAEWOULDBLOCK",
            GetSocketId(s),
            static_cast<unsigned>(s),
            drainedPackets);
        LogSocketError("WSARecvFrom", s, SOCKET_ERROR, &SocketState::lastRecvFromError);
        return SOCKET_ERROR;
    }

    int WSAAPI Hook_recvfrom(SOCKET s, char* buffer, int len, int flags, sockaddr* from, int* fromLen)
    {
        EnsureSocketOptions(s);
        const int rc = g_RealRecvFrom(s, buffer, len, flags, from, fromLen);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        CaptureRecvPathEvent(
            kBufferLogEventRecvFrom,
            s,
            from,
            static_cast<uint16_t>(flags & 0xFFFFu),
            len > 0 ? static_cast<uint32_t>(len) : 0,
            rc >= 0 ? static_cast<uint32_t>(rc) : 0,
            static_cast<uint32_t>(err),
            (rc > 0 && buffer) ? reinterpret_cast<const uint8_t*>(buffer) : nullptr);
        if (rc >= 0)
            LogPacketActivity("recvfrom", s, false, rc, from, fromLen ? *fromLen : 0);
        LogSocketError("recvfrom", s, rc == SOCKET_ERROR ? SOCKET_ERROR : 0, &SocketState::lastRecvFromError);
        return rc;
    }

    int WSAAPI Hook_ioctlsocket(SOCKET s, long cmd, u_long* argp)
    {
        const int rc = g_RealIoctlSocket(s, cmd, argp);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (cmd == FIONBIO)
        {
            BufferLogEvent(
                kBufferLogEventIoctlSocket,
                s,
                nullptr,
                static_cast<uint16_t>((argp && (*argp & 1u)) ? 1u : 0u),
                static_cast<uint32_t>(cmd),
                argp ? static_cast<uint32_t>(*argp) : 0,
                static_cast<uint32_t>(err),
                nullptr,
                0);
        }
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_WSAIoctl(
        SOCKET s,
        DWORD controlCode,
        LPVOID inBuffer,
        DWORD inBufferLen,
        LPVOID outBuffer,
        DWORD outBufferLen,
        LPDWORD bytesReturned,
        LPWSAOVERLAPPED overlapped,
        LPWSAOVERLAPPED_COMPLETION_ROUTINE completionRoutine)
    {
        const int rc = g_RealWSAIoctl(
            s,
            controlCode,
            inBuffer,
            inBufferLen,
            outBuffer,
            outBufferLen,
            bytesReturned,
            overlapped,
            completionRoutine);
        const int err = (rc == SOCKET_ERROR && g_RealWSAGetLastError) ? g_RealWSAGetLastError() : 0;
        if (controlCode == FIONBIO)
        {
            uint32_t mode = 0;
            if (inBuffer && inBufferLen >= sizeof(u_long))
                mode = static_cast<uint32_t>(*reinterpret_cast<u_long*>(inBuffer));
            BufferLogEvent(
                kBufferLogEventWSAIoctl,
                s,
                nullptr,
                static_cast<uint16_t>((mode & 1u) ? 1u : 0u),
                controlCode,
                mode,
                static_cast<uint32_t>(err),
                nullptr,
                0);
        }
        if (rc == SOCKET_ERROR && g_RealWSASetLastError)
            g_RealWSASetLastError(err);
        return rc;
    }

    int WSAAPI Hook_setsockopt(SOCKET s, int level, int optName, const char* optVal, int optLen)
    {
        const int rc = g_RealSetSockOpt(s, level, optName, optVal, optLen);
        int requested = 0;
        if (optVal && optLen >= static_cast<int>(sizeof(int)))
            std::memcpy(&requested, optVal, sizeof(int));

        int readback = -1;
        if (rc == 0 && optLen >= static_cast<int>(sizeof(int)))
        {
            readback = QuerySocketInt(s, level, optName);
            readback = ReassertSocketBufferFloor(s, level, optName, requested, readback);
            if (IsUdpSocket(s) && (level != IPPROTO_IP || optName != IP_TOS || requested != static_cast<int>((g_Config.dscp & 0x3Fu) << 2)))
                ApplyDscpToSocket(s);
        }

        if (g_Config.logSockOptCalls)
        {
            const int err = (rc == 0 || !g_RealWSAGetLastError) ? 0 : g_RealWSAGetLastError();
            Logf("[OpenShimNet] sid=%u setsockopt sock=0x%08X level=%d opt=%s(%d) requested=%d readback=%d rc=%d err=%d",
                GetSocketId(s),
                static_cast<unsigned>(s),
                level,
                SockOptName(level, optName),
                optName,
                requested,
                readback,
                rc,
                err);
            if (rc != 0 && g_RealWSASetLastError)
                g_RealWSASetLastError(err);
        }
        return rc;
    }

    struct HookTarget
    {
        const char* name;
        WORD ordinal;
        FARPROC hook;
    };

    bool PatchImportSlot(HMODULE module, const char* moduleLabel, IMAGE_THUNK_DATA32* origThunk, IMAGE_THUNK_DATA32* thunk, const HookTarget& target, FARPROC* previousTarget)
    {
        if (!origThunk)
            return false;

        while (origThunk->u1.AddressOfData && thunk->u1.Function)
        {
            bool matched = false;
            if (origThunk->u1.Ordinal & IMAGE_ORDINAL_FLAG32)
            {
                matched = target.ordinal != 0 && IMAGE_ORDINAL(origThunk->u1.Ordinal) == target.ordinal;
            }
            else
            {
                auto* importByName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                    reinterpret_cast<uint8_t*>(module) + origThunk->u1.AddressOfData);

                matched = std::strcmp(reinterpret_cast<const char*>(importByName->Name), target.name) == 0;
            }

            if (matched)
            {
                auto** slot = reinterpret_cast<void**>(&thunk->u1.Function);
                void* current = nullptr;
                IatPatch::SwapResult swap = IatPatch::SwapResult::Changed;
                for (int attempt = 0; attempt < 8 && swap == IatPatch::SwapResult::Changed; ++attempt)
                {
                    current = *const_cast<void* volatile*>(slot);
                    swap = IatPatch::SwapSlot(slot, current, reinterpret_cast<void*>(target.hook));
                }
                if (swap != IatPatch::SwapResult::Swapped)
                {
                    LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Could not write the %s import slot in %s", target.name, moduleLabel);
                    return false;
                }
                if (previousTarget)
                    *previousTarget = reinterpret_cast<FARPROC>(current);

                Logf("[OpenShimNet] Patched %s import in %s", target.name, moduleLabel);
                return true;
            }

            ++origThunk;
            ++thunk;
        }

        return false;
    }

    void PatchWinsockImportsForModule(HMODULE module, const char* moduleLabel)
    {
        if (!module)
        {
            LogShimA(LogLevel::Debug, "net", "[OpenShimNet] Module %s not loaded; skipping Winsock IAT patching", moduleLabel);
            return;
        }

        auto* base = reinterpret_cast<uint8_t*>(module);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        {
            LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Module %s has invalid DOS signature; skipping", moduleLabel);
            return;
        }

        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
        {
            LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Module %s has invalid NT signature; skipping", moduleLabel);
            return;
        }

        const auto& importDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (importDir.VirtualAddress == 0)
        {
            LogShimA(LogLevel::Debug, "net", "[OpenShimNet] Module %s has no import table; skipping", moduleLabel);
            return;
        }

        auto* importDesc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + importDir.VirtualAddress);
        for (; importDesc->Name; ++importDesc)
        {
            const char* dllName = reinterpret_cast<const char*>(base + importDesc->Name);
            if (_stricmp(dllName, "ws2_32.dll") != 0)
                continue;

            auto* origThunk = importDesc->OriginalFirstThunk
                ? reinterpret_cast<IMAGE_THUNK_DATA32*>(base + importDesc->OriginalFirstThunk)
                : reinterpret_cast<IMAGE_THUNK_DATA32*>(base + importDesc->FirstThunk);

            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + importDesc->FirstThunk);

            const HookTarget targets[] =
            {
                { "getaddrinfo", 0, reinterpret_cast<FARPROC>(Hook_getaddrinfo) },
                { "socket", 23, reinterpret_cast<FARPROC>(Hook_socket) },
                { "WSASocketW", 0, reinterpret_cast<FARPROC>(Hook_WSASocketW) },
                { "bind", 2, reinterpret_cast<FARPROC>(Hook_bind) },
                { "connect", 4, reinterpret_cast<FARPROC>(Hook_connect) },
                { "WSAConnect", 0, reinterpret_cast<FARPROC>(Hook_WSAConnect) },
                { "closesocket", 3, reinterpret_cast<FARPROC>(Hook_closesocket) },
                { "send", 19, reinterpret_cast<FARPROC>(Hook_send) },
                { "recv", 16, reinterpret_cast<FARPROC>(Hook_recv) },
                { "sendto", 20, reinterpret_cast<FARPROC>(Hook_sendto) },
                { "recvfrom", 17, reinterpret_cast<FARPROC>(Hook_recvfrom) },
                { "setsockopt", 21, reinterpret_cast<FARPROC>(Hook_setsockopt) },
                { "WSASend", 0, reinterpret_cast<FARPROC>(Hook_WSASend) },
                { "WSARecv", 0, reinterpret_cast<FARPROC>(Hook_WSARecv) },
                { "WSASendTo", 0, reinterpret_cast<FARPROC>(Hook_WSASendTo) },
                { "WSARecvFrom", 0, reinterpret_cast<FARPROC>(Hook_WSARecvFrom) },
                // WS2_32 ordinal 12 is inet_ntoa; ioctlsocket is ordinal 10.
                { "ioctlsocket", 10, reinterpret_cast<FARPROC>(Hook_ioctlsocket) },
                { "WSAIoctl", 0, reinterpret_cast<FARPROC>(Hook_WSAIoctl) },
            };

            int patched = 0;
            for (const auto& target : targets)
            {
                FARPROC previousTarget = nullptr;
                if (PatchImportSlot(module, moduleLabel, origThunk, thunk, target, &previousTarget))
                {
                    RememberPatchedImport(target.name, previousTarget);
                    ++patched;
                }
            }

            Logf("[OpenShimNet] %s Winsock IAT hooks installed: %d", moduleLabel, patched);
            return;
        }

        LogShimA(LogLevel::Debug, "net", "[OpenShimNet] Module %s does not import ws2_32.dll; no hooks installed", moduleLabel);
    }

    void PatchCompletionImportsForModule(HMODULE module, const char* moduleLabel)
    {
        if (!g_Config.enableRelayCapture || !module || !g_RealGetQueuedCompletionStatus)
            return;

        auto* base = reinterpret_cast<uint8_t*>(module);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return;
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return;

        const auto& importDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (importDir.VirtualAddress == 0)
            return;

        auto* importDesc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + importDir.VirtualAddress);
        for (; importDesc->Name; ++importDesc)
        {
            const char* dllName = reinterpret_cast<const char*>(base + importDesc->Name);
            if (_stricmp(dllName, "kernel32.dll") != 0)
                continue;

            auto* origThunk = importDesc->OriginalFirstThunk
                ? reinterpret_cast<IMAGE_THUNK_DATA32*>(base + importDesc->OriginalFirstThunk)
                : reinterpret_cast<IMAGE_THUNK_DATA32*>(base + importDesc->FirstThunk);
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + importDesc->FirstThunk);
            const HookTarget target = {
                "GetQueuedCompletionStatus",
                0,
                reinterpret_cast<FARPROC>(Hook_GetQueuedCompletionStatus),
            };
            FARPROC previousTarget = nullptr;
            if (PatchImportSlot(module, moduleLabel, origThunk, thunk, target, &previousTarget))
            {
                if (previousTarget && previousTarget != reinterpret_cast<FARPROC>(Hook_GetQueuedCompletionStatus))
                    g_RealGetQueuedCompletionStatus = reinterpret_cast<GetQueuedCompletionStatusFn>(previousTarget);
                Logf("[OpenShimNet] relay_capture IOCP completion hook installed in %s", moduleLabel);
            }
            return;
        }

        LogShimA(LogLevel::Warn, "net", "[OpenShimNet] relay_capture GetQueuedCompletionStatus import not found in %s", moduleLabel);
    }
} // namespace

    bool IsBzrNetWebSocketPort(uint16_t port)
    {
        const uint16_t selected = g_SelectedWebSocketPort.load(std::memory_order_relaxed);
        return port == kBzrNetWebSocketPort || (selected != 0 && port == selected);
    }

    bool IsBzrNetProbePort(uint16_t port)
    {
        const uint16_t selected = g_SelectedWebSocketPort.load(std::memory_order_relaxed);
        return port == kBzrNetProbePort || (selected != 0 && port == selected + 1);
    }

    bool IsBzrNetRelayPort(uint16_t port)
    {
        return port == kBzrNetRelayPort;
    }

    BOOL CALLBACK InitializeNetworkOptimizerOnce(PINIT_ONCE, PVOID, PVOID*)
    {
        LoadConfig();
        LoadSavedServerOverride();

        LogShimA(LogLevel::Info, "net", "[OpenShimNet] Initializing");
        LogNetIniValues();
        Logf("[OpenShimNet] Config enabled=%d logging=%d sendBufferSize=%u recvBufferSize=%u applySocketBuffers=%d dscp=%u tcpNoDelay=%d keepAlive=%d disableUdpConnReset=%d logSocketErrors=%d logSocketLifecycle=%d logSocketPackets=%d logSockOptCalls=%d logPacketReorder=%d packetLogLimit=%u packetLogInterval=%u enablePacketReorder=%d reorderWindowMs=%u reorderMinWindowMs=%u reorderAdapt=%d reorderWake=%d reorderDepth=%u reorderPeers=%u reorderDrainCap=%u sendDup=%d dupDelayMs=%u dupMaxPps=%u govStart=%u govScan=%d autokickStart=%u autokickPing=%u autokickLoss=%u autokickTime=%u enableBufferLog=%d enableRelayCapture=%d bufferLogPayloadBytes=%u bufferLogRingRecords=%u bufferLogSocketId=%u bufferLogPeer=%s",
            g_Config.enabled ? 1 : 0,
            g_Config.logging ? 1 : 0,
            g_Config.sendBufferSize,
            g_Config.recvBufferSize,
            g_Config.applySocketBuffers ? 1 : 0,
            g_Config.dscp,
            g_Config.tcpNoDelay ? 1 : 0,
            g_Config.keepAlive ? 1 : 0,
            g_Config.disableUdpConnReset ? 1 : 0,
            g_Config.logSocketErrors ? 1 : 0,
            g_Config.logSocketLifecycle ? 1 : 0,
            g_Config.logSocketPackets ? 1 : 0,
            g_Config.logSockOptCalls ? 1 : 0,
            g_Config.logPacketReorder ? 1 : 0,
            g_Config.packetLogLimit,
            g_Config.packetLogInterval,
            g_Config.enablePacketReorder ? 1 : 0,
            g_Config.reorderWindowMs,
            g_Config.reorderMinWindowMs,
            g_Config.adaptivePacketReorder ? 1 : 0,
            g_Config.enableReorderWake ? 1 : 0,
            g_Config.reorderDepth,
            g_Config.reorderPeers,
            g_Config.reorderDrainCap,
            g_Config.sendDup ? 1 : 0,
            g_Config.dupDelayMs,
            g_Config.dupMaxPps,
            g_Config.govStart,
            g_Config.govScan ? 1 : 0,
            g_Config.autoKickStart,
            g_Config.autoKickPing,
            g_Config.autoKickLoss,
            g_Config.autoKickTime,
            g_Config.enableBufferLog ? 1 : 0,
            g_Config.enableRelayCapture ? 1 : 0,
            g_Config.bufferLogPayloadBytes,
            g_Config.bufferLogRingRecords,
            g_Config.bufferLogSocketFilterEnabled ? g_Config.bufferLogSocketId : 0,
            g_Config.bufferLogPeerFilterEnabled ? g_Config.bufferLogPeerText.c_str() : "<off>");
        if (FileExists(JoinPath(GetGameDir(), "netcode_manifest.json")))
            LogShimA(LogLevel::Info, "net", "[OpenShimNet] netcode_manifest.json detected; runtime buffer minimums aligned to manifest profile");

        // NetImprovements=0 is the stock-networking switch for socket/governor
        // MUTATIONS, not for the IAT layer: auth-ticket withholding, the
        // Pre-Lobby server override, LAN/Steam tunnel joins and WebSocket
        // recycle all ride on these hooks, and a tunnel can be requested long
        // after startup. So a disabled optimizer still installs them, with
        // every mutation stood down below (#1431).
        const bool observationOnly = !g_Config.enabled;

        if (observationOnly)
        {
            // A capture request must still work when the player has selected
            // stock networking. Keep the IAT layer strictly observational by
            // standing down every packet/socket/global mutation while leaving
            // the lifecycle, control-plane, and raw-buffer recorders active.
            g_Config.tcpNoDelay = false;
            g_Config.keepAlive = false;
            g_Config.disableUdpConnReset = false;
            g_Config.applySocketBuffers = false;
            g_Config.dscp = 0;
            g_Config.enablePacketReorder = false;
            g_Config.sendDup = false;
            g_Config.govStart = 0;
            g_Config.govScan = false;
            g_Config.autoKickStart = 0;
            g_Config.autoKickPing = 0;
            g_Config.autoKickLoss = 0;
            g_Config.autoKickTime = 0;
            g_Config.netMinBandwidth = 0;
            g_Config.netMaxBandwidth = 0;
            g_Config.netUpCount = 0;
            g_Config.netDownCount = 0;
            g_Config.netMaxPing = 0;
            g_Config.netMaxPingsLost = 0;
            g_Config.netMinSendIntervalMs = 0;
            g_Config.netPingDivisor = 0;
            g_Config.netPingDivisorAuto = false;
            LogShimA(LogLevel::Info, "net",
                "[OpenShimNet] Socket optimizer disabled; installing observational capture hooks only");
        }

        if (g_Config.enablePacketReorder)
        {
            LogShimA(LogLevel::Warn, "net",
                "[OpenShimNet] EXPERIMENTAL packet reordering is enabled. The wire sequence field is unresolved and overlapped WSARecvFrom traffic bypasses this path; use only for controlled diagnostics.");
        }
        if (g_Config.sendDup)
        {
            LogShimA(LogLevel::Warn, "net",
                "[OpenShimNet] DEPRECATED packet duplication is enabled. Testing indicates duplication may worsen constrained uplinks; use only for controlled diagnostics.");
        }

        if (!LoadWinsockExports())
            return TRUE;

        InitializeRelayControlLog();
        InitializeBufferLog();
        PatchWinsockImportsForModule(GetModuleHandleA(nullptr), "battlezone98redux.exe");
        PatchWinsockImportsForModule(GetModuleHandleA("Galaxy.dll"), "Galaxy.dll");
        PatchWinsockImportsForModule(GetModuleHandleA("GalaxyPeer.dll"), "GalaxyPeer.dll");
        PatchWinsockImportsForModule(GetModuleHandleA("steam_api.dll"), "steam_api.dll");
        PatchCompletionImportsForModule(GetModuleHandleA(nullptr), "battlezone98redux.exe");

        if (g_Config.enablePacketReorder && g_Config.enableReorderWake && !g_WakeThread)
        {
            InterlockedExchange(&g_WakeStop, 0);
            g_WakeThread = CreateThread(nullptr, 0, ReorderWakeThread, nullptr, 0, nullptr);
            if (!g_WakeThread)
                LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Failed to start reorder wake thread err=%lu", GetLastError());
        }

        if (g_Config.sendDup && g_Config.dupDelayMs > 0 && !g_DupThread)
        {
            InterlockedExchange(&g_DupStop, 0);
            g_DupThread = CreateThread(nullptr, 0, DupPacerThread, nullptr, 0, nullptr);
            if (!g_DupThread)
            {
                LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Failed to start dup pacer thread err=%lu; falling back to immediate duplicates", GetLastError());
                g_Config.dupDelayMs = 0;
            }
        }

        if (g_Config.govScan && !g_GovScanThread)
        {
            g_GovScanThread = CreateThread(nullptr, 0, GovernorScanThread, nullptr, 0, nullptr);
            if (!g_GovScanThread)
                LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Failed to start governor scan thread err=%lu", GetLastError());
        }

        if (g_Config.govStart != 0 && !g_GovPatchThread)
        {
            InterlockedExchange(&g_GovStop, 0);
            InterlockedExchange(&g_GovLastObserved, 0);
            InterlockedExchange(&g_GovObservationValid, 0);
            InterlockedExchange(&g_GovBumps, 0);
            g_GovPatchThread = CreateThread(nullptr, 0, GovernorPatchThread, nullptr, 0, nullptr);
            if (!g_GovPatchThread)
                LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Failed to start governor patch thread err=%lu", GetLastError());
        }

        const bool wantNetGlobals =
            g_Config.autoKickStart || g_Config.autoKickPing || g_Config.autoKickLoss || g_Config.autoKickTime ||
            g_Config.netMinBandwidth || g_Config.netMaxBandwidth || g_Config.netUpCount ||
            g_Config.netDownCount || g_Config.netMaxPing || g_Config.netMaxPingsLost ||
            g_Config.netMinSendIntervalMs || g_Config.netPingDivisor || g_Config.netPingDivisorAuto;
        if (wantNetGlobals && !g_AutoKickThread)
        {
            InterlockedExchange(&g_AutoKickStop, 0);
            g_AutoKickThread = CreateThread(nullptr, 0, NetGlobalsPatchThread, nullptr, 0, nullptr);
            if (!g_AutoKickThread)
                LogShimA(LogLevel::Warn, "net", "[OpenShimNet] Failed to start net globals patch thread err=%lu", GetLastError());
        }

        g_SendIntervalFloorMs.store(g_Config.netMinSendIntervalMs, std::memory_order_release);

        LogShimA(LogLevel::Info, "net", "[OpenShimNet] Initialization complete");
        return TRUE;
    }

    // ---- Client re-clamp of the host's send interval -------------------------
    //
    // Net::ApplySendInterval 0x00571D00 is __thiscall(Net* this, const int*
    // payload, unsigned len), ret 8; Net::Receive calls it for every 0x4250
    // broadcast from the host (every 2 s). It stores the host's interval
    // (payload byte 4 * 4 ms) into Net::SendInterval, clamped to this machine's
    // LimitLowNPPI/LimitHiNPPI and floored at Net::InboundGapMax /
    // DivisorMPPI2NPPI. The detour calls it unchanged, then lowers the stored
    // value to NetMinSendIntervalMs only when the host broadcast exactly 48, the
    // stock floor (NetSendInterval::ReclampClientSendInterval). Patched only
    // through InstallInlineDetour32 at plugin start, like the other net detours
    // (net_tag_dispatch.cpp); the hook itself only writes .data.
    namespace
    {
        using FnApplySendInterval = void(__thiscall*)(void* net, const int* payload, unsigned len);

        // push ebp / mov ebp,esp / sub esp,0xC; no relative operands.
        constexpr uint8_t kApplySendIntervalStolen[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

        InlineDetour32 g_ApplySendIntervalDetour = {};
        void* volatile g_ApplySendIntervalOriginal = nullptr;
        volatile uint32_t* g_SendIntervalAddr = nullptr;
        volatile uint32_t* g_InboundGapMaxAddr = nullptr;
        volatile uint32_t* g_DivisorMPPI2NPPIAddr = nullptr;
        std::atomic<uint32_t> g_ReclampLastLogged{ 0 };

        void ReclampAfterApply(const int* payload, unsigned len)
        {
            const uint32_t floorMs = g_SendIntervalFloorMs.load(std::memory_order_acquire);
            if (floorMs == 0 || !payload || len < 8)
                return;
            const uint32_t hostMs = static_cast<uint32_t>(reinterpret_cast<const uint8_t*>(payload)[4]) << 2;
            const uint32_t stockResult = *g_SendIntervalAddr;
            // Same signed divide as the engine (cdq / idiv).
            const int32_t divisor = static_cast<int32_t>(*g_DivisorMPPI2NPPIAddr);
            const int32_t gap = static_cast<int32_t>(*g_InboundGapMaxAddr);
            const uint32_t jitterFloor = (divisor > 0 && gap > 0) ? static_cast<uint32_t>(gap / divisor) : 0;
            const uint32_t result = NetSendInterval::ReclampClientSendInterval(stockResult, hostMs, floorMs, jitterFloor);
            if (result != stockResult)
                *g_SendIntervalAddr = result;
            // Change-only, so the 2 s broadcast does not flood the log.
            const uint32_t key = (hostMs << 16) | (result & 0xFFFF);
            if (g_ReclampLastLogged.exchange(key) != key)
            {
                LogShimA(LogLevel::Info, "net",
                    "[OpenShimNet] send_interval: host=%ums engine=%ums jitterFloor=%ums floor=%ums -> %ums",
                    hostMs, stockResult, jitterFloor, floorMs, result);
            }
        }

        void __fastcall ApplySendIntervalHook(void* net, void* /*edx*/, const int* payload, unsigned len)
        {
            const FnApplySendInterval original = reinterpret_cast<FnApplySendInterval>(g_ApplySendIntervalOriginal);
            if (original)
                original(net, payload, len);
            __try
            {
                ReclampAfterApply(payload, len);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                // The stock apply already ran; losing the re-clamp is harmless.
            }
        }
    }

    void InstallSendIntervalReclampIfPossible()
    {
        static std::atomic<bool> done{ false };
        if (done.exchange(true))
            return;
        const uint32_t floorMs = g_SendIntervalFloorMs.load(std::memory_order_acquire);
        if (floorMs == 0)
        {
            LogShimA(LogLevel::Info, "net",
                "[OpenShimNet] send_interval: re-clamp off (NetMinSendIntervalMs = 0 or optimizer off)");
            return;
        }
        // Literal names so patch_registration_tests can check them against
        // scripts/patches.json.
        const uint32_t applyAddr = HookEngine::ResolveNamedAddress("Net::ApplySendInterval");
        const uint32_t intervalAddr = HookEngine::ResolveNamedAddress("Net::SendInterval");
        const uint32_t gapAddr = HookEngine::ResolveNamedAddress("Net::InboundGapMax");
        const uintptr_t divisorAddr = EngineGlobals::NetTunableAddress(EngineGlobals::NetTunable::DivisorMPPI2NPPI);
        if (!applyAddr || !intervalAddr || !gapAddr || !divisorAddr)
        {
            LogShimA(LogLevel::Warn, "net",
                "[OpenShimNet] send_interval: an address did not resolve; re-clamp not installed");
            return;
        }
        g_SendIntervalAddr = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(intervalAddr));
        g_InboundGapMaxAddr = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(gapAddr));
        g_DivisorMPPI2NPPIAddr = reinterpret_cast<volatile uint32_t*>(divisorAddr);
        if (!InstallInlineDetour32(g_ApplySendIntervalDetour, applyAddr, reinterpret_cast<void*>(ApplySendIntervalHook),
                                   sizeof(kApplySendIntervalStolen), kApplySendIntervalStolen,
                                   sizeof(kApplySendIntervalStolen), &g_ApplySendIntervalOriginal))
        {
            LogShimA(LogLevel::Warn, "net",
                "[OpenShimNet] send_interval: Net::ApplySendInterval at 0x%08X failed its byte guard; re-clamp not installed",
                applyAddr);
            return;
        }
        LogShimA(LogLevel::Info, "net",
            "[OpenShimNet] send_interval: installed Net::ApplySendInterval 0x%08X floor=%ums", applyAddr, floorMs);
    }

    void InitializeNetworkOptimizer()
    {
        InitOnceExecuteOnce(&g_NetworkInitOnce, InitializeNetworkOptimizerOnce, nullptr, nullptr);
    }

    void ShutdownNetworkOptimizer()
    {
        SocketTunnel::Stop();
        InterlockedExchange(&g_WakeStop, 1);
        InterlockedExchange(&g_DupStop, 1);
        InterlockedExchange(&g_GovStop, 1);
        InterlockedExchange(&g_AutoKickStop, 1);
        if (g_Config.govStart != 0 &&
            InterlockedCompareExchange(&g_GovObservationValid, 0, 0) != 0)
        {
            const LONG finalObserved = InterlockedCompareExchange(&g_GovLastObserved, 0, 0);
            const LONG finalBumps = InterlockedCompareExchange(&g_GovBumps, 0, 0);
            Logf("[OpenShimNet] governor_patch: shutdown snapshot bumps=%ld finalObserved=%ld target=%u",
                static_cast<long>(finalBumps),
                static_cast<long>(finalObserved),
                g_Config.govStart);
        }
        // Join before freeing anything the workers touch. Closing a thread
        // handle without waiting leaves its final iteration free to run
        // against state torn down below (the ring buffer, capture maps and
        // relay log). Mirrors the ShutdownBzrNetTrace contract: bounded wait,
        // then refuse to free what a still-running worker could reach.
        auto stopWorkerThread = [](void** slot) -> bool
        {
            if (!*slot)
                return true;
            const DWORD wait =
                WaitForSingleObject(static_cast<HANDLE>(*slot), 1500);
            if (wait != WAIT_OBJECT_0)
                return false;
            CloseHandle(static_cast<HANDLE>(*slot));
            *slot = nullptr;
            return true;
        };
        const bool wakeStopped = stopWorkerThread(reinterpret_cast<void**>(&g_WakeThread));
        const bool dupStopped = stopWorkerThread(reinterpret_cast<void**>(&g_DupThread));
        const bool govScanStopped = stopWorkerThread(reinterpret_cast<void**>(&g_GovScanThread));
        const bool govPatchStopped = stopWorkerThread(reinterpret_cast<void**>(&g_GovPatchThread));
        const bool autoKickStopped = stopWorkerThread(reinterpret_cast<void**>(&g_AutoKickThread));
        const bool allStopped = wakeStopped && dupStopped && govScanStopped &&
                                govPatchStopped && autoKickStopped;
        // The wake sender is owned by ReorderWakeThread, which reads and
        // recreates g_WakeSender without a lock. Closing it before that worker
        // is joined let its final iteration send through a closed (and
        // potentially recycled) SOCKET value, or leak a sender it had just
        // created. Close it only after the owning thread has been joined.
        if (wakeStopped && g_WakeSender != INVALID_SOCKET && g_RealCloseSocket)
        {
            g_RealCloseSocket(g_WakeSender);
            g_WakeSender = INVALID_SOCKET;
        }
        if (!allStopped)
        {
            Logf("[OpenShimNet] shutdown: workers exceeded join window "
                 "wake=%d dup=%d govScan=%d govPatch=%d autoKick=%d; leaking "
                 "shared buffers rather than freeing under live threads",
                 static_cast<int>(wakeStopped), static_cast<int>(dupStopped),
                 static_cast<int>(govScanStopped),
                 static_cast<int>(govPatchStopped),
                 static_cast<int>(autoKickStopped));
        }
        LogOutboundBurstSummary();
        if (allStopped)
        {
            FlushBufferLog();
            // Free under g_BufferLogLock: game Winsock threads keep calling
            // BufferLogEvent (which holds the lock while it writes the ring)
            // until ExitProcess, so freeing without it raced live writers
            // (#1405).
            AcquireSRWLockExclusive(&g_BufferLogLock);
            g_BufferLogEnabled = false;
            if (g_BufferLogRing)
            {
                HeapFree(GetProcessHeap(), 0, g_BufferLogRing);
                g_BufferLogRing = nullptr;
            }
            ReleaseSRWLockExclusive(&g_BufferLogLock);
            AcquireSRWLockExclusive(&g_PendingCaptureLock);
            g_PendingCaptureIo.clear();
            ReleaseSRWLockExclusive(&g_PendingCaptureLock);
            AcquireSRWLockExclusive(&g_WebSocketCaptureLock);
            g_WebSocketCapture.clear();
            ReleaseSRWLockExclusive(&g_WebSocketCaptureLock);
            AcquireSRWLockExclusive(&g_RelayControlLogLock);
            if (g_RelayControlLog)
            {
                std::fclose(g_RelayControlLog);
                g_RelayControlLog = nullptr;
            }
            ReleaseSRWLockExclusive(&g_RelayControlLogLock);
        }
    }

    bool GetMatchmakingRedirectTarget(char* out, size_t outSize)
    {
        if (!out || outSize == 0)
            return false;
        out[0] = '\0';
        // Without the resolver hook the configured value redirects nothing.
        if (!g_RealGetAddrInfoA || g_Config.matchmakingRedirectAddress.empty())
            return false;
        std::snprintf(out, outSize, "%s", g_Config.matchmakingRedirectAddress.c_str());
        return true;
    }

    bool GetLaunchServerHost(char* out, size_t outSize)
    {
        if (!out || outSize == 0)
            return false;
        std::snprintf(out, outSize, "%s", GetLaunchServerHostCached().c_str());
        return true;
    }

    void SetMatchmakingServerOverride(const char* host, bool allowOfficialFallback)
    {
        AcquireSRWLockExclusive(&g_ServerOverrideLock);
        g_ServerOverrideHost = host ? host : "";
        g_OverrideAllowOfficialFallback.store(allowOfficialFallback);
        ReleaseSRWLockExclusive(&g_ServerOverrideLock);
        g_OverrideAttemptPending.store(false);
        g_OverrideReached.store(false);
        LanNoAuth::SelectEndpoint(host,!allowOfficialFallback);
        Logf("[OpenShimNet] Matchmaking server override %s%s",
            host && *host ? "set to " : "cleared",
            host && *host ? host : "");
    }

    bool GetMatchmakingServerOverride(char* out, size_t outSize)
    {
        if (!out || outSize == 0)
            return false;
        std::string host;
        CopyServerOverrideHost(host);
        std::snprintf(out, outSize, "%s", host.c_str());
        return !host.empty();
    }

    bool GetBzrNetEffectiveEndpoint(std::string& hostPort, bool& official)
    {
        AcquireSRWLockShared(&g_EffectiveEndpointLock);
        hostPort = g_EffectiveEndpoint;
        official = g_EffectiveEndpointOfficial;
        ReleaseSRWLockShared(&g_EffectiveEndpointLock);
        return !hostPort.empty();
    }

    bool BzrNetLookupHookInstalled()
    {
        return g_RealGetAddrInfoA != nullptr;
    }

    bool RecycleBzrNetWebSocket()
    {
        if (!g_RealShutdown || !g_RealGetPeerName)
            return false;

        struct RecycleCandidate
        {
            SOCKET socket = INVALID_SOCKET;
            uint32_t socketId = 0;
        };

        std::vector<RecycleCandidate> candidates;
        AcquireSRWLockShared(&g_SocketLock);
        candidates.reserve(g_Sockets.size());
        for (const auto& entry : g_Sockets)
        {
            // BZRNet control traffic is TCP. Requiring the tracked socket type
            // prevents an unrelated socket using remote port 1337 from being
            // selected solely by its endpoint.
            if (entry.second.socketId != 0 &&
                entry.second.type == SOCK_STREAM &&
                !entry.second.recycled)
            {
                candidates.push_back({ entry.first, entry.second.socketId });
            }
        }
        ReleaseSRWLockShared(&g_SocketLock);

        uint32_t recycled = 0;
        for (const RecycleCandidate& candidate : candidates)
        {
            const SOCKET s = candidate.socket;
            sockaddr_storage peer = {};
            int peerLen = static_cast<int>(sizeof(peer));
            if (g_RealGetPeerName(s, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0)
                continue;

            uint16_t port = 0;
            if (!TryGetSockaddrPort(reinterpret_cast<const sockaddr*>(&peer), peerLen, &port) ||
                !IsBzrNetWebSocketPort(port))
            {
                continue;
            }
            // A selected port can be a common one (443, 8080): there, only
            // close a socket to an address a BZRNet lookup resolved.
            if (port != kBzrNetWebSocketPort &&
                !IsRecordedLookupAddress(reinterpret_cast<const sockaddr*>(&peer), peerLen))
            {
                continue;
            }

            bool identityMatched = false;
            int shutdownResult = SOCKET_ERROR;
            int shutdownError = 0;

            // Never call closesocket() behind Boost.Asio / websocketpp's back:
            // destroying the OS handle while an HTTP 101 handshake WSARecv
            // completion is already queued in IOCP makes BZRNetInterface's
            // on_open handler call remote_endpoint() -> getpeername() on a
            // closed handle (WSAENOTSOCK / 10038), throwing an uncaught
            // boost::system::system_error on the main thread -> std::terminate
            // (and risks handle reuse before Boost.Asio closes its socket).
            // shutdown(SD_BOTH) keeps the handle valid so getpeername() still
            // succeeds if on_open fires, sends TCP FIN to the peer, and forces
            // websocketpp's next send/recv to fail with WSAESHUTDOWN / EOF so
            // Boost.Asio closes the socket cleanly through Hook_closesocket().
            // Re-check the monotonic identity and type under the table lock
            // immediately before calling shutdown().
            AcquireSRWLockExclusive(&g_SocketLock);
            const auto it = g_Sockets.find(s);
            if (it != g_Sockets.end() &&
                it->second.socketId == candidate.socketId &&
                it->second.type == SOCK_STREAM &&
                !it->second.recycled)
            {
                identityMatched = true;
                shutdownResult = g_RealShutdown(s, SD_BOTH);
                if (shutdownResult == 0)
                {
                    it->second.recycled = true;
                }
                else
                {
                    shutdownError = g_RealWSAGetLastError ? g_RealWSAGetLastError() : -1;
                }
            }
            ReleaseSRWLockExclusive(&g_SocketLock);

            if (!identityMatched)
            {
                Logf("[OpenShimNet] recycle skipped reused socket sock=0x%08X expectedSid=%u",
                    static_cast<unsigned>(s), candidate.socketId);
                continue;
            }

            if (shutdownResult != 0)
            {
                Logf("[OpenShimNet] recycle shutdown failed sock=0x%08X err=%d",
                    static_cast<unsigned>(s), shutdownError);
                continue;
            }

            Logf("[OpenShimNet] recycling bzrnet_ws sock=0x%08X sid=%u peer=%s (shutdown)",
                static_cast<unsigned>(s),
                candidate.socketId,
                FormatSockaddr(reinterpret_cast<const sockaddr*>(&peer), peerLen).c_str());
            ++recycled;
        }

        Logf("[OpenShimNet] RecycleBzrNetWebSocket recycled=%u candidates=%u",
            recycled, static_cast<unsigned>(candidates.size()));
        return recycled > 0;
    }
}
