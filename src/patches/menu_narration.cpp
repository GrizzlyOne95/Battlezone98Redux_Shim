// menu_narration.cpp
// BZR Open Shim - read the focused Options item aloud (issue #1480)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The Options hub and pages hand the phrase for the item under the pointer
// (or under controller D-pad focus, which moves the pointer) to Speak. A
// worker thread owns the SAPI voice: it waits for the focus to settle, then
// speaks the newest phrase and drops any it skipped. What to say is decided in
// include/menu_narration_policy.h, which the host tests cover; this file is
// only the Windows voice.

#include "menu_narration.h"
#include "menu_narration_policy.h"
#include "bzr_options_ui.h"
#include "shim_log.h"

#include <Windows.h>
#include <objbase.h>
#pragma warning(push, 0)
#include <sapi.h>
#pragma warning(pop)

#include <atomic>
#include <mutex>
#include <string>

namespace BZROpenShim::MenuNarration
{
    namespace
    {
        constexpr DWORD kShutdownJoinMs = 2000;
        constexpr DWORD kShutdownGraceMs = 3000;
        // A voice that keeps refusing phrases is not coming back this run.
        constexpr int kMaxSpeakFailures = 3;

        std::atomic<bool> g_Enabled{ false };
        std::atomic<bool> g_Unavailable{ false };
        std::atomic<bool> g_Stop{ false };

        std::mutex g_Mutex;         // guards everything below
        std::wstring g_Pending;     // newest phrase; empty means "be quiet"
        bool g_HasPending = false;
        HANDLE g_WorkEvent = nullptr;
        HANDLE g_Thread = nullptr;

        void LogInfo(const char* message)
        {
            LogShimA(LogLevel::Info, "narration", "[NARRATION] %s", message);
        }

        void LogWarnHr(const char* what, HRESULT hr)
        {
            LogShimA(LogLevel::Warn, "narration", "[NARRATION] %s (hr=0x%08lX); menu narration is off for this run",
                     what, static_cast<unsigned long>(hr));
        }

        std::wstring ToWide(const std::string& text, unsigned codePage)
        {
            if (text.empty())
                return {};
            const int length = static_cast<int>(text.size());
            const int wideLength = MultiByteToWideChar(codePage, 0, text.data(), length, nullptr, 0);
            if (wideLength <= 0)
                return {};
            std::wstring wide(static_cast<size_t>(wideLength), L'\0');
            if (MultiByteToWideChar(codePage, 0, text.data(), length, &wide[0], wideLength) != wideLength)
                return {};
            return wide;
        }

        DWORD WINAPI WorkerThread(LPVOID)
        {
            const HRESULT initHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (FAILED(initHr))
            {
                g_Unavailable = true;
                LogWarnHr("COM would not start on the voice thread", initHr);
                return 0;
            }

            ISpVoice* voice = nullptr;
            const HRESULT createHr = CoCreateInstance(__uuidof(SpVoice), nullptr, CLSCTX_ALL, __uuidof(ISpVoice),
                                                      reinterpret_cast<void**>(&voice));
            if (FAILED(createHr) || !voice)
            {
                g_Unavailable = true;
                LogWarnHr("Windows has no speech voice to use", FAILED(createHr) ? createHr : E_POINTER);
                CoUninitialize();
                return 0;
            }
            LogInfo("speech voice ready");

            int failures = 0;
            while (!g_Stop)
            {
                if (WaitForSingleObject(g_WorkEvent, INFINITE) != WAIT_OBJECT_0)
                    break;
                // Let the focus settle: every newer phrase restarts the wait,
                // so a sweep across rows speaks only the row it stops on.
                while (!g_Stop && WaitForSingleObject(g_WorkEvent, MenuNarrationPolicy::kSettleMs) == WAIT_OBJECT_0)
                {
                }
                if (g_Stop)
                    break;

                std::wstring phrase;
                {
                    std::lock_guard<std::mutex> lock(g_Mutex);
                    if (!g_HasPending)
                        continue;
                    phrase.swap(g_Pending);
                    g_HasPending = false;
                }

                // An empty phrase with the purge flag just stops the voice.
                const DWORD flags = SPF_ASYNC | SPF_PURGEBEFORESPEAK | SPF_IS_NOT_XML;
                const HRESULT speakHr = voice->Speak(phrase.empty() ? nullptr : phrase.c_str(), flags, nullptr);
                if (FAILED(speakHr))
                {
                    if (++failures >= kMaxSpeakFailures)
                    {
                        g_Unavailable = true;
                        LogWarnHr("the speech voice keeps refusing text", speakHr);
                        break;
                    }
                }
                else
                    failures = 0;
            }

            voice->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
            voice->Release();
            CoUninitialize();
            return 0;
        }

        // Starts the worker on first use. Caller holds g_Mutex.
        bool EnsureWorkerLocked()
        {
            if (g_Thread)
                return true;
            if (g_Unavailable || g_Stop)
                return false;
            if (!g_WorkEvent)
                g_WorkEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!g_WorkEvent)
            {
                g_Unavailable = true;
                return false;
            }
            g_Thread = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
            if (!g_Thread)
            {
                g_Unavailable = true;
                LogShimA(LogLevel::Warn, "narration", "[NARRATION] voice thread did not start (%lu)", GetLastError());
                return false;
            }
            return true;
        }

        void Post(std::wstring phrase, bool startWorker)
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (startWorker ? !EnsureWorkerLocked() : g_Thread == nullptr)
                return;
            g_Pending = std::move(phrase);
            g_HasPending = true;
            SetEvent(g_WorkEvent);
        }
    }

    void ReloadConfig()
    {
        bool enabled = false;
        TryGetUserConfigBool("General", "MenuNarration", enabled);
        const bool was = g_Enabled.exchange(enabled);
        if (was && !enabled)
            Silence();
        if (was != enabled)
            LogInfo(enabled ? "MenuNarration on" : "MenuNarration off");
    }

    bool Enabled()
    {
        return g_Enabled && !g_Unavailable;
    }

    void Speak(const std::string& ansiText, unsigned codePage)
    {
        if (!Enabled() || ansiText.empty())
            return;
        std::wstring wide = ToWide(ansiText, codePage);
        if (wide.empty())
            return;
        Post(std::move(wide), true);
    }

    void Silence()
    {
        // Never starts the worker: with no voice running there is nothing to stop.
        Post(std::wstring(), false);
    }

    void Shutdown()
    {
        HANDLE thread = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Stop = true;
            thread = g_Thread;
            g_Thread = nullptr;
            if (g_WorkEvent)
                SetEvent(g_WorkEvent);
        }
        if (!thread)
            return;
        // The worker leaves within one settle interval of the signal. A speech
        // engine stuck inside CoCreateInstance or Speak would hold it longer,
        // and an unbounded join would then hang game exit, so the join is
        // bounded and a stuck worker is left behind. That is safe because
        // BZLoader never FreeLibrary's a loaded plugin (bzloader.cpp, "Phase 1
        // deliberately does not FreeLibrary"): the code it runs stays mapped
        // until the process ends. This runs on the host's normal thread,
        // never under the loader lock.
        DWORD wait = WaitForSingleObject(thread, kShutdownJoinMs);
        if (wait == WAIT_TIMEOUT)
        {
            LogShimA(LogLevel::Warn, "narration",
                     "[NARRATION] voice thread still busy %lu ms after the shutdown signal; giving it %lu ms more",
                     static_cast<unsigned long>(kShutdownJoinMs), static_cast<unsigned long>(kShutdownGraceMs));
            wait = WaitForSingleObject(thread, kShutdownGraceMs);
            if (wait == WAIT_TIMEOUT)
            {
                LogShimA(LogLevel::Warn, "narration",
                         "[NARRATION] voice thread did not stop; leaving it so the game can exit");
                CloseHandle(thread);
                return;
            }
        }
        if (wait != WAIT_OBJECT_0)
            LogShimA(LogLevel::Error, "narration", "[NARRATION] voice thread join failed (wait=%lu err=%lu)",
                     wait, GetLastError());
        CloseHandle(thread);
    }
}
