# Menu text size and menu narration

Two opt-in accessibility options for the OpenShim Options screens (issue
#1480). Both are off by default and change nothing until turned on.

| Option | Where | INI | Default |
|---|---|---|---|
| **Menu Text Size** (Normal / Large / Extra Large) | OpenShim Options → HUD | `[Display] MenuTextSize` | `Normal` |
| **Menu Narration** (On / Off) | OpenShim Options → Audio | `[General] MenuNarration` | `0` |

Reset to Stock writes `Normal` and `0`.

## Scope

Both cover the **OpenShim Options hub and its category pages** only.

Not covered, and still open on issue #1480:

- **Mission text** (messages, objectives, HUD). The stock game already scales
  it with its own HUD scale setting: `FUN_0049F9E0` sets the global character
  size from that setting when it is non-zero, and otherwise from the
  resolution. Menu Text Size does not touch that global, so the two never
  fight. A second multiplier on top of it would change every HUD panel's
  layout and wants its own design and live test.
- **Key Bindings, Database, Menu Colors, Bans, the lobby screens and the stock
  shell screens.** Their layouts are built for stock-size text and each needs
  its own fit pass. They are neither enlarged nor read aloud.

## Menu Text Size

| Value | Scale |
|---|---|
| Normal | 1.00 |
| Large | 1.15 |
| Extra Large | 1.30 |

The rules live in `include/ui_text_size_policy.h` (host tests:
`tests/ui_text_size_policy_tests.cpp`).

- **Row names** and the note line take the selected scale. A name that would
  not fit its well at that scale is drawn at the largest scale that does fit,
  down to 0.7 of stock; only a name too wide even then is ellipsized.
- **Value buttons** and **hub tiles** raise their caption scale by the same
  factor and shrink to fit the button as they already did.
- **Description boxes** use taller lines with a larger pitch: the category box
  holds 5 lines at Normal and 4 at Large and Extra Large; the hub box holds 2,
  3 and 2. A description that would be cut at the selected size is shown one
  size smaller instead, down to Normal, so no text is lost to the option.
- The "Click for ..." hint is dropped before it is allowed to cut a
  description or push it down a size.

Applying: row names and values change the moment the row is clicked. Hub
tiles follow the next time the hub is opened. A description box follows at
once on a page that was opened with a larger size selected; on a page opened
at Normal it follows the next time the page is opened, because the larger
line labels are only built then. At Normal no extra label is built and the
engine's text scale call is neither bound nor called.

Engine use: one call, `cUI_Text::SetScale` (`UiTextSetScale` in
`scripts/patches.json`, GOG 2.2.301), the same routine the stock button
caption scale forwards to. It is bound on first need and fails closed: on a
build whose bytes differ, the option stays at Normal, the log says so once
(`UiTextSetScale does not bind`) and the row's result line reads "saved;
runtime apply failed".

## Menu Narration

Speaks through the Windows speech voice (SAPI `ISpVoice`), on a worker thread
that is created the first time something is spoken. What is said is decided in
`include/menu_narration_policy.h` (host tests:
`tests/menu_narration_policy_tests.cpp`); `src/patches/menu_narration.cpp` is
only the voice.

Spoken:

- the page name when the hub or a category page opens;
- on the hub, the tile under the pointer: its name and its blurb;
- on a page, the row under the pointer: its name, its current value and its
  description;
- after a click, the result line (for example "Radar Size, Large (applied)").

Controller D-pad focus moves the pointer onto the focused widget, so stepping
with the D-pad is read the same way as hovering.

Behaviour:

- A phrase is spoken once per focus; staying on a row does not repeat it.
- The voice waits about 160 ms for the focus to settle, so sweeping across
  rows reads only the row the pointer stops on, and a new phrase cuts off the
  one in progress.
- Leaving the Options screens stops the voice. Quitting the game waits for
  the voice thread to finish before the plugin unloads.
- Text is capped at 600 characters per phrase. Markup that reads badly aloud
  (`*`, `=`, slashes between words) is dropped or turned into a pause.
- The voice uses the Windows default voice and its language. Options text in a
  language the installed voice cannot pronounce will sound wrong; that is a
  property of the voice.
- Where Windows has no speech voice (some Wine/Proton setups), the option
  stays silent and `openshim.log` carries one `[NARRATION]` line saying so.
  Nothing else changes.

## Live checklist

Run 2026-12-16 (GOG, DX11, 1600x900, background): steps 2-4, 6 and 8 pass, 9 partly.
Run 2026-12-21 (v1.0.0.96): steps 11-14 and 16-18 pass.
4:3, controller, 19 and Wine/Proton are open. Preconditions: GOG 2.2.301, this build deployed, both
keys at their defaults.

Defaults

1. Open OpenShim Options, then HUD and Audio. Every page looks as it does on
   `main`. The log has no `[NARRATION]` line and no `UiTextSetScale` line.
2. HUD shows **Menu Text Size** (15 rows on the page) and Audio shows **Menu
   Narration** (7 rows).

Menu Text Size

3. On HUD, click Menu Text Size to Large. Row names and values on the page
   grow at once. No name overlaps its value button or the row below.
4. Go back to the hub and reopen HUD. Hub tile captions are larger and stay
   inside their tiles. The description box shows larger lines that stay above
   the note line and inside the box.
5. Hover rows with long descriptions (for example on Video, Fixes and
   Network). Each description is complete: either at the larger size, or one
   size smaller, never cut with "..." where Normal shows it whole.
6. Repeat 3 to 5 at Extra Large. Check the fullest pages (Lighting, HUD).
7. Check a 4:3 and a 16:9 resolution.
8. Set it back to Normal on the page: names and values return to stock size at
   once; after reopening the page everything matches `main`.
9. Open Key Bindings, Database and Menu Colors at Extra Large: unchanged from
   `main`.
10. Start a mission at Extra Large: mission text and HUD are unchanged.

Menu Narration

11. On Audio, turn Menu Narration On. The result line is spoken. The log shows
    `[NARRATION] MenuNarration on` and `speech voice ready`.
12. Hover rows: each is read once with name, value and description. Sweep
    quickly across several rows: only the last one is read.
13. Click a row: the result line is read, then the row again on the next
    hover with its new value.
14. Go back to the hub: "OpenShim Options" is read, and each tile on hover.
15. With a controller, step through rows with the D-pad: each focused row is
    read.
16. Leave Options while a long description is being read: the voice stops.
17. Quit the game while it is speaking: the game closes normally.
18. Turn it Off: silence, and no further speech on hover.
19. Music and unit voices keep playing while the narrator speaks; no stutter
    when a phrase starts.
20. If available, a Proton or Wine install with no speech voice: the option
    turns On, nothing is spoken, one `[NARRATION]` warning is logged, the menu
    behaves normally.
