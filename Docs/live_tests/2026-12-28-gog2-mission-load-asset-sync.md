# Out-of-band asset sync verification and consecutive DX11 mission loads

- **Result:** Pass — 5/5 consecutive mission loads (`misn01.bzn`, `misn02.bzn`, `misn03.bzn`, `misns1.bzn`, `misn01.bzn`) reached `ready` (`sim=1`) and returned cleanly to the main screen, followed by clean `ExitProcess(0)` with 0 crash dumps.
- **Setup:** GOG2 (`C:\BZRTest\GOG2`), DX11, windowed background (`OPENSHIM_NEVER_ACTIVATE=1`), `openshim.dll` SHA-256 `627523DB28C0`, 1 run of 5 consecutive mission loads via `OPENSHIM_MODE_STRESS_PLAN`.
- **Not covered:** Steam install, 1.0.0.96 -> 1.0.0.97 live auto-update transition, or offline/missing-asset sync failure recovery on live hardware (covered by unit test `openshim_asset_sets_tests`).
- **PR, test mission:** #1920, `misn01.bzn` / `misn02.bzn` / `misn03.bzn` / `misns1.bzn` (`bzcmpgns`)
