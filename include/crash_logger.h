#pragma once

namespace BZROpenShim
{
    // Installs the process crash logger: an unhandled-exception filter that
    // writes a text report (registers, module+RVA, stack scan) to
    // logs\openshim_crash.log and a minidump beside it, plus an optional
    // first-chance vectored logger for fatal exception codes.
    // An AV that executes non-code is written as a full crash with a
    // minidump at first chance (once), since some runtimes skip the filter.
    //
    // Opt-outs:
    //   OPENSHIM_DISABLE_CRASH_LOGGER=1  - install nothing
    //   OPENSHIM_DISABLE_CRASH_VEH=1     - skip the first-chance vectored logger
    //   OPENSHIM_DISABLE_CRASH_DUMP=1    - skip minidump writing ([Diagnostics]
    //                                      CrashMinidumps = 0; default on, newest 3 kept)
    //   OPENSHIM_DISABLE_CRASH_CRT_HANDLERS=1 - skip the purecall / invalid parameter /
    //                                      terminate / SIGABRT handlers
    //   OPENSHIM_DISABLE_CRASH_EXIT_HOOKS=1 - skip the ExitProcess / TerminateProcess /
    //                                      RaiseFailFastException / filter-replacement
    //                                      import hooks
    // A stack overflow is reported from a watcher thread made here.
    void InstallCrashLogger();

    // For a deliberate fail-closed exit (no exception, no dump): appends
    // "<time> FAIL-CLOSED [component]: reason" to logs\openshim_crash.log and
    // keeps a dated openshim_crash_YYYYMMDD_HHMMSS.log copy, as a crash does.
    // Does nothing when the crash logger is not installed.
    void WriteCrashLogFailClosed(const char* component, const char* reason);

    // Publishes the latest pre-flight overlay list for inclusion as a single
    // line in crash reports (#1487). Crash-time reads are lock-free and perform
    // no module walks or heap allocations. Passing nullptr or "" records "none".
    void SetCrashLogOverlaySummary(const char* summary);
}
