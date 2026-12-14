# Controller support

Opt-in XInput gamepad support for the released GOG 2.2.301 game. Two switches
turn it on, both `[General]`, both off by default and both on OpenShim
Options -> Controller:

| Key | Menu row | What it does |
| --- | --- | --- |
| `ControllerUi` | (ini only) | Gamepad navigation of the shell, pause, lobby and OpenShim menus (#1229). |
| `ControllerMission` | Controller Mission | Drive and fight in a mission with the gamepad (phase 2). |

The pad is turned into the keyboard and mouse input your key binds already
answer to, so it follows `input.map` (or `input_bz2.map` with
`Bz2ControlScheme`). If Steam Input also maps the pad to keyboard/mouse, every
input fires twice; remove that mapping.

Everything below needs `ControllerMission = 1`, is off or neutral by default
and applies live (the settings are re-read twice a second).

## In-mission extras (#1476)

| Key | Default | Menu row | Menu choices | INI range |
| --- | --- | --- | --- | --- |
| `ControllerLayout` | `default` | Controller Layout | Default / Southpaw / Bumper Jumper | `default`, `southpaw`, `bumperjumper` |
| `ControllerButtons` | empty | (ini only) | | `input:action` list, see below |
| `ControllerLookSensitivity` | 100 | Controller Look Sensitivity | 25% to 300% | 10-400 percent |
| `ControllerInvertLook` | 0 | Controller Invert Look | Off / On | boolean |
| `ControllerVibration` | 0 | Controller Vibration | Off / Light / Medium / Strong | 0-100 percent (40 / 70 / 100 from the menu) |
| `ControllerMissionHints` | 0 | Controller Hints | Off / On | boolean |

Reset to Stock returns the five menu rows to the defaults above. It leaves
`ControllerButtons` as it is, like every other ini-only key.

### Layouts

The left stick drives (throttle and strafe, turbo at full forward) and the
right stick aims. Buttons:

| Input | Default | Southpaw | Bumper Jumper |
| --- | --- | --- | --- |
| Drive stick | left | right | left |
| Aim stick | right | left | right |
| A | Jump | Jump | Zoom out |
| B | Deploy | Deploy | Deploy |
| X | Special | Special | Special |
| Y | Link | Link | Link |
| LB | Zoom out | Zoom out | Jump |
| RB | Zoom in | Zoom in | Zoom in |
| LT | Next weapon | Next weapon | Next weapon |
| RT | Fire | Fire | Fire |
| D-pad up | Target | Target | Target |
| D-pad down | Beacon | Beacon | Beacon |
| D-pad left / right | Track left / right | same | same |
| Start | Pause | Pause | Pause |
| View (Back) | Center view | Center view | Center view |
| L3 | Cloak | Zoom reset | Cloak |
| R3 | Zoom reset | Cloak | Zoom reset |

Default is the mapping Controller Mission shipped with, unchanged.

### Changing single buttons

`ControllerButtons` lays changes on top of the chosen layout:

```ini
ControllerButtons = x:deploy, y:weapon, dpadup:beacon, l3:none
```

- Inputs: `a b x y lb rb lt rt up down left right start view l3 r3`
  (`back`, `select`, `dpadup`..`dpadright`, `ls`, `rs` are also accepted).
- Actions: `none fire weapon jump deploy zoomin zoomout trackleft trackright
  special link cloak center target beacon zoomreset pause`.
- Entries are separated by commas or semicolons; case, spaces, `-` and `_`
  do not matter. An entry that does not parse is skipped and the count is
  logged as a warning; the rest still apply.
- Any action may sit on any button, the triggers included. Fire, weapon,
  jump, deploy, the zooms and the track turns are held while the button is
  held; the others fire once per press.
- The sticks themselves are not remappable beyond the Southpaw swap.

The active settings are written to `openshim.log` as `[UiController] mission
layout=N overrides=N rejected=N look=N% invert=N hints=N vibration=N` whenever
they change (layout 0 = Default, 1 = Southpaw, 2 = Bumper Jumper). The line is
a warning when `rejected` is not 0.

### Look sensitivity and invert

`ControllerLookSensitivity` multiplies the aim-stick speed (100 = the speed
Controller Mission shipped with). The stick is sent to the game as mouse
movement, so the game's own mouse sensitivity still applies on top.

`ControllerInvertLook = 1` flips the aim stick's vertical axis for the gamepad
only. The game's own Reverse Mouse option acts on all mouse movement and so
flips the stick as well; turning both on cancels out for the stick.

### Vibration

`ControllerVibration` is a strength percent. While you are in a craft:

- a hit rumbles both motors, scaled by the share of hull lost (a hit worth a
  fifth of the hull or more is full strength), for 0.12 to 0.4 seconds; a
  stream of very light hits adds up to a pulse each time it passes 0.2% of
  the hull;
- firing gives a light, short pulse on the right motor each time ammo is
  spent within 0.3 seconds of a fire or weapon input.

It reads the local craft's hull and ammo each frame through the same verified
accessors the HUD fading uses and writes nothing to the game. Nothing is sent
to other players, so it is safe in multiplayer. If those accessors cannot be
bound (an unknown game build) vibration stays off and `openshim.log` says
`[UiController] vibration unavailable on this build` once. Changing craft, hopping out or being repaired never rumbles.

The motors are switched off when the mission context ends (pause, menus,
alt-tab, controller unplugged, mission end, shutdown). A 250 ms watchdog
switches them off if the game stops drawing frames in the middle of a pulse.

### Hints

With `ControllerMissionHints = 1` the buttons of the active layout are shown
as HUD notice lines (three short pages, four seconds each) for twelve seconds
when a mission starts. Hold View (Back) for 0.6 seconds to show them until
you hold it again. A short press of View still does its mapped action. If
`ControllerButtons` puts a held action on View (`view:fire`), the hold no
longer toggles the lines. The lines are English only, like the menu legend.

The lines use the same single HUD notice slot as "Game autosaved." and
"Game quicksaved.", so while they are up they take that notice's place.

## Not included

- Trigger-effect and gyro features of specific pads; XInput exposes two
  rumble motors only.
- Stick curve or deadzone per stick in mission (`ControllerUiDeadzone` is
  shared).
- Button glyph art; the hints are text.
- Rebinding from inside the Options screen; single-button changes are ini
  only for now.

## Tests

`tests/mission_controller_policy_tests.cpp` covers the layouts, the override
parser, sensitivity, invert, the View hold and the hint lines.
`tests/controller_rumble_policy_tests.cpp` covers the hit and shot pulses,
their fade, craft changes and turning vibration off mid-pulse. Both are
engine-free and run in the CMake suite.

## Live checklist

Needs an XInput gamepad, `ControllerMission = 1`, single player unless noted.
Steam Input must not also map the pad to keyboard/mouse.

1. All new rows at their defaults: the pad behaves exactly as before (same
   buttons, same stick speed, no rumble, no hint lines).
2. Options -> Controller shows nine rows; the five new ones read Default,
   100%, Off, Off, Off. Each description fits its box.
3. Controller Look Sensitivity 50% then 200%: the aim stick is clearly slower,
   then faster; the mouse is unchanged. The change takes effect without a
   restart.
4. Controller Invert Look On: stick up looks down. Then also turn on the
   game's Reverse Mouse: the stick is back to normal and the mouse is
   inverted (confirms the documented interaction).
5. Controller Layout Southpaw: right stick drives, left stick aims, L3 zoom
   reset, R3 cloak. Bumper Jumper: LB jumps, A zooms out.
6. `ControllerButtons = x:deploy, y:weapon`: X deploys, Y cycles weapons while
   held, and `openshim.log` has a `[UiController] mission layout=0 overrides=2
   rejected=0` line. Add a bad entry (`q:fire`): the line becomes a warning
   with `rejected=1` and the other two still apply.
7. Controller Hints On, start a mission: three hint pages appear for about
   twelve seconds and match the active layout. Hold View: they come back and
   stay; hold again: they go. A short View press still centres the view.
   Autosave while they are up: the hint line stays and the "Game autosaved."
   text is not shown (expected, see Hints); with the lines gone the autosave
   notice shows as before.
8. Controller Vibration Strong: taking a hit rumbles, a big hit more than a
   small one; firing a cannon gives a light pulse; a weapon with no ammo use
   gives none. Light and Medium are weaker.
9. Rumble stops within a moment when you pause, alt-tab, open the menu, hop
   out, die, finish the mission or unplug and re-plug the pad. No rumble
   carries into the shell or the next mission.
10. Repair or reload at a hangar, pick up a powerup, change craft, load a
    save: no rumble from any of them.
11. Save or load mid-rumble (a long blocking load): the motors stop on their
    own within about half a second.
12. Multiplayer, one match with Vibration on: no desync warning, the other
    player sees nothing different.
13. Quit the game from a mission while rumbling: clean exit, pad silent.
14. Reset to Stock on the Controller page returns the five rows to their
    defaults and keeps `ControllerButtons`.
