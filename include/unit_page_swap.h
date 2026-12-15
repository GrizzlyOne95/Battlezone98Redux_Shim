// unit_page_swap.h
// BZR Open Shim - [Gameplay] ExtendedUnitCap, page 2 of the unit list
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Units past a category's 10 team slots carry teamSlot = -1 and are missing
// from the command panel's unit list. Alt (while the panel's ALT row holds no
// command) swaps the Offense, Defense and Utility slot ranges between the ten
// slotted units (page 1) and up to ten slotless ones (page 2), so the stock
// panel, which reads the Team slot array live while it renders, draws the
// other page. The category menu then reads "Offense 1/2" / "Offense 2/2".
//
// Ported from OpenShim-Extended (psycho37089/OpenShim-Extended, 1.0.0.91),
// reworked: the key is filtered where the game reads it (its PeekMessageA
// loop, not only the window procedure), only taken while the ALT row is
// empty and a second page exists, and single player only.

#pragma once

namespace BZROpenShim::UnitPageSwap
{
    /// Frame thread (bzr_hooks.cpp render-queue seam). Binds once, keeps the
    /// per-category page state current (4 Hz) and applies a pending flip.
    void Tick();

    /// Category menu item (0 Offense, 1 Defense, 2 Utility): 0 when the
    /// category has no second page, else the page now shown (1 or 2).
    int CategoryPage(int item);

    /// True while plain Alt flips the page (a second page exists, single
    /// player, ExtendedUnitCap active). The ALT row then names the key when it
    /// holds no command.
    bool PageKeyArmed();

    /// The ALT row's label while it holds no command ("Change Page"),
    /// localized. Stable buffer; the game draws from it later in the frame.
    const char* AltRowLabelText();
}
