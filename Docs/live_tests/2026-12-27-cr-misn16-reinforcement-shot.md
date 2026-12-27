# Campaign Reimagined Mission 16: CCA reinforcement camera shot

- **Result:** Pass. The old script makes no camera call after the intro. The new one starts the shot at 122.1 s, shows the arriving CCA craft and returns to the cockpit at 126.2 s
- **Setup:** `misn16cr` as instant action in the CR co-op Instance3 copy, DLL `66c14b3ab22a`, two runs (old and new `CRMisn16.lua`). A test script kept the player at the base and removed Furies within 400 m, so the shot's safety check passes
- **Not covered:** co-op, skipping the shot, loading a save made during it, how often Furies near the player suppress it in normal play
- **PR, test mission:** GrizzlyOne95/Battlezone98Redux_CampaignReimagined#942, `misn16cr`

## Bugs

- **Open:** the harness restored stale, empty settings backups over the current ones, see the issue "BZRHarness restores stale or empty settings backups over current ones"
