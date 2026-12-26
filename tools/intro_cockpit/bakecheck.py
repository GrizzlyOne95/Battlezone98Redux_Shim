"""bakecheck.py : does Painter's bake belong to this atlas? Each texel's baked position, seen from the pilot's eye, must land on the film pixel its chart claims; and the same with one part moved on purpose"""
import numpy as np, json; from scipy.ndimage import binary_erosion as Er
I = np.load("sp/ids.npy"); N = json.load(open("sp/ids.json")); G = json.load(open("out/atlas.json")); F = 508.10622; P = np.load("sp/bake/pos.npy").astype("f8"); U = np.zeros(I.shape); V = np.zeros(I.shape)
for q in G.values():
    if not isinstance(q, dict) or "px" not in q: continue
    s = np.s_[q["y"]:q["y"] + q["h"], q["x"]:q["x"] + q["w"]]; v, u = np.mgrid[0:q["h"], 0:q["w"]]; U[s] = q["u0"] + (u + .5) / q["px"]; V[s] = q["v0"] + (v + .5) / q["px"]
m = Er(I >= 0, iterations=4); k = np.flatnonzero(m)[::97]; X = P.reshape(-1, 3)[k]; a = (U.flat[k] - 445) / F; b = (342.5 - V.flat[k]) / F; id_ = I.flat[k]
def fit(a, b):
    """the six numbers of Painter's normalised box (scale and start per axis; overall size does not show in a view), by true pixel error"""
    from scipy.optimize import least_squares
    best = None
    for ax in ((0, 1, 2), (0, 2, 1)):
        x, y, z = (X[:, i] for i in ax)
        for sg in (1, -1):
            for z0 in (.3, .8):
                f = lambda s: np.r_[((s[0] * x + s[1]) / np.maximum(z0 + s[4] * z, .02) - a), ((s[2] * y + s[3]) / np.maximum(z0 + s[4] * z, .02) - b)] * F / 100
                r = least_squares(lambda s: f(s)[::5], [sg * 3, -1.5 * sg, 1, -.8, 1], loss="soft_l1", f_scale=.02); e = f(r.x) * 100; e = np.hypot(e[:len(a)], e[len(a):])
                if best is None or np.median(e) < np.median(best): best = e; fit.s = (ax, z0, r.x)
    return best
def say(e): r = {N[i]: round(float(np.median(e[id_ == i])), 1) for i in np.unique(id_)}; return np.percentile(e, [50, 95, 99]).round(2), {k: v for k, v in r.items() if v > 3}
print("film px off:", *say(fit(a, b))); j = id_ == N.index("ball_fin"); print("planted (fin +8 px):", *say(fit(a + j * 8 / F, b)))
print("box", fit.s)
