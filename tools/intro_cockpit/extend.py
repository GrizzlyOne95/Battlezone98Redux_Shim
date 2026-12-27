"""extend.py : the console's low end (v 643..668) in Painter's maps, for a Painter output made before the console reached below the picture.  python extend.py
The metal comes from the console's own hidden face behind the screen, so it is the same paint. A new Painter bake and export has the whole console: skip this then. Safe to run twice."""
import json, numpy as np
from PIL import Image, PngImagePlugin
q = json.load(open("out/atlas.json"))["console"]; row = lambda v: q["y"] + int((v - q["v0"]) * q["px"]); X0, X1 = q["x"], q["x"] + q["w"]; a, b, end = row(637.5), row(643), q["y"] + q["h"]
sx = q["x"] + int((392 - q["u0"]) * q["px"]); sw = int((490 - 392) * q["px"]); sy = row(562); h = end - a; assert sy + h < row(620)      # a clean piece behind the screen
k = np.arange(q["w"]) % (2 * sw); k = np.where(k < sw, k, 2 * sw - 1 - k); w = np.clip((np.arange(h) + .5) / (b - a), 0, 1)[:, None, None]
for n in ("bake/N", "bake/ACT", "ex/BASE", "ex/ORM"):
    p = f"sp/{n}.png"; i = Image.open(p)
    if i.info.get("console") == "extended": print(p, "already done"); continue
    A = np.array(i.convert("RGB")); old = A[a:end, X0:X1].astype("f4")
    if n.startswith("bake"): new = np.repeat(A[a - 1:a, X0:X1].astype("f4"), h, 0)      # flat there: the bake just goes on
    else: s = A[sy:sy + h, sx:sx + sw].astype("f4")[:, k]; near = A[a - 6:a, X0 + 20:X1 - 20].astype("f4").mean((0, 1)); new = s + (near - s.mean((0, 1)))
    A[a:end, X0:X1] = np.clip(old * (1 - w) + new * w + .5, 0, 255); m = PngImagePlugin.PngInfo(); m.add_text("console", "extended"); Image.fromarray(A).save(p, pnginfo=m); print(p, "rows", a, end)
