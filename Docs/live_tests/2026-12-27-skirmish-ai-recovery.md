# Skirmish AI recovery (no pilots, lost factory, lost barracks)

- **Result:** Pass
  - Old build, Dynamic: stall reproduced. 0/15 pilots, no Constructor or barracks at t=700 s.
  - New build, Dynamic, same setup: Constructor and barracks up, still producing and
    fighting at t=700 s. All four factions built a Constructor and a barracks.
  - Pilots drained, then given back: the unfixed build built nothing for the last 4 minutes
    with 15/15 pilots and 40/40 scrap; the fixed build recovered (barracks, tanks, 13 kills).
  - Pilots held at 0 from t=60 s: the AI went on to a Constructor, then a barracks.
  - Factory destroyed: replaced 10 s later. Two builds without the live-count
    fix never replaced it (at least 390 s, 31 to 40 of 40 scrap).
  - Barracks and every Constructor destroyed: a new Constructor, then
    the barracks, rebuilt in 2 min 45 s.
  - Save made at t=140 s, then loaded: the AI's count of its Recycler and factory was 2
    each without the recount and stayed there; with it, 1 each. Both kept producing.
  - Same save, factory destroyed 36 s after loading: without the recount it was never
    replaced (204 s, 40/40 scrap at the end); with it, replaced in 11 s.
  - Advanced, 20 minutes: full base (barracks, command, hangar, silo, power, supply, armory,
    5 gun towers), 45 kills, still building. Six minutes on the final build: base
    growing normally, no count corrections.
- **Setup:** Campaign Reimagined skirmish (main, with its #856) on Duel, launched from the
  command line, three GOG copies. Final build `openshim.dll` 585ccef79542 for the
  factory loss after loading; the same code (da821e1dcb63) for the plain load; the recount on
  every planner tick (21d7187cd48b) for the factory and barracks losses in a fresh game;
  earlier builds of the same branch for the rest. A probe script removed pilots and destroyed buildings; it gave the AI nothing except
  the pilots in the drain test.
- **Not covered:** Steam, Proton, co-op opt-in, the reporter's own save, a save already
  drained by an old build (may stay stuck unless `[Fixes] AiCreditResync = 1`).
- **PR, test mission:** #1931, CR skirmish on Duel
