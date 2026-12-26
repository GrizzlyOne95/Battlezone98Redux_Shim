// intro_cockpit.h
// BZR Open Shim - the 1998 intro film's cockpit for any craft
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Ctrl+\ swaps the current craft's cockpit for the dash seen in Battlezone's
// 1998 intro: hull on its left bar, ammo on its right, scrap on its screen and
// the live radar on its dish. Visual only. See Docs/INTRO_COCKPIT.md.

#pragma once

namespace BZROpenShim::IntroCockpit
{
    // [Display] IntroFilmCockpit: whether the dash is on at the start.
    // Re-reading the same value leaves a Ctrl+\ choice alone.
    // [Display] IntroFilmCleanView: the weapon list goes away with the dash up.
    void Configure(bool startOn, bool cleanView) noexcept;

    // Key filter, any thread. Applied on the next Tick.
    void RequestToggle() noexcept;

    // True while the dash is what the player sees.
    bool Showing() noexcept;

    // Game thread, once per simulation step.
    void Tick(float dt);

    // Game thread: takes the dash down until the next Tick, for a view that
    // opens while the simulation is paused (Photo Mode).
    void Suspend();

    // Moves the radar projection onto the dish, after the stock layout
    // builder ran. False (nothing written) while the dash is not up.
    // Lowest row for an on-screen message in a picture this high; 0 while the
    // dash is down (no limit).
    int NoticeBottom(int height) noexcept;
    bool PlaceRadar(int& centreX, int& centreY, int& radius, int width, int height) noexcept;

    // The weapon list draw starts a new frame / puts one of its icons or names.
    // Moves it onto the right pod while the dash is up. Frame thread only.
    void BeginWeaponList() noexcept;
    void PlaceWeaponRow(int& x, int& y) noexcept;

    // The scene is about to go. `destroy`: its entities are still alive and
    // ours is destroyed here; otherwise its pointers are only forgotten.
    void SceneEnding(void* sceneManager, bool destroy);
}
