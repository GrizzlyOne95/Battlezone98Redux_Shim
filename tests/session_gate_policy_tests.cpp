// The session rules behind #1661: what a gated hook does before the MP-gate
// tick has run for a mission, and where ODF-keyed and local-file behaviour
// may run online.
#include "session_gate_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
namespace Policy = BZROpenShim::SessionGatePolicy;

int main()
{
    // After the tick has run for this mission, the cached flag is the answer.
    Check(Policy::SimFeatureActive(true, true, false, false, false),
          "reconciled: the cached flag stands even where the live inputs say no");
    Check(!Policy::SimFeatureActive(true, false, true, true, true),
          "reconciled: a cached off stands even where the live inputs say yes");

    // Before it: a single-player flag left by the last mission must not be in
    // force while a network mission loads.
    Check(!Policy::SimFeatureActive(false, true, false, true, false),
          "loading a network game: a stale cached on is ignored");
    Check(Policy::SimFeatureActive(false, true, false, false, true),
          "loading a co-op mission of a latched session: the host's bit decides");
    Check(!Policy::SimFeatureActive(false, false, false, true, false),
          "loading a network game: the local ini does not decide");

    // And a network answer left by the last mission must not hold a
    // single-player load back.
    Check(Policy::SimFeatureActive(false, false, true, true, false),
          "loading single player: the local ini decides, not a stale cached off");
    Check(!Policy::SimFeatureActive(false, true, true, false, true),
          "loading single player with the option off: off");

    // ODF-keyed behaviour.
    Check(Policy::OdfKeyedAllowed(true, false, false), "ODF key: single player runs it");
    Check(Policy::OdfKeyedAllowed(false, true, false), "ODF key: a co-op session runs it");
    Check(Policy::OdfKeyedAllowed(false, false, true), "ODF key: the host's gate lift runs it");
    Check(!Policy::OdfKeyedAllowed(false, false, false), "ODF key: any other network game is stock");

    // A file only this machine has.
    Check(Policy::LocalFileGameplayAllowed(true, false), "local file: single player runs it");
    Check(Policy::LocalFileGameplayAllowed(false, true), "local file: the host's gate lift runs it");
    Check(!Policy::LocalFileGameplayAllowed(false, false), "local file: a network game is stock");

    return OpenShimTest::ExitCode();
}
