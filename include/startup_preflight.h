// startup_preflight.h
// BZR Open Shim - startup diagnostics and Ogre config pre-flight (#1079).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <string>

namespace BZROpenShim
{
    // Runs lightweight startup checks and logs actionable warnings:
    //   - Detects legacy Windows compatibility shims in __COMPAT_LAYER
    //   - Logs known graphics overlay DLLs loaded into the process
    //   - Verifies OgreMain.dll / active RenderSystem_*.dll exist and repairs
    //     a provably corrupt/malformed Ogre.cfg (backing up to Ogre.cfg.bak)
    // Default ON; OPENSHIM_DISABLE_STARTUP_PREFLIGHT=1 skips all checks.
    void InitializeStartupPreflight();

    // Takes a second module snapshot once the active render system is
    // identified (#1487): logs only newly loaded known overlay DLLs and updates
    // the crash logger's cached overlay summary. Safe to call from the backend
    // observation thread; runs at most once per process.
    void RefreshStartupPreflightOverlaysAfterRendererStart();

    // Returns true and fills `outTokens` (e.g. "WINXPSP3") and `outWarningLine`
    // if startup pre-flight detected a legacy Windows compatibility mode (#1488).
    bool GetStartupPreflightCompatLayerNotice(std::string& outTokens, std::string& outWarningLine);
} // namespace BZROpenShim
