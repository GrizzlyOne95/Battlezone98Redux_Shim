// offline_display_message.h
// BZR Open Shim - offline DisplayMessage() HUD fallback (Issue #1112)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

namespace BZROpenShim::OfflineDisplayMessage
{
    bool Configure(bool enabled) noexcept;
    void ResetMission() noexcept;
}
