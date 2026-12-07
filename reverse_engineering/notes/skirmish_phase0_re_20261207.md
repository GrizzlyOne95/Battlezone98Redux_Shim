# Skirmish phase 0 RE: mission class, SetAIP, spawning, mission end (GOG 2.2.301)

Target: GOG `battlezone98redux.exe` SHA-256 8d71f56c...3377413 (Ghidra program
`/battlezone98redux.exe-007c64`). "corpus" = `reverse_engineering/repo_corpora/bzr_gog_best_effort/ghidrecomp/.../decomps/FUN_<addr>-<addr>.c`.
"1.5" = `Battlezone_Source/BZ1/1.5/all_decompiled.c` (semantic aid only). Every
GOG address below was read from the GOG corpus or live Ghidra bytes; anything
not checked that way is marked UNVERIFIED.

## Q1. Where the mission class is chosen

There are two selectors, and a BZN load uses the second.

1. `AiMission::Create(const char* name)` = **0x0045C990**, cdecl. Walks the
   AiMissionClass vector (0x00917378, filled by `FUN_0045c8f0`), calls slot 0
   `Matches(name)` then slot 1 `Create()`, retries with `"empty"`, stores the
   result in `CurrentAiMission` 0x00915694 (corpus FUN_0045c990 lines 24-37, 20).
   Matches is a case-insensitive prefix compare on the registered name
   (0x00461910, `_strnicmp(name, this+4, strlen)`). Registered names:
   "empty", "demo01", "inst01", inst02/03, "UsrMsn" (Inst4X), Lua, "LuaMP", MP,
   "multDM", "multG", "multST" (corpus FUN_00403720..FUN_004092d0 line 5 each).
   MultSTMissionClass::Matches 0x0056EA40 also accepts "mult02"/"mult04".
   LuaMissionClass::Matches 0x0050B460 also matches when `<msn_filename>.lua`
   exists (`strncpy(local_18,&DAT_00915540,8)` + ".lua" + `FUN_00481f10`).
   Callers: 0x004FC020 (new-map/editor create, param_2==0 branch, copies name to
   msn_filename 0x00915540), 0x00572C20, 0x0045BF30. Not the normal BZN path.

2. **`RtimeClass::Load(file)` = 0x005D7370**, cdecl, called for the BZN mission
   tail. Reads a 40-byte class name (corpus line 40), exact-strcmp against the
   RtimeClass registry (0x00918334; registered by `RtimeClass(name, factory,
   parent)` thiscall 0x005D7170, e.g. `"MultSTMission",FUN_0056eb60` at
   FUN_004092f0 line 5), calls the factory at record+8 (line 111), else logs
   "No mission class matches" and substitutes LuaMission `FUN_00508dc0` (55-57),
   then calls the object's vtable+4 Load (59).
   All 16 stock `multst*.bzn` store `MultSTMission` in the tail (toolbox
   `bz1.read_bzn().mission_name`); inst01.bzn stores `Inst01Mission`.

So the BZN, not the menu, picks the class: loading multst01.bzn from the IA
launch path (queued name -> 0x00915540, as `mode_stress_driver.cpp` already
does via FUN_00789b00) instantiates MultSTMission.

**What fails in single player is in the class, not the launch path:**
- Redux MultSTMission derives from LuaMission (vtable 0x00883AE0 slots 5-12
  and 17 are 0x0050Axxx LuaMission methods).
- `MultSTMission::Init` = **0x0056ECE0** (vtable slot 15, entry address
  **0x00883B1C**): whole body is inside `if (DAT_00917f48 != 0 && DAT_00917f4c == 0)`
  (corpus line 38). 0x00917F48 is the net session pointer (`theNet`; .bss,
  zero in SP; same pointer `mp_mission_end_sync.cpp` reads). In SP, Init does
  nothing: no player craft, no UserProcess, no recycler, no scrap. Body when
  networked: SpawnPoint::GetSafest (0x005D9100, "no_spawn_points" error 57),
  Build player craft at spawn with team `DAT_00917f50` (Net::Team) isUser=1
  (line 94), `new UserProcess(mission, obj)` (operator_new(200)+0x00608D40,
  95-98), pilot fixup (102-110), recycler variant (112-116), recycler at
  spawn+20,+20 (117-121), Team::AddScrap (123), mission vtable+0x1C AddObject (125).
- `MultSTMission::Respawn` = 0x0056F180 (slot 14, entry 0x00883B18): if lives
  `DAT_008e8d04 >= 1` (static init value 1) it does `mov ecx,[0x00917F48]; call
  0x00570470` (bytes at 0x0056F1E7), a thiscall reading theNet+0x410: **null
  deref in SP** if a player dies. Else `FUN_005d48b0` -> state 0xB (game over).
- Net::Team 0x00917F50 is .bss zero in SP; do not reuse it.

**Recommended hook point:** keep the stock load (multst BZN -> MultSTMission
via 0x005D7370) and replace the two vtable entries 0x00883B1C (Init) and
0x00883B18 (Respawn) with OpenShim functions that call the original when
`*(void**)0x00917F48 != nullptr` and run the skirmish setup / SP respawn
otherwise. A vtable-slot write is a single guarded dword, MP-transparent, and
needs no BZN edits. (An OpenShim-owned RtimeClass via 0x005D7170 would only be
reached by a BZN whose tail names it, so it needs shipped BZN copies: not
recommended.) Who calls slot 15 and when (after BZN load, before the first
Execute) is UNVERIFIED; take it from the 1.5 AiMission::Init role.
Alternative that needs no new SP code path: the stress driver's `mp_host`
already hosts a one-player LAN game in-process (NoAuthLan, Sync Join off), which
runs the stock networked Init. Then only AI teams need adding.
UNVERIFIED: whether the stock IA map list lists multst maps at all (the
launcher can bypass the list by writing 0x00915540).

## Q2. FUN_005cb2d0 = SetAIP

`void __cdecl SetAIP(const char* aipName, int team)` **0x005CB2D0** (1.5
`SetAIP` 0x0045F99E per the bsim map; inst01 calls `FUN_005cb2d0("inst01.aip",2)`,
FUN_004f55b0 line 22).
- name NULL: `DAT_02a13d20[team] = -1` and `FUN_006a3840(team, 0)` (clears plan).
- else: looks the name up in a cache (`FUN_005ce740` growable array of 0x14-byte
  entries: name[16] + plan* at +0x10; count 0x02A13D84). On miss, copies the
  name **without a length check** into the 16-byte slot (names >= 16 chars
  overwrite the plan pointer: keep names short), loads via
  `FUN_006a37a0(-1, name)`, logs "Could not load AIP" on failure.
- assigns: `FUN_006a3840(team, plan)` -> only if `DAT_00920f04[team] != 0`
  (the AI_Team object exists) -> `FUN_00690380` -> `AI_Team::SetPlan 0x00695560`.
  No bounds check on team.
- After mission start: yes. Stock inst01 calls it from its first Execute frame
  (FUN_004f55b0 line 19-22, guarded by a this+0x2C "setup done" flag). The first
  call lazily creates the AI scheduler process bound to `AiMission::GetCurrent`
  (FUN_006a37a0: `operator_new(0x24)` + `FUN_006a2820(FUN_0045ca50())`), so a
  current mission must exist. Whether `DAT_00920f04[team]` exists for an
  otherwise empty team on a multst map is UNVERIFIED (check live: SetAIP is a
  silent no-op if not).
- Re-calling it resets the team's credit pools (CreditDistribute 0x00692990,
  see ai_stranded_credit.cpp).
- File resolution: `AIP_load_AIP` 0x006902B0 -> `FUN_0068f4d0(out, name)`: tries
  two optional override directories (strings at 0x0093D164, 0x00937157;
  meaning UNVERIFIED), then `FUN_00481f10(name)`, the same engine resource
  existence check used for `<race>vrecy.odf` (FUN_0045dbb0) and `<msn>.lua`
  (0x0050B460). So an .aip in an enabled addon folder resolves like an addon
  ODF does. Live confirmation of addon-folder lookup: UNVERIFIED.
- Cache reset: count zeroed in `FUN_005c7510` line 56 (save/load of the cache,
  role UNVERIFIED).

## Q3. Spawn points, faction/recycler, BuildObject, scrap, alliances

- Spawn points are objects of `pspwn_1.odf` (`classLabel = "spawnpnt"`), not
  paths. Counts per stock multst map: 01:4 02:2 03:4 04:2 11:2 12:4 24:1 25:2
  26:4 28:3 29:3 31:3 32:2 33:2 34:4 35:4. Only path in most is `edge_path`.
  No recyclers are placed in multst BZNs.
- SpawnPoint list: vector pointer at 0x00918338; `SpawnPoint::GetSafest(int)`
  0x005D9100 skips entries with +0x10 != 0 and filters +0xC against the arg
  (corpus lines 47-55). Field meaning (+0xC team?, +0x10 taken?) UNVERIFIED.
  For skirmish, enumerate the vector, or `GetHandle`-style walk of objects with
  odf `pspwn_1`, and use each object's position.
- Faction: the player's vehicle comes from Net::odfName 0x008E8C74
  (`FUN_0045c0c0(&DAT_008e8c74)` = StringToPrjID, Respawn line ~30). Recycler:
  `FUN_0045dbb0(char race)` 0x0045DBB0 returns PrjID `<race>vremp`, else
  `<race>vrecy` (if the .odf exists); race must be 'a'/'s' unless
  byte 0x008E8C0D is set (else 'c'/'s'->'s', other->'a'). Stock has
  avremp/svremp/cvremp/bvremp. So for cv/bv you either set 0x008E8C0D or (better)
  build the recycler ODF yourself. The race argument at the Init call site is
  UNVERIFIED (likely the player class's odf name[0], class+0x38).
- **BuildObject** (native mission API, cdecl, plain ret, returns handle):
  - `0x005C82B0 BuildObject(const char* odf, int team, const MAT_3D* mat, const char* label /*may be 0*/)`:
    `FUN_004ff060(odf)` class lookup; `GameObjectClass::Build` 0x004E1190
    (thiscall ECX=class; args mat, team, isUser=0, -1, 0; verified in bytes
    0x005C82D3-0x005C82E5); SetLabel 0x004D9630 if label; SetLocal in net
    games; `AiMission::GetCurrent()->vtbl[0x1C](obj)` (AddObject); returns
    GetHandle (0x00477590).
  - `0x005C8380(odf, team, const VECTOR_3D* pos, label)`: identity matrix at pos.
  - `0x005C8250(odf, team, const char* path, int point, label)`: path point via
    `AiPath::Find` 0x00460FC0 + `GetPosition` 0x005C8190.
    Return values of 0x005C8380/0x005C8250 are UNVERIFIED (Ghidra shows void).
  - For the player craft use `GameObjectClass::Build(..., isUser=1, ...)` plus
    `new UserProcess(mission, obj)` like Init lines 94-98; BuildObject does not
    make a user.
- `GetHandle(const char* label)` 0x005C7E90 cdecl (walks GameObject::objectList 0x00917A74).
- **SetScrap(int team, int amount)** 0x005CADD0, cdecl (bytes: `mov eax,[ebp+8]; push; call Team::Get 0x005E0BC0; add esp,4 ...`):
  `Team::AddScrap(amount - current)`. **No null check on Team*.**
  `Team::AddScrap` 0x005E1010 thiscall(Team*, int), clamps to this+0x170.
- **Ally(int a, int b)** 0x005C9470 cdecl (bytes verified, null-checks both
  teams, then `FUN_006a9040(a,b,4)` AI notify); **UnAlly** 0x005C94D0 (same,
  flag 1). Team::Ally bit set 0x005A3870 (this+0x194 |= 1<<team).
- Scrap at start in stock Init: `Team::AddScrap(20)`-equivalent via 0x005E1010
  (line 123; amount UNVERIFIED in GOG, 20 in source).

## Q4. Ending the mission

- `AiMission::End` 0x0045DAF0, thiscall(AiMission*, float shutdownTime, const
  char* name, char failed), ret 0xC: sets +0x10 done=1, +0x14 time, +0x18 failed,
  +0x19 name[13] (corpus lines 5-27; already a patches.json row).
- `FailMission` = **0x0045BE30**, `SucceedMission` = **0x0045BE60**: thiscall(
  AiMission* this, float time, const char* desName), ret 8 (bytes: `mov
  [ebp-4],ecx; push 1/0; ... call End; ret 8`). Pass `this` =
  `*(AiMission**)0x00915694` (or `AiMission::GetCurrent` 0x0045CA50).
- Safety from a per-frame hook: End only writes four fields; the shell acts on
  them later. OpenShim already calls it outside Lua (guest side of
  mp_mission_end_sync.cpp). Call it once (latch), on the main thread, with
  `time` = current mission time + delay (absolute time, as Lua scripts pass
  `GetTime()+n`: UNVERIFIED in GOG; check the consumer of +0x14). Keep the
  .des name under 14 chars (it logs "too long" otherwise). In MP the
  mission-end sync hook broadcasts it automatically.

## Blockers / open checks
1. Caller and timing of vtable slot 15 (Init) and whether IA load path calls it
   with no net session (expected yes; confirm with one live log).
2. `DAT_00920f04[team]` existence for AI team 2+ on multst maps (SetAIP no-op risk).
3. SpawnPoint field layout (+0xC, +0x10).

## Correction (2026-12-07, owner)
`MultSTMission` runs offline: Campaign Reimagined ships its co-op missions as `MultSTMission` and they play single-player.
So Q1's "refusal" is only that the stock `Init` (0x0056ECE0, guard at decompile line 38) skips its spawning without `theNet`;
the mission itself loads and runs. No vtable replacement is needed to load a strategy map from IA.
AIP conditions proven under MultSTMission (CR `Docs/AGENT_KNOWLEDGE_BASE.md` §3.5): `SetAIControl(team, true)` once before
the engine's AI init (later null-derefs), `SetAIP` only from Start/Update, team needs recycler/factory and scrap, BZN keeps its `[AiMission]` block.

## Phase 0b: AI control

Corpus = GOG ghidrecomp decomps; vtable bytes read live from Ghidra
(`/battlezone98redux.exe-007c64`, 0x00883AE0, 96 bytes).

### Q1. Native behind Lua SetAIControl
- Lua wrapper `FUN_00503650` (lines 9-17): team = arg1, flag = arg2 (default 1
  when absent), calls `SetAIControl` mission API **0x005CB280** (cdecl(int team,
  bool on), line 5 forwards) -> **0x006A3780** `AI_SetControl` cdecl:
  `DAT_02CE9B18[team*0x1E0] = on` (FUN_006a3780 line 5). That is all it does: a
  per-team byte (`AiTeamData` row in patches.json, byte 0). It creates nothing.
- Getter `IsAIControlled` 0x005CB2A0 (same byte).
- Only writers (Ghidra xrefs to 0x006A3780): AiMission ctor 0x0045CA60 (`0045cb11`)
  and 0x005CB280. Callers of 0x005CB280: Lua wrapper, **MultSTMission ctor
  0x0056EBF0 line 25 `SetAIControl(2,0)`**, and 0x0056C250 line 22 (same, the
  sibling MP mission ctor). Nothing else clears the bytes: teams other than 2
  keep a stale value across mission loads (no reset found; UNVERIFIED beyond grep).

### Q2. Who creates DAT_00920f04[team] and when
- `DR_AI_Init` **0x0068F7B0**: allocates the AI map/team block into 0x00920F04
  (line 52), logs `aicontrol[%d]` for 16 teams (56), then for each team whose
  byte is set calls **`AI_CreateTeam` 0x0068F6C0(team)** (64-67). 0x0068F6C0:
  `FUN_006951d0(block, team, 1)` -> stores the AI_Team at `block + team*4`
  (lines 28-29), adds the team's existing units (30-35, `AI_UnitAdd` 0x0068FB10)
  and buildings (36-41), sets diplomacy to every other team (42-46).
- Call chain: `AI_Start` 0x006A31E0 (line 46 -> 0x006A1BB0 -> 0x006A1960 line 10
  -> DR_AI_Init; 0x006A1960 then sets pair diplomacy from Team alliances lines
  11-31 and `FUN_0068fa20(team)`), then credits every team its current scrap
  (0x006A31E0 lines 47-51: `FUN_006a90a0` + `FUN_00690120`). AI_Start is called
  only from `0x0045D4F0` line 9, which then calls mission vtable+8 (PostLoad).
- BZN load order in `FUN_004fc490`: line 295 `FUN_0045d4b0` = RtimeClass::Load
  (constructs the mission: AiMission ctor sets team2=1 -> LuaMission ctor
  0x00508E50 runs the Lua chunk in `FUN_005090a0` (line 197 "Lua script run
  error") -> MultSTMission ctor sets team2=0), ... line 323 FUN_005c7510,
  line 343 `FUN_0045d4f0` (AI init), line 350 PostLoadAll, line 373 FUN_005c7a50
  (re-applies saved SetAIP assignments via 0x006A3840).
  So the per-team decision is only the byte; the [AiMission] block / team
  objects play no part in creation (units are merely attached if present).
- Why SetAIControl after init null-derefs: flag set but `block[team]` still 0.
  Every flag-gated path then dereferences it, e.g. Team::AddScrap 0x005E1010
  line 25 -> 0x006A3730 (flag check line 20) -> 0x00690120 -> CreditAdd
  0x00692BA0 lines 8/11 (`*(block[team]+0xbc) += n`), and new-unit add
  0x0068FAC0 line 6. Any scrap change on that team crashes.
- Corollary: a chunk-root `SetAIControl(2,true)` under MultSTMission is undone by
  the MultSTMission ctor (0x0056EBF0 line 25 runs after the Lua chunk). Teams
  3+ survive. (CR's working teams are presumably not 2: UNVERIFIED.)

### Inst01 (owner's lead)
- `Inst01Mission` factory 0x004F5BC0 -> ctor 0x004F5C50 line 14 calls AiMission
  ctor 0x0045CA60 (which does `AI_SetControl(2,1)`, line 31) and never clears it.
  So inst01 makes no AI call at all: team 2 is AI by the base-ctor default, the
  load's DR_AI_Init creates it (BZN places `svrecy` x2 and `avrecy` x2), and the
  first Execute (`FUN_004f55b0` lines 19-22) does SetScrap(1,5), SetScrap(2,40),
  SetAIP("inst01.aip",2). MultSTMission differs only by ctor line 25.

### Q3. Simplest native way to get team 2 an AI
(b) recommended: write `*(uint8_t*)(0x02CE9B18 + 2*0x1E0) = 1` after the
MultSTMission ctor and before AI_Start. Hook: MultSTMission vtable slot 1 (Load)
entry **0x00883AE4** (value 0x004F6870 -> LuaMission Load 0x0050A060); RtimeClass::Load
calls it right after construction (prior note, 0x005D7370 line 59), i.e. inside
FUN_004fc490 line 295, before line 343. Wrapper: call original, then (SP +
skirmish active) set the byte. Equivalent alternative: pre-hook AI_Start
0x006A31E0 (generic; gate on `*(void**)0x00915694` vtable == 0x00883AE0).
Then the engine itself creates the team, attaches units, credits scrap, and
later-built units join via the flag-gated add (0x006A3490 lines 34/63-64).
Slot 15 Init (0x00883B1C) is NOT usable: its caller/timing is unverified and the
byte must be set before 0x0045D4F0. Clear the byte(s) for any team other than 2
when leaving skirmish (stale-flag risk, Q1).
(a) late creation (UNVERIFIED as safe, not tried): set the byte, call
0x0068F6C0(team) (needs 0x00920F04 != 0), then for each other team
`FUN_006a9040(team, o, ally?4:1/2)` as 0x006A1960 lines 14-29, `0x0068FA20(team)`,
then SetScrap (credit path) and SetAIP. More moving parts than (b).
[AiMission] block: irrelevant to creation per the above (no read of it found in
the path); multst BZNs lacking it still get DR_AI_Init. UNVERIFIED live.

### Q4. Pilots / deploy
- AI build: `FUN_006a4230` line 12 checks producer vtable+0x68 (meaning
  UNVERIFIED, likely "deployed/can build") then team scrap (lines 23-24), then
  `Producer::BeginBuild` 0x005AECB0, which needs scrapCost <= scrap AND
  pilotCost (`FUN_004e1c10`, class+0x50) <= team pilots (lines 12-17) and
  subtracts both. So give team 2 pilots: SetPilot 0x005CACB0 / AddPilot
  0x005CAC80 (cdecl(team,n); Team::AddPilot 0x005E11B0, curPilot +0x174, clamped
  to max +0x178). Stock pilotCost default: UNVERIFIED.
- Scrap clamps to max scrap Team+0x170 (`AddScrap` 0x005E1010 lines 12-13;
  max raised by 0x005E10F0). Build the recycler before SetScrap; SetScrap(2,40)
  may clamp to svremp's scrapHold 30 (stock svremp.odf). Max-pilot source
  (pilotHold 10) UNVERIFIED.
- svremp: classLabel "recycler", ProducerClass timeDeploy 5.0 (stock_odf). Whether
  the AI deploys a vehicle-form recycler itself, and whether inst01's BZN svrecy is
  stored deployed: UNVERIFIED. If the team never builds after the byte fix, check
  that first (issue a Deploy order, or build via the path inst01's BZN uses).

## Phase 0c: AI deploy and idle

Corpus = GOG ghidrecomp decomps (`battlezone98redux.exe-6777ca`); vtable bytes and
0x004AE300 read live from Ghidra (`battlezone98redux.exe-007c64`).

### Q1. Does the AI deploy an undeployed recycler by itself?
- Yes, confirmed live (coordinator run, 2026-12-07: svremp drove 451 m to a geyser and
  reached +0x228 == 2 by +30 s). The code path that drives it was not traced (UNVERIFIED
  which process; the AI build code only waits for it, see Q2).
- Units built after AI init are attached automatically: the AI tick 0x006A3490 walks all
  objects via iterator 0x006A3B60 (line 25 -> 0x006A0E20), which lazily creates a
  `UnitAttachment` (ctor 0x006A0FA0); if `DAT_00920f04 != 0` it registers the type
  (line 41 `FUN_0069fff0`) and, unless obj+0xA8 > 0 (0x006A0F70), calls the flag-gated
  add 0x0068FAC0 -> `AI_UnitAdd` 0x0068FB10 (lines 50-51).

### Q2. Why a live AI team with a deployed recycler, scrap and pilots stays idle
Root cause (decompile-backed; final live proof pending): **the recycler's class was
first loaded after the AI started, so the AI gives it a dummy type and believes it can
build nothing.**
- AI class registry is built once, in the AiMission ctor (0x0045CA60 line 30 ->
  0x006A3170 -> 0x006A2500 (line 11) then 0x006A1AC0 -> 0x006A3E20 (line 10)).
  0x006A2500 registers (via 0x006A2200, which recurses into the 9 build items
  class+0x608 of producers, sigs ARMR/FACT/RCYC per 0x006A07E0, and CNST, lines 30-37):
  every category-1/6 object already in the world (lines 39-48), the hardcoded
  **"avrecy" and "svrecy"** (lines 31-33; names set by 0x0040EDD0 lines 7-10:
  0x02C00EE0 = "avre"+"cy", 0x02C00EE8 = "svre"+"cy"), the soldier "apcamr"
  (line 51), and the mission list files **"b_<first 6 chars of mission>.odf"** and
  "<first 8 chars>.odf" (lines 71-78; reader 0x006A2340 opens "%.8s.odf", and for a
  list file reads numbered keys and recurses, lines 49-62; stock examples
  `b_misn03.odf` = `buildItem1 = "avrec3"` ...). 0x006A3E20 line 28 snapshots the
  registry size into `DAT_02c00abc`; the build-tree table 0x0069F030 (lines 27-28,
  39-62) is allocated and filled from that snapshot only.
- A class first seen later gets its UnitTypeAttachment lazily (0x006A0A20 ->
  ctor 0x006A0AE0). Line 56-62: if the AI tick counter `DAT_00931014` (incremented
  0x006A3490 line 68, zeroed by AI_Start 0x006A31E0 line 12) is non-zero, its AI type
  = `DAT_02c00a90` = the type of "apcamr" (0x006A3E20 lines 34-35). Same in
  0x006A12B0 lines 60-66. svremp is not in the registry (not in multst01's BZN, not
  hardcoded, no stock `b_multst.odf`/`multst01.odf`), and our Build runs with the AI
  already ticking, so team 2's recycler is typed as an APC soldier.
- Consequence: build nodes need `FUN_006a01f0(type, team)` (= table +0x6C+team,
  "some producer of this team can build it") in the NUMBER_TO_HAVE node add
  0x006912B0 lines 22-27, computed by 0x0069FEB0 lines 25-31 from the producer types the
  team owns (0x0069FFF0); and purchase needs 0x006A0560 (producer type's build list
  +0x14 contains the item). With the producer typed "apcamr" both are false, so the
  node list stays empty and nothing is bought. Inst01 works because its BZN svrecy
  objects (and svrecy's build items) are registered.
- Ruled out:
  - SetAIP before deploy: SetPlan 0x00695560 (lines 8-13) only stores the plan, budgets
    (0x00692D70) and the planner gate +0xB4 (0x00693120). Planner runs when the team is
    active (0x0068F970 lines 12-16: block[team], byte, `DAT_00930f28[team] == 1` set by
    0x0068FA20 from DR_AI_Init's caller 0x006A1960 line 31) and plan +0x60 != 0. Deploy
    is not needed for planning; the build step 0x006A4230 line 12 calls vtable+0x68 =
    **0x004AE300 `return obj+0x228 == 2` (IsDeployed)** (Recycler vtable 0x00886454
    slot 26, bytes read live) and, if not deployed, requeues (lines 13-17) and retries.
    Re-calling SetAIP after deploy would only redistribute credit (CreditDistribute
    0x00692990), not fix the type. AIP load failure: logs "Could not load AIP" (Q2 above);
    no log seen is UNVERIFIED (check the log).
  - Scrap/pilot clamp: Recycler vtable slot 1 0x005B2DF0 -> 0x005AC180 at Build adds
    scrapHold to max scrap (line 6, Team+0x170 via 0x005E10F0), pilotHold to max pilots
    and pilots (lines 7-8). So SetScrap(2,40) clamps to 30 (0x005E1010 lines 12-13), not
    0, and credits the AI (line 25 -> 0x006A3730 -> CreditAdd 0x00692BA0); SetAIP then
    splits it 15/15 Slush/Offensive (inst01.aip budgets 50/50). Cheapest Slush item svmuf
    costs 10 (stock svmuf.odf), svscav 4. Affordable.
  - inst01.aip conditions: only NUMBER_TO_HAVE items (svmuf 1, svturr 6, svscav 5;
    svfigh 4, svturr 5, svtank 5, svmine 1); all are svrecy/svmuf build items. Nothing
    that cannot become true once the recycler is typed correctly.

### Q3. Ordering a deploy natively
Not needed (Q1). Existing row: `GameObject::SetCommand` 0x004DBCE0 thiscall ret 4
(patches.json). Deploy command id and the Lua Goto/Deploy natives: UNVERIFIED (not
traced).

### Q4. DAT_00920f04
A pointer variable at 0x00920F04 holding the base of a 16-entry AI_Team* array:
`*(int*)(*(int*)0x00920F04 + team*4)` (0x0068FA60 line 7, 0x006A3840 line 5;
allocated by DR_AI_Init 0x0068F7B0 line 52). Matches the live read.

### Fix (pick one)
1. Minimal: build `svrecy` / `avrecy` instead of `<race>vremp` (same classLabel
   recycler, scrapHold 30, pilotHold 10, identical build list in stock ODFs); both are
   hardcoded into the AI registry. Covers races 'a' and 's' only.
2. Data-only, all races: ship `b_multst.odf` (6-char prefix of "multst01"; covers every
   multst* map) with `buildItem1 = "svremp"`, `buildItem2 = "avremp"`, ... like stock
   `b_misn03.odf`. Lookup goes through 0x00481F10 (addon-resolvable like other ODFs:
   UNVERIFIED live); the list-vs-class test at 0x006A2340 line 36 (hash keys) is
   UNVERIFIED beyond the stock examples.
3. Native, all races: post-hook 0x006A2500 (or pre-hook 0x006A1AC0) while a skirmish
   load is pending and call `FUN_006a2200(cls, 0)` with `cls = FUN_004e0f70(prjLo,
   prjHi)` (PrjID as two packed dwords, as line 51) for the recycler ODF. Must happen
   inside the AiMission ctor, i.e. before our MultSTMission slot-1 hook; needs the
   skirmish decision known before mission construction.
Do not try a late registration: 0x0069F030 is built once (gated by `DAT_00920c9a`) and
type ids beyond the snapshot index past its calloc.

## Phase 0d: registering any faction's Recycler

- AI mission init 0x006A3170 (from the AiMission constructor 0x0045CA60, so every mission type, single and multiplayer) calls the registry build 0x006A2500 at 0x006A31CD, then the init tail 0x006A1AC0 at 0x006A31D2. The tail ends in Units_Init 0x006A3E20, which snapshots the registry size and assigns type ids; PREREQ_Init 0x0069F030 comes after.
- 0x006A2200 is AddObjectClass(cls, maker), cdecl. maker is the producer that builds cls (0 for a root). An already registered class returns early from FindObjectClass 0x006A2150 with no recursion. A new CNST/ARMR/FACT/RCYC class recurses into its 9 build slots at cls+0x608 (categories 5 and 7 skipped).
- The registry is a heap list with no fixed cap seen.
- skirmish.cpp redirects the call at 0x006A31D2. On a single player multst* map it calls GameObjectClassFindByName (loads the ODF on demand) and AddObjectClass(cls, 0) for the configured AiRecycler, then the original tail. Any faction's Recycler, and *remp, then builds.
- Rejected: shipping b_multst.odf (read as "b_" + mission name up to '.', at most 6 chars; [Builder] buildItem1..N). It would also apply to multiplayer strategy games (it prefers b_multst_mp.odf there), so it changes their AI type ids, and every peer would need the same file.