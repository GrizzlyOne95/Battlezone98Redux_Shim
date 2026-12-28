# Skirmish AI stops building after bzfree

- **Result:** Pass
  - Without the patch, `bzfree` typed at t=68 s: the AI's last new units came by t=165 s, then
    nothing to the end (t=480 s) with 40/40 scrap, 15/15 pilots and its build credit
    fixed at 12. No Constructor or barracks.
  - With the patch, same setup: scrap kept being spent (4 to 14 of 50); Constructor, two
    barracks, tanks and fighters, still replacing losses at t=480 s.
  - With the patch, no cheat: the same kind of base and pace as the run above.
  - The player's own builds, with the patch: a scavenger cost 4 scrap and 1 pilot before
    the cheat, and 0 scrap and 0 pilots after it.
- **Setup:** Campaign Reimagined skirmish on Duel, Dynamic AI (Soviet), launched from the
  command line, three GOG copies, one run per case. The cheat was typed with posted Ctrl+Shift
  key presses and confirmed from the profile flag in memory. `openshim.dll` with the patch
  bcbc77247a08; without it b58d0e3c0607 (same source, only the patch's startup call removed).
  A probe script kept the player alive and destroyed AI units near the player's base.
- **Not covered:** Steam, Proton, Advanced AI mode, turning the cheat off again mid-game,
  loading a save from a game that already stalled (its credit may stay drained).
- **PR, test mission:** @@PR@@, CR skirmish on Duel
