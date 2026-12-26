# Tech buildings (`classLabel = "techbuilding"`)

OpenShim modding enhancement (issue #1102). A tech building is a plain building (it keeps everything an `i76building` does) whose presence unlocks things for its team. It gives the stock cut buildings (Cafeteria, HQ, Launch Pad) the effects their INF text promises.

A team's tech building counts while it is alive. With `requirePower = 1` it also needs power: a live allied power plant whose power radius covers it, the same test the Comm Tower and gun towers use. Several tech buildings of the same ODF do not count twice for prerequisites, but pilot trickle from each one stacks.

Nothing changes until a mod ships an ODF with `classLabel = "techbuilding"` or a `requireName` key, so there is no ini option. Network games: off, except the idle animation (stock behaviour on every peer) unless the mission calls the SDK opt-in `OpenShimSetTechBuildingNetworkEnabled(TRUE)` or the host runs `[Multiplayer] LiftGatesWhenAllOpenShim = 1` with every peer on the same OpenShim build. Kill switch: environment variable `OPENSHIM_DISABLE_TECH_BUILDING=1`.

## Keys on the tech building

```ini
[GameObjectClass]
classLabel = "techbuilding"

[TechBuildingClass]
requirePower = 0        // 1: effects work only while powered
upgradeFrom1 = "assold" // newly produced upgradeFrom units spawn as upgradeTo
upgradeTo1 = "asheav"   // pairs 1..8; a pair with an empty side is ignored
pilotRate = 0           // pilots added per interval (0 = off, at most 100)
pilotInterval = 10      // seconds of game time (at least 0.5)
techGroup = "hq"        // optional: also satisfies requireName = "hq" (one name, 8-char ODF-name rules)
```

All `[BuildingClass]` keys still work.

## Keys on a gated ODF (prerequisites)

Any buildable ODF (unit, building, Armory powerup) can require tech buildings. The key names are Battlezone II's:

```ini
[GameObjectClass]
requireCount = 1
requireName1 = "abhqcp"           // ODF name or techGroup of a tech building
requireText1 = "Requires an HQ"   // optional; shown in openshim.log when an order is refused
```

- Every listed name is needed (all of them, as in BZ2), up to 16.
- Without `requireCount`, names are read from 1 until the first empty one.
- The name must be a `techbuilding` ODF name or a `techGroup`; any other building never satisfies it. An active tech building satisfies a requirement equal to its own ODF name or its `techGroup` (packed to 8 characters like ODF names). Several buildings sharing a group do not count twice.

While a team lacks a prerequisite:

- the player's Recycler, Factory, Armory and Constructor show the entry greyed out;
- a build order for it is refused before scrap or pilots are charged;
- AI teams do not plan it;
- a mission script's `Build()` or `BuildAt()` order still goes through, and `BuildObject()` is never gated.

## Production swap

While the team has an active tech building with `upgradeFrom1 = X` / `upgradeTo1 = Y`, a Recycler, Factory or Constructor that finishes an `X`, or an APC that deploys an `X` soldier, creates a `Y` instead. The cost, build time and button stay `X`'s. Units that already exist are not changed. Version 1 swaps for player (non-AI) teams only. If `Y` has no ODF, `X` is built and the log says so.

## Pilot trickle

Each active tech building with `pilotRate > 0` adds `pilotRate` pilots to its team every `pilotInterval` seconds while the team owns a barracks. The team's pilot maximum (from barracks `pilotHold` and the Recycler) still caps the total.

## Idle animation

If the building's SDF has animation index 4, it starts when the building is created, exactly as it does for `classLabel = "animbuilding"`: looping doors, a turning dish, blinking parts. Nothing to set in the ODF. Without index 4 the building stands still and `BZLogger.txt` gets one line per building created ("has no animation" or "is not in any animation"). The animation does not depend on power, and collision follows the moving parts. It is the one effect that also plays in network games without the opt-in above, as `animbuilding` does: every peer starts it when its own copy is created, so the phase can differ a little between players. A peer on an OpenShim older than this feature sees the building stand still.

## Examples

American Cafeteria (soldiers come out as heavy infantry; `asheav.odf` is a mod asset, the stock game has only Black Dog `bsheav`):

```ini
// abcafe.odf
[GameObjectClass]
classLabel = "techbuilding"
[TechBuildingClass]
upgradeFrom1 = "assold"
upgradeTo1 = "asheav"
```

American HQ (needs power; artillery needs it):

```ini
// abhqcp.odf
[GameObjectClass]
classLabel = "techbuilding"
[TechBuildingClass]
requirePower = 1

// avartl.odf
[GameObjectClass]
requireCount = 1
requireName1 = "abhqcp"
requireText1 = "Requires a powered HQ"
```

Four faction HQs sharing one group, gating a shared Armory item:

```ini
// abhqcp.odf, sbhqcp.odf, cbhqcp.odf, bbhqcp.odf (same key in each)
[GameObjectClass]
classLabel = "techbuilding"
[TechBuildingClass]
techGroup = "hq"

// apwrck.odf (Armory powerup)
[GameObjectClass]
requireCount = 1
requireName1 = "hq"
requireText1 = "Requires an HQ"
```

American Launch Pad (two more pilots every 20 s once a barracks stands):

```ini
// ablpad.odf
[GameObjectClass]
classLabel = "techbuilding"
[TechBuildingClass]
pilotRate = 2
pilotInterval = 20
```

## Log lines

`openshim.log`, component `TECHBLDG`:

- `installed classLabel techbuilding: power=1 armoryMenu=1 aiGate=1 scriptBypass=1 swap=1 pilots=1 ...`: which parts are live (a 0 is a part whose addresses did not match this build; it stays stock).
- `StartBuild prerequisite gate installed`: logged when the first ODF with `requireName` is read. `unavailable` means another hook (for example EXU's opt-in build events) already holds Producer::StartBuild; entries are then only greyed, and a hotkey or queued order could still start them. The reverse also holds: once this gate is installed, a later `exu.SetBuildEventsEnabled(true)` fails closed and returns false.
- `built ODF abhqcp as techbuilding ...`: the ODF keys as read.
- `team N now has M active techbuilding type(s)`: a team's tech state changed.
- `team N cannot build X: needs Y - text`: a refused order (at most one line every 2 s).
- `team N menu slot S X greyed: needs Y` / `available`: a producer's gated entry changed state (logged only on change).
- `team N builds X as Y`: a production swap (at most one line every 2 s).

## Limits

- Requirements are enforced from the moment the gated ODF is read, whether or not its tech building has ever loaded: a unit gated on a tech building nobody can build or place stays unavailable.
- The StartBuild refusal installs when the first ODF with `requireName` is read (normally when a producer's menu first lists it). Until then nothing is refused, so an order that reaches a producer before any gated entry has been listed or planned is not checked.
- The prerequisite check does not show `requireText` in the game UI; the entry is only greyed.
- AI teams do not get the production swap (their construction counts expect the type they ordered).
- The tech state is refreshed four times a second, so a prerequisite can lag a building's death or a power change by up to 250 ms.

Implementation notes and addresses: `Docs/TECHBUILDING_RE.md`, `src/patches/techbuilding.cpp`.
