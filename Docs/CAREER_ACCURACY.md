# Career weapon accuracy

Issue #1109. The Career screen's OVERALL box shows `Accuracy` = shots hit / shots fired across all profiles. The counts are stored in `career_stats.cfg` as `profile.<key>.career.shotsFired` and `profile.<key>.career.shotsHit`. The feature runs whenever `[Career] StatsTracking` is on, in single player and network games. It only reads engine state.

## What counts

- **A shot** is one ordnance round that a weapon of the local player's current craft or pilot builds. That covers Cannon, MachineGun, Launcher, ChargeGun, BeamGun, PopperGun, RemoteDetonator and TargetingGun, including the TargetingGun's leader round. A cannon salvo counts each round. A beam counts once for its whole life.
- **Not a shot:**
  - a network peer's round (`Ordnance::Receive`);
  - child rounds (Popper, QuakeBlast, splinter payloads);
  - FlareMine rounds;
  - mines, which dispensers build as GameObjects and which never reach the factory.
- **A hit** is credited when a recorded shot's damage lands on a non-allied target with a damage value above 0. Neutral targets (team 0) count. The player's own team, allied teams and powerups do not.
  - Each shot scores at most one hit: a direct impact plus splash on three targets is one hit. Accuracy therefore never exceeds 100%, and the screen also clamps it.
  - Hits are not confirmed by a health drop. In a network game a remote victim's health does not change locally.

## Native seams (GOG/Steam 2.2.301)

| Seam | Row (`scripts/patches.json` engine_addresses) | Purpose |
| --- | --- | --- |
| Inline detour of the OrdnanceClass factory 0x00586FF0 (6-byte prologue) | `CareerAccuracyOrdnanceFactory` | Records each player round by its Ordnance pointer. Every round returned forgets the pointer first, because ordnance is pooled. |
| 5-byte call thunk at 0x0058416C in `Ordnance::SimulateAll` | `CareerAccuracySimulateCall` | Names the round whose Simulate runs. Bullet::Hit's direct damage and its explosion splash both happen inside that call. |
| Return addresses of 5 non-weapon factory calls | `CareerAccuracyFlareMineBuild`, `...ReceiveBuild`, `...PopperChildBuild`, `...QuakeChildBuild`, optional `...SprayPayloadBuild` | Excluded callers. A SprayBuilding payload call redirected by the splinter payload fix is excluded by `ChildOrdnanceScope` in `splinter_payload_local.cpp`. Callers outside the game image and `openshim.dll` (EXU Lua `BuildOrdnance`) are excluded too. |
| Shared DamageAlloc adapters (`hud_feedback.cpp`) | `HudFeedback*Damage` | DAMAGE `{damager OBJ76, source OBJ76, flags, float value}`. A source of class 0x33 (ordnance, `+0x84`) gives its round at `+0x88`. A class 0x34 source (explosion) takes the round being simulated. The damager must be the owner the shot was recorded with. |

## Cost

- **Per round built (anyone's):** one 256-pointer scan. A round with a non-excluded caller also costs three engine calls to compare its owner with the player.
- **Per damage event:** an early out unless the source is ordnance or an explosion and the round is one of the player's.
- **No allocation and no per-frame scan.** Counts reach the career writer at most every 10 s and at session end.

## Limits

- Hits outside `Ordnance::SimulateAll` still credit through the 0x33 source. Splash from such a hit does not. RE marks every Hit implementation except Bullet's as unverified.
- When more than 256 of the player's rounds are in flight, the oldest records are dropped. Those rounds count as fired but can no longer score, so accuracy reads low rather than high.
- Counts still pending when the game process exits (at most 10 s of play) are lost.
