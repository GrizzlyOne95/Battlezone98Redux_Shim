# Olympian hangar `obolha` (Resurgence pack)

- **Result:** Pass. The repair arm slides along its rail without a script: `repairdepot` starts SDF clip 0 itself, and the clip loops forever (watched for 40 seconds). It repairs 50 health per second at 6 m, 31 m and 45 m and nothing at 75 m, the same as the stock `abhang` beside it. The Olympian constructor builds it for 7 scrap. AI tanks ordered through it from five sides drive around it in 7 to 8 seconds (`abhang` about 9), and a tank parked inside drives out. The player's craft, driven with real key presses, gets in at the front and the side and out at the side; the walls stop it. It breaks apart when destroyed.
- **Setup:** GOG2, background runs on a flat Mars map with scripted probes: looks, repair, construction, destruction and driving in DX11; the arm loop, construction and destruction again in DX9. Two loads of the playground map in DX11; the first showed its hangar on a 13 m slope, so it was moved to level ground. `winmm.dll` 4cdda5dff621, `plugins\openshim.dll` e02e9757253e.
- **Not covered:** OpenGL, multiplayer, slopes.
- **PR, test mission:** local mod content, no PR; probe maps are kept with the model
