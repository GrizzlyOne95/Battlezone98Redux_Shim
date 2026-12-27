"""plates3.py : the compass plates' circle from the still frame ref/a48.png: three plates a quarter turn apart, their places and their sizes."""
import numpy as np
from PIL import Image
from scipy.ndimage import label, find_objects
from scipy.optimize import least_squares
F = 508.10622; a = np.asarray(Image.open("ref/a48.png").convert("RGB"), "f4").min(-1); M = []
for u, v, r in ((143, 480, 13), (292, 530, 15), (160, 645, 19)):
    w = a[v - r:v + r + 1, u - r:u + r + 1]; m = w > .5 * w.max(); y, x = np.where(m); M.append((u - r + (x.min() + x.max()) / 2, v - r + (y.min() + y.max()) / 2, x.max() - x.min() + 1, y.max() - y.min() + 1))
M = np.array(M, float); print("plates", M.tolist())
def pts(p, an):
    el, yaw, r, cu, cv = p[:5]; n = np.array([np.sin(yaw) * np.cos(el), -np.cos(yaw) * np.cos(el), np.sin(el)]); c = np.array([(cu - 445) / F, 1, (342.5 - cv) / F]) * .82; e = np.cross([0, 1, 0], n); e /= np.linalg.norm(e); g = np.cross(n, e); return c + r * (np.cos(an)[:, None] * e + np.sin(an)[:, None] * g), n, c, e, g
def res(p):
    q = pts(p, p[5] - np.arange(3) * np.pi / 2)[0]; return np.r_[445 + F * q[:, 0] / q[:, 1] - M[:, 0], 342.5 - F * q[:, 2] / q[:, 1] - M[:, 1], .5 * (F * p[6] / q[:, 1] - M[:, 2:].mean(1))]
S = [least_squares(res, [el, yw, .25, 148, 560, ph, .035]) for el in (.9, 1.2) for yw in (0, .2) for ph in (1.6, 2.4, .8)]; b = min(S, key=lambda s: s.cost); p = b.x
print("rms %.2f px" % np.sqrt((b.fun ** 2).mean()), "el %.1f yaw %.1f r %.4f centre %.1f %.1f first plate at %.1f deg plate %.4f" % (*np.degrees(p[:2]), *p[2:5], np.degrees(p[5]), p[6]))
q, n, c, e, g = pts(p, np.radians(np.arange(0, 360, 45))); print("path", np.stack([445 + F * q[:, 0] / q[:, 1], 342.5 - F * q[:, 2] / q[:, 1]], -1).round().astype(int).tolist(), "size", (F * p[6] / q[:, 1]).round(1).tolist())
o = lambda v: [round(float(k), 5) for k in (-v[0], v[2], v[1])]; print("mesh axes: centre", o(c), "right*r", o(e * p[2]), "ahead*r", o(g * p[2]))
