"""glyphs.py : the dash's lettering, drawn in strokes after the film's own (87-89 s): small capitals for "SCRAP:" and "PILOTS:", figures, and the compass plates' letters.
-> tex/osh_film_glyphs.png (512 x 128). R = the strokes, G = the glow round them. Labels 184 wide in two rows; upper right ten figures of 30; lower right N E S W, 64 each"""
import numpy as np; from PIL import Image, ImageDraw, ImageFilter
K = 4; I = Image.new("L", (512 * K, 128 * K)); D = ImageDraw.Draw(I)
# strokes on a 0..1 box, y down; corners are square, as in the film
A = dict(S=[[(1, 0), (0, 0), (0, .5), (1, .5), (1, 1), (0, 1)]], C=[[(1, 0), (0, 0), (0, 1), (1, 1)]], R=[[(0, 1), (0, 0), (1, 0), (1, .55), (0, .55)], [(.55, .55), (1, 1)]], A=[[(0, 1), (0, 0), (1, 0), (1, 1)], [(0, .6), (1, .6)]], P=[[(0, 1), (0, 0), (1, 0), (1, .6), (0, .6)]], I=[[(.5, 0), (.5, 1)]], L=[[(0, 0), (0, 1), (1, 1)]], O=[[(.5, 0), (1, 0), (1, 1), (0, 1), (0, 0), (.5, 0)]], T=[[(0, 0), (1, 0)], [(.5, 0), (.5, 1)]],
    N=[[(0, 1), (0, 0), (.5, 0), (.5, 1), (1, 1), (1, 0)]], E=[[(1, .5), (0, .5)], [(1, .5), (1, 0), (0, 0), (0, 1), (1, 1)]], W=[[(0, 0), (0, 1), (1, 1), (1, 0)], [(.5, 0), (.5, 1)]])
A.update({"0": A["O"], "1": [[(.25, 0), (.6, 0), (.6, 1)]], "2": [[(0, 0), (1, 0), (1, .5), (0, .5), (0, 1), (1, 1)]], "3": [[(0, 0), (1, 0), (1, 1), (0, 1)], [(.2, .5), (1, .5)]], "4": [[(0, 0), (0, .55), (1, .55)], [(.75, .2), (.75, 1)]], "5": A["S"], "6": [[(1, 0), (0, 0), (0, 1), (1, 1), (1, .5), (0, .5)]], "7": [[(0, 0), (1, 0), (1, 1)]], "8": A["O"] + [[(0, .5), (1, .5)]], "9": [[(1, .55), (0, .55), (0, 0), (1, 0), (1, 1), (0, 1)]]})
def round_(q, r):      # corners cut twice, so the bends are soft
    for _ in range(2):
        o = [q[0]]
        for i in range(1, len(q) - 1):
            a, b, c = map(np.array, q[i - 1:i + 2]); la, lc = np.linalg.norm(a - b), np.linalg.norm(c - b); o += [tuple(b + (a - b) / la * min(r, la / 2)), tuple(b + (c - b) / lc * min(r, lc / 2))]
        o.append(q[-1]); q = [p for i, p in enumerate(o) if not i or np.hypot(p[0] - o[i - 1][0], p[1] - o[i - 1][1]) > .01]; r /= 2.6
    return q
def draw(ch, x, y, w, h, t, r):
    for s in A[ch]:
        q = round_([(x + a * w, y + b * h) for a, b in s], r); D.line(q, 255, int(t), joint="curve")
        for a, b in q: D.ellipse([a - t / 2, b - t / 2, a + t / 2, b + t / 2], 255)
def label(word, y0):      # a tall first letter, then small capitals, as the film sets them
    x = 10.; n = len(word); g = 7.; big = 25.; small = (184 - 20 - 5 - big - g * n) / (n - 1)
    for i, c in enumerate(word):
        w = big if not i else small; top = 14 if not i else 23
        if c == "I": w *= .4
        draw(c, x * K, (y0 + top) * K, w * K, (52 - top) * K, 5.2 * K, 4 * K); x += w + g
    for v in (28, 49): D.ellipse([(x - 1) * K, (y0 + v - 3) * K, (x + 5) * K, (y0 + v + 3) * K], 255)
label("SCRAP", 0); label("PILOTS", 64)
for n in range(10): draw(str(n), (184 + 30 * n + 6.5) * K, 14 * K, 17 * K, 38 * K, 5.2 * K, 4 * K)
for n, c in enumerate("NESW"): draw(c, (184 + 64 * n + 14) * K, (64 + 14) * K, 36 * K, 36 * K, 8.6 * K, 8 * K)
s = I.filter(ImageFilter.GaussianBlur(2.2)).resize((512, 128), 3); g = I.filter(ImageFilter.GaussianBlur(4.5 * K)).resize((512, 128), 3); g = np.clip(np.asarray(g, "f4") * 1.7, 0, 255).astype("u1")
Image.merge("RGB", (s, Image.fromarray(g), s)).save("tex/osh_film_glyphs.png")
