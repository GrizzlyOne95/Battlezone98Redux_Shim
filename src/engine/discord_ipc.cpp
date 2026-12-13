// discord_ipc.cpp
// BZR Open Shim - Discord Rich Presence transport worker. See discord_ipc.h.

#include "discord_ipc.h"

#include "shim_log.h"

#include <Windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace BZROpenShim::DiscordIpc
{
    namespace
    {
        using DiscordPresencePolicy::Snapshot;
        using DiscordPresencePolicy::Config;

        constexpr DWORD kIoTimeoutMs = 3000;
        constexpr DWORD kReconnectBackoffMs = 15000;
        constexpr DWORD kShutdownJoinMs = 10000;
        // A READY dispatch is a few hundred bytes; anything far beyond this
        // is not a frame we want to buffer.
        constexpr uint32_t kMaxFramePayload = 65536;

        std::mutex g_Mutex;
        std::string g_ApplicationId;
        Snapshot g_Latest;
        Config g_Config;
        bool g_HasSnapshot = false;
        uint64_t g_Sequence = 0;

        HANDLE g_Thread = nullptr;
        HANDLE g_StopEvent = nullptr;
        HANDLE g_WorkEvent = nullptr;
        volatile LONG g_Running = 0;

        // Ok = the transfer finished; Timeout = the deadline passed with
        // nothing (idle pipe, keep waiting); Broken = the pipe is gone
        // (EOF/error, drop and reconnect).
        enum class TransferResult : uint8_t
        {
            Ok,
            Timeout,
            Broken,
        };

        bool StopSignalled()
        {
            return g_StopEvent && WaitForSingleObject(g_StopEvent, 0) == WAIT_OBJECT_0;
        }

        void LogInfo(const char* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVA(LogLevel::Info, "discord", fmt, args);
            va_end(args);
        }

        void LogWarn(const char* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVA(LogLevel::Warn, "discord", fmt, args);
            va_end(args);
        }

        uint64_t NowMs()
        {
            return GetTickCount64();
        }

        void PutLe32(char* dst, uint32_t value)
        {
            dst[0] = static_cast<char>(value & 0xFF);
            dst[1] = static_cast<char>((value >> 8) & 0xFF);
            dst[2] = static_cast<char>((value >> 16) & 0xFF);
            dst[3] = static_cast<char>((value >> 24) & 0xFF);
        }

        uint32_t GetLe32(const char* src)
        {
            const auto* p = reinterpret_cast<const unsigned char*>(src);
            return static_cast<uint32_t>(p[0]) |
                   (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) |
                   (static_cast<uint32_t>(p[3]) << 24);
        }

        // One overlapped transfer with a deadline. Reads loop until `len`
        // bytes arrive; a timeout cancels and reaps the operation so the
        // pipe is never left with a live OVERLAPPED behind our back.
        TransferResult TransferWithDeadline(HANDLE pipe, bool write, char* data, size_t len,
                                            uint64_t deadlineMs)
        {
            size_t done = 0;
            while (done < len)
            {
                const uint64_t now = NowMs();
                if (now >= deadlineMs)
                    // Part of the buffer already arrived: the stream is out
                    // of frame sync, so only a reconnect recovers it.
                    return done > 0 ? TransferResult::Broken : TransferResult::Timeout;
                OVERLAPPED ov = {};
                ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (!ov.hEvent)
                    return TransferResult::Broken;
                const BOOL started = write
                    ? WriteFile(pipe, data + done, static_cast<DWORD>(len - done), nullptr, &ov)
                    : ReadFile(pipe, data + done, static_cast<DWORD>(len - done), nullptr, &ov);
                TransferResult result = TransferResult::Broken;
                if (started)
                {
                    DWORD transferred = 0;
                    if (GetOverlappedResult(pipe, &ov, &transferred, TRUE) != FALSE &&
                        transferred > 0)
                    {
                        done += transferred;
                        result = TransferResult::Ok;
                    }
                }
                else if (GetLastError() == ERROR_IO_PENDING)
                {
                    const uint64_t remainingMs = deadlineMs - now;
                    const DWORD remaining = static_cast<DWORD>(
                        remainingMs > 0x7FFFFFFF ? 0x7FFFFFFF : remainingMs);
                    if (WaitForSingleObject(ov.hEvent, remaining) == WAIT_OBJECT_0)
                    {
                        DWORD transferred = 0;
                        if (GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE &&
                            transferred > 0)
                        {
                            done += transferred;
                            result = TransferResult::Ok;
                        }
                    }
                    else
                    {
                        // Reap the cancelled operation before ov (on this
                        // stack) goes away: a timed wait could return with
                        // the I/O still pending and the kernel would later
                        // write into a dead frame. Pipe I/O completes
                        // promptly once cancelled, so this blocking wait is
                        // bounded. Bytes that raced in break the framing.
                        CancelIoEx(pipe, &ov);
                        DWORD transferred = 0;
                        const BOOL reaped = GetOverlappedResult(pipe, &ov, &transferred, TRUE);
                        result = (reaped != FALSE && transferred > 0) || done > 0
                            ? TransferResult::Broken
                            : TransferResult::Timeout;
                    }
                }
                CloseHandle(ov.hEvent);
                if (result != TransferResult::Ok)
                    return result;
            }
            return TransferResult::Ok;
        }

        bool WriteFrame(HANDLE pipe, uint32_t opcode, const std::string& payload, DWORD timeoutMs)
        {
            std::string frame;
            frame.resize(8 + payload.size());
            PutLe32(&frame[0], opcode);
            PutLe32(&frame[4], static_cast<uint32_t>(payload.size()));
            if (!payload.empty())
                std::memcpy(&frame[8], payload.data(), payload.size());
            return TransferWithDeadline(pipe, true, frame.data(), frame.size(),
                                        NowMs() + timeoutMs) == TransferResult::Ok;
        }

        // Reads one frame within the budget. Timeout is not an error: the
        // caller drains opportunistically while idle (opcode 3 PING frames
        // must be answered with opcode 4 PONG).
        TransferResult ReadFrame(HANDLE pipe, DWORD timeoutMs, uint32_t& opcode,
                                 std::string& payload)
        {
            const uint64_t deadline = NowMs() + timeoutMs;
            char header[8] = {};
            const TransferResult headerResult =
                TransferWithDeadline(pipe, false, header, sizeof(header), deadline);
            if (headerResult != TransferResult::Ok)
                return headerResult;
            opcode = GetLe32(header);
            const uint32_t length = GetLe32(header + 4);
            if (length > kMaxFramePayload)
                return TransferResult::Broken;
            payload.assign(length, '\0');
            if (length > 0)
            {
                const TransferResult bodyResult =
                    TransferWithDeadline(pipe, false, payload.data(), length, deadline);
                if (bodyResult != TransferResult::Ok)
                    // A header consumed but body not: the byte stream is
                    // desynchronised; only a reconnect resyncs it.
                    return TransferResult::Broken;
            }
            return TransferResult::Ok;
        }

        HANDLE ConnectToDiscordPipe(int pipeIndex)
        {
            char name[64] = {};
            // \\.\pipe\discord-ipc-N
            std::snprintf(name, sizeof(name), "\\\\.\\pipe\\discord-ipc-%d", pipeIndex);
            HANDLE pipe = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY)
            {
                WaitNamedPipeA(name, 250);
                pipe = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            }
            return pipe;
        }

        bool Handshake(HANDLE pipe, const std::string& applicationId)
        {
            if (!WriteFrame(pipe, 0, DiscordPresencePolicy::BuildHandshakeJson(applicationId),
                            kIoTimeoutMs))
                return false;
            uint32_t opcode = 0;
            std::string payload;
            if (ReadFrame(pipe, kIoTimeoutMs, opcode, payload) != TransferResult::Ok)
                return false;
            // Opcode 1 carrying the READY dispatch. Anything else (an error
            // frame, a close) means Discord refused this application id.
            return opcode == 1 &&
                   payload.find("READY") != std::string::npos;
        }

        void InterruptibleSleep(DWORD ms)
        {
            if (g_StopEvent)
                WaitForSingleObject(g_StopEvent, ms);
            else
                Sleep(ms);
        }

        DWORD WINAPI WorkerThread(void* /*unused*/)
        {
            const uint32_t pid = GetCurrentProcessId();
            uint64_t nonceCounter = 0;
            int handshakeFailures = 0;
            auto nextNonce = [&]() { return std::to_string(++nonceCounter); };

            while (!StopSignalled())
            {
                std::string applicationId;
                {
                    std::lock_guard<std::mutex> lock(g_Mutex);
                    applicationId = g_ApplicationId;
                }

                // Scan every pipe with a handshake each: another app (or a
                // second Discord client) may own the low pipes and refuse
                // our application id while a usable pipe sits higher. A
                // refused handshake is per-pipe, not a reason to back off.
                HANDLE pipe = INVALID_HANDLE_VALUE;
                int pipeIndex = -1;
                for (int i = 0; i <= 9 && !StopSignalled(); ++i)
                {
                    HANDLE candidate = ConnectToDiscordPipe(i);
                    if (candidate == INVALID_HANDLE_VALUE)
                        continue;
                    if (Handshake(candidate, applicationId))
                    {
                        pipe = candidate;
                        pipeIndex = i;
                        break;
                    }
                    CloseHandle(candidate);
                }
                if (pipe == INVALID_HANDLE_VALUE)
                {
                    // A bad application id fails every retry; say so once
                    // per outage instead of every backoff cycle.
                    if (++handshakeFailures == 1)
                        LogWarn("no Discord pipe accepted the handshake "
                                "(Discord closed, or not accepting this application id)");
                    InterruptibleSleep(kReconnectBackoffMs);
                    continue;
                }
                handshakeFailures = 0;
                LogInfo("connected to Discord on pipe %d; rich presence live", pipeIndex);

                uint64_t lastSendMs = 0;
                uint64_t sentSequence = 0;
                bool linkOk = true;

                while (!StopSignalled() && linkOk)
                {
                    // Drain whatever Discord sent us (ping replies, errors)
                    // on a short budget so the pipe never backs up.
                    uint32_t opcode = 0;
                    std::string payload;
                    const TransferResult drained = ReadFrame(pipe, 200, opcode, payload);
                    if (drained == TransferResult::Broken)
                    {
                        linkOk = false;
                        break;
                    }
                    if (drained == TransferResult::Ok)
                    {
                        if (opcode == 3)
                        {
                            if (!WriteFrame(pipe, 4, payload, kIoTimeoutMs))
                                linkOk = false;
                        }
                        else if (opcode == 2)
                        {
                            linkOk = false;
                        }
                        continue;
                    }

                    Snapshot snapshot;
                    Config config;
                    uint64_t sequence = 0;
                    bool haveSnapshot = false;
                    {
                        std::lock_guard<std::mutex> lock(g_Mutex);
                        haveSnapshot = g_HasSnapshot;
                        sequence = g_Sequence;
                        if (haveSnapshot)
                        {
                            snapshot = g_Latest;
                            config = g_Config;
                        }
                    }
                    if (!haveSnapshot || sequence == sentSequence)
                    {
                        if (g_WorkEvent)
                            WaitForSingleObject(g_WorkEvent, 200);
                        continue;
                    }

                    const uint64_t now = NowMs();
                    if (!DiscordPresencePolicy::RateGateAllows(lastSendMs, now))
                    {
                        const uint64_t resumeAt = lastSendMs + DiscordPresencePolicy::kMinUpdateIntervalMs;
                        const DWORD waitMs = static_cast<DWORD>(
                            resumeAt > now ? resumeAt - now : 0);
                        if (g_WorkEvent)
                            WaitForSingleObject(g_WorkEvent, waitMs > 1000 ? 1000 : waitMs);
                        continue;
                    }

                    const std::string json =
                        DiscordPresencePolicy::BuildSetActivityJson(snapshot, config, pid,
                                                                    nextNonce());
                    if (!WriteFrame(pipe, 1, json, kIoTimeoutMs))
                    {
                        LogWarn("activity send failed; will reconnect");
                        linkOk = false;
                        break;
                    }
                    lastSendMs = NowMs();
                    sentSequence = sequence;
                    LogInfo("%s | %s",
                            DiscordPresencePolicy::ComposeState(snapshot, config).c_str(),
                            DiscordPresencePolicy::ComposeDetails(snapshot, config).c_str());
                }

                if (!linkOk)
                    LogWarn("pipe %d connection lost; retrying in %lu ms", pipeIndex,
                            static_cast<unsigned long>(kReconnectBackoffMs));
                else if (StopSignalled())
                {
                    // Best-effort clear so Discord does not keep showing the
                    // last mission after the shim unloads. (Closing the pipe
                    // clears it too; this just makes it immediate.)
                    WriteFrame(pipe, 1,
                               DiscordPresencePolicy::BuildClearActivityJson(pid, nextNonce()),
                               1000);
                }
                CloseHandle(pipe);

                if (!StopSignalled())
                    InterruptibleSleep(kReconnectBackoffMs);
            }

            InterlockedExchange(&g_Running, 0);
            return 0;
        }
    }

    bool Start(const std::string& applicationId)
    {
        if (!DiscordPresencePolicy::IsValidApplicationId(applicationId))
        {
            LogWarn("not starting: application id is not a Discord snowflake");
            return false;
        }
        if (InterlockedCompareExchange(&g_Running, 1, 0) != 0)
            return false;

        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_ApplicationId = applicationId;
        }
        g_StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_WorkEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_Thread = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
        if (!g_StopEvent || !g_WorkEvent || !g_Thread)
        {
            LogWarn("not starting: thread/event creation failed (%lu)", GetLastError());
            if (g_Thread) CloseHandle(g_Thread);
            if (g_StopEvent) CloseHandle(g_StopEvent);
            if (g_WorkEvent) CloseHandle(g_WorkEvent);
            g_Thread = g_StopEvent = g_WorkEvent = nullptr;
            InterlockedExchange(&g_Running, 0);
            return false;
        }
        LogInfo("worker started (application id ...%s)",
                applicationId.size() >= 4 ? applicationId.c_str() + applicationId.size() - 4 : "?");
        return true;
    }

    void Publish(const Snapshot& snapshot, const Config& config)
    {
        if (InterlockedCompareExchange(&g_Running, 0, 0) == 0)
            return;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Latest = snapshot;
            g_Config = config;
            g_HasSnapshot = true;
            ++g_Sequence;
        }
        if (g_WorkEvent)
            SetEvent(g_WorkEvent);
    }

    void Shutdown()
    {
        if (g_StopEvent)
            SetEvent(g_StopEvent);
        if (g_WorkEvent)
            SetEvent(g_WorkEvent);
        bool detached = false;
        if (g_Thread)
        {
            const DWORD wait = WaitForSingleObject(g_Thread, kShutdownJoinMs);
            if (wait != WAIT_OBJECT_0)
            {
                LogWarn("worker did not stop within %lu ms; detaching", static_cast<unsigned long>(kShutdownJoinMs));
                detached = true;
            }
            else
                CloseHandle(g_Thread);
            g_Thread = nullptr;
        }
        // Publish() gates on g_Running before touching the events, so clear
        // it before closing them: no publisher can race a closed handle.
        InterlockedExchange(&g_Running, 0);
        // A detached worker still waits on both events (and reads the stop
        // event to decide to exit): leave them open and signalled rather
        // than close handles a reused value could alias. Exit-time only.
        if (detached)
            return;
        if (g_StopEvent) CloseHandle(g_StopEvent);
        if (g_WorkEvent) CloseHandle(g_WorkEvent);
        g_StopEvent = g_WorkEvent = nullptr;
    }

    bool IsRunning()
    {
        return InterlockedCompareExchange(&g_Running, 0, 0) != 0;
    }
}
