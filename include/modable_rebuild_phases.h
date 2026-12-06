// modable_rebuild_phases.h
// BZR Open Shim - where a deferred Modable rebuild spends its time.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Pure accounting behind the summary line of src/patches/deferred_modable_rebuild.cpp,
// kept free of the engine so tests can drive it. The rebuild is pre-helper,
// clearResourceGroup, initialiseResourceGroup, post-helper. Inside initialise,
// Ogre 1.10 lists the script files of every location (findResourceFileInfo),
// fires resourceGroupScriptingStarted, parses each script (imports included)
// between scriptParseStarted/Ended, fires resourceGroupScriptingEnded, then runs
// createDeclaredResources. A ResourceGroupListener feeds those events here, so
// init splits into list + parse + declare. All times are milliseconds on one clock.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace BZROpenShim
{
    namespace DeferredModablePolicy
    {
        struct RebuildPhases
        {
            double preMs = 0, clearMs = 0, postMs = 0;
            double initStart = -1, initEnd = -1;
            double scriptingStarted = -1, scriptingEnded = -1;
            uint32_t scripts = 0;       // scripts parsed (skipped ones excluded)
            double materialMs = 0;      // .material / .program parse time
            double otherMs = 0;         // every other script type
            double slowestMs = 0;
            char slowest[64] = {};
            uint32_t created = 0, removed = 0;
            bool listened = false;      // the listener was registered

            double scriptStart = -1;
            bool scriptIsMaterial = false;
            char scriptName[64] = {};

            static bool EndsWithNoCase(const char* s, const char* suffix)
            {
                const size_t n = std::strlen(s), m = std::strlen(suffix);
                if (n < m) return false;
                for (size_t i = 0; i < m; ++i)
                {
                    char c = s[n - m + i];
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    if (c != suffix[i]) return false;
                }
                return true;
            }

            void OnScriptingStarted(double t)
            {
                if (scriptingStarted < 0) scriptingStarted = t;
            }
            void OnScriptingEnded(double t) { scriptingEnded = t; }

            void OnScriptStart(double t, const char* name)
            {
                if (!name) name = "";
                scriptStart = t;
                scriptIsMaterial = EndsWithNoCase(name, ".material") || EndsWithNoCase(name, ".program");
                std::snprintf(scriptName, sizeof(scriptName), "%s", name);
            }

            // Ogre raises the end event for a skipped script too; it is not a parse.
            void OnScriptEnd(double t, bool skipped)
            {
                if (scriptStart < 0) return;
                const double ms = t - scriptStart;
                scriptStart = -1;
                if (skipped) return;
                ++scripts;
                (scriptIsMaterial ? materialMs : otherMs) += ms;
                if (ms > slowestMs)
                {
                    slowestMs = ms;
                    std::memcpy(slowest, scriptName, sizeof(slowest));
                }
            }

            double InitMs() const { return initEnd >= initStart && initStart >= 0 ? initEnd - initStart : 0; }

            // Appends " (pre .., clear .., init .. = list .. + parse .. + declare .., post .. ms)".
            // Without scripting events init is reported whole.
            int Format(char* out, size_t cap) const
            {
                if (!out || !cap) return 0;
                if (listened && initStart >= 0 && scriptingStarted >= initStart && scriptingEnded >= scriptingStarted &&
                    initEnd >= scriptingEnded)
                {
                    return std::snprintf(
                        out, cap,
                        " (pre %.0f, clear %.0f [%u removed], init %.0f = list %.0f + parse %.0f [%u scripts: "
                        "material %.0f, other %.0f; slowest %s %.0f] + declare %.0f [%u created], post %.0f ms)",
                        preMs, clearMs, removed, InitMs(), scriptingStarted - initStart,
                        scriptingEnded - scriptingStarted, scripts, materialMs, otherMs,
                        slowest[0] ? slowest : "-", slowestMs, initEnd - scriptingEnded, created, postMs);
                }
                return std::snprintf(out, cap, " (pre %.0f, clear %.0f, init %.0f, post %.0f ms%s)", preMs, clearMs,
                                     InitMs(), postMs, listened ? "; no scripting events" : "");
            }
        };
    }
}
