# Camera comfort investigation

2026-10-19, released GOG Redux 2.2.301. The first part is research; the
2026-12-14 section at the end describes the `[Display] CameraShake` setting
built on it (#1477, default Stock, which installs nothing).

## Findings

The existing quake replay-fade fix in `src/patches/ui_camera_fixes.cpp` is a
save/load repair, not a general visual-intensity control. Its native sites
already live in the catalog as `EarthQuakeStartQuake`, `EarthQuakeUpdateQuake`,
`EarthQuakeStopQuake` and `EarthQuakeSimulate`.

Released static analysis establishes that StartQuake stores scale at +0x28
and starts the looping `gquak01.wav`; UpdateQuake changes both that scale and
the loop's gain. Simulate iterates craft, derives terrain-relative attenuation,
generates random vectors, changes the object's transform and passes an
additional motion vector into the craft path. The latter accumulates fields
at +0x12C/+0x130/+0x134 and updates a vector magnitude and reciprocal. These
are simulation writes, beyond a final local view transform.

Consequently, multiplying the quake scale or skipping Simulate is not a
qualified cosmetic implementation of Reduced/Off. Stopping quake audio is
also outside the proposed camera-comfort control. The existing replay-fade
repair must retain its lifecycle and script-ownership behavior.

## Recommended next implementation boundary

Investigate the final local player camera pose after stock simulation and
before its render-camera submission. Separate at least:

- explosion/earthquake-induced view motion;
- cockpit or walking bob;
- weapon presentation recoil;
- intentional scripted/cinematic camera motion.

Suggested eventual player choices: Stock (100%), Reduced (50%) and Off,
default Stock. Only a proven visual component should be scaled. A generic
low-pass filter on the whole camera would add aim latency and alter intended
turning, so it is not an acceptable substitute.

Qualification needs locked-input A/B recordings showing identical player and
AI motion, aim and projectile behavior, damage, quake audio and mission
scripts. Test cockpit/chase/on-foot, save/load, restart, cinematics and the
network-session gate. Live tracing must establish the released call site,
argument ownership and view lifetime before adding any native patch row or
player-facing setting. Steam/Proton/Wine remain separate runtime lanes.

No new shake hook or user option is introduced by this investigation.

## 2026-12-14: the CameraShake setting (#1477)

Static reading of the released GOG 2.2.301 image only. Nothing below has been
run in the game yet, so the live tracing and A/B recordings asked for above
are still owed; they are the in-game test this setting waits on.

### What the further tracing found

- There is one separate visual shake, and it belongs to collisions. The
  shared collision step 0x008245F0 (cdecl: own entity, other entity or zero
  for terrain, three pointers; nine call sites across the Craft, Person,
  Walker and Building collision code) works out what a hit is worth. When
  the own entity carries flag 0x10 at +0x14 (read as the player's) and the
  hit is worth more than 20, it calls 0x008244F0 with half the excess, which
  arms one global shake (0x009467A4..0x009467B0). 0x008244F0 has no other
  caller. While the shake is armed, the world-submit path (0x006176A0,
  reached from 0x006175C0) calls 0x00824270 with the camera, at 0x006176E8.
  That routine decays the shake, builds a rotation from three noise-driven
  angles, each (shake x [camera+0x24] / 320), and multiplies it into the
  camera's inverse matrix (+0x40..+0x7F). It touches nothing else of the
  camera; the only other thing it writes is the shake's own decay state. A craft thrown by a quake or a wave that
  then hits the ground arms it too.
- Everything else that shakes the view does so because the craft shakes:
  the cockpit (view mode 0, callback 0x0061A510) and chase (mode 1,
  0x0061ACC0) cameras are built from the player craft's transform. The view
  mode is the dword at 0x008EAAD8.
- Three things shake the craft, all by writing its motion record (object
  +0x114; velocity at +0x18, turn rate at +0x24 of the record):
  - EarthQuake::Simulate 0x004C0CF0 (mission script quakes), while the
    strength float at earthQuake+0x28 is above zero.
  - SeismicWave::Simulate 0x005CF510 (ordnance class "seismic"), for craft
    the wave front is passing. This is the weapon ground shake, and a
    different effect from the earthquake: it does not go through the quake
    object. The Thumper fires one wave. The Day Wrecker's blast is class
    "quakeblast", which sends out a ring of them (quakeCount = 12,
    quakeClass = "dayquake" in the 1.5 stock data; Redux's own data files
    were not read).
  - Explosion::Simulate 0x004CA430, for an explosion whose ODF gives
    omegaShake (this+0x2C; the value at +0x30 is its decay): each tick it
    adds random turn rate and velocity to every object inside its radius.
    In the 1.5 stock data only xgndshk has one (omegaShake = 5.0, radius
    50). It is the engine's global xplGround, loaded at 0x004C9880 and
    added by two Explode routines (0x0047F330, 0x004AD070) when something
    big blows up.
- The collision response at 0x0060E120 is Walker's only (vtable 0x0088A104),
  not the general craft's. The craft's real bounce off an obstacle is
  simulation and is left alone.
- The view callbacks write the main camera record (0x008EAAE0) through
  SetCameraMatrix 0x00689090, which writes exactly the position (+0x160), four
  frustum corners (+0x178..+0x1D7), their bounding sphere (+0x80..+0x9F) and
  the inverse matrix (+0x40..+0x7F).
- The frame function 0x00618130 runs the simulation and view callback, then
  the audio update (which reads the camera position), and only then calls
  0x006175C0 (submit the world, at 0x00618233) and 0x00682540 (the Ogre frame
  render, at 0x0061823B) with the main camera. That pair is "after stock
  simulation and before render-camera submission".
- Walking bob appears to come from an animated eye bone (read through
  0x0067DAC0 in the cockpit view); it was not traced further. The plain push
  from an explosion without omegaShake was not traced either.

### What the setting does

Two separate things, in `src/patches/camera_shake.cpp`.

**The collision screen shake is scaled.** The call at 0x006176E8 is
redirected to a thunk. With Reduced or Off in single player it copies the
camera's first 0x80 bytes, multiplies the factor at +0x24 of the copy by 0.5
or 0, runs the stock routine on the copy (so the shake decays exactly as
stock) and, unless the factor is zero, copies the resulting inverse matrix
back to the camera. Because the angles are linear in that factor, Reduced is
exactly half the stock angles and Off is none. This works in every view and
needs no filter. One difference from stock remains outside the picture: the
stock routine leaves its shaken matrix in the camera record until the next
view callback rewrites it, and with Reduced or Off that leftover is smaller
or absent. Whether anything reads it in between was not traced.

**The craft-pushing shakes are steadied in the drawn view.** The two draw
calls are redirected. While a shake is reported, in single player, in view
mode 0 or 1, the first thunk saves the bytes SetCameraMatrix owns and calls
SetCameraMatrix with a steadied rotation and the unchanged position; the
second thunk draws and then puts the saved bytes back. Each of the four
things SetCameraMatrix writes is judged on its own: a part something else
wrote meanwhile keeps that writer's values (logged and counted), every other
part goes back to stock. The simulation, AI, mission scripts, audio and the
next view callback therefore read the stock camera. Nothing is written to
the quake, the craft or any other object.

How it knows such a shake is running:

- The earthquake is read from its strength float.
- The other two have no flag, so one call inside each is redirected to a
  thunk that looks, notes the time if the craft being pushed is the player's
  (the pointer in GameObject::userObject), and then makes the stock call with
  the stock argument and returns its result untouched:
  - 0x004CA6C7 in Explosion::Simulate, a call to 0x0045C490 (returns the
    motion record) with the shaken object in ecx, inside the omegaShake
    branch;
  - 0x005D06D7 in SeismicWave::Simulate, the same call in the branch that
    writes the turn rate.
  A blast or a wave reports on every tick it pushes the player, and each
  report holds the steadying for 0.3 s. The thunks' only write is this
  file's own "steady until" tick.
- The steadying rows are required. The two trigger sites and the collision
  shake's two rows are optional groups of their own: if one does not bind,
  the log says what is not covered and the rest still works.

The steadying (`include/camera_shake_policy.h`, host tested) is a low-pass on
the drawn rotation. Its cutoff rises with the smoothed turn rate on each axis
(so a deliberate turn is followed) and with how far the drawn view has fallen
behind (so a slow turn is not left hanging); the correction is softly limited
to 10 degrees from the real view, and fades out over 1 s after the last
report. Reduced blends half way.

### How this differs from the recommendation above

The recommendation rejected a generic low-pass on the whole camera because it
adds aim latency and alters intended turning. The collision screen shake is a
separate component and is scaled directly, as recommended. The other shakes
have no separate component, so a filter on the drawn view is the only
render-only choice for them, and this one is narrowed instead: it runs only while a shake is reported, only in two
views, only on rotation, never changes where the craft or its guns point, and
follows a deliberate turn (host test: about 1 to 3 degrees behind a steady
turn on average, against a synthetic rattle). The cost that remains: for a
moment after a wave passes, or while a quake lasts, the view centre can sit up to 10
degrees from the craft's true heading, and the cockpit model, which follows
the craft, moves against the steadier world.

### Not covered, and still to qualify in game

- Only the direction of the view is steadied, not its position: a craft
  thrown by a wave or a quake still visibly moves. In chase view the craft
  may appear to slide a little against the steadier frame.
- A collision's real effect on the craft (it stops, bounces, glances off) is
  unchanged; only the added screen shake is scaled.
- The push from an explosion without omegaShake, weapon recoil and walking
  bob are unchanged.
- The filter constants were chosen against synthetic rattles and jolts, not a
  recording. How much of a real wave or quake Off removes is not known.
- The Day Wrecker and xgndshk facts come from the 1.5 stock data files;
  Redux's own data files were not read.
- The filter runs on wall-clock time. If the world is drawn while the game is
  paused mid-shake, the drawn view settles onto the real one over about a
  second; a changed game speed shifts the constants by the same factor.
- Not every reader of the camera record inside the two draw calls has been
  traced, which is one of the two reasons for the single-player gate (the
  other: shake weapons are meant to disturb aim).
- Scripted cameras that keep view mode 0 or 1 during a shake would be
  smoothed too; a cut of more than 25 degrees in one frame is passed through.
- Save/load, restart, pause, satellite, on-foot, Steam and Proton lanes.
