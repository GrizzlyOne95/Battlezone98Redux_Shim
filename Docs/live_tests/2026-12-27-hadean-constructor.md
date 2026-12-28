# Hadean Constructor and the constructor digging animation (Resurgence pack)

- **Result:** Pass after one fix (the claw embers came out green: an amber tint on the blue `plasma.tga`; now `fxglow_red.tga`). `hvhcon` builds the Hadean Power Plant, Gun Tower and Comm Tower and the Fury Barracks in a row; the Fury `hvcnst` builds a Power Plant and a Resource Silo. Both dig with their claws while deployed (`constructionrig` plays clip 4 in a loop). A deployed Hadean Recycler builds `hvhcon` from slot 8. No damage to either rig.
- **Setup:** GOG2 in DX11 and GOG3 in DX9, scripted probe on a flat Mars map, full run in both. No crash dumps or script errors.
- **Not covered:** multiplayer, the AI using the constructor, the installed pack itself, and the Fury Resource Silo, Service Bay and Supply built by `hvhcon`.
- **PR, test mission:** local mod content, no PR; probe map `hadtst1`
