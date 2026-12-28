# TugPiloted: picking up a crewed craft (#1929)

GOG 2.2.301, DX11, `addon\lcbench`, windowed in the background, EXU loaded, `[Gameplay] TugPiloted=1` unless noted. Plugin built from `fix/tug-piloted-pickup` with its `patches.json`.

| Case | Result | Evidence |
|---|---|---|
| Player order (select Tug, Space on own crewed tank) | PASS | Carried within 10 s, gap 5 m, tank 3.6 m up; log `loaded: ... its AI is held until the drop`. |
| Drive while carrying, then `Dropoff` | PASS | Tank stayed at 4 m gap, dropped, then drove 100+ m on a new order. |
| Script `Pickup` | PASS | Same as the player order; Tug drove 187 m with the tank. |
| Tug destroyed while loaded | PASS | Tank alive and crewed, then drove 303 m on a new order. |
| Quicksave and quickload while carrying | PASS | Still carried after load, dropped, tank drove 108 m. |
| Empty tank, option on; and option off | PASS, unchanged | Picked up in both; option off logs `not installed`. |

The player-order and Tug-death runs used the build before the review fix (`DoNear` return type); save/load and the empty-tank run used the fixed build. Not run: relic pickup, deployed or player-driven craft (refused by design), multiplayer.
