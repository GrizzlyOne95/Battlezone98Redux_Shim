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
// Nothing in the audio path is hooked. The game keeps one audio message manager object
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
//   1. <stem>_<language>.txt (fr, de, es, it, ru, pt) when the game does not
//      run in English, through the game's file system;
//   2. <stem>.txt the same way (a mod's own lines);
//   3. the built-in table of stock lines (resources/subtitles/
//      stock_voice_lines.txt, GoombaBZ's transcripts).
// A mission whose files include durations.csv (Campaign Reimagined's
// ScriptSubtitles table) draws its own subtitles, so the shim shows none
// there.
//
// The painter is HudGaugeOverlay's top painter: it runs on the frame thread
// after the game's own HUD elements, so the line lands on top of the radar and
// hull bar it can cross. The gauge slot only records the HUD's text size and
// sprite depth. Both are put in place (size times SubtitleSize) around the
// painter's own measure and draw calls and then restored.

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
        constexpr uint32_t kPanelRgb = 0x00040804u;
        constexpr uint32_t kBorderArgb = 0xD0FFFFFFu;
        // Longest voice file read for its clip length.
        constexpr int kVoiceFileMax = 4 * 1024 * 1024;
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
        // view width or the text size (HUD scale times the size setting)
        // changes. Frame thread only.
        struct PaintCache
        {
            uint32_t textSerial = 0;
            uint32_t layoutSerial = 0;
            int viewW = 0;
            float charSize = 0.0f;
            char text[kMaxTextChars + 1] = {};
            Layout layout;
            Paging paging;
        };

        struct StateGuard
        {
            float x = 0.0f, y = 0.0f, depth = 0.0f;
            bool applied = false;
        };

        SRWLOCK g_lock = SRWLOCK_INIT;
        Line g_line;                              // g_lock
        std::atomic<bool> g_enabled{false};
        std::atomic<float> g_scale{1.0f};
        std::atomic<uint32_t> g_panelArgb{0};     // 0 = no panel
        int g_installState = 0;                   // 0 untried, 1 ready, -1 unavailable
        uint32_t g_isPlayingAddr = 0;             // bound for its guard bytes only
        uint32_t g_managerAddr = 0;
        uint32_t g_charSizeXAddr = 0;
        uint32_t g_charSizeYAddr = 0;
        // Text size and sprite depth of the HUD pass, taken in the gauge slot:
        // by the time the subtitle draws, other elements have changed them.
        // Frame thread only.
        struct HudState
        {
            float sizeX = 0.0f, sizeY = 0.0f, depth = 0.0f;
            bool valid = false; // recorded this frame; the painter clears it
        };
        HudState g_hud;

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
        bool ReadGameFile(const std::string& file, int maxSize, std::string& out)
        {
            out.clear();
            // Absent files never reach the engine read (it logs a miss).
            const size_t known = GameFileSize(file);
            if (known == 0 || known > static_cast<size_t>(maxSize))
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
                if (attempt > 0 || retry <= 0 || retry > maxSize)
                    break;
                buffer.resize(static_cast<size_t>(retry));
            }
            return false;
        }

        // The game's language as a file suffix; "" for English or unknown.
        const char* GameLanguageCode() noexcept
        {
            using LanguageFn = int(__cdecl*)();
            static uint32_t s_addr = 0;
            static int s_state = 0; // 0 untried, 1 bound, -1 unavailable
            if (s_state == 0)
            {
                const HookEngine::EngineRow rows[] = { { "GameLanguageGet", &s_addr } };
                s_state = HookEngine::BindEngineRows("Subtitles language", rows) ? 1 : -1;
            }
            if (s_state < 0)
                return "";
            __try
            {
                return LanguageCode(reinterpret_cast<LanguageFn>(static_cast<uintptr_t>(s_addr))());
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return "";
            }
        }

        // Length of the voice file the game would play for this stem (a dub or
        // a mod's replacement differs from the stock English clip). 0 = unknown.
        uint32_t VoiceFileDurationMs(const char* stem)
        {
            std::string wav;
            if (!ReadGameFile(std::string(stem) + ".wav", kVoiceFileMax, wav))
                return 0;
            return WavDurationMs(reinterpret_cast<const uint8_t*>(wav.data()), wav.size(), wav.size());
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
            const char* const language = GameLanguageCode();
            if (*language &&
                ReadGameFile(std::string(stem) + "_" + language + kTextFileExtension, kTextFileMax, raw))
            {
                length = SanitizeText(raw, text, std::strcmp(language, "ru") != 0);
                if (length > 0)
                    source = "translated text file";
            }
            if (length == 0 && ReadGameFile(std::string(stem) + kTextFileExtension, kTextFileMax, raw))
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
            // The playing file's own length first; the table's is the stock
            // English clip's. Either only moves page turns.
            uint32_t durationMs = VoiceFileDurationMs(stem);
            if (durationMs == 0)
                durationMs = entry ? entry->durationMs : EstimateDurationMs(length);
            PublishLine(text, length, durationMs);
            if (InterlockedDecrement(&g_logBudget) >= 0)
                LogShimA(LogLevel::Info, kComponent, "showing %s (%s, %u chars, %u ms)", stem, source,
                         static_cast<unsigned>(length), static_cast<unsigned>(durationMs));
        }

        // ---- painter ----

        bool RecordHudState(const HudGaugeOverlay::Frame& frame) noexcept
        {
            __try
            {
                g_hud.sizeX = *reinterpret_cast<const float*>(static_cast<uintptr_t>(g_charSizeXAddr));
                g_hud.sizeY = *reinterpret_cast<const float*>(static_cast<uintptr_t>(g_charSizeYAddr));
                g_hud.depth = *frame.spriteZ;
                // Only sizes that look like a HUD scale are used.
                g_hud.valid = g_hud.sizeX > 0.05f && g_hud.sizeX < 32.0f && g_hud.sizeY > 0.05f && g_hud.sizeY < 32.0f;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_hud.valid = false;
                return false;
            }
        }

        // Puts the HUD's text size, times factor, and its sprite depth in place.
        bool BeginStateSeh(const HudGaugeOverlay::Frame& frame, float factor, StateGuard& guard) noexcept
        {
            __try
            {
                float* const sizeX = reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeXAddr));
                float* const sizeY = reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeYAddr));
                guard.x = *sizeX;
                guard.y = *sizeY;
                guard.depth = *frame.spriteZ;
                // Marked before the writes so a fault between them still restores.
                guard.applied = true;
                *sizeX = g_hud.sizeX * factor;
                *sizeY = g_hud.sizeY * factor;
                *frame.spriteZ = g_hud.depth;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void EndStateSeh(const HudGaugeOverlay::Frame& frame, const StateGuard& guard) noexcept
        {
            if (!guard.applied)
                return;
            __try
            {
                *reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeXAddr)) = guard.x;
                *reinterpret_cast<float*>(static_cast<uintptr_t>(g_charSizeYAddr)) = guard.y;
                *frame.spriteZ = guard.depth;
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

        // Panel and a thin frame just outside it.
        bool FillPanelSeh(const HudGaugeOverlay::Frame& frame, const Box& box, uint32_t panelArgb) noexcept
        {
            __try
            {
                const int b = box.border;
                frame.fill(frame.pane, box.x1, box.y1, box.x2, box.y2, panelArgb, 0);
                frame.fill(frame.pane, box.x1 - b, box.y1 - b, box.x2 + b, box.y1, kBorderArgb, 0);
                frame.fill(frame.pane, box.x1 - b, box.y2, box.x2 + b, box.y2 + b, kBorderArgb, 0);
                frame.fill(frame.pane, box.x1 - b, box.y1, box.x1, box.y2, kBorderArgb, 0);
                frame.fill(frame.pane, box.x2, box.y1, box.x2 + b, box.y2, kBorderArgb, 0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool DrawPage(const HudGaugeOverlay::Frame& frame, const Box& box,
                      const char (&lineText)[kLinesPerPage][kMaxLineChars + 1], size_t lines) noexcept
        {
            const uint32_t panelArgb = g_panelArgb.load(std::memory_order_relaxed);
            // Same depth throughout: call order puts the text over the panel.
            bool ok = panelArgb == 0 || FillPanelSeh(frame, box, panelArgb);
            for (size_t i = 0; ok && i < lines; ++i)
                ok = HudGaugeOverlay::DrawPanelText(frame, 0, 0, 0, 0, 0u, box.textX,
                                                    box.textY + static_cast<int>(i) * box.lineStep, lineText[i],
                                                    kTextArgb, 1);
            return ok;
        }

        // Draws the current page. The caller holds the size scale, if any.
        bool PaintLine(const HudGaugeOverlay::Frame& frame, uint32_t serial, uint32_t elapsedMs,
                       uint32_t durationMs, float charSize) noexcept
        {
            if (g_cache.layoutSerial != serial || g_cache.viewW != frame.viewW || g_cache.charSize != charSize)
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
                g_cache.charSize = charSize;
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
            return DrawPage(frame, box, lineText, lines);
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

            // A view without the scrap gauge (a cutscene) records nothing; the
            // live values are the HUD's there.
            if (!g_hud.valid)
            {
                if (!RecordHudState(frame))
                    return false;
                if (!g_hud.valid)
                    return true;
            }

            // The recorded character size is the live HUD scale, so the
            // subtitle follows it at every resolution and HUD Size.
            const float scale = g_scale.load(std::memory_order_relaxed);
            StateGuard guard;
            const bool ok = BeginStateSeh(frame, scale, guard) &&
                            PaintLine(frame, serial, elapsedMs, durationMs, g_hud.sizeX * scale);
            EndStateSeh(frame, guard);
            g_hud.valid = false;
            return ok;
        }

        bool SetPainters(bool on) noexcept
        {
            const bool ready = HudGaugeOverlay::SetTopPainter(on ? &PaintSubtitles : nullptr);
            HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::Subtitles, on && ready ? &RecordHudState : nullptr);
            return ready;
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
            LogShimA(LogLevel::Info, kComponent, "voice-line subtitles ready (reads the audio message state)");
            return true;
        }
    }

    bool Configure(bool enabled, float scale, int backgroundPercent) noexcept
    {
        g_scale.store(scale, std::memory_order_relaxed);
        const uint32_t percent = static_cast<uint32_t>((std::clamp)(backgroundPercent, 0, 100));
        g_panelArgb.store(percent == 0 ? 0u : ((percent * 255u / 100u) << 24) | kPanelRgb,
                          std::memory_order_relaxed);
        if (!enabled || !EnsureInstalled())
        {
            g_enabled.store(false, std::memory_order_relaxed);
            SetPainters(false);
            ClearLine();
            g_tickId = 0;
            return !enabled;
        }
        if (!SetPainters(true))
        {
            g_enabled.store(false, std::memory_order_relaxed);
            return false;
        }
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
            SetPainters(false);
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
