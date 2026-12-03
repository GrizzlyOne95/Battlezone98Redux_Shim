# Campaign reset (stock campaigns)

Issue #1061. A finished stock campaign keeps its campaign screen on the last
mission, and the earlier missions can be replayed only from the Archive, which
skips the briefing screen and its narration. Players used to fix this by
hand-editing `cpProgress.def`. OpenShim adds a **RESET PROGRESS** button to
the five stock campaign screens. It opens a confirmation screen, and
confirming rewinds that campaign through the game's own progress table and
writer.

Kill switch: `OPENSHIM_DISABLE_CAMPAIGN_RESET=1` (read each time a campaign
screen is built). No ini key and no Options row. The button changes nothing
until the player confirms.

Code: `src/patches/campaign_reset.cpp`; rules in
`include/campaign_reset_policy.h` (ctest `campaign_reset_policy_tests`).

## Where the button sits

Single Player > Stars and Stripes (or Red Brigade, Training, Black Dogs, Red
Odyssey) opens that campaign's `cUI_Mission` screen. The button sits at
**bottom centre**, design rect `535.5, 1012, 369x68`, with the stock
`tomnoff/tomnon/tomnclk` skin (`kResetButtonRect`).

Stock layout of that screen (ctor 0x0078F030, PC branch; args read from the
pushes before each button ctor call):

| Widget | Rect / flags |
| --- | --- |
| Back | 0,0 342x77, flags 0x20 (top left; only when there is history) |
| Options | 0,1003 342x77, flags 0x24 (bottom left) |
| Launch | 0,0 342x77, flags 0xA2 (top right) |
| Archive | 0,1003 342x77, flags 0xA6 (bottom right; only once furthest > 0, always on Training) |
| MainMenu | 0,0 369x68, flags 0x60 (top centre) |
| Title text | 904,85 416x100 |
| Mission text | 904,119 416x837 (ends y 956) |
| Planet text | 117,675 634x225 (ends y 900) |
| movie | 100,95 700x515 |

The bottom centre is the one free slot, and the button mirrors MainMenu there.
It is built only when the campaign has progress (`current > 0` or
`furthest > 0`), and never on custom campaigns (screen 0x25).

## Confirmation screen

OpenShim shell screen `kCampaignResetScreenId` (`kCustomScreenIdBase + 8`).
Back, Esc and CANCEL return to the campaign screen without changing anything.

- **RESTART CAMPAIGN** (only when `current > 0`): `current = 0`,
  `furthest = max(furthest, current)`. The screen opens on mission 1 with
  its briefing and narration, and the Archive keeps every mission reached.
- **ERASE PROGRESS**: `current = 0`, `furthest = 0`, as on a new
  profile. The Archive button goes away until a mission is won (stock
  `FUN_004895D0`), except on Training, which always shows it.

After either choice the record is saved and the shell goes Back. The factory
rebuilds the campaign screen from the table, so it opens on mission 1.

Side effect: Single Player shows its training prompt (stock first-run
screen) when every campaign has no progress and Training is at or below 3
(`FUN_004894F0`). Erasing everything therefore brings that prompt back, as
on a new profile.

Saved games are not touched.

## RE facts (GOG 2.2.301)

- Single Player buttons: `USAMission_SinglePlayer` -> 0x07,
  `USSRMission_SinglePlayer` -> 0x08, `trainingMission_SinglePlayer` -> 0x09,
  `BDMission_SinglePlayer` -> 0x21, `CHMission_SinglePlayer` -> 0x22
  (callbacks 0x007BED30/90/F0/40/C0 -> 0x007BEF10/50/90/30/70).
- Factory 0x007C7AD0 builds `cUI_Mission` for those ids with the keys
  `usa` (0x0094FFE0), `ussr` (0x0094FEA8), `training` (0x0094FEF8),
  `blackdogs` (0x0094FE78), `chinese` (0x0094FE90); the static initializers
  at 0x00404903..0x004049C3 assign the literals. Archives: 0x18/0x1A/0x19/
  0x23/0x24 (FUN_00489390). 0x22 is Red Odyssey, not Red Brigade (an older
  note had it wrong).
- `cUI_Mission` copies the key to +0x144 (0x0078F120); Archive and Launch
  read it there.
- Progress table: `std::map<std::string, {int current; int furthest}>` at
  0x0094FFD8. `operator[]` 0x0048A3B0 is thiscall(map, const std::string*),
  RET 4, and returns node + 0x18.
- Writer 0x00487F30, cdecl void: clamps records (0x004879F0), writes
  `current`/`furthest` per key, and saves to the path in the std::string at
  0x0095001C (save dir + `cpProgress.def`, 0x00482E65). Stock progression
  FUN_004897D0 ends with it (0x00489B53).
- On a win, FUN_004897D0 keeps `current` at the last mission once the
  campaign is done and sets `furthest` to the mission count. That is why a
  finished campaign never offers mission 1 again (cpProgress.def shows, for
  example, `[usa] current = 16 furthest = 17`).

Rows (`scripts/patches.json` engine_addresses): `CampaignProgressEntry`,
`CampaignProgressSave` (16-byte guards), `CampaignProgressMap` (data;
checked against `mov ecx, imm32` at 0x00487F7C at bind), and
`CampaignKeyUsa/Ussr/Training/BlackDogs/Chinese` (data; their text is read
before every use).

## Log

`[CAMPRESET]` lines: installed or why not, button added (key, current,
furthest), confirmation opened, and `<key> restart|erase: current a -> b,
furthest c -> d; cpProgress.def saved`, or the failure.

## Live checklist

UNVERIFIED: none of this has run yet.

1. Fresh profile: no button on any campaign screen.
2. Finished Stars and Stripes (`[usa] current = 16 furthest = 17`): the
   button shows at bottom centre, clear of Options, Archive and the Mission
   text, at 16:9, 4:3 and a wide window.
3. Click it: the confirmation shows the campaign name, "mission 17" and all
   three choices. Esc, Back and CANCEL each return with nothing changed
   (compare cpProgress.def).
4. RESTART CAMPAIGN: back on the campaign screen showing mission 1 with its
   briefing and narration; cpProgress.def has `current = 0 furthest = 17`;
   the Archive still lists every mission. Launch plays mission 1. On a win,
   mission 2 is offered and furthest stays 17.
5. ERASE PROGRESS on another campaign: mission 1, no Archive button,
   `current = 0 furthest = 0`.
6. Repeat 2-5 for Red Brigade, Black Dogs, Red Odyssey and Training; other
   campaigns' records are unchanged.
7. Restart the game: the reset survives (file written).
8. Steam with Cloud on: the reset survives a restart (the game's own writer
   is used, so Cloud should sync it).
9. Custom campaign (Campaign Reimagined) screen: no button.
10. `OPENSHIM_DISABLE_CAMPAIGN_RESET=1`: no button.
