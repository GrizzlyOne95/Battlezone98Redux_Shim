// subtitles.cpp
// BZR Open Shim - subtitles for mission voice lines (Issue #1475)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock Redux draws no text for the voice lines a mission plays with
// AudioMessage(). With [Display] Subtitles = 1 the shim shows each line's
// text at the bottom of the HUD while the game reports it playing.
//
// No hook is installed. The game keeps one audio message manager object
// (the AudioMessageManager row); AudioMessage, IsAudioMessageDone,
// StopAudioMessage and IsAudioMessagePlaying all load its address and call a
// member. Its update (0x00438550) starts the next queued file when nothing is
// playing and records, in the object:
//   +0x34  byte   a message is playing
//   +0x3C  int    id of the playing message (the value AudioMessage returned)
//   +0x40  char[16] file name of the playing message
// The done callback (0x00438080) clears the flag and the id. Tick() reads
// those three fields once per frame, under SEH, and never writes to them.
// The AudioMessageIsPlaying row is bound only for its guard bytes: they hold
// the manager's address, so a build where the object moved binds nothing.
//
// Text for a line, by voice file stem ("misn0101.wav" -> "misn0101"):
//   1. <stem>.txt through the game's file system (a mod's own lines, or a
//      translation dropped in addon\);
//   2. the built-in table of stock lines (resources/subtitles/
//      stock_voice_lines.txt, GoombaBZ's transcripts).
// A mission whose files include durations.csv (Campaign Reimagined's
// ScriptSubtitles table) draws its own subtitles, so the shim shows none
// there.
//
// The painter runs in HudGaugeOverlay::Slot::Subtitles on the frame thread.
// "Large" multiplies the two global HUD character-size floats around its own
// measure and draw calls and puts them back, the way the options page's
// width measure does (bzr_options_ui.cpp).

#include "subtitles.h"
#include "subtitles_policy.h"
#include "subtitle_content_resources.h"

#include "des_reader.h"
#include "game_state.h"
#include "hook_engine.h"
#include "hud_gauge_overlay.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace BZROpenShim::Subtitles
{
    namespace
    {
        using ReadFileFn = int(__cdecl*)(const char* name, int* size, void* buffer, int capacity);

        constexpr const char* kComponent = "subtitles";
        // Fields of the game's audio message manager (see the file header).
        constexpr size_t kPlayingOffset = 0x34;
        constexpr size_t kCurrentIdOffset = 0x3C;
        constexpr size_t kCurrentNameOffset = 0x40;
        constexpr int kTextFileMax = 16 * 1024;
        constexpr uint32_t kTextArgb = 0xFFFFFFFFu;
        constexpr uint32_t kPanelArgb = 0xA0000000u;
        constexpr float kMaxMeasure = 65536.0f;

        struct ManagerState
        {
            bool playing = false;
            int32_t id = 0;
            char name[kNameBufferChars] = {};
        };

        // The line on screen. Written by Tick, read by the painter.
        struct Line
        {
            bool active = false;
            uint32_t serial = 0;
            uint32_t durationMs = 0;
            uint32_t elapsedMs = 0;
            char text[kMaxTextChars + 1] = {};
        };

        // The painter's own copy and its wrap, rebuilt when the line, the
        // view width or the size changes. Frame thread only.
        struct PaintCache
        {
            uint32_t textSerial = 0;
            uint32_t layoutSerial = 0;
            int viewW = 0;
            bool large = false;
            char text[kMaxTextChars + 1] = {};
            Layout layout;
            Paging paging;
        };

        struct ScaleGuard
        {
            float x = 0.0f, y = 0.0f;
            bool applied = false;
        };

        SRWLOCK g_lock = SRWLOCK_INIT;
        Line g_line;                              // g_lock
        std::atomic<bool> g_enabled{false};
        std::atomic<bool> g_large{false};
        std::atomic<bool> g_background{true};
        int g_installState = 0;                   // 0 untried, 1 ready, -1 unavailable
        uint32_t g_isPlayingAddr = 0;             // bound for its guard bytes only
        uint32_t g_managerAddr = 0;
        uint32_t g_charSizeXAddr = 0;
        uint32_t g_charSizeYAddr = 0;

        std::vector<TableEntry> g_table;          // built once; views into the DLL's resource
        ReadFileFn g_readFile = nullptr;          // frame thread
        int g_readState = 0;                      // 0 unresolved, 1 ready, -1 unavailable

        // Frame thread only.
        int32_t g_tickId = 0;
        uint64_t g_lastTickMs = 0;
        int g_missionState = 0;                   // 0 not asked, 1 show, -1 the mission draws its own
        bool g_readFaultLogged = false;
        PaintCache g_cache;
        LONG g_logBudget = 12;

        // ---- game state ----

        bool ReadManagerSeh(ManagerState& out) noexcept
        {
            __try
            {
                const uint8_t* const base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(g_managerAddr));
                out.playing = base[kPlayingOffset] != 0;
                out.id = *reinterpret_cast<const int32_t*>(base + kCurrentIdOffset);
                std::memcpy(out.name, base + kCurrentNameOffset, kNameBufferChars);
                out.name[kNameBufferChars - 1] = '\0';
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeReadFile(const char* name, int& size, void* buffer, int capacity) noexcept
        {
            __try
            {
                return g_readFile(name, &size, buffer, capacity) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ResourceSizeSeh(const std::string& name, size_t& size) noexcept
        {
            __try
            {
                size = DesReader::ResourceSize(name);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                size = 0;
                return false;
            }
        }

        // True once the game's file queries are bound. Without them only the
        // built-in table is used.
        bool EnsureFileReads()
        {
            if (g_readState == 0)
            {
                g_readFile = reinterpret_cast<ReadFileFn>(
                    static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("PathBlock::ReadFile")));
                g_readState = g_readFile && DesReader::Bind() ? 1 : -1;
                if (g_readState < 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "game file queries unresolved; subtitles use the built-in table only");
            }
            return g_readState > 0;
        }

        size_t GameFileSize(const std::string& name)
        {
            size_t size = 0;
            if (!EnsureFileReads() || !ResourceSizeSeh(name, size))
                return 0;
            // The game's query is a signed int; a negative answer is "absent".
            return size > static_cast<size_t>(0x7FFFFFFF) ? 0 : size;
        }

        // The game's own file read, so a mod's or addon\ copy is found the
        // way the game finds it. Same two-attempt contract as kill_ticker.cpp.
        bool ReadGameText(const std::string& file, std::string& out)
        {
            out.clear();
            // Absent files never reach the engine read (it logs a miss).
            const size_t known = GameFileSize(file);
            if (known == 0 || known > static_cast<size_t>(kTextFileMax))
                return false;
            std::vector<char> buffer(known + 1);
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                int size = 0;
                if (SafeReadFile(file.c_str(), size, buffer.data(), static_cast<int>(buffer.size())) &&
                    size > 0 && static_cast<size_t>(size) <= buffer.size())
                {
                    out.assign(buffer.data(), static_cast<size_t>(size));
                    return true;
                }
                const int retry = size > static_cast<int>(buffer.size()) ? size : 0;
                if (attempt > 0 || retry <= 0 || retry > kTextFileMax)
                    break;
                buffer.resize(static_cast<size_t>(retry));
            }
            return false;
        }

        // ---- built-in table ----

        void LoadTable()
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCSTR>(&g_lock), &module))
                module = nullptr;
            HRSRC resource = module ? FindResourceA(module, MAKEINTRESOURCEA(IDR_OPENSHIM_SUBTITLE_TABLE), RT_RCDATA)
                                    : nullptr;
            HGLOBAL loaded = resource ? LoadResource(module, resource) : nullptr;
            const void* data = loaded ? LockResource(loaded) : nullptr;
            const DWORD size = resource ? SizeofResource(module, resource) : 0;
            if (!data || size == 0)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "built-in subtitle table missing; only a mod's <voice file>.txt can supply text");
                return;
            }
            std::vector<std::string> errors;
            // The resource stays mapped for the life of the DLL, so the views
            // ParseTable keeps into it stay valid.
            const size_t rows = ParseTable(std::string_view(static_cast<const char*>(data), size), g_table, &errors);
            for (size_t i = 0; i < errors.size() && i < 4; ++i)
                LogShimA(LogLevel::Warn, kComponent, "built-in subtitle table: %s", errors[i].c_str());
            LogShimA(LogLevel::Info, kComponent, "built-in subtitle table: %u stock voice lines",
                     static_cast<unsigned>(rows));
        }

        // ---- the line on screen ----

        void ClearLine() noexcept
        {
            AcquireSRWLockExclusive(&g_lock);
            g_line.active = false;
            g_line.elapsedMs = 0;
            ReleaseSRWLockExclusive(&g_lock);
        }

        void PublishLine(const char* text, size_t length, uint32_t durationMs) noexcept
        {
            AcquireSRWLockExclusive(&g_lock);
            const size_t count = (std::min)(length, kMaxTextChars);
            std::memcpy(g_line.text, text, count);
            g_line.text[count] = '\0';
            g_line.durationMs = durationMs;
            g_line.elapsedMs = 0;
            ++g_line.serial;
            if (g_line.serial == 0)
                g_line.serial = 1;
            g_line.active = true;
            ReleaseSRWLockExclusive(&g_lock);
        }

        // A new voice line started: find its text and put it up. May read a
        // small file and allocate; called from Tick, never from the painter.
        void StartLine(const char* name)
        {
            char stem[kMaxStemChars + 1] = {};
            if (!StemFromName(name, kNameBufferChars, stem))
            {
                ClearLine();
                return;
            }
            if (g_missionState == 0)
            {
                g_missionState = GameFileSize(kScriptSubtitleMarkerFile) > 0 ? -1 : 1;
                if (g_missionState < 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "this mission's files include %s, so it draws its own subtitles; none shown by the shim",
                             kScriptSubtitleMarkerFile);
            }
            if (g_missionState < 0)
            {
                ClearLine();
                return;
            }

            const TableEntry* const entry = FindEntry(g_table, stem);
            char text[kMaxTextChars + 1] = {};
            size_t length = 0;
            const char* source = "built-in";
            std::string raw;
            if (ReadGameText(std::string(stem) + kTextFileExtension, raw))
            {
                length = SanitizeText(raw, text);
                if (length > 0)
                    source = "text file";
            }
            if (length == 0 && entry)
                length = SanitizeText(entry->text, text);
            if (length == 0)
            {
                if (InterlockedDecrement(&g_logBudget) >= 0)
                    LogShimA(LogLevel::Info, kComponent, "no subtitle text for %s", stem);
                ClearLine();
                return;
            }
            // The table's clip length is the stock file's; a mod's replacement
            // of the same name may differ, which only shifts page turns.
            const uint32_t durationMs = entry ? entry->durationMs : EstimateDurationMs(length);
            PublishLine(text, length, durationMs);
            if (InterlockedDecrement(&g_logBudget) >= 0)
                LogShimA(LogLevel::Info, kComponent, "showing %s (%s, %u chars, %u ms)", stem, source,
                         static_cast<unsigned>(length), static_cast<unsigned>(durationMs));
        }

        // ---- painter ----

        bool BeginScaleSeh(float factor, ScaleGuard& guard) noexcept
        {
            guard.applied = false;
            __try
            {
                float* const sizeX = reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeXAddr));
                float* const sizeY = reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeYAddr));
                guard.x = *sizeX;
                guard.y = *sizeY;
                // Only scale sizes that look like a HUD scale; otherwise the
                // line is drawn at the normal size.
                if (!(guard.x > 0.05f && guard.x < 32.0f && guard.y > 0.05f && guard.y < 32.0f))
                    return false;
                // Marked before the writes so a fault between them still restores.
                guard.applied = true;
                *sizeX = guard.x * factor;
                *sizeY = guard.y * factor;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void EndScaleSeh(const ScaleGuard& guard) noexcept
        {
            if (!guard.applied)
                return;
            __try
            {
                *reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeXAddr)) = guard.x;
                *reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeYAddr)) = guard.y;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool MeasureSeh(const HudGaugeOverlay::Frame& frame, const char* text, float& width, float& height) noexcept
        {
            width = 0.0f;
            height = 0.0f;
            __try
            {
                frame.measure(frame.style, text, &width, &height);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            // Same sanity bound as the options page's width measure.
            if (!std::isfinite(width) || width < 0.0f || width > kMaxMeasure)
                width = 0.0f;
            if (!std::isfinite(height) || height < 0.0f || height > kMaxMeasure)
                height = 0.0f;
            return true;
        }

        // Draws the current page. The caller holds the size scale, if any.
        bool PaintLine(const HudGaugeOverlay::Frame& frame, uint32_t serial, uint32_t elapsedMs,
                       uint32_t durationMs, bool large) noexcept
        {
            if (g_cache.layoutSerial != serial || g_cache.viewW != frame.viewW || g_cache.large != large)
            {
                bool faulted = false;
                const auto measure = [&frame, &faulted](const char* text) noexcept {
                    float width = 0.0f, height = 0.0f;
                    if (!MeasureSeh(frame, text, width, height))
                        faulted = true;
                    return width;
                };
                WrapText(g_cache.text, MaxLineWidth(frame.viewW), measure, g_cache.layout);
                if (faulted)
                    return false;
                BuildPaging(g_cache.layout, durationMs, g_cache.paging);
                g_cache.layoutSerial = serial;
                g_cache.viewW = frame.viewW;
                g_cache.large = large;
            }
            if (g_cache.layout.count == 0)
                return true;

            const size_t first = PageAt(g_cache.paging, elapsedMs) * kLinesPerPage;
            if (first >= g_cache.layout.count)
                return true;
            const size_t lines = (std::min)(kLinesPerPage, g_cache.layout.count - first);
            char lineText[kLinesPerPage][kMaxLineChars + 1] = {};
            float widest = 0.0f, tallest = 0.0f;
            for (size_t i = 0; i < lines; ++i)
            {
                const size_t length = std::min<size_t>(g_cache.layout.length[first + i], kMaxLineChars);
                std::memcpy(lineText[i], g_cache.text + g_cache.layout.start[first + i], length);
                lineText[i][length] = '\0';
                float width = 0.0f, height = 0.0f;
                if (!MeasureSeh(frame, lineText[i], width, height))
                    return false;
                widest = (std::max)(widest, width);
                tallest = (std::max)(tallest, height);
            }

            const Box box = ComputeBox(frame.viewW, frame.viewH, widest, tallest, lines);
            const uint32_t panelArgb = g_background.load(std::memory_order_relaxed) ? kPanelArgb : 0u;
            for (size_t i = 0; i < lines; ++i)
            {
                // The first call lays the panel for the whole page.
                if (!HudGaugeOverlay::DrawPanelText(
                        frame, box.x1, box.y1, box.x2, box.y2, i == 0 ? panelArgb : 0u,
                        box.textX, box.textY + static_cast<int>(i) * box.lineStep, lineText[i], kTextArgb, 1))
                {
                    return false;
                }
            }
            return true;
        }

        bool PaintSubtitles(const HudGaugeOverlay::Frame& frame) noexcept
        {
            if (!g_enabled.load(std::memory_order_relaxed))
                return true;

            bool active = false;
            uint32_t serial = 0, elapsedMs = 0, durationMs = 0;
            AcquireSRWLockShared(&g_lock);
            active = g_line.active;
            if (active)
            {
                serial = g_line.serial;
                elapsedMs = g_line.elapsedMs;
                durationMs = g_line.durationMs;
                if (g_cache.textSerial != serial)
                {
                    std::memcpy(g_cache.text, g_line.text, sizeof(g_cache.text));
                    g_cache.textSerial = serial;
                }
            }
            ReleaseSRWLockShared(&g_lock);
            if (!active)
                return true;

            const bool wantLarge = g_large.load(std::memory_order_relaxed);
            ScaleGuard guard;
            const bool large = wantLarge && BeginScaleSeh(kLargeScale, guard);
            const bool ok = PaintLine(frame, serial, elapsedMs, durationMs, large);
            EndScaleSeh(guard);
            return ok;
        }

        bool EnsureInstalled() noexcept
        {
            if (g_installState != 0)
                return g_installState > 0;

            const HookEngine::EngineRow rows[] = {
                { "AudioMessageIsPlaying", &g_isPlayingAddr },
                { "AudioMessageManager", &g_managerAddr },
                { "UiFontCharSizeX", &g_charSizeXAddr },
                { "UiFontCharSizeY", &g_charSizeYAddr },
            };
            if (!HookEngine::BindEngineRows("Subtitles", rows) || !HudGaugeOverlay::Ensure())
            {
                g_installState = -1;
                return false;
            }
            try
            {
                LoadTable();
            }
            catch (...)
            {
                g_table.clear();
            }
            g_installState = 1;
            LogShimA(LogLevel::Info, kComponent, "voice-line subtitles ready (no hook; reads the audio message state)");
            return true;
        }
    }

    bool Configure(bool enabled, bool large, bool background) noexcept
    {
        g_large.store(large, std::memory_order_relaxed);
        g_background.store(background, std::memory_order_relaxed);
        if (!enabled || !EnsureInstalled())
        {
            g_enabled.store(false, std::memory_order_relaxed);
            HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::Subtitles, nullptr);
            ClearLine();
            g_tickId = 0;
            return !enabled;
        }
        HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::Subtitles, &PaintSubtitles);
        g_enabled.store(true, std::memory_order_relaxed);
        return true;
    }

    void Tick() noexcept
    {
        if (!g_enabled.load(std::memory_order_relaxed))
            return;

        ManagerState state;
        if (!ReadManagerSeh(state))
        {
            if (!g_readFaultLogged)
            {
                g_readFaultLogged = true;
                LogShimA(LogLevel::Warn, kComponent, "audio message state unreadable; subtitles off for this run");
            }
            g_enabled.store(false, std::memory_order_relaxed);
            HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::Subtitles, nullptr);
            ClearLine();
            return;
        }

        const uint64_t now = GetTickCount64();
        if (!state.playing || state.id == 0)
        {
            if (g_tickId != 0)
            {
                g_tickId = 0;
                ClearLine();
            }
            g_lastTickMs = now;
            return;
        }
        if (state.id != g_tickId)
        {
            g_tickId = state.id;
            g_lastTickMs = now;
            try
            {
                StartLine(state.name);
            }
            catch (...)
            {
                ClearLine();
            }
            return;
        }
        // Same line as last frame: move page time on, except behind the
        // pause menu.
        const uint64_t last = g_lastTickMs;
        g_lastTickMs = now;
        if (IsPauseMenuOpen())
            return;
        AcquireSRWLockExclusive(&g_lock);
        if (g_line.active)
            g_line.elapsedMs = AdvanceElapsed(g_line.elapsedMs, last, now);
        ReleaseSRWLockExclusive(&g_lock);
    }

    void ResetMission() noexcept
    {
        ClearLine();
        g_tickId = 0;
        g_missionState = 0;
        InterlockedExchange(&g_logBudget, 12);
    }
}
