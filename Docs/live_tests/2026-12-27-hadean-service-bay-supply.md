# Hadean Service Bay and Supply (Resurgence pack)

- **Result:** Pass after one fix. `hvhcon` builds both. Service Bay `hbhbay`: a tank parked at 40% hull goes from 1360 to 2460 in 22 s. Supply `hbhsup`: ammo goes from 450 to 1500 in 22 s. A control tank far away stays unchanged. The fix: the Fury Service Bay's ODF sets `[RepairDepotClass] repairRange = 0.0` because ISDF Chronicles repairs from `supply.lua`; the pack has no such script, so the copy repaired nothing. It now uses the engine's own repair (45 m, 50 hull a second). The unchanged Fury `hbsbay` in the same run still repairs nothing.
- **Setup:** GOG2 in DX11 and GOG3 in DX9, scripted probe on a flat Mars map, full run in both. No crash dumps or script errors.
- **Not covered:** multiplayer, the AI, the installed pack itself, and the Fury Barracks and Resource Silo built by `hvhcon`.
- **PR, test mission:** local mod content, no PR; probe map `hadtst1`
