# Olympian barracks `obolba` (Resurgence pack)

- **Result:** Pass after one change. The first version had doors on a looping SDF clip 0; class `barracks` never started it (no pixel changed in 19 seconds), so the doors now stand open. The barracks raises the pilot limit by 5 and brings 5 pilots, the same as the stock `abbarr` beside it, and the limit drops again when it is destroyed. The Olympian constructor builds it for 8 scrap. AI tanks ordered to the far side drive around it in 5.5 to 6 seconds (`abbarr` the same, empty ground 4 to 4.5). The bunk rooms behind both doors are lit in DX11 and DX9.
- **Setup:** GOG2, background runs on a flat Mars map with scripted probes: closed-door version in DX11, final version in DX11 and DX9. Four loads of the playground map in DX11; they showed the barracks on a 5 m hump and four buildings placed 1 m too high, both corrected. `winmm.dll` 4cdda5dff621, `plugins\openshim.dll` e02e9757253e.
- **Not covered:** OpenGL, multiplayer, slopes, walking up to the doors on foot, the break-up on camera.
- **PR, test mission:** local mod content, no PR; probe maps are kept with the model
