# Legacy 1.5 HUD: reverse-engineering notes

Target: GOG Redux 2.2.301 (SHA256 8D71F56C...3377413). Reference: BZ 1.5 (`bzone.exe` 1.5 and its function decompiles).
Static analysis in Ghidra, 2026-12-19. Nothing here is live-verified yet.

Tags: **PROVEN** means the decompile or bytes were read for this note. **INFERRED** means a reasoned guess that still needs a check.
"Existing row" means an address that already has its own verified row in `scripts/patches.json`.

Coordinates: BZ 1.5 drew at native pixels with no UI scale. Its numbers below are pixels from the viewport edges (W, H); at 640x480 they are the design units.
Redux positions are `anchor + const * uiScale / 2`, where `FUN_00689EB0` returns the (x, y) UI scale pair. Most Redux constants are therefore in half-pixel units of a 2x design.

---

## 1. Redux StatusDisplay (hull / ammo / weapon list)

### Object and vtable
- vtable 0x008882C8 (**PROVEN**, bytes): slot 1 Init 0x005DBD70, slot 5 Simulate 0x005DBEA0, slot 6 Render 0x005DC300. The Render slot pointer is at **0x008882E0**.
- The fields Init sets (**PROVEN**):
  - +0x08 / +0x0C hold the sprite ids `status_left` / `status_right`. Redux looks them up but **never draws them**.
  - +0x14 is `hull_bar` and +0x20 is `ammo_bar`.
  - +0x18 is the **smoothed hull ratio** and +0x24 the **smoothed ammo ratio** (floats 0..1). Simulate filters them each frame through 0x004C1050, the low-pass equivalent of 1.5's `lpfilter`. Render only reads them.
  - +0x28 is the low-hull latch and +0x29 the out-of-ammo latch (bytes).
  - +0x10 / +0x1C are the hull and ammo label sprite ids. Render rewrites them every frame from globals: `hulltext`/`shulltext` (0x00918350/0x0091833C) and `ammotext`/`sammotext` (0x00918360/0x0091834C).
  - The weapon backplate is chosen as `weaponunderlay` 0x00918348 or `sweaponunderlay` 0x00918354, and the result goes to 0x00918364.
  - The choice is made per frame by the faction char from 0x0047C070: `'a'` uses the unprefixed sprite, anything else the `s` variant.
  - Hardpoint icons are looked up by name from the table at 0x008EA398, stride 8, ids at 0x008EA39C. Order, indexed by class_id-0x46: `weapon_*`, `weapon_C`, `weapon_R`, `weapon_M`, `weapon_S` (**PROVEN**, string bytes).

### What Render 0x005DC300 does (**PROVEN**, decompile)
1. Pick the faction label and backplate sprites (above). Get the player (0x00417C70) and the HUD material name (0x004D9B40, see Q3). If there is no player, return.
2. Weapon-row anchor: x = W + (-200)·sx and y = H + (-100)·sy, using constants 0x008EA360..0x008EA36C (bytes -200, -100, 2, 2). The backplate and row origins also use runtime globals 0x00918340/44/58/5C and 0x008EA3C0..CC (INFERRED: the layout writes these at runtime).
3. Weapon loop, five slots. The data sources are in the second table below. Per slot it does:
   - If slot 0, W > 400 and flag 0x00915567 is clear: **backplate** HudSpriteSubmit (existing row HudFadeWeaponPlate, CALL 0x005DC843) at sprite z + 0.0001.
   - Pick the row colour. Selected and enabled+affordable: 0x00917560. Selected otherwise: colorWhite 0x0091755C. Unselected and enabled+affordable: colorGreen 0x009175B0. Unselected otherwise: 0x00917588. This is the same logic as 1.5, so 0x00917560 is yellow and 0x00917588 grey (INFERRED from the 1.5 mapping).
   - SetColor 0x00417990(colour).
   - **Icon**: 0x0068C560 with flags 5 at x + 8·sx, y + 11·i·sy + sy (existing row HudFadeWeaponIcon, CALL 0x005DCAB5).
   - **Name**: Localize 0x0081CB40("names", weaponClass+0x38), set the font colour, then font draw 0x00689D10 at x + 18·sx (existing row HudFadeWeaponText, CALL 0x005DCB37).
   - Icon and name are skipped while 0x00915567 is set. That flag is a global UI-mode byte read by many HUD functions (INFERRED: the iPad/touch layout), so it is not a usable suppress switch.
4. **Warnings stay inside Render.** If all enabled weapons are unaffordable it calls 0x0047C330 (AmmoWarning) on the rising edge of +0x29. If the vtable hull ratio of the player sub-object at +0x18 (slot 0x1C) is below 0.25, it calls 0x0047C380 (HullWarning) on the rising edge of +0x28. This matches 1.5 `BettyVoice::AmmoWarning/HullWarning` order exactly. Replacing Render outright would drop these.
5. Save the buffer pane (draw buffer `*0x00917580`, ints at +8/+0xC/+0x10/+0x14 = x0, y0, x1, y1).
6. **Hull**:
   - Colour = 0x005DB9B0(+0x18). The existing HudPaletteHullCall CALL 0x005DCC3D is 1.5's `GetHealthColor`.
   - SetColor, then the label HudSpriteSubmit with flags 0x20005 (right-aligned, tinted) (existing HudFadeHullLabel, CALL 0x005DCDF4).
   - Set the pane to the bar box, with the top moved down by `(1-ratio)·(boxH+1)`.
   - Fill HudSpriteSubmit at (0, -crop) with flags 0x200005 (pane-relative, clipped, tinted) (existing HudFadeHullFill, CALL 0x005DCEF5).
   - Restore the pane.
   - The bar box uses consts 0x008EA378..84 (0, 19, 72, 161), each ·s/2 from the anchor.
7. **Ammo**:
   - SetColor(colorBlue 0x00917578), then the label with flags 5 (existing HudPaletteAmmoLabelCall, CALL 0x005DD0C4).
   - Same pane crop with +0x24, fill flags 0x200001 (palette colour, not tinted) (existing HudPaletteAmmoFillCall, CALL 0x005DD1C5).
   - The box uses consts 0x008EA388..94 (76, 17, 115, 161).
8. **Ammo count**: if the summed selected cost > 0, sprintf `"%4ld"` of ammo / cost and draw it with the font in white (existing HudFadeAmmoText, CALL 0x005DD2F8).
9. **Cost marker**: if ammoRatio minus selectedCost/maxAmmo > 0, draw three one-pixel-high white filled rects forming a small wedge (existing HudFadeAmmoMark0/1/2, CALLs 0x005DD3EE / 0x005DD41E / 0x005DD44E, helper 0x0068AF70).

### Data sources for a 1.5 redraw (**PROVEN** via existing rows and this decompile)

| Value | Source |
|---|---|
| Player | 0x00417C70 |
| Carrier | 0x00417CA0 (obj+0x1A0, may be null) |
| Selected mask | 0x00417F90 (carrier+0x30) |
| Enabled mask | 0x00417FB0 (carrier+0x34) |
| Hardpoint class per slot | 0x00417F40(slot) (carrier+4+slot·4); class_id at +0x84, range 0x46..0x4A selects the icon |
| Weapon instance | 0x00417F60(slot) |
| Shot cost | weapon+0xB0 |
| Name key | `*(weapon+8)+0x38`, a localized "names" key |
| Ammo | 0x00417C80 (obj+0x210 ^ 0x33333333) |
| Max ammo | 0x0046D060 |
| Smoothed ratios | StatusDisplay +0x18 / +0x24 |

The `this` pointer for these reads is ECX on entry to Render.

### Recommended suppression hook
- **Keep 0x005DC300 running** so the warnings and latches stay stock.
- With the option on, retarget its draw CALLs to a cdecl `ret` stub. The caller cleans the stack, so one stub fits every arity. The sites are 0x005DC843, 0x005DCAB5, 0x005DCB37, 0x005DCDF4, 0x005DCEF5, 0x005DD0C4, 0x005DD1C5, 0x005DD2F8, 0x005DD3EE, 0x005DD41E and 0x005DD44E.
- Then draw the 1.5 layout after the original returns. Use a wrapper on vtable slot **0x008882E0** (same pattern as HudFadeRadarRenderSlot).
- **Risk:** HudFade* and HudPalette* already retarget several of these same CALL sites. Legacy mode must chain through or take precedence over those patches, never fight them.
- A different route is to replace Render and re-implement the two warning edges. That needs 0x0047C330/0x0047C380 and their arg conventions (thiscall on 0x0094F4B0 = bettyVoice, arg player, INFERRED from the `mov ecx,0x0094F4B0` bytes before the calls). It is not recommended.

---

## 2. Cockpit radar

### Redux
CockpitRadar vtable 0x008770AC. Render is slot 6 at 0x008770C4, which points to **0x00493EC0** (**PROVEN**). Init is 0x004930E0 (**PROVEN**). The radar is **entirely 2D**: there is no 3D mesh. The "elliptical green radar" is a backdrop sprite plus a projected point-grid line set.

Render 0x00493EC0, in order (**PROVEN**, decompile and CALL bytes):
1. Outer gate HudFadeRadarShow 0x008EAAAC, player and radar state; ping sound.
2. 0x004933E0 at CALL 0x0049401C. INFERRED: it rebuilds the projected grid at self+0x74, like 1.5 `CockpitRadar::Simulate` building `radarMesh`.
3. UI scale 0x00689EB0 at CALL 0x0049402B.
4. **Layout** 0x00492EC0(screenH) at CALL **0x0049405B**. It writes radius 0x009173C0, centre 0x008E7924/28, backdrop pos 0x008E77A8/AC and the scale 0x008E77B0 (existing Radar* rows). This is Redux's `UpdateRadarData` with UI scale.
5. **Backdrop** 0x00493D40 at CALL **0x00494069**, thiscall.
   - At sprite z + 0.04 it draws `radarunderlay` (faction 'a'/'b') or `sradarunderlay` via HudSpriteSubmit with the faction HUD material, scaled by 0x008E77B0 (existing HudPaletteBackgroundCall 0x00493E47).
   - **This is the art to suppress.**
6. **Grid** 0x00493E60 at CALL **0x00494074**, thiscall. At z + 0.03 it calls 0x0043FB30(buffer, self+0x74): line strips through 0x00687340, colour at grid+0x20018 (existing HudPaletteGridCall 0x00493E9C). This is 1.5 `RenderMesh` / `Draw_RadarMesh`. **Keep it.**
7. Two view-cone lines to the centre, helper 0x0068AF40, colour 0xAFFFFFFF. This is 1.5's two `Clipped_Line` calls. Keep them.
8. Compass `compas_E/N/W/S` at z + 0.02. The ids are at 0x008E7738 stride 8. Drawn by 0x0068C560 with flags 0x250001, same as 1.5 (existing HudFadeRadarCompass 0x004944D0). Keep.
9. Contacts, pings (`ping_*`), unit numbers (`circ_1..`), unit-type rings (`circ_O..`), diamonds (0x0068AED0), command lines and the attack growl. These are the 1.5 RadarItem loop. Keep.

### 1.5 mapping
| 1.5 | Redux |
|---|---|
| `UpdateRadarData(H)` | 0x00492EC0 |
| `RenderBackdrop` | 0x00493D40 |
| `RenderMesh` / `Draw_RadarMesh` | 0x00493E60 / 0x0043FB30 |
| `Render` (cone, compass, items) | rest of 0x00493EC0 |

In 1.5, Backdrop and Mesh were separate globals (`Render_RadarBackdrop`, `Render_RadarMesh`). Redux inlined them into Render.

### Hook points
- **Backdrop**: retarget CALL 0x00494069, or the inner HudSpriteSubmit at 0x00493E47, to a hook that draws `radar_left`/`radar_right` instead at the same z. This mirrors the scrap/pilot plate pattern.
- **Geometry** (optional, only if the 1.5 art must line up with a 1.5-sized disc): retarget CALL 0x0049405B to a wrapper that runs the original and then overwrites radius 0x009173C0 and centre 0x008E7924/28 with 1.5 values × UI scale. Render reads the centre directly for the cone lines (**PROVEN**). INFERRED: contact projection 0x00493330 also uses these globals.
- Grid colour, if 1.5 tinting is wanted: grid+0x20018 (existing HudPaletteGridSubmit).

---

## 3. Drawing our own textured quad

### HudSpriteSubmit 0x0068CA30 (**PROVEN**)
Signature: cdecl `(buffer, const char* materialName, spriteId, x, y, w, h, flags, unused)`.
- **material**: an **Ogre material name C string**. 0x00686520 → 0x00679BC0 resolves it through MaterialManager on every call (it compares against the current batch material and starts a new batch when it differs). It is *not* taken from the sprite table.
  - Stock callers get it from 0x004D9B40. That returns `"HUDcomb"` + the player's race char, or `"HUDIPad"` + race char when 0x004344A0()==2. If that material does not exist it falls back to `HUDcombi` (0x00879B58) or `HUDIPadi` (0x00879B70).
- **spriteId**: supplies only the **UVs** (record +0x10..+0x1C) and the palette index (flags low nibble at +0x20). Out-of-range ids become 0.
- **w, h**: the drawn size, stretched.
- **flags**:
  - Low 3 bits are the colour mode, via 0x0068F030. Mode 5 uses the SetColor tint at 0x00920EF8 with its **own alpha**. Mode 2 sets alpha A0, mode 3 sets 60, anything else is palette colour at FF.
  - 0x10000 centres x and 0x20000 right-aligns. 0x40000 centres y and 0x80000 bottom-aligns.
  - 0x100000 mirrors U.
  - 0x200000 makes x, y pane-relative and clips to the pane in `*buffer` +8..+0x14. The clip helper 0x0068BF30 crops UVs in proportion to the passed w/h.
- **Depth** is the global 0x00920EF4 (HudSpriteZ), clamped by 0x0068B050. Bigger values sit farther back; stock plates add 0.001 and restore.
- **Tint**: SetColor 0x00417990(ARGB), then flags mode 5. 1.5 hull_bar used exactly this (0x200005).

### 0x0068C560 (**PROVEN**)
Signature: cdecl `(buffer, spriteId, x, y, flags, scale)`.
- Draws at the sprite's natural size × UI scale × scale.
- Uses the **sprite record's own MaterialPtr** (record +0 / table 0x025F8F38) through 0x00686590 → 0x00679D70.

### Sprite id 0 is a ready-made full-texture sprite (**PROVEN**)
- Table setup 0x0068B0E0 reserves id 0 as a 16x16 rect with UV (0,0)-(1,1) and flags 0.
- The `.st`/`.sta` parser starts its name search at 1, so id 0 is never overwritten.
- So **`HudSpriteSubmit(buffer, "<our material>", 0, x, y, w, h, flags, 0)` draws a whole PNG stretched to w×h**, with tint mode 5 and pane clipping.
- This is the recommended path: one cropped PNG per 1.5 element (status_left, status_right, hull_bar, ammo_bar, radar_left, ...), one material each.
- Bar cropping can reuse stock's pane trick: set pane +8..+0x14, use flags 0x200000|5, restore the pane.

### Lower-level quad, for custom UVs (**PROVEN**)
This is what HudSpriteSubmit itself does:
1. `0x0068B050()` to clamp z.
2. `if (0x00684CE0(0)) { 0x00686520(materialName, z); 0x00686600(0, verts, 4, argb); 0x006856E0(); }`
3. Each vertex is 6 floats: `x, y, 1/z, u, v, 1.0`. Order: TL, TR, BR, BL (fan).
4. 0x00686600 subtracts the pixel offset 0x00920E9C and projects through the HUD camera itself.

### Sprite table facts (**PROVEN**)
- Name table: 0x00920F08 (0x20 per name). Count: 0x00920F00, cap 0x800. Records: 0x025F8F38 + id·0x24.
- Lookup 0x0068BED0 is `GetSpriteIndex`: a case-insensitive scan from the top down, returning 0 when not found.
- The table is built by 0x0068B0E0, called from 0x00434448, 0x00617077 and 0x00618E46 (INFERRED: game and shell start). Order:
  1. Clear.
  2. Id 0.
  3. `bzfont.st` (or `bzfont_ru.st`).
  4. `spritea.st`, falling back to the 1.5 binary `spritea.stb` via 0x0068BA00, which reads 52-byte records.
  5. Every `*.sta` in the game file index (enumerator 0x008287D0 over the index at 0x009468CC).
  6. A second list (INFERRED: mod/addon tables).
- Text row format (parser 0x0068B340): `"name" material u v w h refW refH 0xFLAGS`. There is also a 7-field form that takes the size from `<tex>.MAP` or the texture, and an `@include "file"` form. A row with an existing name **overwrites** it, and the material is resolved by name at parse time.
- So new sprites *can* be registered natively by shipping a `.sta`. **Blocker:** it is unproven that `openshim\ui` is in the game file index that `*.sta` enumeration walks. That index is the BZ i76FS/addon index, not the Ogre `General` group. The rows also need their materials to exist when the table is built. **Prefer the sprite-0 route.**
- Runtime writes into the table are possible (see hud_sprite_rects.cpp) but must not touch the MaterialPtr use counts. Avoid them.

### Making the material
- Stock `BZ_ASSETS/pc/materials/sprites.material` defines the base `BZSprite/AlphaHUDPixel` (pass texture_unit, `filtering none`). It also already has `material scrncut : BZSprite/AlphaHUDPixel { set_texture_alias DiffuseMap scrncut.png }`. `radarhw` is commented out (**PROVEN**, file read).
- `openshim\ui` is registered lazily, after resource groups initialise. A `.material` script dropped there is probably never parsed (INFERRED).
- Create the materials in code instead: `MaterialManager::getByName("BZSprite/AlphaHUDPixel")->clone("OpenShim/Legacy15/<name>")`, then set technique 0 / pass 0 / texture unit 0 to `<name>.png`. The PNG resolves by bare name from General.
- Use OpenShim-prefixed material and PNG names. A file named `scrncut.png` would collide with the stock `scrncut` material's texture alias.

---

## 4. BZ 1.5 layout (pixels, origin top-left)

Source: 1.5 `StatusDisplay::Render` 0x004DB0FA, `UpdateRadarData` 0x004BF791, `CockpitRadar::RenderBackdrop` 0x004BF550, `RenderMesh` 0x004BF63A, `DrawSprite` 0x004FBE30 (flag bits identical to Redux). All **PROVEN** from those decompiles.

### Status display
Let X0 = W-181 and Y0 = H-93. At 640x480: X0 = 459, Y0 = 387.

**Plates**, only if W > 400, at sprite z + 0.001:
- `status_left` top-left at (X0, Y0), flags 1.
- `status_right` at (X0 + width(status_left), Y0), which is X0 + 63, flags 1.

**Weapon rows**, i = 0..4, rowY = Y0 + 12·i:
- Black filled backing (W-117, rowY+25)-(W-16, rowY+35), only if W > 400, at z + 0.001.
- Hardpoint icon at (W-115, rowY+27), flags 5 (row-colour tint).
- Name at (W-104, rowY+26): a bitmap name sprite if the weapon class has one, else font text in the row colour.
- Row colours:

  | | Enabled and affordable | Otherwise |
  |---|---|---|
  | Selected | yellow | white |
  | Unselected | green | grey |

**Hull**:
- Title sprite `hull` at (X0+35, H-86), flags 0x20005: right-aligned at that x, tinted GetHealthColor(hullRatio).
- Bar pane x X0+5..X0+35, y top H-76 .. bottom Y0+74 = H-19.
- crop = (1-ratio)·(bottom-top+1). Pane top = top + crop.
- `hull_bar` is drawn at pane-relative (0, -crop), flags 0x200005.
- So the bar image is anchored at y = H-76, its **top part is cut away**, and it **fills bottom-up**, tinted by hull colour.

**Ammo**:
- Title sprite `ammo` at (X0+42, H-86), flags 5, colorBlue.
- Bar pane x X0+42..X0+55, same y range and crop rule with ammoRatio.
- `ammo_bar` flags 0x200001: untinted, palette colour.

**Ammo count**: `"%4d"` = ammo / selected-cost-sum at (W-116, H-86), white.

**Cost marker**, if d = ammoRatio - selectedCost/maxAmmo > 0:
- y = (H-19) - d·56.
- Three white lines: (X0+50..X0+55, y), (X0+52..X0+55, y+1), (X0+54..X0+55, y+2).

### Radar
Let S = min(H, 480).
- Radius = S·110/480.
- Centre = (S·120/480, H - S·80/480). At 640x480 that is (120, 400) with radius 110.
- Software backdrop, top-left at centre + (S·-112/480, S·-46/480):
  - W > 512: `radar6` (223x112).
  - 401..512: `radar5` (179x90).
  - Nothing at 400 or below.
  - `radar4` is not referenced by 1.5 code.
  - Table order RADAR_BACKGROUND = {radar6, radar5, radar_left, radar_right} (**PROVEN**, pointer table 0x006296D8 in the 1.5 exe).
- **Hardware (D3D) backdrop**, at sprite z + 0.015 (mesh at + 0.01). This is the one to mimic:
  - `radar_left` at (cx, cy+10), flags 0x60001: right-aligned so it ends at cx, vertically centred.
  - `radar_right` at (cx-1, cy+10), flags 0x140001: starts at cx-1, vertically centred, **U-mirrored**.
  - A Workshop copy of Redux's `spritea.st` maps both to `radarhw` at u = v = 0 (111x112 and 112x112 of 128x128). So the right half is the mirrored left half (INFERRED for stock: read from mod 3686673790's table).
  - At 640x480 the art spans about x 9..231, y 354..466.
- Compass sprites are drawn with flags 0x250001 at projected points, the same as Redux.
- 1.5 also sets render flag 0x800 (`D3IniFlags`) around the plates and backdrop. Its meaning is unknown (INFERRED: a texture filtering/blend tweak); `filtering none` in the base material probably covers it.

### Mapping to Redux scale
Redux positions everything from the bottom-right using UI scale 0x02BF041C/0x02BF0420. Draw the 1.5 offsets as `W - k·sx`, `H - k·sy`, the same approach `scrap_pilot_hud.cpp` already uses for its plates.

---

## Open items / blockers
- Whether `*.sta` enumeration sees `openshim\ui` is unproven, so use sprite id 0 plus explicit materials.
- Where the 1.5 `hull` and `ammo` title sprites live (texture and rect) was not in the brief's sprite list. Check `spritea.stb` before cutting PNGs.
- Draw-CALL collisions with the HudFade/HudPalette patches need a precedence rule.
- The radar backdrop alignment needs a live check against the Redux disc radius. Moving the projection globals (0x009173C0, 0x008E7924/28) is optional.

---

## 5. Re-implementing Render's side effects

This section supports replacing StatusDisplay Render through vtable slot 0x008882E0. The instance is the static global **0x025F5DDC**. Its constructor runs from 0x0040C0A0 → 0x005DBC90 with `mov ecx,0x025F5DDC`, and the destructor is 0x008673C0 (**PROVEN**, bytes).

### 5.1 Ammo warning edge (**PROVEN**, decompile and bytes 0x005DCB44..0x005DCB9C)
The masks are built in the weapon loop, one bit per slot i in 0..4:
- `sel` = selected mask, 0x00417F90 (carrier+0x30), and `en` = enabled mask, 0x00417FB0 (carrier+0x34). Both are 0 when the carrier (0x00417CA0) is null.
- `cost_i` = `*(int*)(w+0xB0)`, where w = 0x00417F60(slot) on the carrier. It is 0 when the carrier or w is null.
- `ammo` = 0x00417C80(player), read **once before the loop**.
- `insuff |= bit` when `ammo < cost_i`, a **signed** compare (`cmp eax,[cost]; jge skip`). It is set for **every** slot, whether or not it is enabled or selected. Empty slots have cost 0, so they never set a bit.

The latch:
- `depleted = (insuff != 0 && insuff == en)`. This is exact equality with the enabled mask, so an unaffordable slot that is *not* enabled blocks the warning.
- If `this+0x29 == 0 && depleted`, call AmmoWarning.
- Then **always** store `this+0x29 = depleted`. That write is what clears it.

### 5.2 Hull warning edge (**PROVEN**, bytes 0x005DCB9F..0x005DCC0F)
- The ratio comes from `ecx = player+0x18`, calling `[[player+0x18]+0x1C]` with **no stack args** (no push before `call eax`). The result is an x87 **ST0 float** (`fstp`).
  - player+0x18 is the GameObject's secondary base sub-object.
  - INFERRED: the slot is the health ratio (cur/max). It is the same call Simulate 0x005DBEA0 uses as the hull smoothing target, and HullWarning re-checks it.
- `low = (0.25f > ratio)` via `comiss` against the constant at 0x008A2554 (0x3E800000). A NaN gives false.
- If `this+0x28 == 0 && low`, call HullWarning.
- Then **always** store `this+0x28 = low`.
- Note the latch uses the **raw** ratio, not the smoothed +0x18 field.

### 5.3 Warning callees (**PROVEN**, bytes)
Both are **thiscall with ECX = 0x0094F4B0** (bettyVoice) and one stack arg, the player GameObject*. They end in `ret 4` (`C2 04 00`), so the callee cleans the stack.

| Callee | Call site | Push | Behaviour |
|---|---|---|---|
| 0x0047C330 AmmoWarning | `push [ebp-0x50]; mov ecx,0x0094F4B0; call` at 0x005DCB8B / 0x005DCB90 | player | Arg == player: queues voice event 6 through `this`→0x0047C540. Otherwise: event 4 if the arg's team matches. |
| 0x0047C380 HullWarning | `push [ebp-0x50]; mov ecx,0x0094F4B0; call` at 0x005DCBFC / 0x005DCC01 | player | Returns if the arg is null. If the arg is the player, it re-reads the same ratio slot and queues event 8 only if < 0.25. Otherwise it queues event 7. |

C++: `using FnBetty = void(__thiscall*)(void* betty, void* obj);` called as `fn((void*)0x0094F4B0, player)`.

### 5.4 Other side effects of Render (**PROVEN**)
- It writes the label sprite ids `this+0x10` (hull) and `this+0x1C` (ammo), and the global 0x00918364 (backplate id), every frame from the faction char 0x0047C070('a'). **Only Render reads them.**
  - Xrefs to 0x00918364: writes at 0x005DC332/0x005DC356, reads at 0x005DC757/0x005DC797/0x005DC832, all inside Render.
  - 0x00918350 is written only by Init and read only by Render.
  - The instance 0x025F5DDC has no other code xrefs. Its fields are reached only through `this` in its own vtable methods. Slots 2, 3, 4, 7 and 8 are shared generic stubs 0x004178A0 / 0x00417C60 (INFERRED to be no-ops; not decompiled).
  - **Nothing else breaks if the replacement skips these writes.**
- Transient state, all restored before return:
  - HudSpriteZ 0x00920EF4 (+0.0001 around the backplate).
  - The buffer pane `*0x00917580` +8..+0x14 (saved before the hull draw and restored twice).
  - UI scale, which is temporarily ×0.9 via 0x00689EC0 around the ammo text only when 0x00915567 is set.
- Persistent but harmless writes:
  - SetColor 0x00417990 leaves the sprite tint 0x00920EF8 at the last row/label colour.
  - The font foreground of `*0x0091552C` is left set.
- Render plays **no sounds directly**. Its only side effects are the two Betty calls; Simulate owns +0x18/+0x24.

### 5.5 1.5 weapon icons and title sprites (**PROVEN**: 1.5 exe pointer table and `stock\spritea.stb`)
1.5 `HARDPOINT_INFO` (exe 0x0062A640, stride 8, name pointer then index) holds `weapon_*`, `weapon_C`, `weapon_R`, `weapon_M`, `weapon_S`, indexed by class_id-0x46. That is the same order as Redux 0x008EA398.

INFERRED: 1.5 Render's odd symbol `RING_MAPS[4].fraction + class*2` is this table's index field rebased by -0x46.

Rects (tex, u, v, w, h) in `stock\spritea.stb`:

| Sprite | Tex | u | v | w | h |
|---|---|---|---|---|---|
| `weapon_*` | sprite_n | 121 | 0 | 7 | 7 |
| `weapon_C` | sprite_n | 121 | 8 | 7 | 7 |
| `weapon_M` | sprite_n | 121 | 16 | 7 | 7 |
| `weapon_R` | sprite_n | 121 | 24 | 7 | 7 |
| `weapon_S` | sprite_n | 121 | 32 | 7 | 7 |
| `status_left` | scrncut | 0 | 0 | 63 | 84 |
| `status_right` | scrncut | 63 | 0 | 53 | 24 |
| `hull_bar` | scrncut | 63 | 24 | 30 | 57 |
| `ammo_bar` | scrncut | 115 | 24 | 13 | 57 |

The `hull_bar` and `ammo_bar` widths match the 1.5 pane widths: 30 = X0+5..X0+35, and 13 = X0+42..X0+55.

Title sprites:
- 1.5 `GetSpriteIndex` scans **from the last record down** with `_strnicmp(...,32)`, so the highest matching index wins.
- `"hull"` resolves to record 698 **`Hull`: names_01 (72, 0, 24, 8)**. It is the only match.
- `"ammo"` matches records 673 (`Ammo`, names_00 (0, 64, 24, 8)) and 699 (`Ammo`, names_01 (96, 0, 24, 8)). **Record 699 wins.**
- So both titles are 24x8 bitmap words from `names_01`. `scrncut` does not hold them, even though scrncut.map shows baked-in "Hull"/"Ammo" pixel text. INFERRED: that baked text is part of `status_left` and the title sprites are drawn over it; check against the image.
- This assumes no later `.sta`/addon table redefines those names.

---

## 6. Target cam

### 6.1 BZ 1.5 `TargetCam::Render` 0x004DB7E6 (**PROVEN**, 1.5 decompile)
1.5 draws **no sprite art** for the target cam. Everything is flat rects plus one label.
- **3D view** (camera window, set only when it changes): x0 = 3W/4 - 10, y0 = 10, x1 = W - 10, y1 = H/4 + 11. At 640x480: (470, 10)-(630, 131). No UI scale.
- **Frame**: four solid **black** filled rects at spriteZ 249 (far back), forming a 2 px border: top (x0-2, 8)-(x1+1, 9), left (x0-2, 10)-(x0-1, y1-1), right (x1, 10)-(x1+1, y1-1), bottom (x0-2, y1)-(x1+1, y1+1), all inclusive. The view itself fills x0..x1-1, 10..y1-1, so the outer edges are 3W/4-12 and W-9.
- **Backdrop**: the view is cleared with palette colour 0xDF (the sky/fog clear) before the scene.
- **Label**: the target's bitmap name sprite at (x0+2, 11), flags 5, tinted by `GameObject::GetColor(target)`. When the object has no name sprite, font text at the same spot in the same colour. No range or health readout.
- **D3D only**: a quad of colour 0x0100FF00 (alpha 1, effectively invisible) over (x0-2, 8)-(x1+1, y1+1) at spriteZ + 0.01, built by `D3D_Color_Rectangle` 0x005460C7 (INFERRED: a depth/cover quad, not visible art).
- Friendly target (mutual `FriendP`): view from the target's eyepoint or its matrix, full terrain + entities. Otherwise a chase view from 2 x radius back, target only.

### 6.2 Redux TargetCam
- vtable 0x008884B0 (**PROVEN**, RTTI and bytes): slot 1 Init 0x005DDC20, slot 5 Simulate 0x005DDD90, slot 6 **Render 0x005DDE00**, slot pointer at **0x008884C8**. Instance **0x025F5FE0** (the enabled predicate 0x005DDDE0 does `mov ecx,0x025F5FE0`; existing row TargetCamEnabledWrapper).
- Render 0x005DDE00 (**PROVEN**, decompile and bytes), in order:
  1. Gate: `useDisplayInterface` 0x008EAAB0 (existing hud_visibility row) and this+0x1F0.
  2. Underlay id: `targetunderlay` (faction char 'a') or `stargetunderlay`, looked up **every frame** into 0x00918368.
  3. View rect, non-iPad: x0 = 3W/4 - 44, y0 = 20, x1 = W - 20, y1 = H/4 + 10, in pixels, **no UI scale**. Immediates: `sub eax,0x2C` at 0x005DDFC8 (imm byte **0x005DDFCA**), `mov [ebp-10h],0x14` at 0x005DDFCE (imm dword **0x005DDFD1**), `sub eax,0x14` at 0x005DDFDA (imm byte **0x005DDFDC**), `add eax,0x0A` at 0x005DDFEE (imm byte **0x005DDFF0**). The iPad branch (0x004344A0()==2) overwrites all four afterwards.
  4. If the rect differs from this+0x2C/0x30/0x34/0x38 (floats left/top/right/bottom), Camera_Set_Window 0x006886A0(this+0x18, x0, y0, x1, y1) at CALL **0x005DE155**. The Ogre PiP viewport is derived from that camera rect by the frame driver 0x00682540, which writes the normalised rect to 0x00920EC8 (left/W), 0x00920EB8 (top/H + const), 0x00920EC4 (width/W), 0x00920EBC (height/H) (**PROVEN**, bytes 0x00682996..0x006829CE). So moving the camera window moves the PiP (INFERRED; needs the live check).
  5. Scene: background fill 0x006869C0 over the view rect with the clear colour bytes 0x02CD9120..22 (CALL 0x005DE710), then terrain/entity submits. Matches 1.5's 0xDF clear. Keep.
  6. **Name**: localized `"names"` key from 0x004978B0, font colour from 0x00492CE0 (INFERRED: the team relation colour, 1.5 `GetColor`), drawn by 0x00689D10 at (x0 + 5·sx/2, y0 + 45·sy/2) (consts 0x008A285C = 5, 0x008A2968 = 45, /2.0 at 0x008A2750) at base z. CALL **0x005DE846**, cdecl (font, buffer, x, y, text).
  7. The 0x0100FF00 cover quad, 0x0043FB00(colour, x0-2, y0-2, x1+2, y1+2) at z + 0.01 (CALL 0x005DE887). Same as 1.5. Keep.
  8. **Underlay art**: HudSpriteSubmit at CALL **0x005DE9D2** (`E8 59 E0 0A 00`), material from 0x004D9B40, sprite 0x00918368, x = (ec8 - 0.035)·W, y = (eb8 - 0.026)·H, w = (ec4 + 0.045)·W, h = (ebc + 0.048)·H, flags 0, at base z. With 0x00915567 set it uses 0.028/0.04 instead of 0.035/0.045. This is the **only** art draw.
- Stock table rows (Workshop copy of Redux `spritea.st`, INFERRED same as stock): `targetunderlay` HUDcombi (0, 0, 590, 312), `stargetunderlay` HUDcombS, same rect.

### 6.3 Already owned by OpenShim (**PROVEN**, patches.json and src grep)
- TargetCamEnabledCall 0x00682679 (frame driver's call to 0x005DDDE0, ui_camera_fixes satellite fix).
- hud_visibility only reads 0x008EAAB0.
- Nothing else in 0x005DDE00..0x005DE9E8 and no HudFade/HudPalette row. The Render slot 0x008884C8 is free.

### 6.4 Recommended legacy hooks
- **Art**: retarget CALL 0x005DE9D2 to a cdecl hook with HudSpriteSubmit's nine arguments. Legacy on and not iPad: skip the underlay and draw the 1.5 2 px black border with HudFillRect 0x0068AF70(buffer, x0, y0, x1, y1 inclusive, 0xFF000000, mode 0) four times, taking the rect from the live camera floats at 0x025F5FE0 + 0x2C..0x38. Base z is already restored at that point. Legacy off: forward to 0x0068CA30.
  - 0x0068AF70 is (buffer, x0, y0, x1, y1, argb, mode) and fills (x0, y0)-(x1+1, y1+1) through 0x006869C0. Mode via 0x0068AC50: 2 scales alpha by A0/FF, 3 by 60/FF, 5 uses the SetColor tint 0x00920EF8, anything else passes argb through (**PROVEN**, decompile).
- **View rect** (optional, to sit where 1.5 did): byte-patch the four immediates to 0x0A, 0x0A, 0x0A, 0x0B (x0 = 3W/4-10, y0 = 10, x1 = W-10, y1 = H/4+11). Restore on toggle-off; the change check re-sets the window next frame. 1.5's rect is also unscaled pixels, so no UI-scale maths.
- **Name** (optional): retarget CALL 0x005DE846 to a wrapper that moves (x, y) to (x0 + 2·sx, y0 + 1·sy) with top alignment, matching 1.5's label inside the view's top-left. Keep the localized font text; 1.5's bitmap name sprites are per-object and not worth shipping.
- No new PNGs are needed for the target cam.

---

## 7. Command panel

### 7.1 BZ 1.5 `ControlPanel::Render` 0x004C4998 (**PROVEN**, 1.5 decompile and `bzone.exe` 1.5 data)
1.5 draws **no backdrop sprite**. Its art is flat rects, key-cap sprites and bitmap word labels.
- Layout data (static, read from the 1.5 exe):
  - `MODE_BUTTON_RECT` 0x00629900, 13 x {l, t, r, b}: left 10, right 156, 8 px tall. Tops: rows 0..9 at 26 + 11·i (26..125); row 10 (SPACE) 141, row 11 (ALT) 157, row 12 (TAB) 173.
  - `MODE_BUTTON_POS` 0x00B44428 (built by the dynamic initializer 0x005CB891): x = left + 27 = 37, y = row centre (30, 41, ..., 129, 145, 161, 177).
  - `CMD_BUTTON_POS`/`ALT_BUTTON_POS`/`CANCEL_BUTTON_POS` are pointers (0x006299D0/D8/E0) to rows 10/11/12; `CANCEL_BUTTON_RECT` (0x006299DC) points to row 12.
  - `CONTROL_PANEL_RECT` 0x00629CA4 = (10, 10, row12.right, row12.bottom) = (10, 10, 156, 181) after 0x005CBA66.
  - `TITLE_BUTTON_POS` 0x00629C9C = (10, 14).
  - Japanese builds re-space the rows from `lang.ini` MenuGap (`AdjustPositions` 0x004C3A30).
- Draws:
  - **Backdrop**, only if W > 400: black filled (8, 8)-(158, 183), ONE_THIRD_TRANSLUCENT, at spriteZ + 0.3.
  - **Selected row**: `MODE_BUTTON_RECT[menuItem]` filled **colorDkGrey**, solid, at spriteZ + 0.2.
  - **Unit gauges** (single selection): `DrawHorizontalGauge` 0x004C8FC3 health (10, 10)-(156, 13) in GetHealthColorDim (red while recently shot), ammo (10, 15)-(156, 18) colorDkBlue, at z + 0.1. Unit name white at TITLE_BUTTON_POS, centred on y 14.
  - **Title**: the `Unit Types` bitmap word (or the category name) white at TITLE_BUTTON_POS.
  - **Rows**: key cap `NUM_KEY[i]` at (pos.x - 4, pos.y), flags 0x60001 (right-aligned, v-centred, palette colour, untinted). Then the label (bitmap word sprite, flags 0x40005, tinted; or font text) at pos. Colours: itemColor white/green/red by team; unit rows yellow (selected), white (enabled), grey (unavailable); command rows red/yellow/green/grey by state.
  - **SPACE / ALT / TAB rows**: `key_SPC`, `key_ALT`, `key_TAB` at (pos.x - 4, pos.y) flags 0x60001, then the command/`Cancel` label flags 0x40005. The SPACE command also draws a line from the row to the target plus a 5x5 box, in the command colour.
- Sprite names (pointer tables, 8-byte name/index pairs): `TITLE_TEXT` 0x006299E4, `MODE_TEXT` 0x006299F0 (24), `COMMAND_TEXT` 0x00629AB0 (27), `BUILD_LABEL`/`CANCEL_LABEL`/`CMD_KEY`/`ALT_KEY`/`CANCEL_KEY` 0x00629B88..A8, `NUM_KEY` 0x00629BB0 (`key_1`..`key_9`, `key_0`), `MENU_ITEM` 0x00629C00 (stride 16).

### 7.2 Redux ControlPanel / CommandUI render 0x004A08E0 (**PROVEN**, bytes and decompile)
- vtable 0x00877E50, Render slot 6 at 0x00877E68. Layout builder 0x0049F9E0 writes row rects 0x009173E8 (13 x rect), row anchors 0x009174E8 (13 x {x, y}), key inset 0x008E7BD0 (sx·4) and the bounds rect **0x0260D748** = (10, 5, row12.right, row12.bottom) via 0x00689EE0. The 10 and 5 come from 0x008FE62C/30 (raw, unscaled).
- Init 0x004A0020 looks up `menuunderlay` → 0x0260D744 and `smenuunderlay` → 0x0260D730. Render looks up `mobileunderlay` → 0x0260D734 every frame.
- **Art draws**:
  1. **Frame**: only if W > 400 and 0x00915567 == 0, at z + 0.04. HudSpriteSubmit CALL **0x004A0CC0** (`E8 6B BD 1E 00`): material 0x004D9B40, sprite 0x009173E4 (`menuunderlay` for 'a', else `smenuunderlay`), x = bounds.left - (int)(18·sx), y = bounds.top 0x0260D74C, w = (spriteW + 110)·sx/2, h = spriteH·sy/2 (sprite w/h from 0x0068F090/0x0068F0C0). Table rect: HUDcombi/HUDcombS (0, 312, 386, 360).
  2. **Selected row highlight** at z + 0.03: HudFillRect 0x0068AF70(buffer, rect.l, rect.t, rect.r - 0x009173E0, rect.b, colorWhite 0x0091755C, mode 3) for the row in this+0x1198. CALL **0x004A0D91**. 1.5 used solid DkGrey.
  3. **Key caps**: 0x0068C560(buffer, id, anchor.x - inset, anchor.y, 0x60001, 0.0), where scale 0 means 1.0. 11 CALL sites:
     - Number rows (id `[i*8 + 0x008E7C04]`, anchors 0x009174E8): **0x004A1AFE, 0x004A39C3, 0x004A4575, 0x004A4BA4, 0x004A51A1, 0x004A5F5F, 0x004A64FC**.
     - SPACE (id 0x008E7C98, anchor via 0x008E7BF8): **0x004A205B**.
     - ALT (id 0x008E797C, anchor via 0x008E798C): **0x004A26A0**.
     - TAB (id 0x008E7A08, anchor via 0x008E7C8C): **0x004A15E4, 0x004A2920**.
     - Redux uses the **same names and rects** as 1.5 (`key_1`..`key_0`, `key_SPC`, `key_ALT`, `key_TAB`, on `sprite_n`, natural 9x9 / 23x9 / 15x9 / 15x9). Only the texture differs: Redux's `sprite_n.dds` (1024²) has bare glyphs; 1.5's `sprite_n.map` has white key caps with dark glyphs (both checked visually).
- **Not art** (leave stock): unit gauges 0x004C0000 (existing HudPaletteUnitGauge00..16), the command line and box (0x0068AF40 / 0x0068AFB0 at 0x004A1433..0x004A1562 and 0x004A2432..0x004A2560), all font text (29 0x00689D10 calls, localized), item colours (existing ControlPanelItemColorInit/TitleColorRead/ChildColorRead, same white/green/red as 1.5).

### 7.3 Already owned by OpenShim (**PROVEN**, patches.json and src grep)
- **Render slot 0x00877E68**: contextual_hud's shared command wrapper (HudFadeCommandRender/HudFadeCommandRenderSlot). It runs fade plus registered before/after scopes (`RegisterCommandPanelRenderScope`), and stands down when EXU claims the commands group (`ExternallyOwned(Group::Commands)`). **Do not take the slot.**
- Inside 0x004A08E0: unit gauges (HudPalette), label localize calls (0x004A207C, 0x004A26C1, 0x004A521D, 0x004A57AB, 0x004A6976), broadcast/select calls (0x004A1F7A, 0x004A1FB0, 0x004A1FD7, 0x004A25DB, 0x004A2611, 0x004A2638, 0x004A3679, 0x004A4A64, 0x004A50A5, 0x004A511D, 0x004A2E26, 0x004A637B), group key loop 0x004A1D03, nav loop 0x004A465A/0x004A49BE, colour thunks 0x004A16CD/0x004A1742/0x004A1A4E, scrap-cost format 0x004A52D1.
- Read-only users: scrap_pilot_hud (frame right edge from 0x009173E4/0x0260D748, row rects), producer_rally_points (key inset, anchors), bz2_control_scheme (draws its own F-key caps as a white fill plus black text after Render).
- **Free**: 0x004A0CC0, 0x004A0D91 and all 11 key-cap sites. No row names them.

### 7.4 Minimal legacy hook set
1. **Frame** CALL 0x004A0CC0 → hook(HudSpriteSubmit args). Legacy on: draw the 1.5 backdrop as HudFillRect(buffer, b.l - 2·sx, b.t - 2·sy, b.r + 2·sx, b.b + 2·sy, 0x55000000, 0) from the bounds rect 0x0260D748, at the same z (+0.04 is already set). The ARGB is INFERRED from ONE_THIRD_TRANSLUCENT. 1.5's top was 10; Redux's bounds.top is 5, so either accept 5 or use row 0 top - 16·sy. Legacy off: forward.
   - **scrap_pilot_hud measures the stock frame width** from 0x009173E4's sprite record. In legacy mode its "frame right" is wrong: it should use bounds.right + 2·sx (or the row rect, which it already falls back to).
2. **Highlight** CALL 0x004A0D91 → hook(HudFillRect args): replace colour/mode with solid dark grey (INFERRED 0xFF404040, mode 0; 1.5 colorDkGrey). Optional.
3. **Key caps**, 11 CALL sites → one hook with 0x0068C560's six cdecl args. If `id` is one of the 13 Redux key ids (read once from 0x008E7C04 stride 8, 0x008E7C98, 0x008E797C, 0x008E7A08 after Init), draw the matching 1.5 PNG with HudSpriteSubmit(buffer, "<material>", 0, x, y, w·sx, h·sy, flags, 0). The flags 0x60001 already right-align and v-centre. Use mode 5 with SetColor 0xFFFFFFFF and restore 0x00920EF8 afterwards; sprite 0's palette colour is unproven. Unknown ids forward to 0x0068C560.
- All three are reached only while 0x004A08E0 runs, inside contextual_hud's fade scope. INFERRED: the fade applies to them like the stock draws, since it scopes the whole render.
- Skip the touch/alt layout (0x00915567 set): it draws no frame, and contextual_hud also leaves it alone.
- Bitmap word labels (`Unit Types`, `Offense`, `Go To`...) are **not recommended**. Redux's labels are localized font text and per-object names come from ODF keys. The 1.5 rects are in 7.5 in case they are wanted later.

### 7.5 1.5 sprites to ship (**PROVEN**, `stock\spritea.stb`, last match wins)
Command panel key caps, all on `sprite_n` (128x128). Ship unsmoothed (crisp glyphs), like the weapon icons:

| Sprite | u | v | w | h |
|---|---|---|---|---|
| `key_ALT` | 0 | 0 | 15 | 9 |
| `key_SPC` | 38 | 0 | 23 | 9 |
| `key_TAB` | 62 | 0 | 15 | 9 |
| `key_0` | 0 | 10 | 9 | 9 |
| `key_1`..`key_9` | 10·n | 10 | 9 | 9 |

`key_SHF` (16, 0, 21, 9) is not drawn by the 1.5 panel. The target cam needs no sprites.

Optional labels, 24..77 x 8, all on names_02/names_03:
- `Unit Types` names_03 (0, 8, 54, 8), `Cancel` names_03 (88, 0, 36, 8).
- `Offense` names_03 (54, 8, 42, 8), `Defense` names_03 (0, 16, 42, 8), `Utility` names_03 (42, 16, 34, 8), `Nav Beacons` names_03 (0, 24, 64, 8).
- `Go To` names_02 (0, 88, 28, 8), `Attack` names_02 (28, 88, 36, 8), `Back` names_02 (0, 80, 24, 8).
