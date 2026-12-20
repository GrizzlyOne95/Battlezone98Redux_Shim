// Opt-in WebSocket snapshots for external live-world spectators.
#include "game_state_broadcast.h"
#include "game_state_broadcast_policy.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "openshim_layout.h"
#include "shim_log.h"

#include <Windows.h>
#include <winhttp.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iomanip>
#include <locale>
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = GameStateBroadcastPolicy;

        constexpr size_t kMaxObjects = 4096;
        // Objects a delayed feed may hold across all its frames (148 bytes
        // each, so about 28 MB). A new frame that would pass it is dropped,
        // so the held ones still go out on time and the feed shows a gap.
        constexpr size_t kMaxDelayedObjects = 196608;
        constexpr ULONGLONG kSampleIntervalMs = 100;
        constexpr size_t kQueueCapacity = 2;
        constexpr const char* kComponent = "game_state_broadcast";

        struct ObjectSample
        {
            uint32_t handle = 0;
            int32_t team = 0;
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
            float forwardX = 0.0f;
            float forwardY = 0.0f;
            float forwardZ = 0.0f;
            // GameObject healthRatio clamped to 0..1; hasHealth false when unreadable.
            float health = 0.0f;
            bool hasHealth = false;
            char className[96] = {};
            // The object's ODF name (e.g. "avtank"); empty when unreadable.
            char odf[Hooks::kProducerBuildMenuTokenLen + 1] = {};
        };

        // Maximum capacity of the queued mission name buffer (64 when LongMapNameFix is active).
        constexpr size_t kMapNameLen = static_cast<size_t>(Hooks::kQueuedLoadNameBufferLen);

        struct Snapshot
        {
            uint64_t sequence = 0;
            uint64_t tickMs = 0;
            Policy::View view = Policy::View::OwnTeam;
            uint32_t delayMs = 0;
            int32_t localTeam = 0; // own-team view only
            char map[kMapNameLen + 1] = {}; // mission stem; empty when unreadable
            uint32_t objectCount = 0;
            uint64_t droppedSnapshots = 0;
            std::array<ObjectSample, kMaxObjects> objects = {};
        };

        std::mutex g_QueueMutex;
        std::mutex g_LifecycleMutex;
        std::condition_variable g_QueueChanged;
        std::array<Snapshot, kQueueCapacity> g_Queue = {};
        size_t g_QueueHead = 0;
        size_t g_QueueCount = 0;
        uint64_t g_DroppedSnapshots = 0;
        std::atomic<bool> g_StopWriter{ false };
        bool g_WriterStarted = false;
        std::atomic<bool> g_ShutdownRequested{ false };
        // Heap-held and never destroyed at process exit on purpose. When the
        // game leaves through exit() without the plugin shutdown having run,
        // Windows kills the worker first and the CRT then runs this module's
        // atexit destructors during DLL_PROCESS_DETACH. A namespace-scope
        // std::thread is still joinable there, and ~thread() calls
        // std::terminate(): the fail-fast abort seen in every ingame-test
        // session that had the broadcast on (dump 20368, 2026-12-11).
        std::thread* g_Writer = nullptr;

        bool g_ConfigRead = false;
        bool g_Enabled = false;
        std::string g_Url;
        // [Diagnostics] GameStateBroadcastFile: the same frames as JSON Lines
        // in logs\game_state_broadcast.jsonl.
        bool g_FileSink = false;
        std::wstring g_FilePath;
        bool g_MultiplayerAllTeams = false;
        uint32_t g_MultiplayerDelaySec = Policy::kDefaultMultiplayerDelaySec;
        ULONGLONG g_LastSampleMs = 0;
        uint64_t g_NextSequence = 1;

        // Game thread only: the plan the last sample used, and the frames a
        // delayed feed holds until their delay has passed.
        struct DelayedFrame
        {
            uint64_t sequence = 0;
            uint64_t tickMs = 0;
            Policy::Plan plan;
            char map[kMapNameLen + 1] = {};
            std::vector<ObjectSample> objects;
        };
        bool g_HavePlan = false;
        Policy::Plan g_LastPlan;
        std::deque<DelayedFrame> g_Delayed;
        size_t g_DelayedObjects = 0;

        void AppendJsonString(std::ostringstream& out, const char* value)
        {
            out << '"';
            if (value)
            {
                for (const unsigned char* p = reinterpret_cast<const unsigned char*>(value); *p; ++p)
                {
                    switch (*p)
                    {
                    case '"': out << "\\\""; break;
                    case '\\': out << "\\\\"; break;
                    case '\b': out << "\\b"; break;
                    case '\f': out << "\\f"; break;
                    case '\n': out << "\\n"; break;
                    case '\r': out << "\\r"; break;
                    case '\t': out << "\\t"; break;
                    default:
                        if (*p < 0x20)
                            out << "?";
                        else
                            out << static_cast<char>(*p);
                        break;
                    }
                }
            }
            out << '"';
        }

        std::string FormatSnapshot(const Snapshot& snapshot)
        {
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << std::fixed << std::setprecision(3);
            out << "{\"schema\":\"openshim.game_state\",\"version\":1,\"sequence\":"
                << snapshot.sequence << ",\"tick_ms\":" << snapshot.tickMs
                << ",\"dropped_snapshots\":" << snapshot.droppedSnapshots
                << ",\"view\":\"" << Policy::ViewName(snapshot.view) << '"'
                << ",\"delay_ms\":" << snapshot.delayMs;
            if (snapshot.view == Policy::View::OwnTeam)
                out << ",\"local_team\":" << snapshot.localTeam;
            if (snapshot.map[0])
            {
                out << ",\"map\":";
                AppendJsonString(out, snapshot.map);
            }
            out << ",\"objects\":[";
            for (uint32_t i = 0; i < snapshot.objectCount; ++i)
            {
                const ObjectSample& object = snapshot.objects[i];
                if (i != 0)
                    out << ',';
                out << "{\"handle\":" << object.handle << ",\"team\":" << object.team
                    << ",\"position\":[" << object.x << ',' << object.y << ',' << object.z
                    << "],\"forward\":[" << object.forwardX << ',' << object.forwardY << ','
                    << object.forwardZ << "],\"class\":";
                AppendJsonString(out, object.className);
                if (object.odf[0])
                {
                    out << ",\"odf\":";
                    AppendJsonString(out, object.odf);
                }
                if (object.hasHealth)
                    out << ",\"health\":" << object.health;
                out << '}';
            }
            out << "]}";
            return out.str();
        }

        struct WinHttpApi
        {
            HMODULE module = nullptr;
            decltype(&WinHttpOpen) open = nullptr;
            decltype(&WinHttpConnect) connect = nullptr;
            decltype(&WinHttpOpenRequest) openRequest = nullptr;
            decltype(&WinHttpSendRequest) sendRequest = nullptr;
            decltype(&WinHttpReceiveResponse) receiveResponse = nullptr;
            decltype(&WinHttpSetOption) setOption = nullptr;
            decltype(&WinHttpSetTimeouts) setTimeouts = nullptr;
            decltype(&WinHttpCrackUrl) crackUrl = nullptr;
            decltype(&WinHttpWebSocketCompleteUpgrade) completeUpgrade = nullptr;
            decltype(&WinHttpWebSocketSend) webSocketSend = nullptr;
            decltype(&WinHttpWebSocketClose) webSocketClose = nullptr;
            decltype(&WinHttpCloseHandle) closeHandle = nullptr;

            bool Load()
            {
                module = LoadLibraryW(L"winhttp.dll");
                if (!module)
                    return false;
#define LOAD_WINHTTP(member, name) member = reinterpret_cast<decltype(member)>(GetProcAddress(module, name))
                LOAD_WINHTTP(open, "WinHttpOpen");
                LOAD_WINHTTP(connect, "WinHttpConnect");
                LOAD_WINHTTP(openRequest, "WinHttpOpenRequest");
                LOAD_WINHTTP(sendRequest, "WinHttpSendRequest");
                LOAD_WINHTTP(receiveResponse, "WinHttpReceiveResponse");
                LOAD_WINHTTP(setOption, "WinHttpSetOption");
                LOAD_WINHTTP(setTimeouts, "WinHttpSetTimeouts");
                LOAD_WINHTTP(crackUrl, "WinHttpCrackUrl");
                LOAD_WINHTTP(completeUpgrade, "WinHttpWebSocketCompleteUpgrade");
                LOAD_WINHTTP(webSocketSend, "WinHttpWebSocketSend");
                LOAD_WINHTTP(webSocketClose, "WinHttpWebSocketClose");
                LOAD_WINHTTP(closeHandle, "WinHttpCloseHandle");
#undef LOAD_WINHTTP
                return open && connect && openRequest && sendRequest && receiveResponse &&
                       setOption && setTimeouts && crackUrl && completeUpgrade && webSocketSend &&
                       webSocketClose && closeHandle;
            }
        };

        struct WinHttpWebSocket
        {
            WinHttpApi* api = nullptr;
            HINTERNET session = nullptr;
            HINTERNET connection = nullptr;
            HINTERNET socket = nullptr;

            explicit WinHttpWebSocket(WinHttpApi& value) : api(&value) {}
            ~WinHttpWebSocket() { Close(); }

            void Close() noexcept
            {
                if (!api)
                    return;
                if (socket)
                {
                    api->webSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
                    api->closeHandle(socket);
                    socket = nullptr;
                }
                if (connection)
                {
                    api->closeHandle(connection);
                    connection = nullptr;
                }
                if (session)
                {
                    api->closeHandle(session);
                    session = nullptr;
                }
            }

            bool Connect(const std::string& url, std::string& error)
            {
                Close();
                const int wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                                            url.c_str(), static_cast<int>(url.size()), nullptr, 0);
                if (wideLength <= 0)
                {
                    error = "URL is not valid UTF-8";
                    return false;
                }
                std::wstring wideUrl(static_cast<size_t>(wideLength), L'\0');
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.c_str(),
                                    static_cast<int>(url.size()), wideUrl.data(), wideLength);

                URL_COMPONENTS parts{};
                parts.dwStructSize = sizeof(parts);
                parts.dwSchemeLength = static_cast<DWORD>(-1);
                parts.dwHostNameLength = static_cast<DWORD>(-1);
                parts.dwUrlPathLength = static_cast<DWORD>(-1);
                parts.dwExtraInfoLength = static_cast<DWORD>(-1);
                if (!api->crackUrl(wideUrl.c_str(), 0, 0, &parts) || !parts.lpszScheme || !parts.lpszHostName)
                {
                    error = "could not parse WebSocket URL";
                    return false;
                }
                const std::wstring scheme(parts.lpszScheme, parts.dwSchemeLength);
                const bool secure = _wcsicmp(scheme.c_str(), L"wss") == 0;
                if (!secure && _wcsicmp(scheme.c_str(), L"ws") != 0)
                {
                    error = "URL scheme must be ws or wss";
                    return false;
                }
                const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
                std::wstring path = parts.dwUrlPathLength
                    ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength)
                    : L"/";
                if (parts.dwExtraInfoLength)
                    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
                const INTERNET_PORT port = parts.nPort ? parts.nPort : (secure ? 443 : 80);

                session = api->open(L"BZR-OpenShim-GameState/1",
                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                if (!session)
                    session = api->open(L"BZR-OpenShim-GameState/1",
                                        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                if (!session)
                {
                    error = "WinHttpOpen failed (" + std::to_string(GetLastError()) + ")";
                    return false;
                }
                api->setTimeouts(session, 5000, 5000, 5000, 5000);
                connection = api->connect(session, host.c_str(), port, 0);
                if (!connection)
                {
                    error = "WinHttpConnect failed (" + std::to_string(GetLastError()) + ")";
                    Close();
                    return false;
                }
                HINTERNET request = api->openRequest(connection, L"GET", path.c_str(), nullptr,
                                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                      secure ? WINHTTP_FLAG_SECURE : 0);
                if (!request)
                {
                    error = "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
                    Close();
                    return false;
                }
                const bool upgraded = api->setOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET,
                                                     nullptr, 0) &&
                    api->sendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                     WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    api->receiveResponse(request, nullptr);
                if (!upgraded)
                {
                    error = "WebSocket handshake failed (" + std::to_string(GetLastError()) + ")";
                    api->closeHandle(request);
                    Close();
                    return false;
                }
                socket = api->completeUpgrade(request, 0);
                api->closeHandle(request);
                if (!socket)
                {
                    error = "WebSocket upgrade failed (" + std::to_string(GetLastError()) + ")";
                    Close();
                    return false;
                }
                DWORD keepAliveIntervalMs = 30000;
                api->setOption(socket, WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL,
                               &keepAliveIntervalMs, sizeof(keepAliveIntervalMs));
                return true;
            }

            bool SendText(const std::string& message, std::string& error)
            {
                if (message.size() > MAXDWORD)
                {
                    error = "WebSocket frame exceeds the WinHTTP size limit";
                    return false;
                }
                const DWORD result = api->webSocketSend(socket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                                        const_cast<char*>(message.data()),
                                                        static_cast<DWORD>(message.size()));
                if (result != NO_ERROR)
                {
                    error = "WebSocket send failed (" + std::to_string(result) + ")";
                    return false;
                }
                return true;
            }
        };

        void NoteDroppedSnapshot()
        {
            std::lock_guard<std::mutex> lock(g_QueueMutex);
            ++g_DroppedSnapshots;
        }

        // JSON Lines file sink, written by the worker thread only.
        struct FileSink
        {
            std::wstring path;
            HANDLE file = INVALID_HANDLE_VALUE;
            uint64_t bytes = 0;
            bool failed = false;

            ~FileSink() { Close(); }

            void Close() noexcept
            {
                if (file != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(file);
                    file = INVALID_HANDLE_VALUE;
                }
            }

            bool WriteRaw(const std::string& line)
            {
                DWORD written = 0;
                if (!WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) ||
                    written != line.size())
                    return false;
                bytes += written;
                return true;
            }

            // A new file each session (and on rotation) starts with stream_start.
            bool Open(const char* map)
            {
                Close();
                const std::filesystem::path target(path);
                Layout::Detail::EnsureDirectory(target.parent_path());
                file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE)
                    return false;
                bytes = 0;
                return WriteRaw(Policy::FormatStreamStart(GetCurrentProcessId(), map) + "\n");
            }

            void Write(const std::string& message, const char* map)
            {
                if (failed || path.empty())
                    return;
                const std::string line = message + "\n";
                if (file != INVALID_HANDLE_VALUE &&
                    Policy::ShouldRotateFile(bytes, line.size(), Policy::kMaxFileSinkBytes))
                {
                    Close();
                    const std::wstring previous = path + L".1";
                    MoveFileExW(path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING);
                }
                if (file == INVALID_HANDLE_VALUE && !Open(map))
                {
                    const DWORD error = GetLastError();
                    failed = true;
                    Close();
                    LogShimA(LogLevel::Warn, kComponent, "could not open the game-state file (%lu); file output off",
                             static_cast<unsigned long>(error));
                    return;
                }
                if (!WriteRaw(line))
                {
                    const DWORD error = GetLastError();
                    failed = true;
                    Close();
                    LogShimA(LogLevel::Warn, kComponent, "game-state file write failed (%lu); file output off",
                             static_cast<unsigned long>(error));
                }
            }
        };

        // One worker: formats each queued snapshot once, writes it to the file
        // sink (when on) and sends it to the receiver (when a URL is set).
        // While the receiver is down the worker does not sleep: it keeps
        // draining the queue for the file and only retries the connection once
        // the reconnect delay has passed, dropping the receiver's copy meanwhile.
        void WriterMain(std::string url, std::wstring filePath)
        {
            const bool useSocket = !url.empty();
            WinHttpApi api;
            const bool socketAvailable = useSocket && api.Load();
            if (useSocket && !socketAvailable)
                LogShimA(LogLevel::Warn, kComponent, "WinHTTP WebSocket support is unavailable");
            if (!socketAvailable && filePath.empty())
                return;
            std::unique_ptr<Snapshot> snapshot(new (std::nothrow) Snapshot());
            if (!snapshot)
            {
                LogShimA(LogLevel::Warn, kComponent, "could not allocate writer snapshot");
                return;
            }

            FileSink sink;
            sink.path = std::move(filePath);
            WinHttpWebSocket socket(api);
            uint32_t reconnectDelay = Policy::kFirstReconnectDelayMs;
            ULONGLONG nextConnectMs = 0;
            bool connected = false;
            for (;;)
            {
                {
                    std::unique_lock<std::mutex> lock(g_QueueMutex);
                    g_QueueChanged.wait(lock, [] { return g_StopWriter.load(std::memory_order_acquire) || g_QueueCount != 0; });
                    if (g_QueueCount == 0 && g_StopWriter.load(std::memory_order_acquire))
                        break;
                    *snapshot = g_Queue[g_QueueHead];
                    g_QueueHead = (g_QueueHead + 1) % kQueueCapacity;
                    --g_QueueCount;
                }

                std::string message;
                try
                {
                    message = FormatSnapshot(*snapshot);
                }
                catch (...)
                {
                    LogShimA(LogLevel::Warn, kComponent, "snapshot formatting failed; stopping sender");
                    break;
                }

                sink.Write(message, snapshot->map);
                if (!socketAvailable)
                    continue;

                std::string error;
                if (!connected)
                {
                    if (GetTickCount64() < nextConnectMs)
                    {
                        NoteDroppedSnapshot();
                        continue;
                    }
                    bool ok = socket.Connect(url, error);
                    if (!ok)
                        LogShimA(LogLevel::Warn, kComponent, "WebSocket connect failed: %s", error.c_str());
                    if (ok && !socket.SendText(Policy::FormatStreamStart(GetCurrentProcessId(), snapshot->map), error))
                    {
                        LogShimA(LogLevel::Warn, kComponent, "WebSocket start frame failed: %s", error.c_str());
                        socket.Close();
                        ok = false;
                    }
                    if (!ok)
                    {
                        NoteDroppedSnapshot();
                        nextConnectMs = GetTickCount64() + reconnectDelay;
                        reconnectDelay = Policy::NextReconnectDelayMs(reconnectDelay);
                        continue;
                    }
                    connected = true;
                    reconnectDelay = Policy::kFirstReconnectDelayMs;
                    LogShimA(LogLevel::Info, kComponent, "connected to spectator receiver");
                }

                if (!socket.SendText(message, error))
                {
                    NoteDroppedSnapshot();
                    LogShimA(LogLevel::Warn, kComponent, "WebSocket send failed: %s", error.c_str());
                    socket.Close();
                    connected = false;
                    nextConnectMs = GetTickCount64() + reconnectDelay;
                    reconnectDelay = Policy::NextReconnectDelayMs(reconnectDelay);
                }
            }
        }

        bool StartWriter(const std::string& url, const std::wstring& filePath)
        {
            std::lock_guard<std::mutex> lifecycleLock(g_LifecycleMutex);
            if (g_ShutdownRequested.load(std::memory_order_acquire))
                return false;
            if (g_WriterStarted)
                return true;
            try
            {
                {
                    std::lock_guard<std::mutex> lock(g_QueueMutex);
                    g_StopWriter = false;
                    g_QueueHead = 0;
                    g_QueueCount = 0;
                    g_DroppedSnapshots = 0;
                }
                g_Writer = new std::thread(WriterMain, url, filePath);
                g_WriterStarted = true;
                return true;
            }
            catch (...)
            {
                LogShimA(LogLevel::Warn, kComponent, "could not start stream writer");
                return false;
            }
        }

        void QueueSnapshot(const Snapshot& snapshot)
        {
            {
                std::lock_guard<std::mutex> lock(g_QueueMutex);
                if (g_StopWriter.load(std::memory_order_acquire))
                    return;
                if (g_QueueCount == kQueueCapacity)
                {
                    g_QueueHead = (g_QueueHead + 1) % kQueueCapacity;
                    --g_QueueCount;
                    ++g_DroppedSnapshots;
                }
                const size_t tail = (g_QueueHead + g_QueueCount) % kQueueCapacity;
                g_Queue[tail] = snapshot;
                ++g_QueueCount;
            }
            g_QueueChanged.notify_one();
        }
    }

    namespace
    {
        bool ReadMultiplayerDelaySec(uint32_t& out)
        {
            std::string text;
            long long seconds = 0;
            if (!TryGetUserConfigString("Diagnostics", "GameStateBroadcastMultiplayerDelaySeconds", text) ||
                !Policy::ParseDelaySeconds(text, seconds))
                return false;
            out = Policy::ClampMultiplayerDelaySec(seconds);
            return true;
        }

        // GameObject healthRatio: the float GameObject::Save writes as
        // "healthRatio" at complete+0x200 (career_stats.cpp FIELD EVIDENCE;
        // also read by mru_class.cpp and local_damage.cpp). It is the value
        // the network keeps in step. NaN when unreadable.
        constexpr size_t kGameObjectHealthRatioOffset = 0x200;

        float ReadHealthRatio(const void* object) noexcept
        {
            __try
            {
                return *reinterpret_cast<const volatile float*>(static_cast<const uint8_t*>(object) +
                                                                kGameObjectHealthRatioOffset);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return NAN;
            }
        }

        // The current mission's short name (the buffer the shell fills when a
        // mission is queued for load; autosave.cpp reads it for save labels),
        // as a stem without ".bzn". Empty when the row is unbound or unreadable.
        void ReadMapStemRaw(char (&raw)[kMapNameLen + 1]) noexcept
        {
            raw[0] = '\0';
            const uintptr_t address = Hooks::QueuedLoadNameBufferAddr();
            if (!address)
                return;
            const size_t cap = Hooks::QueuedLoadNameBufferCapacity();
            const size_t limit = cap < kMapNameLen ? cap : kMapNameLen;
            __try
            {
                const auto* text = reinterpret_cast<const volatile char*>(address);
                size_t i = 0;
                for (; i < limit && text[i]; ++i)
                    raw[i] = text[i];
                raw[i] = '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                raw[0] = '\0';
            }
        }

        void ReadMapStem(char (&out)[kMapNameLen + 1])
        {
            char raw[kMapNameLen + 1] = {};
            ReadMapStemRaw(raw);
            Policy::CopyToken(raw, out, sizeof(out));
            Policy::StripBznSuffix(out);
        }

        // The local player's team, or INT_MIN when no player object is
        // readable (the own-team view then sends no objects).
        int LocalPlayerTeam()
        {
            void* const user = Hooks::TryGetHeadlightPlayerObject();
            return user ? Hooks::GetGameObjectActualTeam(user) : INT_MIN;
        }

        // Fills out[] with the objects the plan allows; returns the count.
        uint32_t SampleObjects(const Policy::Plan& plan, int localTeam, ObjectSample* out, size_t capacity)
        {
            if (plan.view == Policy::View::OwnTeam && !Policy::IsRealTeam(localTeam))
                return 0;
            void* objects[kMaxObjects] = {};
            const size_t count = Hooks::CollectLiveGameObjectsFromArena(objects, kMaxObjects);
            uint32_t written = 0;
            for (size_t i = 0; i < count && written < capacity; ++i)
            {
                void* const objectPtr = objects[i];
                float position[3] = {};
                float forward[3] = {};
                int handle = 0;
                const int team = Hooks::GetGameObjectActualTeam(objectPtr);
                if (team == INT_MIN || !Policy::IncludeObject(plan.view, team, localTeam))
                    continue;
                if (!Hooks::TryGetGameObjectHandleValue(objectPtr, handle) ||
                    !Hooks::TryGetGameObjectWorldPose(objectPtr, position, forward))
                    continue;
                if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]) ||
                    !std::isfinite(forward[0]) || !std::isfinite(forward[1]) || !std::isfinite(forward[2]))
                    continue;

                ObjectSample sample = {};
                sample.handle = handle;
                sample.team = team;
                sample.x = position[0];
                sample.y = position[1];
                sample.z = position[2];
                sample.forwardX = forward[0];
                sample.forwardY = forward[1];
                sample.forwardZ = forward[2];
                Hooks::TryGetRttiClassName(objectPtr, sample.className, sizeof(sample.className));
                char odf[Hooks::kProducerBuildMenuTokenLen + 1] = {};
                if (Hooks::TryGetObjectOdfToken(objectPtr, odf))
                    Policy::CopyToken(odf, sample.odf, sizeof(sample.odf));
                sample.hasHealth = Policy::HealthFraction(ReadHealthRatio(objectPtr), sample.health);
                out[written++] = sample;
            }
            return written;
        }

        void ClearDelayedFrames()
        {
            g_Delayed.clear();
            g_DelayedObjects = 0;
        }

        void StampDroppedAndQueue(Snapshot& snapshot)
        {
            {
                std::lock_guard<std::mutex> lock(g_QueueMutex);
                snapshot.droppedSnapshots = g_DroppedSnapshots;
            }
            QueueSnapshot(snapshot);
        }

        // Sends every held frame whose delay has passed, oldest first.
        void SendDueDelayedFrames(ULONGLONG now, Snapshot& scratch)
        {
            while (!g_Delayed.empty() &&
                   Policy::DueForSend(g_Delayed.front().tickMs, now, g_Delayed.front().plan.delayMs))
            {
                DelayedFrame& frame = g_Delayed.front();
                scratch.sequence = frame.sequence;
                scratch.tickMs = frame.tickMs;
                scratch.view = frame.plan.view;
                scratch.delayMs = frame.plan.delayMs;
                scratch.localTeam = 0;
                std::memcpy(scratch.map, frame.map, sizeof(scratch.map));
                scratch.objectCount = static_cast<uint32_t>(frame.objects.size());
                std::copy(frame.objects.begin(), frame.objects.end(), scratch.objects.begin());
                g_DelayedObjects -= frame.objects.size();
                g_Delayed.pop_front();
                StampDroppedAndQueue(scratch);
            }
        }
    }

    void TickGameStateBroadcast() noexcept
    {
        if (g_ShutdownRequested.load(std::memory_order_acquire))
            return;
        if (!g_ConfigRead)
        {
            g_ConfigRead = true;
            g_Enabled = TryGetUserConfigBool("Diagnostics", "GameStateBroadcast", g_Enabled) && g_Enabled;
            g_FileSink = TryGetUserConfigBool("Diagnostics", "GameStateBroadcastFile", g_FileSink) && g_FileSink;
            if (!TryGetUserConfigString("Diagnostics", "GameStateBroadcastUrl", g_Url))
                g_Url.clear();
            if (g_Enabled && g_Url.empty() && !g_FileSink)
            {
                g_Enabled = false;
                LogShimA(LogLevel::Warn, kComponent,
                         "GameStateBroadcast is enabled, but GameStateBroadcastUrl is empty and "
                         "GameStateBroadcastFile is off; sender disabled");
            }
            if (g_Enabled && g_FileSink)
            {
                g_FilePath = (Layout::LogsDirectory() / L"game_state_broadcast.jsonl").wstring();
                if (Layout::GameRoot().empty())
                    g_FilePath.clear();
            }
            g_MultiplayerAllTeams =
                TryGetUserConfigBool("Diagnostics", "GameStateBroadcastMultiplayerAllTeams", g_MultiplayerAllTeams) &&
                g_MultiplayerAllTeams;
            ReadMultiplayerDelaySec(g_MultiplayerDelaySec);
            LogShimA(LogLevel::Info, kComponent,
                     "configured=%d intervalMs=%llu mpAllTeams=%d mpDelaySec=%u receiver=%d file=%d",
                     g_Enabled ? 1 : 0, static_cast<unsigned long long>(kSampleIntervalMs),
                     g_MultiplayerAllTeams ? 1 : 0, static_cast<unsigned>(g_MultiplayerDelaySec),
                     g_Url.empty() ? 0 : 1, (g_Enabled && !g_FilePath.empty()) ? 1 : 0);
        }
        if (!g_Enabled || !HookEngine::IsKnownBuild())
            return;

        const ULONGLONG now = GetTickCount64();
        if (now - g_LastSampleMs < kSampleIntervalMs || !StartWriter(g_Url, g_FilePath))
            return;
        g_LastSampleMs = now;

        const Policy::Plan plan =
            Policy::ChoosePlan(Hooks::IsSinglePlayerSession(), g_MultiplayerAllTeams, g_MultiplayerDelaySec);
        if (!g_HavePlan || plan != g_LastPlan)
        {
            // A change of view or delay (a session switch) drops what the old
            // plan held, so nothing sampled under one rule goes out under another.
            ClearDelayedFrames();
            g_HavePlan = true;
            g_LastPlan = plan;
            LogShimA(LogLevel::Info, kComponent, "view=%s delayMs=%u", Policy::ViewName(plan.view),
                     static_cast<unsigned>(plan.delayMs));
        }

        std::unique_ptr<Snapshot> snapshot(new (std::nothrow) Snapshot());
        if (!snapshot)
            return;
        char map[kMapNameLen + 1] = {};
        ReadMapStem(map);
        try
        {
            if (plan.delayMs == 0)
            {
                const int localTeam = plan.view == Policy::View::OwnTeam ? LocalPlayerTeam() : 0;
                snapshot->sequence = g_NextSequence++;
                snapshot->tickMs = now;
                snapshot->view = plan.view;
                snapshot->delayMs = 0;
                snapshot->localTeam = Policy::IsRealTeam(localTeam) ? localTeam : 0;
                std::memcpy(snapshot->map, map, sizeof(snapshot->map));
                snapshot->objectCount = SampleObjects(plan, localTeam, snapshot->objects.data(), kMaxObjects);
                StampDroppedAndQueue(*snapshot);
                return;
            }

            // Delayed full view: sample into the held frames (at most
            // kMaxDelayedFrames across the delay), then send the due ones.
            if (g_Delayed.empty() || now - g_Delayed.back().tickMs >= Policy::DelayedSampleIntervalMs(plan.delayMs))
            {
                const uint32_t count = SampleObjects(plan, 0, snapshot->objects.data(), kMaxObjects);
                const uint64_t sequence = g_NextSequence++;
                if (!g_Delayed.empty() && g_DelayedObjects + count > kMaxDelayedObjects)
                {
                    NoteDroppedSnapshot();
                }
                else
                {
                    DelayedFrame frame;
                    frame.sequence = sequence;
                    frame.tickMs = now;
                    frame.plan = plan;
                    std::memcpy(frame.map, map, sizeof(frame.map));
                    frame.objects.assign(snapshot->objects.begin(),
                                         snapshot->objects.begin() + static_cast<std::ptrdiff_t>(count));
                    g_Delayed.push_back(std::move(frame));
                    g_DelayedObjects += count;
                }
            }
            SendDueDelayedFrames(now, *snapshot);
        }
        catch (...)
        {
            // Out of memory for the held frames: drop them rather than stall.
            ClearDelayedFrames();
            NoteDroppedSnapshot();
        }
    }

    void ShutdownGameStateBroadcast() noexcept
    {
        g_ShutdownRequested.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lifecycleLock(g_LifecycleMutex);
        if (!g_WriterStarted)
            return;
        {
            std::lock_guard<std::mutex> lock(g_QueueMutex);
            g_StopWriter.store(true, std::memory_order_release);
        }
        g_QueueChanged.notify_one();
        if (g_Writer && g_Writer->joinable())
            g_Writer->join();
        delete g_Writer;
        g_Writer = nullptr;
        g_WriterStarted = false;
    }
}
