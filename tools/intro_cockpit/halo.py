"""halo.py : how the lamp's light falls off over the ball, as an angle seen from the ball's centre -> out/halo.json (the shader's curve)"""
import io, contextlib, json, math, numpy as np
with contextlib.redirect_stdout(io.StringIO()): exec(open("paint.py", encoding="utf8").read())
Fx = 317.5 / math.tan(math.radians(32)); P3 = lambda u, v, d: np.array([(u - 445) / Fx * d, d, (342.5 - v) / Fx * d]); bc = P3(737, 574, .93); br = 126 / Fx * .93 * .985
def dirs(u, v):
    q = np.stack([(u - 445) / Fx, np.ones_like(u), (342.5 - v) / Fx], -1); q /= np.linalg.norm(q, axis=-1, keepdims=True); b = q @ bc; w = q * b[..., None] - bc; p2 = (w ** 2).sum(-1); return (q * (b - np.sqrt(np.clip(br * br - p2, 0, None)))[..., None] - bc) / br, p2 < (.985 * br) ** 2
t = math.radians(38); du, dv = U - LAMP[0], -(V - LAMP[1]); th = np.degrees(np.arctan2(dv, du)) % 360; k = np.hypot((du * np.cos(t) + dv * np.sin(t)) / 50.3, (-du * np.sin(t) + dv * np.cos(t)) / 39.3); out = (k - 1) * 45      # about film pixels outside the ring
m = bm & ~near(of("port_ring0", "port_ring1", "port_ring2", "ball_fin", "brow"), 4) & ~corner & (V < 658)
print("luma of the film by direction (deg, 90 = up) and distance outside the ring"); D_ = [2, 5, 9, 13, 18, 24, 31, 40, 50, 62]; print("dir ", D_[:-1])
for a in range(0, 360, 30):
    row = []
    for p, q in zip(D_[:-1], D_[1:]): z = m & (out >= p) & (out < q) & (np.abs((th - a + 180) % 360 - 180) < 15); row.append(tuple((100 * np.median(F48[z], 0)).round(1)) if z.sum() > 8 else None)
    print(a, row)
