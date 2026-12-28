# Faction jet flames with Contextual HUD fade (shared sprite color hook)

- **Result:** Pass — `[SPRITECOLOR] Shared sprite color hook installed at 0x0068F030`, `[HUDFADE] Scoped weapon-list and scrap/pilot draw adapters installed`, and 4/4 `[FLAME-CHECK]` assertions for Soviet craft (`svfigh`, `svhraz`, `svtank`, `faction=s`) reported `sprite=exhaust_r.0 expected=exhaust_r.0 result=ok` with zero `FAIL` or `RGB sprite color hook unavailable` lines.
- **Setup:** `FactionVfx = 1`, `WeaponListFade = 1`, `KillTicker = 1`, `GlobalCrAssets = 0`, `OPENSHIM_ASSERT_JET_FLAMES = 1`, DLL SHA-256 `FA6C73262BFE`, 1 run across `misns2.bzn` + `ia multst01.bzn` (files and saves hash-restored).
- **Not covered:** RGB flame path via EXU/CR (`GlobalCrAssets = 1` / `final=0x01FF6814` live in-game), DX9, OpenGL, Steam, multiplayer, visual pixel check of weapon-list fade.
- **PR, test mission:** Fixes #1927, `misns2.bzn` + `ia multst01.bzn`
