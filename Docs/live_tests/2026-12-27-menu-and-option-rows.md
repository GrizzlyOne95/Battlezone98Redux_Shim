# Menu and option rows on 1.0.0.103 (12d1ce2b)

GOG 2.2.301, DX11, 3840x2160 windowed in the background, shell driven by posted clicks.

| Feature | Result | Evidence and limits |
|---|---|---|
| Run Benchmark | PASS | System > Support > Run launches `crbench.bzn`; finished at 170.2 s, 100.3 fps average, 36.6 fps 1% low, shown on Mission Completed. Stock `demo01` fallback and command line not run. |
| Menu Text Size (ExtraLarge) | PASS at 16:9 | Main, Options, OpenShim, System and Database pages fit. Key Bindings truncates two labels at every size, [#1932](https://github.com/GrizzlyOne95/Battlezone98Redux_Shim/issues/1932). 4:3 not run. |
| Database `[Features] Database=0` | PASS | DATABASE button gone from Single Player; with 1 it opens and Esc returns. Env kill switch not run. |
| Sky horizon haze | active, effect not visible | `fgm0658`, haze x volumetric fog: log reports the band active, no seam; frames with haze on and off look the same. |
| IPv4-only matchmaking lookup | not testable here | With GOG Galaxy not signed in no lookup happens. |
| MachineGun `shotAlternate` | unchanged PASS | `lcbench_weaponkeys`: the three alternate guns log "fires as a cannon". |
| Daywrecker AI defence | unchanged PASS | `lcbench_daywrecker`: units ordered onto the falling bomb. Rows 4 and 8 still open. |
| Remote pose hold (`exu.HoldRemotePose`) | PASS | Two local co-op clients, misn03cr, run `bl-pose2`: the guest held the host's `avtank` 30 m up (31.0 m above ground, 1531 of 1531 calls true), it returned to 1.0 m after the calls stopped; on an own craft the call returns false. First run (`bl-pose`) was a test-script fault (hooked a local `Update`, 0 calls). |
| Person Attack order | PASS | Soldier selected, menu key 3, Space on an enemy: command 4 on that enemy, enemy 100000 -> 92500 health until the soldier's ammo ran out. |
| Person Defend order | PASS (matches a tank) | Menu key 9 closes the menu at once and the command reads 0 for the soldier, as it does for a tank given Defend the same way. Whether it then guards was not measured. |
| `TugPiloted` retest | FAIL confirmed (#1929) | Finer sampling: Space gives command 7 (Pickup) on the crewed tank, distance 46 -> 23 m, command drops to 0 after 1.6 s, never carried. |
| RTS range rings, DX11 and DX9 | PASS (satellite view) | `lcbench_rts`, weapon/radar/mine rings and labels on: rings on own units and four mine ticks draw on both renderers. Chase view, mid-mission toggling and LAN not run. |
| CR gun tower blue-white stabber | PASS (with one look left) | Co-op misn03cr, `bbtowe` and `abtowe` on an enemy team firing on the host: the NSDF tower's shot reads blue-white, the Black Dog tower's flash sits on its muzzle tip and reads white with warm edges; nothing green. |
| Subtitles in a CR mission (step 12) | PASS | misn03cr co-op with `Subtitles=1`, Large: the table loads and the shim stands down for a mission with its own `durations.csv`, drawing none. |
| Menu Text Size and Database at 4:3 | PASS | 1024x768, ExtraLarge: main menu, Single Player, Database and Options pages fit. |
