# Skirmish AI without Campaign Reimagined

- **Result:** Pass
  - All four faction AIs, on their build plan with no Campaign Reimagined installed, had a
    Constructor by about 1 minute, two Barracks by about 1.5 minutes, a power plant and first
    gun tower by about 3 to 4 minutes, and a Silo, Supply Depot and second plant by about 8
    minutes. Soviet reached 2 of its 4 towers in 15 minutes, CRA 3 in 10, NSDF and Black Dog 4.
  - The previous plans, on the same map for the same 15 minutes (Soviet and NSDF), had a
    Constructor at 8 to 12 minutes and no gun towers, and ran out of pilots.
  - With the bonus the army was not late: two tanks by about 3 minutes, against one before.
    Without it (Easy) the first tank came at about 5 minutes, so the plans now buy two tanks
    before the second Barracks. Same map on Easy after that: two tanks by 3 minutes, the first
    gun tower at about 8 minutes instead of 5. On Medium: two tanks by 2 minutes, and a full
    base with 2 towers and 14 combat units (4 fighters, 3 tanks, 3 turrets, 3 APCs and others)
    by 9.5 minutes.
  - The bonus was paid about every 130 s at Medium and never lowered the AI's scrap.
  - With Campaign Reimagined running the team (`AiMode = units`), OpenShim paid no bonus.
  - `AiDifficulty = -1` paid the amount for the game's own difficulty.
  - A Very Hard save loaded at 158 s was paid 69 s after the load, then every 65 s. The build
    before that waited 132 s, the Medium interval, which cost the AI a payment per reload.
- **Setup:** GOG, maps `multst01` and `multst03`, player idle, `AiMode = units`, difficulty 2
  unless stated. Plans: DLL `765f426fcd1d`, one run per faction (Soviet and NSDF 900 s, CRA and
  Black Dog 600 s), plus one run each of the previous build for Soviet and NSDF. DLL
  `587b6f71942d`: one 300 s run with Campaign Reimagined (map `duelstrt`), and a 220 s run at
  the game difficulty that saved. DLL `3d6c8b42fce7`: that save loaded for 200 s, and Easy
  before the tank change, 600 s. Final build, DLL `f72e4864b565`: Easy and Medium, 600 s each,
  Soviet only.
- **Not covered:** the final plans for NSDF, CRA and Black Dog in game (they differ from the
  tested ones by the same two tanks), a player who attacks, Very Easy in game, a beaten
  AI in a three-sided game (code review only), Steam. The plans and the bonus were tested
  together, so the gain from each alone is not known.
- **PR, test mission:** #PRNUM, `multst01`
