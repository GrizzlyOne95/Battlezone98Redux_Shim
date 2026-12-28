# Dynamic skirmish AI builds gun towers

- **Result:** Pass
  - CCA, CRA and Black Dog AIs each built two Barracks, then one solar plant, then two gun
    towers. The plant was up by t=420 to 540 s, the first tower by 540 to 600 s and the
    second by 660 to 720 s.
  - Every tower stood 44 to 114 m from the plant (it reaches 200 m) and 46 to 118 m from
    the Recycler, and hit an enemy scavenger placed 70 m away, so it had power.
  - The army kept being replaced to the end of each run (780 to 900 s).
  - With one tower and the plant destroyed at t=180 s, the AI had rebuilt both by t=240 s,
    and the new tower fired. This run gave the AI extra scrap to get there sooner.
- **Setup:** Campaign Reimagined, map `duelstrt`, `AiMode = units`, difficulty 2, player
  idle and kept alive, AI units near the player's base destroyed by the test script. DLL
  `d1f96dc54550`. Four runs: CCA, CRA, Black Dogs, CCA rebuild.
- **Not covered:** an NSDF AI (same buildings and Constructor as the Black Dogs), other
  maps, two AI teams, play without Campaign Reimagined, whether the towers stand where
  attacks come from (the planner takes the first free spot near the base centre).
- **PR, test mission:** #@@PR@@, `duelstrt`
