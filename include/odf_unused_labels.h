#pragma once
// odf_unused_labels.h
// BZR Open Shim - opt-in modder diagnostic logging ODF labels never read
// under their section (#1522). Off by default; zero cost when disabled.

namespace BZROpenShim::OdfUnusedLabels
{
    // Installs ParameterDB OpenScope/RawGet/PopScope diagnostic detours only
    // when [ODF] LogUnusedOdfLabels = 1 or OPENSHIM_LOG_UNUSED_ODF_LABELS=1.
    // Safe to call repeatedly; fails closed if any site guard fails.
    void InstallOdfUnusedLabelDiag();

    // Evaluates accumulated ODF lookup records and logs unused labels. Called
    // when SimSessionEnded is delivered (as the next world starts), on the game's
    // exit() and on plugin shutdown.
    // No-op when the diagnostic is disabled or no unreported ODFs exist.
    void FlushOdfUnusedLabelDiag(const char* reason);
} // namespace BZROpenShim::OdfUnusedLabels
