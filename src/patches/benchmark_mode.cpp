// Battlezone benchmark: Options button, and frame timing for CR's crbench.
// See include/benchmark_mode.h.
#include "benchmark_mode.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "mode_stress_driver.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace BZROpenShim::Benchmark
{

        constexpr const char* kComponent = "Benchmark";
        constexpr const char* kCrBenchBzn = "crbench.bzn";
        constexpr const char* kStockBzn = "demo01.bzn";
        constexpr ULONGLONG kWriteIntervalMs = 250;

        uint32_t g_SimLoopAddr = 0;
        int g_Bound = -1;  // -1 untried, 0 failed, 1 bound

        bool g_Timing = false;
        LARGE_INTEGER g_Freq{};
        LARGE_INTEGER g_LastFrame{};
        ULONGLONG g_LastWriteMs = 0;
        std::vector<float> g_FrameMs;

        std::filesystem::path GameRoot()
        {
            wchar_t exe[MAX_PATH] = {};
            const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            if (n == 0 || n >= MAX_PATH)
                return {};
            return std::filesystem::path(exe).parent_path();
        }

        std::filesystem::path DesPath()
        {
            const auto root = GameRoot();
            return root.empty() ? root : root / L"addon" / L"bzbench.des";
        }

        bool Bind()
        {
            if (g_Bound < 0)
            {
                const HookEngine::EngineRow rows[] = { { "SimLoopRunning", &g_SimLoopAddr } };
                g_Bound = (HookEngine::BindEngineRows("Benchmark", rows) &&
                           Hooks::QueuedLoadNameBufferAddr() != 0) ? 1 : 0;
            }
            return g_Bound == 1;
        }

        // The sim is running the crbench map.
        bool CrBenchRunning()
        {
            int run = Hooks::kBzrRunStateUnknown;
            if (!Hooks::TryReadBzrRunState(run) || run != Hooks::kBzrRunStateStarted)
                return false;
            char name[64] = {};
            __try
            {
                if (*reinterpret_cast<const volatile uint32_t*>(g_SimLoopAddr) == 0)
                    return false;
                const char* queued = reinterpret_cast<const char*>(Hooks::QueuedLoadNameBufferAddr());
                const size_t cap = Hooks::QueuedLoadNameBufferCapacity();
                const size_t copyLen = cap < (sizeof(name) - 1) ? cap : (sizeof(name) - 1);
                std::memcpy(name, queued, copyLen);
                name[copyLen] = '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return _stricmp(name, kCrBenchBzn) == 0;
        }

        void WriteDes()
        {
            const auto path = DesPath();
            if (path.empty())
                return;
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (out)
                out << FormatDes(ComputeStats(g_FrameMs), "Campaign Reimagined: Achilles (crbench)");
        }

        void Stop(const char* why)
        {
            WriteDes();
            const Stats s = ComputeStats(g_FrameMs);
            LogShimA(LogLevel::Info, kComponent,
                     "[BENCH] crbench %s: %.1f s, %.1f fps average, %.1f fps 1%% low, %zu frames", why,
                     s.seconds, s.averageFps, s.low1PercentFps, s.frames);
            g_Timing = false;
            g_FrameMs.clear();
            g_FrameMs.shrink_to_fit();
        }
    namespace
    {
        void FrameTick()
        {
            const bool running = CrBenchRunning();
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            if (!g_Timing)
            {
                if (!running)
                    return;
                QueryPerformanceFrequency(&g_Freq);
                g_FrameMs.clear();
                g_FrameMs.reserve(1 << 16);
                g_LastFrame = now;
                g_LastWriteMs = GetTickCount64();
                g_Timing = true;
                LogShimA(LogLevel::Info, kComponent, "[BENCH] crbench timing started");
                return;
            }
            if (!running)
                return Stop("finished");
            const double ms = 1000.0 * static_cast<double>(now.QuadPart - g_LastFrame.QuadPart) /
                              static_cast<double>(g_Freq.QuadPart);
            g_LastFrame = now;
            g_FrameMs.push_back(static_cast<float>(ms));
            // The Mission Completed screen reads the file when it opens, so keep
            // it current; the last write lands at most kWriteIntervalMs before.
            const ULONGLONG tick = GetTickCount64();
            if (tick - g_LastWriteMs >= kWriteIntervalMs)
            {
                g_LastWriteMs = tick;
                WriteDes();
            }
        }

        using FnRootGet = void*(__cdecl*)();
        using FnRootAddFrameListener = void(__thiscall*)(void*, void*);

        // Ogre::FrameListener laid out to its 1.10 vtable (as mode_stress_driver).
        // frameEnded runs once per rendered frame, menus included, so timing
        // stops on the first frame after the sim does.
        class BenchmarkFrameListener
        {
        public:
            virtual bool frameStarted(const void*) { return true; }
            virtual bool frameRenderingQueued(const void*) { return true; }
            virtual bool frameEnded(const void*)
            {
                FrameTick();
                return true;
            }
            virtual ~BenchmarkFrameListener() = default;
        };
        BenchmarkFrameListener g_FrameListener;
        bool g_ListenerInstalled = false;
    }

    void RenderTick()
    {
        if (g_ListenerInstalled || g_Bound == 0)
            return;
        if (!Bind())
        {
            LogShimA(LogLevel::Warn, kComponent, "[BENCH] engine rows did not bind; crbench timing off");
            return;
        }
        const auto rootGet = Hooks::ResolveOgreProc<FnRootGet>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
        const auto addListener = Hooks::ResolveOgreProc<FnRootAddFrameListener>(
            "?addFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z");
        if (!rootGet || !addListener)
            return;
        void* root = nullptr;
        try
        {
            root = rootGet();
        }
        catch (...)
        {
            root = nullptr;
        }
        if (!root)
            return;
        g_ListenerInstalled = true;
        addListener(root, &g_FrameListener);
    }

    bool StartFromShell(std::string& status)
    {
        // Prefer CR's dressed map when an installed mod ships it.
        const char* bzn = kStockBzn;
        const auto root = GameRoot();
        std::error_code ec;
        for (const wchar_t* top : { L"mods", L"addon" })
        {
            for (std::filesystem::directory_iterator it(root / top, ec), end; !ec && it != end; it.increment(ec))
            {
                if (it->is_directory(ec) && std::filesystem::exists(it->path() / kCrBenchBzn, ec))
                {
                    bzn = kCrBenchBzn;
                    break;
                }
            }
            if (bzn == kCrBenchBzn)
                break;
        }
        std::string why;
        if (!LaunchMapFromShell(bzn, why))
        {
            status = "Benchmark could not start: " + why + ".";
            LogShimA(LogLevel::Warn, kComponent, "[BENCH] launch of %s refused: %s", bzn, why.c_str());
            return false;
        }
        status = std::string("Starting the benchmark (") + bzn + "). Results show when it ends.";
        LogShimA(LogLevel::Info, kComponent, "[BENCH] launching %s", bzn);
        return true;
    }
}
