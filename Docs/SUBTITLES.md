# Subtitles for mission voice lines

Opt-in, visual-only. While a mission's voice line plays, its text is shown at
the bottom centre of the HUD. Stock Redux has no subtitles: it ships no text
for its voice files and has no draw path for one (Issue #1475).

OpenShim Options → Audio:

| Row | INI (`[Display]`) | Values | Default |
|---|---|---|---|
| **Subtitles** | `Subtitles` | On / Off | `0` (Off) |
| **Subtitle Size** | `SubtitleSize` | `Normal`, `Large` | `Normal` |
| **Subtitle Background** | `SubtitleBackground` | On / Off | `1` (On) |

All three apply live. Reset to Stock writes `Subtitles = 0` and keeps the other
two.

## What gets a subtitle

Every sound a mission starts through the game's audio message queue: the
`AudioMessage()` call of stock missions, DLL missions and Lua missions alike.
That covers briefing chatter, orders, warnings and the training narrator.

Not covered: unit acknowledgements ("Yes sir"), the cockpit computer and other
sounds that do not go through that queue. Movies are not covered either.

A line is shown from the frame the game starts it to the frame the game
reports it finished or stopped, so a line a mission cuts short with
`StopAudioMessage()` leaves the screen with it.

## Where the text comes from

By the voice file's name without folder or extension (`misn0101.wav` →
`misn0101`), first match wins:

1. **`<stem>.txt` through the game's file system.** A mission or mod can ship
   `myline01.txt` beside `myline01.wav`; a translation of a stock line is a
   `misn0101.txt` in `addon\`. Plain text, up to 16 KB read, up to 1,023
   characters shown. Line breaks become spaces. The game's HUD font is a
   single-byte font: typographic quotes, dashes and ellipses in UTF-8 are
   mapped to ASCII, other multi-byte text is passed through as its bytes and
   will not render as intended. Short letter-only tags such as `<kbd>` are
   dropped.
2. **The built-in table**, `resources/subtitles/stock_voice_lines.txt`, embedded
   in `openshim.dll`: 778 English lines for the stock NSDF, CCA and Black Dog
   campaigns, the training missions and the intro, with each clip's length.
   The text is GoombaBZ's transcription of the stock voice files, the same
   source the Database screen content already quotes. The table is generated;
   do not edit it by hand:

   ```
   python3 scripts/sync_subtitle_transcripts.py --source <campaigns.csv>
   python3 scripts/sync_subtitle_transcripts.py --check
   ```

   `--check` runs in the host test suite (`subtitle_transcripts_check`).

A voice file with no text from either source shows nothing. The first twelve
lines of a mission are named in `openshim.log` (`showing <stem>` or
`no subtitle text for <stem>`), which is the quickest way for a mod author to
see which files still need a `.txt`.

Speaker names are not shown: about four in ten lines of the source have none.

## Missions that draw their own subtitles

Campaign Reimagined draws subtitles from Lua with its own overlay and reads its
clip lengths from a `durations.csv` it loads by bare name. When the first voice
line of a mission starts, the shim asks the game's file system whether
`durations.csv` exists. If it does, the shim shows nothing for that mission and
logs one line saying so. The check is repeated for each mission.

A mod that draws its own subtitles some other way has no such marker, and its
players would see both; they should leave this option off for that mod.

## Layout

- Up to two lines at a time, centred, wrapped at 56% of the view width (at
  least 240 px), measured with the game's own text measure at the current HUD
  scale.
- A longer line is split into pages of two lines. Each page's time on screen is
  its share of the clip's length by character count, with a 1.5 s floor (the
  pages are squeezed in proportion if the clip is too short for that). The last page
  stays until the voice line ends. A `.txt` for a voice file that is not in the
  built-in table has no clip length, so its pages turn at 18 characters a
  second.
- Page time does not advance while the pause menu is open.
- The panel's bottom edge sits at 86% of the view height.
- **Large** multiplies the HUD text size by 1.5 for the subtitle's own measure
  and draw calls and puts it back.
- Hidden with the rest of the shim's HUD overlays by Hide HUD, and wherever the
  game does not draw the cockpit gauges (see Limits).

## How it works

No hook is installed and no game memory is written apart from the text-size
change described above.

The game keeps one audio message manager object. `AudioMessage`,
`IsAudioMessageDone`, `StopAudioMessage` and `IsAudioMessagePlaying` each load
its address and call a member; its update starts the next queued file when
nothing is playing. Each frame the shim reads three fields of that object under
structured exception handling: whether a message is playing, the id of the
playing message, and its file name. A new id starts a subtitle; "not playing"
clears it. A faulting read turns subtitles off for the rest of the run and logs
once.

Engine rows (`scripts/patches.json`): `AudioMessageIsPlaying` (bound only so its
guard bytes, which contain the manager's address, prove that address on this
build), `AudioMessageManager`, `UiFontCharSizeX`, `UiFontCharSizeY`, plus the
shared HUD gauge overlay rows. If any row does not bind, the option stays
inactive and the log says which row.

The text is drawn by the shared HUD gauge overlay (`Slot::Subtitles`), with the
same panel-and-text call the kill ticker and the FPS overlay use. The painter
allocates nothing; the wrap is recomputed only when the line, the view width or
the size changes.

Rules that do not depend on the game (name parsing, text clean-up, table
format, wrap, paging, box placement) live in `include/subtitles_policy.h` and
are covered by `tests/subtitles_policy_tests.cpp`, which also parses the
shipped table and wraps every line of it.

## Limits and what is not yet seen in game

Offsets and addresses were read from the GOG 2.2.301 executable. Nothing here
has been run in the game yet.

- **Cutscenes.** The overlay paints when the game draws the cockpit gauges. If
  the game skips that draw during a cinematic camera, lines spoken there get no
  subtitle. Not checked.
- **Placement.** 86% of the view height was chosen from the HUD layout notes,
  not from a screenshot. It may sit over a stock element at some resolutions or
  HUD scales.
- **Large.** The HUD text draw is known to leave the size floats alone during
  its measure and draw; that the larger size renders cleanly is not confirmed.
- **Mod voice files that reuse a stock name** with different content get the
  stock text unless the mod ships its own `.txt`.
- **Multiplayer.** Not gated to single player; voice lines in multiplayer
  missions are untested.
- **English only** for the built-in table. Translations go in as `.txt` files.
