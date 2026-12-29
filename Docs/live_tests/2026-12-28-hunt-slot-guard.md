# Hunt task dead team slot guard

- **Result:** Pass (install, clean mission run, and kill switch). Active run logged `[HUNTGUARD] installed at 0x004F1A40` on `multst01.bzn` with clean exit and no crashes; kill-switch run (`OPENSHIM_DISABLE_HUNT_SLOT_GUARD=1`) logged `[HUNTGUARD] disabled (OPENSHIM_DISABLE_HUNT_SLOT_GUARD)` with clean exit.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background, DLL SHA-256 `B193C6C3FBD6`, 2 runs.
- **Not covered:** Reproducing an actual destroyed object left in a team slot (root cause unknown; long Daywrecker skirmish not run), DX9, multiplayer.
- **PR, test mission:** #1955, `multst01.bzn`
