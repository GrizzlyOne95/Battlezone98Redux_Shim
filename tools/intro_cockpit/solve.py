"""solve.py : which lamps and which paint give the film frame. Alternates: lamp colours (non-negative least squares), then one paint gain per material.  -> out/solved.json, renders/solved.png"""
import numpy as np, json
from PIL import Image
from scipy.optimize import nnls
Z = np.load("out/bank.npz"); B = Z["B"].astype(float); ids = Z["ids"]; names = [n[2:] for n in Z["names"]]; n, H, W, _ = B.shape
a = np.median([np.array(Image.open(f"ref/m/s48_{i:02d}.png").convert("RGB"), float) for i in range(1, 9)], 0)[435:660, 20:870]
a = np.array(Image.fromarray(a.round().astype("uint8")).resize((W, H), 1), float) / 255; film = np.where(a > .04045, ((a + .055) / 1.055) ** 2.4, a / 12.92)
V, U = np.mgrid[0:H, 0:W]; u = 20 + (U + .5) * 2; v = 435 + (V + .5) * 225 / H; lit = ["ball", "ball_fin", "brow", "bulkhead", "console", "knee", "radar_bowl", "radar_dish", "radar_ring", "screen_frame", "ledge", "wing", "radar_nub"]
use = np.isin(ids, [names.index(k) + 1 for k in lit])
for c, r in (((143, 480), 14), ((292, 530), 17), ((160, 645), 24)): use &= np.hypot(u - c[0], v - c[1]) > r      # N E S W
use &= ~((u - 20 + 660 - v < 60) & (v > 600)) & ~((870 - u + 660 - v < 55) & (v > 600)) & ~((abs(abs(u - 148) - (538 - v) * 1.0) < 5) & (v < 542) & (v > 490))      # picture corners, view cone
emi = np.isin(ids, [names.index(k) + 1 for k in ("port_ring", "bar_heat", "bar_cold", "lamp", "fuse0", "fuse1", "wire", "screen")]); e2 = emi.copy()
for dy in (-1, 0, 1):
    for dx in (-1, 0, 1): e2 |= np.roll(np.roll(emi, dy, 0), dx, 1)
use &= ~e2; m = ids[use]; X = B[:, use]; Y = film[use]; wt = 1 / (Y.mean(1) + .02) ** .75; G = {k: np.ones(3) for k in lit}      # weight: dark areas count nearly as much as bright ones
g = np.ones((len(m), 3)); w = np.zeros((n, 3)); idx = [np.where(m == names.index(k) + 1)[0] for k in lit]; sc = X.mean((1, 2)) + 1e-9
for it in range(14):
    for c in range(3): A = (X[:, :, c] * g[:, c]).T / sc; A = np.r_[A * wt[:, None], np.eye(n) * .15 * np.sqrt(len(m)) * .02]; w[:, c] = nnls(A, np.r_[Y[:, c] * wt, np.zeros(n)])[0] / sc
    P = np.einsum("lpc,lc->pc", X, w)
    for k, i in zip(lit, idx):
        if len(i) > 8: G[k] = np.clip(((P[i] * Y[i]) * wt[i, None] ** 2).sum(0) / ((P[i] ** 2) * wt[i, None] ** 2).sum(0).clip(1e-12), .15, 5); g[i] = G[k]
    if it % 4 == 1 or it == 13: print(it, "error", round(float((np.abs(P * g - Y) * wt[:, None]).mean()), 4))
full = np.einsum("lhwc,lc->hwc", B, w)
for k in lit: full[ids == names.index(k) + 1] *= G[k]
s = lambda x: (lambda y: (255 * np.clip(y, 0, 1) ** .55).astype("uint8"))(np.where(x > .0031308, 1.055 * x.clip(1e-9) ** (1 / 2.4) - .055, x * 12.92)); full[emi] = film[emi] * .5
S = Image.new("RGB", (1700, 1350)); [S.paste(Image.fromarray(q).resize((1700, 450), 3), (0, i * 450)) for i, q in enumerate((s(film), s(full), np.where(use[..., None], s(np.abs(film - full)), 0).astype("uint8")))]; S.save("renders/solved.png")
C = Z["C"]; L = [dict(pos=C[i, :3].tolist(), aim=C[i, 3:6].tolist(), size=float(C[i, 6]), w=w[i].tolist()) for i in range(n) if w[i].max() * sc[i] > 1e-5]; json.dump(dict(lights=L, gain={k: list(map(float, q)) for k, q in G.items()}), open("out/solved.json", "w"), indent=0); print("lamps used", len(L)); print({k: q.round(2).tolist() for k, q in G.items()})
