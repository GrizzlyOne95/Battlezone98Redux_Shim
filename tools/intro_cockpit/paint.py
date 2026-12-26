"""paint.py : the dash atlas. Colour and shading = the film, smoothed inside each part's own outline with the hologram masked out; edges, relief and grain = detail.py's renders of the model.
-> tex/dash_d.png (4096x2048), tex/dash_e.png (what shines by itself), out/atlas.json (where each part's eye picture sits)"""
import numpy as np, json, os
from PIL import Image
from scipy.ndimage import gaussian_filter as gf, map_coordinates as mc, binary_erosion, binary_dilation
from concurrent.futures import ThreadPoolExecutor
os.makedirs("tex", exist_ok=True); lin = lambda a: np.where(a > .04045, ((a + .055) / 1.055) ** 2.4, a / 12.92); srgb = lambda x: np.where(x > .0031308, 1.055 * np.clip(x, 1e-9, None) ** (1 / 2.4) - .055, x * 12.92)
A48 = np.median([np.array(Image.open(f"ref/m/s48_{i:02d}.png").convert("RGB"), float) for i in range(1, 9)], 0) / 255; MED = np.array(Image.open("ref/dash_median.png").convert("RGB"), float) / 255
ids0 = np.load("out/ids.npy"); names = json.load(open("out/ids.json")); G = json.load(open("out/atlas.json")); PAD = 200      # canvas: film picture with 200 pixels of nothing around it
def canvas(a): z = np.zeros((900 + PAD, 900 + 2 * PAD) + a.shape[2:], a.dtype); z[:700, PAD:PAD + 900] = a; return z
F48, FM = canvas(lin(A48)), canvas(lin(MED)); ids = np.zeros((700, 900), int); ids[435:660, 20:870] = ids0; ids = canvas(ids); V, U = np.mgrid[0:F48.shape[0], 0:F48.shape[1]]; U = U - PAD + .5; V = V + .5
LAMP = (778.4, 611.3); badge = np.zeros(ids.shape, bool)
for c, r in (((143, 480), 14), ((292, 530), 17), ((160, 645), 24)): badge |= np.hypot(U - c[0], V - c[1]) < r
corner = ((U - 20 + 660 - V < 66) & (V > 590)) | ((870 - U + 660 - V < 60) & (V > 590)); of = lambda *n: np.isin(ids, [i + 1 for i, k in enumerate(names) if any(k.startswith(q) for q in n)])
near = lambda m, n: binary_dilation(m, iterations=n)
def field(img, m, s0, er=1, rest=(34, 26, 17), top=40):      # film colour inside mask m at scale s0; where the film shows nothing of the part it settles into `rest`
    m = binary_erosion(m, iterations=er) if er else m; w = m.astype(float); out = np.zeros(img.shape) + np.sqrt(lin(np.array(rest) / 255.)); y, x = np.where(m); b = np.s_[max(y.min() - 130, 0):y.max() + 130, max(x.min() - 130, 0):x.max() + 130]; w = w[b]; q0 = [np.sqrt(img[b][..., c]) * w for c in range(3)]; o = out[b]
    for s in (80, 40, 20, 10, 5, 2.5, 1.2):
        if s < s0 * .99: break
        if s > top: continue
        d = gf(w, s, truncate=2.5); q = np.stack([gf(c, s, truncate=2.5) for c in q0], -1) / np.maximum(d, 1e-6)[..., None]; k = np.clip((d - .04) / .3, 0, 1)[..., None]; o = o * (1 - k) + q * k
    out[b] = o; return out ** 2
def up(f, g):      # a canvas picture on a group's own fine grid
    q = G[g]; vv, uu = np.mgrid[0:q["h"], 0:q["w"]]; v = q["v0"] + (vv + .5) / q["px"] - .5; u = q["u0"] + (uu + .5) / q["px"] - .5 + PAD; return np.stack([mc(f[..., c], [v, u], order=1, mode="nearest") for c in range(f.shape[2])], -1), u - PAD + .5, v + .5
def relief(g, s, k=1., lo=.3, hi=2.6, tint=.6):      # the painted model in the film's lamps over its own surroundings: forms, wear, joints, and part of their colour
    a = np.load(f"out/d_{g}.npy").astype(float); w = a[..., 3]; q = G[g]; own = np.isin(IDS[q["y"]:q["y"] + q["h"], q["x"]:q["x"] + q["w"]], [n for n, x in enumerate(IDN) if x in q["parts"]]); C = np.where((w > .5)[..., None], a[..., :3] / np.maximum(w, 1e-3)[..., None], 0); L = C @ (.3, .55, .15); m = (binary_erosion((w > .98) & own, iterations=1) & (L > .02 * np.median(L[w > .98]))).astype(float); s *= q["px"]; n = np.maximum(gf(m, s, truncate=2.5), 1e-4)
    low = np.maximum(gf(L * m, s, truncate=2.5) / n, 1e-5); r = L / low; hue = C / np.maximum(L, 1e-5)[..., None]; hl = np.stack([gf(hue[..., c] * m, s, truncate=2.5) / n for c in range(3)], -1); h = np.clip(hue / np.maximum(hl, 1e-3), .5, 2) ** tint; r = np.clip(r, lo, hi)[..., None] ** k * h; d = gf(m, 1.2); f = np.stack([gf(r[..., c] * m, 1.2) for c in range(3)], -1) / np.maximum(d, 1e-3)[..., None]; r = np.where((m > 0)[..., None], r, np.where((d > .01)[..., None], f, 1)); return r
IDS = np.load("sp/ids.npy"); IDN = json.load(open("sp/ids.json"))
D, E = {}, {}; Z = lambda g: np.zeros((G[g]["h"], G[g]["w"], 1))
def put(g, col, emit=0.): D[g] = col; E[g] = Z(g) + emit
hot = of("lamp", "fuse", "wire", "collar", "fbase"); bars = of("bar_heat", "bar_cold") & ~of("bar_heat_f", "bar_cold_f"); ports = of("port_"); halo = np.hypot(U - LAMP[0], V - LAMP[1]); bm = of("ball") & ~of("ball_")
clean = bm & ~near(ports, 7) & ~near(of("ball_fin", "brow"), 3) & ~corner; bf = None
def j_brow(): c = field(F48, of("brow") & ~badge & ~near(hot, 2), 2.5); put("brow", up(c, "brow")[0] * relief("brow", 5, .85))
def j_tips():      # on from the brow's own ends, whose colour is `rest` there
    for g in ("tipl", "tipr"): put(g, lin(np.array([34, 26, 17]) / 255.) * relief(g, 5, .85))
def j_ring(): put("ring", up(field(F48, of("radar_ring") & ~badge & ~corner, 2.5), "ring")[0] * relief("ring", 5, .9))
def j_bowl(): put("bowl", up(field(FM, of("radar_bowl") & ~near(badge, 2) & ~near(of("radar_ring", "radar_dish"), 3) & ~corner & (V > 560), 10, 0, (14, 13, 10)), "bowl")[0] * relief("bowl", 12, .5))
def j_dish(): put("dish", up(field(FM, of("radar_dish", "radar_nub", "radar_hub") & ~near(badge, 2) & ~corner, 10, 4, (22, 34, 33), 80), "dish")[0] * .84 * relief("dish", 9, .9))
def j_ball(): global bf; bf = field(F48, clean & (halo > 102), 10, 1, (5, 4, 5), 80); bw = bf.copy(); bw[..., 1] = np.minimum(bw[..., 1], .8 * bw[..., 0] + .0012); bw[..., 2] = np.minimum(bw[..., 2], .5 * bw[..., 0] + .002); put("ball", up(bw, "ball")[0] * relief("ball", 9, .8))
def j_fin(): put("fin", up(field(F48, of("ball_fin") & ~near(ports, 3), 2.5), "fin")[0] * relief("fin", 6, .85))
def j_console(): put("console", up(field(F48, of("console") & ~near(bars | of("screen_frame", "bar_heat_frame", "bar_cold_frame", "ledge"), 2) & ~near(badge, 3), 5, 0, (16, 4, 3)), "console")[0] * relief("console", 8, .9))
def j_panes():
    f = field(F48, of("screen_frame", "ledge") & ~near(bars | of("screen") & ~of("screen_f"), 1) & ~near(badge, 3), 1.2, 0, (110, 78, 64)); c, u, v = up(f, "panes"); bez = up(field(F48, of("bar_heat_frame", "bar_cold_frame"), .8, 0, (70, 56, 48)), "panes")[0]; bez = .3 * bez + .7 * bez.mean(-1, keepdims=True) * np.array([1.08, .98, .9]); side = ((u < 374.2) & (v > 543.3 - 8.5 * (np.clip(367.8 - u, 0, 60) / 49.) ** 2 - 1)) | ((u > 514) & (v > 543)); put("panes", np.where(side[..., None], bez, c) * relief("panes", 3.5, .9))
def j_wings(): c, u, v = up(F48[..., :1], "wings"); put("wings", lin(np.array([40, 29, 19]) / 255.) * relief("wings", 20, .8) * np.clip(np.maximum(-u - 10, u - 905) / 110, .06, 1)[..., None])
put("dark", np.full((G["dark"]["h"], G["dark"]["w"], 3), (.0009, .0006, .0006)))
with ThreadPoolExecutor(6) as X: [f.result() for f in [X.submit(j) for j in (j_brow, j_tips, j_ring, j_ball, j_dish, j_bowl, j_fin, j_console, j_panes, j_wings)]]
# ports: a white core with teal edges, brighter where the film's ring is
cd = lambda g: np.load(f"out/d_{g}.npy").astype(float); q = cd("ports"); L = np.clip(q[..., :3].mean(-1), 0, 2); _, u, v = up(F48[..., :1], "ports"); best = np.full(u.shape, 9.); ang = np.zeros(u.shape)
FA = np.radians(np.arange(-180, 180, 6.))
def ringfade(cu, cv, a, b, t):      # how bright the film's ring is, by direction, against its own bright side
    du, dv = U - cu, -(V - cv); k = np.hypot((du * np.cos(t) + dv * np.sin(t)) / a, (-du * np.sin(t) + dv * np.cos(t)) / b); th = np.arctan2(dv, du); m = (np.abs(k - .955) < .11) & (of("ball") | of("port_")) & ~corner & (V < 657); y = np.full(len(FA), np.nan); L_ = F48[..., 1]
    for n, f in enumerate(FA):
        z = m & (np.abs((th - f + np.pi) % (2 * np.pi) - np.pi) < .07)
        if z.sum() > 5: y[n] = np.percentile(L_[z], 88)
    ok = ~np.isnan(y); y = np.interp(FA, FA[ok], y[ok], period=2 * np.pi); y = gf(np.r_[y, y, y], 1.1)[len(y):2 * len(y)]; return np.clip(y / np.percentile(y, 75), .06, 1.) ** 1.4
for (cu, cv, a, b, g) in [(647.5, 487.6, 44.8, 25.6, 45), (788.3, 480.3, 44.8, 29., -35), (647.5, 600.7, 50.3, 26.5, -51.5), (778.4, 611.3, 50.3, 39.3, 38)]: t = np.radians(g); du, dv = u - cu, -(v - cv); k = np.hypot((du * np.cos(t) + dv * np.sin(t)) / a, (-du * np.sin(t) + dv * np.cos(t)) / b); d = np.abs(k - .955); fade = ringfade(cu, cv, a, b, t); th = np.arctan2(dv, du); w = np.interp(th, FA, fade, period=2 * np.pi); ang = np.where(d < best, w, ang); best = np.minimum(best, d)
core = np.exp(-(best / .034) ** 2)[..., None]; ringc = lin(np.array([8, 128, 140]) / 255) * (1 - core) + lin(np.array([195, 255, 250]) / 255) * core; ringc = ringc * ang[..., None] ** np.array([1.35, 1., .8])
lk = np.hypot(((u - 778.4) * np.cos(np.radians(38)) - (v - 611.3) * np.sin(np.radians(38))) / 50.3, (-(u - 778.4) * np.sin(np.radians(38)) - (v - 611.3) * np.cos(np.radians(38))) / 39.3); lm = lk < .885; st = np.array([0, .3, .6, .86]); lc = np.stack([np.interp(lk, st, lin(np.array(c) / 255.)) for c in ((200, 188, 150, 84), (242, 232, 196, 136), (231, 222, 190, 140))], -1); put("ports", np.where(lm[..., None], lc, ringc), 1.)
# lamps, fuses, wires
q = cd("bits"); L = np.where(q[..., 3] > .3, q[..., :3].mean(-1) / np.maximum(q[..., 3], .01), .35); _, u, v = up(F48[..., :1], "bits"); c = np.zeros(u.shape + (3,)); c[:] = lin(np.array([168, 24, 14]) / 255); led = u < 425.5; yel = (u > 425.5) & (u < 463) & (v < 511); g_ = G["bits"]; ib = IDS[g_["y"]:g_["y"] + g_["h"], g_["x"]:g_["x"] + g_["w"]]; from scipy.ndimage import distance_transform_edt as edt; ib = ib[tuple(edt(ib < 0, return_distances=False, return_indices=True))]      # the gaps take the nearest part, so no other colour bleeds over an edge
isp = lambda k: np.isin(ib, [i for i, n in enumerate(IDN) if n.startswith(k)])
rim = isp("collar"); c[rim] = lin(np.array([62, 84, 44]) / 255); fb_ = isp("fbase"); c[fb_] = lin(np.array([92, 16, 12]) / 255); led = isp('lamp'); yel = isp('fuse0'); c[led] = lin(np.array([44, 176, 22]) / 255); c[yel] = lin(np.array([172, 146, 52]) / 255); s = np.clip(L / np.median(L[q[..., 3] > .9]), .3, 3)[..., None]; hot = np.zeros_like(u)
for x in (354, 371, 388, 405, 420): hot = np.maximum(hot, np.exp(-((u - x + 1) ** 2 + (v - 512.5) ** 2) / 5.))
c = c * s ** .9 + hot[..., None] * lin(np.array([225, 255, 200]) / 255); put("bits", c); E["bits"] = np.where(led | yel, .85, .35)[..., None]
# lamp light on the ball: what the film has over the bare ball, by distance from the lamp on the ball
ex = np.clip(F48 - bf, 0, None); bins = np.arange(56, 134, 6); prof = [np.median(ex[clean & (np.abs(halo - r) < 3) & (U < 800) & (V > 510)], 0).round(3).tolist() for r in bins]; print("HALO", dict(zip(bins.tolist(), prof)))
at = np.zeros((2048, 4096, 3)); em = np.zeros((2048, 4096)); used = np.zeros((2048, 4096), int)
for g, q in G.items(): x, y, h, w = q["x"], q["y"], q["h"], q["w"]; at[y:y + h, x:x + w] = D[g]; em[y:y + h, x:x + w] = np.broadcast_to(E[g], (h, w, 1))[..., 0]; used[y:y + h, x:x + w] += 1
assert used.max() == 1; Image.fromarray((255 * np.clip(srgb(at), 0, 1)).round().astype("uint8")).save("tex/dash_d.png"); Image.fromarray((255 * np.clip(em, 0, 1)).astype("uint8")).save("tex/dash_e.png"); print("ATLAS fill %.2f" % (used > 0).mean())
