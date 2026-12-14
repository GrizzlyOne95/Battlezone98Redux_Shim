// subtitles.h
// BZR Open Shim - subtitles for mission voice lines (Issue #1475)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

namespace BZROpenShim::Subtitles
{
    // [Display] Subtitles / SubtitleSize / SubtitleBackground, as read by
    // HudFeedback::ReloadConfig. Game/frame thread. False when subtitles were
    // asked for and the engine rows did not bind (the feature stays off).
    bool Configure(bool enabled, bool large, bool background) noexcept;

    // Once per rendered frame, on the frame thread: follows the game's
    // voice-message state and keeps the line the HUD painter shows.
    void Tick() noexcept;

    void ResetMission() noexcept;
}
