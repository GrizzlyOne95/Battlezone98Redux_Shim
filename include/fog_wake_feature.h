#pragma once

#include <cctype>
#include <cstddef>

namespace BZROpenShim
{
    // Engine-facing glue for the interactive fog wake simulation.
    //
    // Off unless [Experimental] InteractiveFogWakes = 1 (or the
    // OPENSHIM_INTERACTIVE_FOG_WAKES environment name). Rendering is an
    // in-shader ground-fog spike on DX11 Enhanced (fog_wake_shader.cpp). With the feature
    // disabled (or opted out by the active map's .trn via [OpenShim] GroundFog = 0)
    // every entry point below is a single atomic read and does no CPU or GPU work.
    //
    // See Docs/INTERACTIVE_FOG_WAKES.md.

    // The session & map gate: the option only takes effect in a single player
    // session (the trail would reveal where enemy craft went) and when the
    // active map's .trn has not opted out.
    inline bool FogWakeGateAllows(bool configured, bool singlePlayer, bool trnOptOut = false)
    {
        return configured && singlePlayer && !trnOptOut;
    }

    // Pure parser for a .trn file's [OpenShim] opt-out keys:
    //   [OpenShim]
    //   GroundFog = 0          (or false / off / no)
    //   InteractiveFogWakes = 0
    // Returns true when the .trn explicitly opts out of ground fog.
    inline bool FogWakeTrnOptOutFromText(const char* text, std::size_t length)
    {
        if (!text || length == 0)
            return false;

        auto equalsIgnoreCase = [](const char* a, std::size_t aLen, const char* b) -> bool
        {
            std::size_t i = 0;
            for (; i < aLen && b[i] != '\0'; ++i)
            {
                if (std::tolower(static_cast<unsigned char>(a[i])) !=
                    std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            }
            return i == aLen && b[i] == '\0';
        };
        auto trim = [](const char*& begin, const char*& end)
        {
            while (begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r'))
                ++begin;
            while (end > begin && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
                --end;
        };

        std::size_t pos = 0;
        if (length >= 3 &&
            static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB &&
            static_cast<unsigned char>(text[2]) == 0xBF)
        {
            pos = 3;
        }

        bool inOpenShimSection = false;
        bool optedOut = false;

        while (pos < length)
        {
            std::size_t lineEnd = pos;
            while (lineEnd < length && text[lineEnd] != '\n')
                ++lineEnd;

            const char* b = text + pos;
            const char* e = text + lineEnd;
            for (const char* p = b; p < e; ++p)
            {
                if (*p == ';' || *p == '#')
                {
                    e = p;
                    break;
                }
            }
            trim(b, e);

            if (b < e)
            {
                if (*b == '[' && e[-1] == ']')
                {
                    const char* sb = b + 1;
                    const char* se = e - 1;
                    trim(sb, se);
                    inOpenShimSection = equalsIgnoreCase(sb, static_cast<std::size_t>(se - sb), "OpenShim");
                }
                else if (inOpenShimSection)
                {
                    const char* eq = nullptr;
                    for (const char* p = b; p < e; ++p)
                    {
                        if (*p == '=')
                        {
                            eq = p;
                            break;
                        }
                    }
                    if (eq)
                    {
                        const char* kb = b;
                        const char* ke = eq;
                        const char* vb = eq + 1;
                        const char* ve = e;
                        trim(kb, ke);
                        trim(vb, ve);
                        const std::size_t kLen = static_cast<std::size_t>(ke - kb);
                        const std::size_t vLen = static_cast<std::size_t>(ve - vb);
                        if (equalsIgnoreCase(kb, kLen, "GroundFog") ||
                            equalsIgnoreCase(kb, kLen, "InteractiveFogWakes"))
                        {
                            if (equalsIgnoreCase(vb, vLen, "0") ||
                                equalsIgnoreCase(vb, vLen, "false") ||
                                equalsIgnoreCase(vb, vLen, "off") ||
                                equalsIgnoreCase(vb, vLen, "no"))
                            {
                                optedOut = true;
                            }
                            else if (equalsIgnoreCase(vb, vLen, "1") ||
                                     equalsIgnoreCase(vb, vLen, "true") ||
                                     equalsIgnoreCase(vb, vLen, "on") ||
                                     equalsIgnoreCase(vb, vLen, "yes"))
                            {
                                optedOut = false;
                            }
                        }
                    }
                }
            }

            pos = (lineEnd < length) ? (lineEnd + 1) : length;
        }
        return optedOut;
    }

    bool FogWakeFeatureEnabled();

    // Mission run-state transitions. Emitter identity is a raw engine pointer,
    // so a session boundary must discard tracking as well as the field.
    void FogWakeNotifyMissionRunStateChanged(bool running);

    // Called by file_io_hooks when the game opens a .trn file for reading.
    // Inspects [OpenShim] GroundFog / InteractiveFogWakes and gates both CPU
    // simulation and GPU shader work when opted out.
    void FogWakeNotifyTrnOpened(const wchar_t* path);

    // Reports where an emitter is now, in world XZ. Never simulates: safe from a
    // hook that runs more than once per simulation step.
    void FogWakeObserveEmitter(const void* emitter, float worldX, float worldZ);

    // Advances the simulation to the current time. Safe to call once per camera:
    // the runtime steps a fixed cadence off a monotonic clock, so extra calls
    // within one tick do nothing.
    void FogWakeRenderFrameTick();

    // Render-side view of the clearance bank, for the in-shader ground fog
    // (src/patches/fog_wake_shader.cpp). Valid only while a bank is placed.
    // Coordinates are sim world XZ; clearance is row-major z * width + x.
    struct FogWakeRenderView
    {
        const float* clearance = nullptr;
        unsigned width = 0;
        unsigned height = 0;
        double originX = 0;
        double originZ = 0;
        double cellSize = 0;
        unsigned long long revision = 0; // Changes whenever clearance may have.
        unsigned long long steps = 0;
        unsigned bankGeneration = 0;
    };
    bool FogWakeGetRenderView(FogWakeRenderView& out);

    // Places the bank around a sim XZ point when none is placed yet (a scene
    // without thrusting craft still gets fog around the player). Never stamps.
    // Returns true when a bank is placed after the call.
    bool FogWakePlaceBankIfAbsent(float worldX, float worldZ);

    // In-shader ground fog (DX11 Enhanced only). Called from
    // FogWakeRenderFrameTick on the render thread; binds or unbinds the
    // per-frame shader resources. Implemented in fog_wake_shader.cpp.
    void FogWakeShaderFrameTick(bool active);
}
