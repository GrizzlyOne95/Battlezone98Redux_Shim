// crash_filter_chain.h
// BZR Open Shim - keeps our unhandled-exception filter on top (#1816).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Windows holds one unhandled-exception filter per process. On Steam the
// game's C runtime starts after OpenShim and sets its own, which passes an
// access violation straight on to Windows, so no crash report or minidump was
// written. A hooked SetUnhandledExceptionFilter call therefore puts ours back
// and keeps the caller's filter as the next one ours calls.
//
// Pure logic: the real setter is a parameter, so it can be unit tested.

#pragma once

#include <atomic>

namespace BZROpenShim
{
namespace CrashFilterChain
{
    template <typename Filter>
    struct SetResult
    {
        Filter previous;  // what the caller gets back
        bool chained;     // ours was displaced and is on top again
    };

    // `setReal` is the real SetUnhandledExceptionFilter. When ours was not on
    // top (another module set its own past our hooks), the call goes through
    // unchanged: that filter may already lead to ours, and chaining it behind
    // ours could loop.
    template <typename Filter, typename SetReal>
    SetResult<Filter> Set(Filter ours, std::atomic<Filter>& next, Filter requested, SetReal setReal)
    {
        const Filter previous = setReal(requested);
        if (previous != ours || requested == ours)
            return { previous, false };
        // The caller sees the filter it would have seen without OpenShim, so
        // putting that one back later works too.
        const Filter callerSees = next.exchange(requested);
        setReal(ours);
        return { callerSees, true };
    }
}
}
