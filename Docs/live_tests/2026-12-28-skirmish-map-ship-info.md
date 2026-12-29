# Skirmish map facts and ship info

- **Result:** Pass (visual check on full-resolution crops via `OPENSHIM_FRAME_CAPTURE` at 1600x900). Reached the Skirmish screen through the player's entry path (Main Menu -> Single Player -> Instant Action -> `SKIRMISH`, `[SHELLUI] creating screen Skirmish (id 0x4F530009)`). Verified on full-res crops of the right-hand Map and Starting Ship boxes:
  - Map facts update when cycling maps: `multst02` showed `WORLD: Venus`, `SIZE: Medium`, `POWERUPS: No`, `GEYSERS: 11`, `SCRAP: 500`; `multst12` showed `WORLD: Achilles`, `SIZE: Medium`, `POWERUPS: No`, `GEYSERS: 18`, `SCRAP: 420`, both cleanly inside the painted map-info well.
  - `multst35` left the map-info box blank with no `?` placeholders or stale text.
  - Ship descriptions and 3D previews render cleanly inside the ship box, including pilots: `Eagle Lander` (`avland` preview: `HULL: 1000`, `AMMO: 2000`, `RAVE GUN!`) and `NSDF Pilot` (`aspilo` preview: `HULL: 100`, `AMMO: 3`, `Plasma Gun`, `Sniper Rifle`).
  - Returning to `Map default` cleared both the 3D preview and the ship description text.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background (`[NOACTIVATE]`), DLL SHA-256 `DBFE2ECB12E9` + `osh_skirmish_center.png` SHA-256 `132A9CE96F42` + branch `scripts/patches.json`. All modified game files restored by hash.
- **Not covered:** Workshop/addon `.mpdes`/`.des` map facts, non-NSDF faction ships, multi-line wrapping on long modded `.des` files, Steam/Proton.
- **PR, test mission:** #1962, Skirmish shell screen (`multst02`, `multst12`, `multst35`)
