// Boot stall log (#1575): a launch that stops before its first frame leaves
// nothing behind, because the player closes it by force. This records where
// each thread is while it hangs.
//
// Any lock may be held by the thread that is stuck, the heap and openshim.log
// included, so after the wait nothing here uses the heap, the loader or the
// shared log. Every line goes straight to its own file, and a thread is named
// before it is probed, so a probe that never returns is visible too.
#include "boot_stall_log.h"

#include "bool_token.h"
#include "game_log_path.h"
#include "hook_engine.h"

#include <Windows.h>
#include <Psapi.h>
#include <TlHelp32.h>
#include <process.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        constexpr DWORD kDumpAtMs[] = {20000, 60000};
        constexpr size_t kStackWords = 2048;
        constexpr int kMaxFrames = 24;

        constexpr DWORD kMaxFileBytes = 1024 * 1024;

        std::atomic<bool> g_BootDone{false};
        char g_Path[MAX_PATH] = {};
        HANDLE g_File = INVALID_HANDLE_VALUE;
        DWORD g_Stack[kStackWords];  // one watcher thread

        template <typename... Args>
        void Line(const char* format, Args... args)
        {
            char text[1024];  // wsprintfA never writes more
            const int n = wsprintfA(text, format, args...);
            DWORD written = 0;
            if (n > 0)
                WriteFile(g_File, text, static_cast<DWORD>(n), &written, nullptr);
        }

        // "module.dll+0x1234" without the loader lock. False outside a module's code.
        bool DescribeCode(uintptr_t address, char (&out)[128])
        {
            MEMORY_BASIC_INFORMATION info = {};
            constexpr DWORD kExecutable =
                PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) || info.Type != MEM_IMAGE ||
                (info.Protect & kExecutable) == 0)
                return false;
            // The W call: the A one allocates from the heap.
            wchar_t path[MAX_PATH] = {};
            const DWORD n = K32GetMappedFileNameW(GetCurrentProcess(), info.AllocationBase, path, MAX_PATH);
            const wchar_t* base = (n > 0 && n < MAX_PATH) ? std::wcsrchr(path, L'\\') : nullptr;
            char name[65] = "?";
            for (size_t i = 0; base && i + 1 < sizeof(name); ++i)
            {
                const wchar_t c = base[i + 1];
                name[i] = c < 0x80 ? static_cast<char>(c) : '?';
                if (c == 0)
                    break;
                name[i + 1] = 0;
            }
            wsprintfA(out, "%.64s+0x%X", name,
                      static_cast<unsigned>(address - reinterpret_cast<uintptr_t>(info.AllocationBase)));
            return true;
        }

        // A stack word counts as a return address when a call ends just before it.
        bool FollowsCall(uintptr_t address)
        {
            BYTE code[7] = {};
            SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address - sizeof(code)), code,
                                   sizeof(code), &read) || read != sizeof(code))
                return false;
            if (code[2] == 0xE8)
                return true;
            // FF /2: register or [register] (2 bytes), disp8 (3), disp32 or absolute (6).
            // With an index byte: disp8 (4) or disp32 (7).
            for (const int at : {0, 1, 3, 4, 5})
                if (code[at] == 0xFF && (code[at + 1] & 0x38) == 0x10)
                    return true;
            return false;
        }

        void DumpThread(DWORD id)
        {
            Line("thread %lu", id);
            if (HookEngine::IsGraphicsDriverThread(id))
            {
                // Suspending one can block for seconds (hook_engine.cpp).
                Line(" graphics driver, not probed\r\n");
                return;
            }
            HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, id);
            if (!thread)
            {
                Line(" open failed %lu\r\n", GetLastError());
                return;
            }
            CONTEXT context = {};
            context.ContextFlags = CONTEXT_CONTROL;
            SIZE_T read = 0;
            const DWORD suspended = SuspendThread(thread);
            bool ok = false;
            if (suspended != static_cast<DWORD>(-1))
            {
                ok = GetThreadContext(thread, &context) != FALSE;
                // Shrink until the read fits above the stack pointer.
                for (size_t words = kStackWords; ok && words >= 64 && read == 0; words /= 2)
                    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(context.Esp), g_Stack,
                                           words * sizeof(DWORD), &read))
                        read = 0;
                ResumeThread(thread);
            }
            CloseHandle(thread);
            if (!ok)
            {
                Line(" probe failed\r\n");
                return;
            }
            char where[128];
            if (!DescribeCode(context.Eip, where))
                wsprintfA(where, "0x%08X", context.Eip);
            // Above 0: someone else holds it suspended, a code write for one.
            Line(" suspendCount=%lu at %s\r\n", suspended, where);
            int frames = 0;
            for (size_t i = 0; i < read / sizeof(DWORD) && frames < kMaxFrames; ++i)
                if (DescribeCode(g_Stack[i], where) && FollowsCall(g_Stack[i]))
                {
                    Line("    %s\r\n", where);
                    ++frames;
                }
        }

        void Dump(DWORD elapsedMs)
        {
            SYSTEMTIME now = {};
            GetSystemTime(&now);
            Line("[%04u-%02u-%02uT%02u:%02u:%02uZ] no frame drawn %lu s after start; code write holding thread %lu\r\n",
                 now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, elapsedMs / 1000,
                 HookEngine::HeldThread());
            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snapshot == INVALID_HANDLE_VALUE)
                return;
            THREADENTRY32 entry = {};
            entry.dwSize = sizeof(entry);
            for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
                if (entry.th32OwnerProcessID == GetCurrentProcessId() && entry.th32ThreadID != GetCurrentThreadId())
                    DumpThread(entry.th32ThreadID);
            CloseHandle(snapshot);
            Line("end\r\n\r\n");
        }

        bool BootDone()
        {
            return g_BootDone.load(std::memory_order_relaxed) || HookEngine::FrameThreadSeen();
        }

        unsigned __stdcall Watch(void*)
        {
            // Touches no game code, and must keep running while a code write
            // holds every other thread.
            const HookEngine::CodeHoldExclusion holdExclusion;
            const ULONGLONG start = GetTickCount64();
            for (const DWORD at : kDumpAtMs)
            {
                while (GetTickCount64() - start < at)
                {
                    if (BootDone())
                        break;
                    Sleep(250);
                }
                if (BootDone())
                    break;
                Dump(at);
            }
            const DWORD size = GetFileSize(g_File, nullptr);
            CloseHandle(g_File);
            // Nothing to report; an earlier launch's dump stays.
            if (size == 0)
                DeleteFileA(g_Path);
            return 0;
        }
    }

    void StartBootStallLog()
    {
        char value[16] = {};
        const DWORD n = GetEnvironmentVariableA("OPENSHIM_DISABLE_BOOT_STALL_LOG", value,
                                                static_cast<DWORD>(sizeof(value)));
        if (n > 0 && n < sizeof(value) && BoolToken::IsTruthy(value, n))
            return;
        const std::string path = GetGameLogPath("openshim_boot_stall.log");
        if (path.empty() || path.size() >= sizeof(g_Path))
            return;
        std::memcpy(g_Path, path.c_str(), path.size() + 1);
        // Everything that may take the heap or loader lock happens now.
        g_File = CreateFileA(g_Path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
        if (g_File == INVALID_HANDLE_VALUE)
            return;
        if (SetFilePointer(g_File, 0, nullptr, FILE_END) > kMaxFileBytes)
        {
            SetFilePointer(g_File, 0, nullptr, FILE_BEGIN);
            SetEndOfFile(g_File);
        }
        HookEngine::IsGraphicsDriverThread(GetCurrentThreadId());
        if (const uintptr_t thread = _beginthreadex(nullptr, 0, &Watch, nullptr, 0, nullptr))
            CloseHandle(reinterpret_cast<HANDLE>(thread));
        else
            CloseHandle(g_File);
    }

    void NoteBootDone()
    {
        g_BootDone.store(true, std::memory_order_relaxed);
    }
}
