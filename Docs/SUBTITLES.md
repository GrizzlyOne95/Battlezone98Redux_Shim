# Subtitles for mission voice lines

Opt-in, visual-only. While a mission's voice line plays, its text is shown at
the bottom centre of the HUD. Stock Redux has no subtitles: it ships no text
for its voice files and has no draw path for one (Issue #1475).

OpenShim Options → Audio:

| Row | INI (`[Display]`) | Values | Default |
|---|---|---|---|
| **Subtitles** | `Subtitles` | On / Off | `0` (Off) |
| **Subtitle Size** | `SubtitleSize` | `Normal`, `Large` (1.5x), `Extra Large` (2x), or a number from 0.85 to 2.00 | `Normal` |
| **Subtitle Background** | `SubtitleBackground` | On / Off | `1` (On) |
| (ini only) | `SubtitleOpacity` | 0-100, how solid the panel is | `65` |

All apply live. Reset to Stock writes `Subtitles = 0` and keeps the rest.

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

1. **`<stem>_<language>.txt`**, when the game does not run in English: `_fr`,
   `_de`, `_es`, `_it`, `_pt` or `_ru` (`misn0101_fr.txt`). Saved in the game
   font's code page: Windows-1251 for Russian, Windows-1252 for the rest. The game's file names
   stop at 15 characters, so the voice file's own name must be 8 or shorter. The
   stock dubs cover about 500 of the 778 built-in lines; no translations ship
   yet, so those players see the English text.
2. **`<stem>.txt` through the game's file system.** A mission or mod can ship
   `myline01.txt` beside `myline01.wav`. Used in every language. Plain text, up to 16 KB read, up to 1,023
   characters shown. Line breaks become spaces. The game's HUD font is a
   single-byte font: typographic quotes, dashes and ellipses in UTF-8 are
   mapped to ASCII, other multi-byte text is passed through as its bytes and
   will not render as intended. Short letter-only tags such as `<kbd>` are
   dropped.
3. **The built-in table**, `resources/subtitles/stock_voice_lines.txt`, embedded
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
  pages are squeezed in proportion if the clip is too short for that). The last
  page stays until the voice line ends.
- The clip's length is read from the WAV file the game plays, so dubs and
  replaced files page correctly. If it cannot be read, the built-in table's
  length is used, then 18 characters a second.
- Page time does not advance while the pause menu is open.
- The panel's bottom edge sits at 95.5% of the view height, the same place as
  Campaign Reimagined's own subtitles. It can cross the radar and the hull bar,
  so the panel, its thin frame and the text are drawn in front of the stock HUD.
- The size setting multiplies the HUD text size for the subtitle's own measure
  and draw calls and puts it back.
- Hidden with the rest of the shim's HUD overlays by Hide HUD, and wherever the
  game does not draw the cockpit gauges (see Limits).

## How it works

Nothing in the audio path is hooked. The drawing uses one redirected call in the
HUD pass, installed the first time subtitles are turned on.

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
build), `AudioMessageManager`, `UiFontCharSizeX`, `UiFontCharSizeY`,
`HudElementListCall`, `HudElementListDraw`, plus the shared HUD gauge overlay
rows. If any of these does not bind, the option stays inactive and the log says
which row. `GameLanguageGet` is optional; without it the language is English.

The text is drawn right after the game's own HUD elements
(`HudGaugeOverlay::SetTopPainter`), so it lands on top of them. Depth cannot do
that job: HUD sprites at one depth are drawn in call order, the stock gauges
already sit at the camera's near plane, and glyphs nearer than that are clipped
away. The shared gauge slot (`Slot::Subtitles`) only records the HUD's text size
and sprite depth, because other elements change both before the line is drawn.
The painter allocates nothing; the wrap is recomputed only when the line, the
view width or the text size changes.

Rules that do not depend on the game (name parsing, text clean-up, table
format, wrap, paging, box placement) live in `include/subtitles_policy.h` and
are covered by `tests/subtitles_policy_tests.cpp`, which also parses the
shipped table and wraps every line of it.

## Seen in game, and limits

Checked live on GOG 2.2.301 (DX11, 2026-12-16) at 1024x768, 1600x900 and
2560x1440: position, all three sizes, text over the radar and hull bar, paging,
an early stop, a custom text file, and a line spoken as a mission opens in a cutscene.

- **Not checked:** DX9, Steam, a game running in another language, a HUD Size
  other than the 2x those runs used.
- The hull and ammo bars stay bright behind the panel where it crosses them.
- **Mod voice files that reuse a stock name** with different content get the
  stock text unless the mod ships its own `.txt`.
- **Multiplayer.** Not gated to single player; voice lines in multiplayer
  missions are untested.
- **English only** for the built-in table. Translations go in as `.txt` files.
