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
} // namespace BZROpenShim::OdfUnusedLabels
