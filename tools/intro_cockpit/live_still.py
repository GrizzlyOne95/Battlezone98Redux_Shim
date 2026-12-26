"""live_still.py : a still of the live readouts (screen, hull bar, ammo bar) for proof.py -> tex/live.png. The game draws these in the shader."""
import numpy as np
from PIL import Image
S = Image.new("RGB", (1060, 400)); r = lambda st, t: np.stack([np.interp(t, [a for a, _ in st], [c[i] for _, c in st]) for i in range(3)], -1)
v, u = np.mgrid[0:360, 0:595]; d = np.hypot(u / 5 + 382 - 480, v / 5 + 551 - 549) / 112; S.paste(Image.fromarray(r([[0, [178, 42, 96]], [.25, [122, 28, 74]], [.5, [50, 14, 44]], [.75, [14, 5, 22]], [1, [6, 2, 14]]], d).astype("uint8")), (0, 0))
v = np.mgrid[0:400, 0:240][0] / 400; S.paste(Image.fromarray(r([[0, [40, 225, 150]], [.18, [20, 255, 70]], [.42, [190, 255, 60]], [.58, [255, 235, 70]], [.78, [250, 120, 25]], [1, [215, 15, 8]]], v).astype("uint8")), (600, 0))
v = np.mgrid[0:390, 0:210][0] / 390; S.paste(Image.fromarray(r([[0, [95, 170, 225]], [.2, [150, 225, 250]], [.45, [170, 255, 253]], [1, [185, 250, 255]]], v).astype("uint8")), (850, 0)); S.save("tex/live.png")
