"""masks.py : what Painter paints where, and the relief too fine for the model (seams, screws, ribs, the dish's grid, braid), all placed in film pixels.  -> sp/m_<name>.png (4096x2048), sp/height.npy (film pixels, + towards the pilot)"""
import numpy as np, json, re, math; from PIL import Image; from scipy.ndimage import gaussian_filter as gf, binary_dilation
I = np.load("sp/ids.npy"); N = json.load(open("sp/ids.json")); G = json.load(open("out/atlas.json")); F = 508.10622; H = np.zeros(I.shape, "f4"); rng = np.random.default_rng(7)
of = lambda *n: np.isin(I, [i for i, k in enumerate(N) if any(k.startswith(q) for q in n)])
M = dict(copper=of("brow", "ball_fin", "screen_frame", "console", "wing", "tip"), gold=of("radar_ring", "ledge"), dark=of("bar_heat_frame", "bar_cold_frame", "collar", "radar_bowl", "fbase", "knee", "bulkhead", "ball_pivot"), dish=of("radar_dish", "radar_nub"), hub=of("radar_hub"), ball=(I == N.index("ball")), glass=of("port_ring", "port_lamp"), green=np.isin(I, [i for i, k in enumerate(N) if re.fullmatch(r"lamp\d", k)]), red=of("fuse1", "wire"), yellow=of("fuse0"))
assert (sum(m.astype(int) for m in M.values()) == (I >= 0)).all()
groove, metal = np.zeros(I.shape, "f4"), np.zeros(I.shape, "f4")      # where dirt sits, where paint is rubbed away
def chart(g): q = G[g]; s = np.s_[q["y"]:q["y"] + q["h"], q["x"]:q["x"] + q["w"]]; v, u = np.mgrid[0:q["h"], 0:q["w"]]; return s, q["u0"] + (u + .5) / q["px"], q["v0"] + (v + .5) / q["px"], I[s] >= 0
line = lambda d, w: np.exp(-(d / w) ** 2)      # a soft groove, d = distance to its middle in film pixels
def add(s, h, g=None, m=None): H[s] += h; groove[s] = np.maximum(groove[s], np.clip(g, 0, 1)) if g is not None else groove[s]; metal[s] = np.maximum(metal[s], np.clip(m, 0, 1)) if m is not None else metal[s]
def seam(s, d, w=.5, deep=.55, ok=1): l = line(d, w) * ok; add(s, -deep * l + .12 * line(np.abs(d) - w * 2.1, w * .7) * ok, l, .55 * line(np.abs(d) - w * 2.1, w * .8) * ok)
def screw(s, u, v, cu, cv, r=2.1, a=None, sq=1.):      # a slotted head in a countersink; sq = how flat the face is seen
    x, y = u - cu, (v - cv) / sq; d = np.hypot(x, y); a = rng.uniform(0, math.pi) if a is None else a; sl = np.abs(x * math.sin(a) - y * math.cos(a)); head = np.clip((r - d) / .5, 0, 1); slot = line(sl, .34) * head * (d < r * .86); add(s, .55 * head * (1 - .25 * (d / r) ** 2) - .5 * slot - .4 * line(d - r - .35, .4), np.maximum(line(d - r - .4, .45), slot), .8 * head * (1 - slot))
exec(re.search(r"(?s)LIP = \[.*?\]\n", open("dash.py", encoding="utf8").read()).group(0))
def curve(rows, m=6):
    r = np.array(rows, float); r = np.r_[[2 * r[0] - r[1]], r, [2 * r[-1] - r[-2]]]; o = []
    for i in range(1, len(r) - 2):
        for t in np.arange(m) / m: a, b, c, d = r[i - 1:i + 3]; o.append(.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t ** 3))
    return np.array(o + [r[-2]])
L = curve(LIP); top = lambda u: np.interp(u, L[:, 0], L[:, 1]); low = lambda u: np.interp(u, L[:, 0], L[:, 3])
# brow: joints, screws, a framed lamp channel, two fine rolled lines
s, u, v, ok = chart("brow"); a, b = top(u), low(u); t = (v - a) / (b - a); wide = np.clip((b - a - 14) / 14, 0, 1)
for t0, w in ((.215, .45), (.66, .45)): seam(s, (t - t0) * (b - a), w, .35, wide)
for c in (-62, 46, 904, 962): lean = (t - .5) * (b - a) * .18 * np.sign(445 - c); seam(s, u - c - lean, .5, .55)
for c in (-70, -54, 896, 912, 954, 970): c = float(c); screw(s, u, v, c, float(top(c) + .45 * (low(c) - top(c))), 1.9 if 200 < c < 700 else 2.1)
bx = np.maximum(np.abs(u - 402) - 64, np.abs(t - .455) * (b - a) - 7.4); seam(s, bx, .4, .4)      # round the lamps and fuses
for c in (341.5, 477): screw(s, u, v, c, float(top(c) + .455 * (low(c) - top(c))), 1.7)
for g, cs in (("tipl", (-186, -258)), ("tipr", (1076, 1148))):      # the ends for wide screens: the same rolled lines, a joint each
    s, u, v, ok = chart(g); a, b = top(u), low(u); t = (v - a) / (b - a)
    for t0, w in ((.215, .45), (.66, .45)): seam(s, (t - t0) * (b - a), w, .35)
    for c in cs: seam(s, u - c - (t - .5) * (b - a) * .18 * np.sign(445 - c), .5, .55); c += 8 * np.sign(445 - c); screw(s, u, v, c, float(top(c) + .45 * (low(c) - top(c))), 2.1)
# rim: bearing notches on the outer ridge, one long one each quarter
s, u, v, ok = chart("ring"); th = np.arctan2(-(v - 585) / 128, (u - 148) / 152); k = np.hypot((u - 148) / 152, (v - 585) / 128)
for i in range(24): d = np.abs((th - math.radians(15 * i) + math.pi) % (2 * math.pi) - math.pi) * 145; r0 = 1.022 if i % 6 else 1.0; seam(s, d, .42, .5, np.clip((k - r0) / .004, 0, 1) * np.clip((1.066 - k) / .004, 0, 1))
add(s, .05 * np.sin(k * 152 * 2 * math.pi / 1.7) * ok)
# dish: the film's fine wire grid, a rim line, a seat round the hub
s, u, v, ok = chart("dish"); x, y = (u - 147) / 135, (v - 554) / 84; k = np.hypot(x, y); D = I[s] == N.index("radar_dish"); fr = lambda a, p: np.abs((a / p + .5) % 1 - .5) * p
g = np.maximum(line(fr(x, .0317) * 135, .42), line(fr(y, .0467) * 84, .42)) * D * (k > .4) * (k < .955); add(s, .30 * g, .8 * D * (k > .4) * (k < .955) * (1 - g) ** 2, .5 * g)
for r in (.955, .40): seam(s, (k - r) * 100, .6, .6, D)
hb = I[s] == N.index("radar_hub"); add(s, .12 * hb * line((k * 135) % 6 - 3, .7))
# ball: a seat round each port, two seams between them, a cast skin
s, u, v, ok = chart("ball"); B = np.array([.5344552, -.4237205, .93]); R = 120.8 / F * .93 * .985; d = np.stack([(u - 445) / F, (342.5 - v) / F, np.ones_like(u)], -1); d /= np.linalg.norm(d, axis=-1, keepdims=True); q = d @ B; dis = np.maximum(q * q - (B @ B - R * R), 0); n = (d * (q - np.sqrt(dis))[..., None] - B) / R
PORT = [(647.5, 487.6, 44.8, 25.6, 45), (788.3, 480.3, 44.8, 29., -35), (647.5, 600.7, 50.3, 26.5, -51.5), (778.4, 611.3, 50.3, 39.3, 38)]; far = np.full(u.shape, 9.); C = []
for cu, cv, a, b, ang in PORT:
    w = math.radians(ang); du, dv = u - cu, cv - v; k = np.hypot((du * math.cos(w) + dv * math.sin(w)) / a, (dv * math.cos(w) - du * math.sin(w)) / b); far = np.minimum(far, k); seam(s, (k - 1.17) * (a + b) / 2, .45, .3, .6); i, j = int((cv - G["ball"]["v0"]) * 3.2), int((cu - G["ball"]["u0"]) * 3.2); C.append(n[i, j] / np.linalg.norm(n[i, j]))
free = np.clip((far - 1.2) / .02, 0, 1)
for (i, j), (k, l) in (((0, 2), (1, 3)), ((0, 1), (2, 3))): e = C[i] + C[j] - C[k] - C[l]; e /= np.linalg.norm(e); seam(s, (n @ e) * 126, .45, .28, free * .55)
# fin: a joint and three screws down the broad face
s, u, v, ok = chart("fin"); FIN = curve([(618, 646, 473), (611, 634, 491), (602, 623, 511), (592, 613, 545), (588, 612, 579), (590, 622, 618), (594, 639, 652), (601, 664, 700)]); fa, fb = (np.interp(v, FIN[:, 2], FIN[:, k]) for k in (0, 1))
seam(s, v - 560 - .25 * (u - fa), .5, .5)
for c in (548, 574, 640): w = lambda k: float(np.interp(c, FIN[:, 2], FIN[:, k])); screw(s, u, v, w(0) + .78 * (w(1) - w(0)), c, 1.8)
# bezels: fine ribs on the inner step, screws in the screen's foot, a joint each side of it; the twisted trims
s, u, v, ok = chart("panes"); X = lambda n: I[s] == N.index(n); fr_ = X("screen_frame"); ex = np.maximum(np.abs(u - 441.5) - 59.5, np.abs(v - 587) - 36); side = np.abs(u - 441.5) - 59.5 > np.abs(v - 587) - 36; step = fr_ * np.clip((ex - .9) / .3, 0, 1) * np.clip((3.6 - ex) / .3, 0, 1) * side; rib = .5 + .5 * np.cos(v * 2 * math.pi / 2.2); add(s, .3 * rib * step, .7 * (1 - rib) * step, .4 * rib * step)
for c in (380.5, 502.5): screw(s, u, v, c, 632.4, 2.0)
seam(s, u - 441.5, .4, .4, fr_ * (v > 623)); seam(s, u - 441.5, .4, .4, fr_ * (v < 551))
for c in ("bar_heat_frame", "bar_cold_frame"): seam(s, v - 588, .4, .4, X(c))
for c, sg in (("ledge0", 1), ("ledge1", -1)): z = X(c); tw = np.cos((u + sg * v * 1.4) * 2 * math.pi / 3.4); add(s, .07 * tw * z, .22 * (tw < -.55) * z, .3 * (tw > .5) * z)
# console: screws, cooling slots right of the ammo bar
s, u, v, ok = chart("console")
for c in ((306, 634), (603, 634), (307, 540), (597, 538), (374.5, 634), (510, 634)): screw(s, u, v, *c, 1.9)
for i in range(7): c = 566 + i * 7.5; q = np.maximum(np.abs(v - c) - 1.2, np.abs(u - 588) - 9); add(s, -.8 * np.clip(-q / .8 + .5, 0, 1), np.clip(-q + 1, 0, 1), .5 * line(q - .9, .5))
# wires: braid. bowl: turned lines. wings: joints and screws
s, u, v, ok = chart("bits"); w = np.isin(I[s], [i for i, k in enumerate(N) if k.startswith("wire")]); br = np.cos((u + 1.2 * v) * 2 * math.pi / 2.6); add(s, .10 * br * w, .5 * (br < -.6) * w)
s, u, v, ok = chart("bowl"); k = np.hypot((u - 147) / 146, (v - 566) / 112); add(s, .10 * np.cos(k * 146 * 2 * math.pi / 5))
s, u, v, ok = chart("wings")
for c in (548, 602, 650): seam(s, v - c + .1 * np.abs(u - 445), .8, .8)
for c in (-128, -70, 958, 1018): seam(s, u - c, .8, .8)
H[I < 0] = 0; keep = binary_dilation(I >= 0, iterations=6); g1, g2 = gf(rng.standard_normal(I.shape).astype("f4"), .8), gf(rng.standard_normal(I.shape).astype("f4"), 3.); cast = (M["copper"] | M["dark"] | M["ball"]); H += cast * (.022 * g1 / g1.std() + .03 * g2 / g2.std()) * np.where(M["ball"], 1.4, 1)
np.save("sp/height.npy", H.astype("f2")); M["groove"] = groove; M["metal"] = metal
for k, m in M.items(): Image.fromarray((255 * np.clip(binary_dilation(m, iterations=5) if m.dtype == bool else m, 0, 1)).astype("uint8")).save(f"sp/m_{k}.png", compress_level=1)
gx, gy = np.gradient(gf(H, .6)); sh = np.clip(.5 - .5 * gx - .35 * gy, 0, 1) * (.3 + .7 * keep); Image.fromarray((sh * 255).astype("uint8")).save("out/height_look.png"); print("height", H.min().round(2), H.max().round(2))
