"""nrm.py : Painter's baked normals + the drawn relief (sp/height.npy, film pixels) -> tex/dash_n.png (what the game reads, green down) and tex/dash_n_gl.png (Blender, green up)
A chart is the eye's flat picture, so its tangents are the picture's right and down and the drawn slope is simply height per film pixel."""
import numpy as np, json; from PIL import Image; from scipy.ndimage import gaussian_filter as gf
H = np.load("sp/height.npy").astype("f4"); G = json.load(open("out/atlas.json")); I = np.load("sp/ids.npy"); B = np.asarray(Image.open("sp/bake/N.png").convert("RGB"), "f4") / 127.5 - 1; N = json.load(open("sp/ids.json")); K = np.zeros(I.shape, "f4")
for g, q in G.items(): K[q["y"]:q["y"] + q["h"], q["x"]:q["x"] + q["w"]] = q["px"]
gy, gx = np.gradient(gf(H, .55)); m = I >= 0; lim = np.hypot(gx, gy) * K; s = np.minimum(1, 1.1 / np.maximum(lim, 1e-6)); dx, dy = -gx * K * s * m, -gy * K * s * m
z = np.maximum(B[..., 2], .15); n = np.stack([B[..., 0] / z + dx, B[..., 1] / z + dy, np.ones_like(z)], -1); n[~m] = (0, 0, 1); n /= np.linalg.norm(n, axis=-1, keepdims=True); o = ((n * .5 + .5) * 255).round().astype("uint8")
Image.fromarray(o).save("tex/dash_n.png", compress_level=1); o[..., 1] = 255 - o[..., 1]; Image.fromarray(o).save("tex/dash_n_gl.png", compress_level=1); print("tilt p50 p99", np.percentile(np.degrees(np.arccos(n[m][:, 2])), [50, 99]).round(1))
# the game's sheet (DXT5): alpha = slope right, green = slope down, red = gloss
o = np.asarray(Image.open("tex/dash_n.png")); r = np.asarray(Image.open("sp/ex/ORM.png").convert("RGB"), "f4") / 255; g = ((1 - r[..., 1]) ** 1.35) * (.62 + .5 * r[..., 2]) * (.3 + .7 * r[..., 0]) * m
g = np.maximum(g, .0); Image.fromarray(np.dstack([(255 * np.clip(g, 0, 1)).astype("uint8"), o[..., 1], np.zeros(g.shape, "uint8"), o[..., 0]]), "RGBA").save("tex/dash_ng.png", compress_level=1); print("gloss p50 p95", np.percentile(g[m], [50, 95]).round(2))
