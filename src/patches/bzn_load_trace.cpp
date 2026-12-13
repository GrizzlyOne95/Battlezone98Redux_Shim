// bzn_load_trace.cpp
// BZR Open Shim - mission (.bzn) load diagnostics
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// See include/bzn_load_trace.h for why this exists. The analysis itself is a
// pure function in include/bzn_analysis.h so it can be unit tested off-target;
// this file is only the file-open hook, the read, and the report.

#include "bzn_load_trace.h"

#include "bzn_analysis.h"
#include "bzn_failure_log.h"
#include "bzn_filename_identity.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "game_log_path.h"
#include "patcher.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        // A mission is a few hundred KB. Anything past this is not a mission we
        // understand, and reading it would be the diagnostic causing a stall.
        constexpr size_t kMaxBznBytes = 16u * 1024u * 1024u;

        // Missions are opened more than once per session (shell preview, load,
        // restart). Bound the total so a long session cannot fill the log.
        constexpr int kMaxReportsPerProcess = 64;

        // The per-object table is the large part of the output. Cap it so an
        // unexpectedly large mission cannot produce a multi-megabyte log.
        constexpr size_t kMaxObjectRows = 4096;
        constexpr size_t kMaxGameLogTail = 512u * 1024u;

        bool g_ConfigLoaded = false;
        bool g_Verbose = false;
        int g_ReportsEmitted = 0;

        // Separate budget from the reports themselves: an open that gets
        // filtered out still costs a line, and "the hook never ran" and "a
        // filter dropped it" have to be distinguishable in the log.
        constexpr int kMaxSeenLogs = 32;
        int g_SeenLogged = 0;

        // Reading the file re-enters the CreateFile hook that called us.
        // Per-thread so a background open cannot mask a real one on the main
        // thread.
        thread_local bool t_InTrace = false;

        struct MissionSnapshot
        {
            std::wstring path;
            std::vector<BznAnalysis::ObjectRecord> objects;
        };
        std::mutex g_MissionSnapshotMutex;
        MissionSnapshot g_MissionSnapshot;

        void ClearMissionSnapshot() noexcept
        {
            try
            {
                std::lock_guard<std::mutex> lock(g_MissionSnapshotMutex);
                g_MissionSnapshot = {};
            }
            catch (...)
            {
            }
        }

        std::string GameRootLogPath()
        {
            char modulePath[MAX_PATH] = {};
            const DWORD len = GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
            if (len == 0 || len >= MAX_PATH)
                return "BZLogger.txt";
            char* lastSlash = std::strrchr(modulePath, '\\');
            if (!lastSlash)
                return "BZLogger.txt";
            *(lastSlash + 1) = '\0';
            return std::string(modulePath) + "BZLogger.txt";
        }

        bool ReadGameLogTail(const std::string& path, std::string& out)
        {
            const HANDLE file = CreateFileA(path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;

            LARGE_INTEGER size{};
            if (!GetFileSizeEx(file, &size) || size.QuadPart < 0)
            {
                CloseHandle(file);
                return false;
            }

            const LONGLONG start = (std::max)(0LL,
                size.QuadPart - static_cast<LONGLONG>(kMaxGameLogTail));
            LARGE_INTEGER position{};
            position.QuadPart = start;
            if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN))
            {
                CloseHandle(file);
                return false;
            }

            out.resize(static_cast<size_t>(size.QuadPart - start));
            DWORD read = 0;
            const bool ok = out.empty() ||
                (ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) &&
                 read == out.size());
            CloseHandle(file);
            return ok;
        }

        void LoadConfig()
        {
            if (g_ConfigLoaded)
                return;
            g_ConfigLoaded = true;

            bool verbose = false;
            if (TryGetUserConfigBool("Diagnostics", "TraceBznLoad", verbose))
                g_Verbose = verbose;
            if (EnvFlagEnabled("OPENSHIM_TRACE_BZN_LOAD"))
                g_Verbose = true;
        }

        bool PathEndsWithBzn(const wchar_t* path)
        {
            if (!path)
                return false;
            const size_t len = wcslen(path);
            if (len < 4)
                return false;
            const wchar_t* ext = path + (len - 4);
            return (ext[0] == L'.') &&
                   (ext[1] == L'b' || ext[1] == L'B') &&
                   (ext[2] == L'z' || ext[2] == L'Z') &&
                   (ext[3] == L'n' || ext[3] == L'N');
        }

        const wchar_t* BaseName(const wchar_t* path)
        {
            const wchar_t* slash = wcsrchr(path, L'\\');
            const wchar_t* fwd = wcsrchr(path, L'/');
            if (fwd && (!slash || fwd > slash))
                slash = fwd;
            return slash ? slash + 1 : path;
        }

        std::string NarrowAcp(const wchar_t* value)
        {
            if (!value || !value[0])
                return {};

            const int bytes = WideCharToMultiByte(
                CP_ACP, 0, value, -1, nullptr, 0, nullptr, nullptr);
            if (bytes <= 1)
                return {};

            std::string out(static_cast<size_t>(bytes), '\0');
            BOOL usedDefaultChar = FALSE;
            if (WideCharToMultiByte(
                    CP_ACP, 0, value, -1, out.data(), bytes, nullptr, &usedDefaultChar) <= 0 ||
                usedDefaultChar)
            {
                return {};
            }

            out.resize(static_cast<size_t>(bytes) - 1);
            return out;
        }

        bool ReadWholeFile(const wchar_t* path, std::vector<char>& out)
        {
            const HANDLE handle = CreateFileW(path, GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                return false;

            LARGE_INTEGER size{};
            if (!GetFileSizeEx(handle, &size) || size.QuadPart <= 0 ||
                static_cast<unsigned long long>(size.QuadPart) > kMaxBznBytes)
            {
                CloseHandle(handle);
                return false;
            }

            out.resize(static_cast<size_t>(size.QuadPart));
            size_t offset = 0;
            while (offset < out.size())
            {
                DWORD read = 0;
                const DWORD want = static_cast<DWORD>(
                    (std::min)(static_cast<size_t>(1u << 20), out.size() - offset));
                if (!ReadFile(handle, out.data() + offset, want, &read, nullptr) || read == 0)
                    break;
                offset += read;
            }
            CloseHandle(handle);
            return offset == out.size();
        }

        // The reason this module exists: say plainly that the file is mixed, and
        // name the object the engine will stop on, so the log answers the
        // question instead of posing it.
        void ReportLineEndings(const BznAnalysis::Result& report, const wchar_t* name)
        {
            const auto& endings = report.endings;

            if (!endings.unsafe())
            {
                Log(L"[BZNLOAD] %s line endings safe (%zu CRLF lines)\n",
                    name, endings.crlf);
                return;
            }

            Log(L"[BZNLOAD] *** %s HAS %hs LINE ENDINGS: %zu CRLF lines, %zu bare-LF lines, %zu bare-CR lines\n",
                name,
                endings.mixed() ? "MIXED/UNSAFE" : "UNSAFE",
                endings.crlf, endings.bareLf, endings.bareCr);
            Log(L"[BZNLOAD] *** ASCII BZN files must use CRLF exclusively. Bare LF or bare CR terminators\n");
            Log(L"[BZNLOAD] *** can collapse or corrupt the engine's line-oriented parse and abort mission loading.\n");

            if (report.unsafeEnclosingObject != BznAnalysis::kNone)
            {
                const auto& rec = report.objects[report.unsafeEnclosingObject];
                Log(L"[BZNLOAD] *** First non-CRLF terminator is line %zu, inside GameObject #%zu "
                    L"(PrjID=%hs label=%hs). Expect loading to fail at or after obj #%zu.\n",
                    endings.firstUnsafeLine, rec.index,
                    rec.prjId.empty() ? "?" : rec.prjId.c_str(),
                    rec.label.empty() ? "?" : rec.label.c_str(),
                    rec.index);
            }
            else
            {
                Log(L"[BZNLOAD] *** First non-CRLF terminator is line %zu, before the first GameObject.\n",
                    endings.firstUnsafeLine);
            }

            Log(L"[BZNLOAD] *** Fix: rewrite the entire ASCII BZN using uniform CRLF line endings.\n");
            Log(L"[BZNLOAD] *** Git may still report the file clean because autocrlf can normalize the bytes.\n");
        }

        void EmitReport(const wchar_t* path, const std::vector<char>& data)
        {
            const wchar_t* name = BaseName(path);
            const BznAnalysis::Result report =
                BznAnalysis::Analyze(std::string_view(data.data(), data.size()));
            {
                std::lock_guard<std::mutex> lock(g_MissionSnapshotMutex);
                g_MissionSnapshot.path = path;
                const size_t rows = (std::min)(report.objects.size(), kMaxObjectRows);
                g_MissionSnapshot.objects.assign(report.objects.begin(),
                    report.objects.begin() + rows);
            }
            const std::string openedName = NarrowAcp(name);
            const auto filenameIdentity =
                BznFilenameIdentity::Compare(openedName, report.missionFilename);
            const bool missionFilenameMismatch =
                report.ascii && filenameIdentity.comparable && !filenameIdentity.matches;
            const auto terrainRelationship =
                BznFilenameIdentity::CompareTerrainName(openedName, report.terrainName);
            const bool terrainNameDiffers =
                report.ascii && terrainRelationship.comparable && !terrainRelationship.matches;

            Log(L"[BZNLOAD] %s: %zu bytes, %zu lines, format=%hs version=%hs terrain=%hs msn_filename=%hs\n",
                name, data.size(), report.lineCount,
                report.ascii ? "ascii" : "binary/unknown",
                report.version.empty() ? "?" : report.version.c_str(),
                report.terrainName.empty() ? "?" : report.terrainName.c_str(),
                report.missionFilename.empty() ? "?" : report.missionFilename.c_str());

            for (const std::string& problem : report.byteProblems)
                Log(L"[BZNLOAD] *** %s: %hs\n", name, problem.c_str());

            if (!report.ascii)
            {
                // A binary save has no line structure to check and no readable
                // object table; saying so beats reporting nothing.
                Log(L"[BZNLOAD] %s is not an ascii save; structural checks skipped\n", name);
                return;
            }

            Log(L"[BZNLOAD] %s: %zu GameObject blocks (declared %hs), %zu AOI blocks (declared %hs), "
                L"%zu AiPath blocks (declared %hs), seq_count=%hs max_seqno=%ld\n",
                name, report.objects.size(),
                report.declaredObjectCount.empty() ? "?" : report.declaredObjectCount.c_str(),
                report.aoiBlocks,
                report.declaredAoiCount.empty() ? "?" : report.declaredAoiCount.c_str(),
                report.pathBlocks,
                report.declaredPathCount.empty() ? "?" : report.declaredPathCount.c_str(),
                report.seqCount.empty() ? "?" : report.seqCount.c_str(),
                report.maxObjectSeqno);

            ReportLineEndings(report, name);

            if (missionFilenameMismatch)
            {
                Log(L"[BZNLOAD] *** %s: embedded msn_filename='%hs' differs from opened BZN basename '%hs'\n",
                    name, report.missionFilename.c_str(), openedName.c_str());
                Log(L"[BZNLOAD] *** Redux overwrites its mission-name global from msn_filename during load; "
                    L"mission Lua lookup later derives the companion .lua name from that global.\n");
                Log(L"[BZNLOAD] *** TerrainName is independent and may legitimately differ; it is not part of this check.\n");
            }

            if (terrainNameDiffers)
            {
                const std::string openedStem(terrainRelationship.openedBasename);
                Log(L"[BZNLOAD] note: %s stem='%hs' differs from TerrainName='%hs'\n",
                    name, openedStem.c_str(), report.terrainName.c_str());
                Log(L"[BZNLOAD] note: this can be intentional when a mission reuses existing terrain; "
                    L"it is not a structural BZN error and is never auto-fixed.\n");
                Log(L"[BZNLOAD] note: TerrainName selects the terrain resource identity; "
                    L"verify that terrain payload if the mission fails to load.\n");
            }

            for (const std::string& problem : report.problems)
                Log(L"[BZNLOAD] *** %s: %hs\n", name, problem.c_str());

            if (report.problems.empty() && report.byteProblems.empty() &&
                !report.endings.unsafe() && !missionFilenameMismatch)
                Log(L"[BZNLOAD] %s structural checks passed\n", name);

            if (!g_Verbose)
            {
                Log(L"[BZNLOAD] %s object table suppressed; set [Diagnostics] TraceBznLoad=1 to list "
                    L"every object by index\n", name);
                return;
            }

            const size_t rows = (std::min)(report.objects.size(), kMaxObjectRows);
            for (size_t i = 0; i < rows; ++i)
            {
                const auto& rec = report.objects[i];
                Log(L"[BZNLOAD]   obj #%zu PrjID=%hs label=%hs team=%hs seqno=%hs addr=%hs\n",
                    rec.index,
                    rec.prjId.empty() ? "?" : rec.prjId.c_str(),
                    rec.label.empty() ? "?" : rec.label.c_str(),
                    rec.team.empty() ? "?" : rec.team.c_str(),
                    rec.seqno.empty() ? "?" : rec.seqno.c_str(),
                    rec.objAddr.empty() ? "?" : rec.objAddr.c_str());
            }
            if (rows < report.objects.size())
                Log(L"[BZNLOAD]   ... %zu further objects not listed\n", report.objects.size() - rows);
        }

        // Everything with a destructor lives here: MSVC refuses __try in a
        // function that requires object unwinding, so the SEH frame below can
        // hold no C++ objects of its own.
        void TraceBody(const wchar_t* path)
        {
            std::vector<char> data;
            if (!ReadWholeFile(path, data) || data.empty())
                return;
            g_ReportsEmitted++;
            EmitReport(path, data);
        }
    }

    BznLoadTraceQuietScope::BznLoadTraceQuietScope() noexcept : m_Previous(t_InTrace)
    {
        t_InTrace = true;
    }

    BznLoadTraceQuietScope::~BznLoadTraceQuietScope() noexcept
    {
        t_InTrace = m_Previous;
    }

    bool IsBznLoadTraceVerbose() noexcept
    {
        LoadConfig();
        return g_Verbose;
    }

    void BznLoadTraceOnMissionQuit() noexcept
    {
        try
        {
            // Consume the current snapshot even on a normal quit or unreadable
            // log; a later mission must never reuse this object's table.
            MissionSnapshot snapshot;
            {
                std::lock_guard<std::mutex> lock(g_MissionSnapshotMutex);
                snapshot = std::move(g_MissionSnapshot);
                g_MissionSnapshot = {};
            }
            std::string gameLog;
            const std::string logsPath = GetGameLogPath("BZLogger.txt");
            const std::string rootPath = GameRootLogPath();
            // The stock game writes BZLogger.txt to the logs folder on some
            // installs and to the game root on others (Steam).
            if (!ReadGameLogTail(logsPath, gameLog) && !ReadGameLogTail(rootPath, gameLog))
            {
                Log(L"[BZNLOAD] Mission quit: BZLogger.txt could not be read (tried %hs and %hs); load-failure correlation unavailable\n",
                    logsPath.c_str(), rootPath.c_str());
                return;
            }

            const BznFailureLog::Result failure = BznFailureLog::Parse(gameLog);
            if (!failure.failed)
                return;

            if (!failure.hasObjectIndex)
            {
                Log(L"[BZNLOAD] *** Redux reported 'failed to load game files'; stock log did not name an object\n");
                return;
            }
            if (failure.objectIndex >= snapshot.objects.size())
            {
                Log(L"[BZNLOAD] *** Redux load failed after obj #%zu; BZN object table unavailable (mission=%s)\n",
                    failure.objectIndex,
                    snapshot.path.empty() ? L"?" : BaseName(snapshot.path.c_str()));
                return;
            }

            const auto& object = snapshot.objects[failure.objectIndex];
            Log(L"[BZNLOAD] *** Redux load failed while loading %s obj #%zu: PrjID=%hs label=%hs team=%hs seqno=%hs (last object named by stock logger)\n",
                BaseName(snapshot.path.c_str()), object.index,
                object.prjId.empty() ? "?" : object.prjId.c_str(),
                object.label.empty() ? "?" : object.label.c_str(),
                object.team.empty() ? "?" : object.team.c_str(),
                object.seqno.empty() ? "?" : object.seqno.c_str());
            Log(L"[BZNLOAD] *** Inspect this object's ODF and dependencies; the stock message does not identify the underlying file or parse error.\n");
        }
        catch (...)
        {
            // Diagnostics must never affect the game's mission transition.
        }
    }

    void BznLoadTraceOnOpenA(const char* absolutePath, uint32_t desiredAccess) noexcept
    {
        if (t_InTrace || !absolutePath || !absolutePath[0])
            return;

        const int wide = MultiByteToWideChar(CP_ACP, 0, absolutePath, -1, nullptr, 0);
        if (wide <= 0 || wide > MAX_PATH * 4)
            return;

        std::wstring converted(static_cast<size_t>(wide), L'\0');
        if (MultiByteToWideChar(CP_ACP, 0, absolutePath, -1, converted.data(), wide) <= 0)
            return;
        converted.resize(static_cast<size_t>(wide) - 1);

        BznLoadTraceOnOpen(converted.c_str(), desiredAccess);
    }

    void BznLoadTraceOnOpen(const wchar_t* absolutePath, uint32_t desiredAccess) noexcept
    {
        if (t_InTrace)
            return;
        if (!absolutePath || !absolutePath[0])
            return;
        if (!PathEndsWithBzn(absolutePath))
            return;

        LoadConfig();

        // Record the open before any filter can drop it, so a missing report is
        // never ambiguous between "the hook did not run" and "the hook ran and
        // skipped it".
        if (g_SeenLogged < kMaxSeenLogs)
        {
            g_SeenLogged++;
            Log(L"[BZNLOAD] open %s access=0x%08X%hs\n",
                BaseName(absolutePath),
                desiredAccess,
                (desiredAccess & GENERIC_WRITE) ? " (write; not analysed)" : "");
        }

        if ((desiredAccess & GENERIC_WRITE) != 0)
            return;  // the editor save path owns writes

        // Same (main) thread as the lobby that recorded the map's required items.
        {
            char narrow[MAX_PATH] = {};
            if (WideCharToMultiByte(CP_ACP, 0, BaseName(absolutePath), -1, narrow, sizeof(narrow), nullptr, nullptr) > 0)
                Hooks::LogMissingWorkshopRequirementsForMission(narrow);
        }
        // Invalidate before the report cap or an unreadable BZN can prevent a
        // fresh capture. An unavailable table is safer than a stale one.
        ClearMissionSnapshot();
        if (g_ReportsEmitted >= kMaxReportsPerProcess)
            return;

        // A C++ catch would not see an access violation under /EHsc, and this
        // parses a file that is by definition suspect. Guard it with SEH so a
        // malformed mission is reported rather than turned into a crash.
        t_InTrace = true;
        __try
        {
            TraceBody(absolutePath);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            // A diagnostic must never be the reason a mission fails to load.
        }
        t_InTrace = false;
    }
}
