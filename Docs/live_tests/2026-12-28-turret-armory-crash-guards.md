# Turret attack and Armory launch guards

- **Result:** Pass (install, smoke test, and kill switch). Run 1 (default active): both guards installed (`[ORDERGUARD] turret attack guard installed at 0x005F8660`, `[ORDERGUARD] Armory launch guard installed at 0x00474B80`); an NSDF Armory (`avslf`) deployed on a geyser and ordered an ammo pod (`apammo`) while an NSDF Turret (`avturr`) took a Defend order cleanly with no crash. Run 2 (`OPENSHIM_DISABLE_ORDER_GUARDS=1`): logged `[ORDERGUARD] disabled (OPENSHIM_DISABLE_ORDER_GUARDS)` and neither guard installed.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background (`[NOACTIVATE]`), DLL SHA-256 `DDC454BCF87B` + branch `scripts/patches.json`, 2 runs. All modified game files and `Save\*` restored by hash.
- **Not covered:** Triggering the exact null-task turret crash or empty-target Armory launch crash in live play (covered by unit tests in `tests/ai_order_guards_policy_tests.cpp`), multiplayer, Steam/Proton.
- **PR, test mission:** #1960, `lcbench.bzn` (inline Lua fixture)
