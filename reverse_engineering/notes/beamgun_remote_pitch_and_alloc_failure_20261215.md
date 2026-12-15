# Beamgun remote pitch, and allocation-failure diagnostics (2026-12-15)

Status: **reported, not yet verified.** Secondhand engine information and a
player report; treat each claim as a hypothesis. Companion notes:
`object_entity_limits_and_collision_scaling_20261215.md`,
`parameterdb_blank_values_and_blockcells_20261215.md`.
Tracking: #1524 (beamgun pitch), #1525 (allocation-failure diagnostic).

## 1. Beamguns on remote turret craft ignore aim pitch

Player report (long-standing, also in BZ 1.5): a continuous beam weapon
(e.g. Flash, `beamgun` class) on a turret craft, pitched up or down while
firing, is drawn on other machines as firing straight ahead along the hull.
Reportedly remote targets above or below cannot be damaged. Gun towers do not
show the problem. Only beamguns are affected.

Reported cause: continuous beams use the hardpoint's forward axis every frame.
The aim pitch control may be replicated, but the remote copy likely does not
apply pitch to the weapon/hardpoint, so the beam axis stays level there.

Why only beams (inference): projectile weapons spawn ordnance with the
direction taken at fire time on the shooter; a beam is re-traced from the
hardpoint pose every frame on each machine.

Our evidence: `src/patches/tracked_vehicle_class.cpp` documents that the
engine does not replicate turret angle for that class; OpenShim sends its own
per-frame `'T','Y'` batch (keyed by `dwLocalID`, `tracked_vehicle_net.h`) and
the replica slews toward it. Nothing equivalent exists for pitch or for stock
turret tanks. Existing pitch hooks: `TurretTank Aim Pitch Multiplier`,
`TurretCraft Aim Pitch Multiplier` (`patcher.cpp`).

Open questions:
1. Which machine applies beam damage (shooter, victim owner, host)? This
   decides whether the bug is cosmetic or changes results.
2. Is the aim pitch control replicated at all for TurretTank/TurretCraft, and
   where does the remote copy drop it?
3. Why gun towers are unaffected (different aim path, separate turret nodes,
   or no pitch split).

Fix options:
- Cosmetic only: apply the received pitch to the remote hardpoint, or send it
  in a `'T','Y'`-style batch.
- If the remote copy decides damage: a multiplayer-affecting stock fix; needs
  every peer on the same OpenShim build (version handshake), else peers
  disagree.

## 2. `operator new` failures are indistinguishable in crash reports

Reported: the game's `operator new` loops `malloc`, calls `_callnewh(size)` on
failure, and throws `std::bad_alloc` when no handler frees memory. Nothing
catches it, so it crashes. A 32-bit process may fail to find one contiguous
block, e.g. 16 MiB for texture data.

Arithmetic: a 2048x2048 RGBA8 texture (a decoded PNG) is exactly 16 MiB, about
21 MiB with mips, plus any conversion copy. The same texture is 4 MiB as DXT5
and 2 MiB as DXT1. PNG is a source format; the game converts it at load.

Our evidence: Windows Redux 2.2.301 is Large Address Aware. Stock runs kept a
largest free block of about 2 GiB with commit peaking near 710 MiB and no
fragmentation (`frame_hitch_va_measurement_20261020.md`). Stock content should
not hit this; heavy texture mods might. A genuine out-of-memory and a garbage
size (e.g. the blank-`renderCount` case, #1521/#65) both end as the same
`bad_alloc` crash, and the crash logger has no handling that names that
exception.

Proposed diagnostic: install a new-handler in the game's CRT (believed to be
`msvcr120.dll`; unverified) that logs the requested size, largest free VA
block and commit, chains any existing handler, and otherwise returns 0 so the
stock throw is unchanged.

Modder guidance: ship DDS, not PNG: DXT1 for opaque diffuse/normal maps,
DXT5 with alpha.
