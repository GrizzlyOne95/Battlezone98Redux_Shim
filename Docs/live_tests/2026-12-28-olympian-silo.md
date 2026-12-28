# Olympian scrap silo `obolsi` (Resurgence pack)

- **Result:** Pass. The scrap wheel turns the right way on a `scrapsilo` without a power plant (about 46 degrees per second, 45 planned). A scavenger unloads there as fast as at the stock `absilo`. The Olympian constructor builds it for 4 scrap; each silo raises the scrap limit by 20 and lowers it again when destroyed. Dropped tanks rest on it, and a tank pushed into it is stopped no worse than by `absilo`.
- **Setup:** GOG2, background runs on a flat Mars map with scripted probes: the full test in DX11 and in DX9, a ramming test in DX11 and one load of the installed playground map in DX11. One further run failed on an error in the probe script and was repeated. `winmm.dll` 4cdda5dff621, `plugins\openshim.dll` e02e9757253e.
- **Not covered:** OpenGL, multiplayer, slopes, AI pathing around it.
- **PR, test mission:** local mod content, no PR; probe maps are kept with the model
