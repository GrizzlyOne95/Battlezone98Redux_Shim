// session_gate_policy.h
//
// Three session rules that had no single home (#1661). Header-only and
// engine-free so the Linux CTest lane runs them
// (tests/session_gate_policy_tests.cpp).
#pragma once

namespace BZROpenShim::SessionGatePolicy
{
    // A simulation feature whose hook can run while a mission loads.
    //
    // Each such feature keeps a cached "active" flag that the MP-gate tick
    // reconciles against the session. The tick does not run until the mission
    // world is live, so during a load the flag still holds what the previous
    // mission (or the static default) left: a single-player answer can be in
    // force while a network mission loads, and the reverse. Until the tick has
    // run for this mission the hook asks the session directly instead:
    //   single player -> the local ini value
    //   network game  -> the co-op mask bit, false while none is latched
    //                    (none is during a load, so every machine runs stock
    //                    until the first tick)
    inline bool SimFeatureActive(bool reconciledThisMission, bool cachedActive, bool singlePlayer,
                                 bool localEnabled, bool sessionAllowsBit)
    {
        if (reconciledThisMission)
            return cachedActive;
        return singlePlayer ? localEnabled : sessionAllowsBit;
    }

    // Behaviour switched on by a key in an ODF, with no ini option (mine and
    // shield tower teamFilter, legacyAI, a producer's buildMenuRoot). The
    // content is the opt-in, so single player always runs it. Online it runs
    // in a co-op session, where the map opts in and every machine reads the
    // same ODFs (the rule mission-scripted features follow), or when the host
    // lifts gates with every peer on this build. Any other network game takes
    // the stock path, as it does on a peer without OpenShim.
    inline bool OdfKeyedAllowed(bool singlePlayer, bool coopSession, bool mpGateLift)
    {
        return singlePlayer || coopSession || mpGateLift;
    }

    // A choice made in a file that exists only on this machine (the type
    // mapping and per-ODF entries of openshim_producer_build_menus.ini). No
    // other machine can be assumed to hold the same file, co-op or not, so
    // online it needs the host's gate lift.
    inline bool LocalFileGameplayAllowed(bool singlePlayer, bool mpGateLift)
    {
        return singlePlayer || mpGateLift;
    }
}
