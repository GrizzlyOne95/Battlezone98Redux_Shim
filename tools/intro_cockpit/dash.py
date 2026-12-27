"""dash.py : greybox of the Battlezone (1998) intro dash. Every outline is measured in the film frame ref/A_master.png (900x700 crop, pixels u,v) and pushed out from the pilot's eye through
the game's 64 degree lens, so the model matches the film from the eye. Eye = origin, metres, Blender axes: x right, y forward, z up.   blender -b --factory-startup -P dash.py -- [plant] [hi]
hi = the same shapes with every corner rounded, for the bake -> dash_hi.blend"""
import bpy, bmesh, math, sys, json, numpy as np
from mathutils import Vector as V
from mathutils.bvhtree import BVHTree
CU, CV = 445., 342.5; F = 317.5 / math.tan(math.radians(32)); E0 = V((0, 0, 0))
ray = lambda u, v: V(((u - CU) / F, 1., (CV - v) / F))
P = lambda u, v, d: ray(u, v) * d
def on(u, v, c, n): r = ray(u, v); return r * (c.dot(n) / r.dot(n))
def nrm(el, yaw=0.): e, y = math.radians(el), math.radians(yaw); return V((math.sin(y) * math.cos(e), -math.cos(y) * math.cos(e), math.sin(e)))
COL = dict(bronze=(.36, .21, .10), gold=(.62, .42, .16), ball=(.15, .09, .065), black=(.035, .035, .045), dish=(.05, .13, .12), blue=(.10, .30, .55), cyan=(.10, .85, .85), white=(.85, .95, .95), screen=(.05, .03, .12), green=(.1, .8, .12), red=(.65, .05, .03), yellow=(.8, .75, .1), wing=(.20, .15, .11))
PARTS = {}; HI = "hi" in sys.argv
def cut(q, closed, n=3):      # corners rounded by cutting them (Chaikin): stays inside the low shape
    for _ in range(n): k = len(q); z = [w for i in range(k if closed else k - 1) for w in (q[i] * .8 + q[(i + 1) % k] * .2, q[i] * .2 + q[(i + 1) % k] * .8)]; q = z if closed else [q[0]] + z + [q[-1]]
    return q
for o in list(bpy.data.objects): bpy.data.objects.remove(o)
def make(name, verts, faces, col, smooth=40):
    me = bpy.data.meshes.new(name); me.from_pydata([tuple(v) for v in verts], [], faces); bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-6); bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    if bm.calc_volume(signed=True) < 0: bmesh.ops.reverse_faces(bm, faces=bm.faces)
    bm.to_mesh(me); bm.free(); o = bpy.data.objects.new(name, me); bpy.context.collection.objects.link(o); me.polygons.foreach_set("use_smooth", [True] * len(me.polygons)); me.set_sharp_from_angle(angle=math.radians(smooth))
    m = bpy.data.materials.get(col) or bpy.data.materials.new(col); m.diffuse_color = COL[col] + (1,); me.materials.append(m); o.color = COL[col] + (1,); PARTS[name] = o; return o
def push(k, *names):      # nearer or farther along the lines of sight: the picture from the eye stays, only what hides what changes
    for n, o in PARTS.items():
        if n.startswith(names): o.data.transform(__import__("mathutils").Matrix.Scale(k, 4))
def loft(name, loops, col, wrap=False, smooth=40, hi=""):
    """loops of equal length, joined ring to ring; wrap = last joins first (a frame), otherwise both ends are capped. hi: which way the high version is rounded, i = along each loop, j = from loop to loop, nothing = small bevels"""
    if HI and "i" in hi: loops = [cut(list(l), True) for l in loops]
    if HI and "j" in hi: loops = [list(l) for l in zip(*[cut(list(c), wrap) for c in zip(*loops)])]
    n = len(loops[0]); k = len(loops); vs = [p for l in loops for p in l]; fs = []
    for j in range(k if wrap else k - 1):
        for i in range(n): a, b, c = j * n + i, j * n + (i + 1) % n, ((j + 1) % k) * n; fs.append((a, b, c + (i + 1) % n, c + i))
    if not wrap: fs += [tuple(range(n))[::-1], tuple(range((k - 1) * n, k * n))]
    o = make(name, vs, fs, col, 180 if HI and hi else smooth)
    if HI and not hi: b = o.modifiers.new("b", "BEVEL"); b.width = .0011; b.segments = 3; b.limit_method = "ANGLE"; b.angle_limit = math.radians(35); b.harden_normals = False; o.data.polygons.foreach_set("use_smooth", [True] * len(o.data.polygons)); o.data.attributes.remove(o.data.attributes["sharp_edge"]) if "sharp_edge" in o.data.attributes else None
    return o
def ell(cx, cy, a, b, c, n, off=0., N=56): return [on(cx + a * math.cos(t), cy - b * math.sin(t), c + n * off, n) for t in np.arange(N) * 2 * math.pi / N]
def ball(name, c, r, col, nu=12, nv=6):
    if HI: nu, nv = nu * 3, nv * 3
    vs = [c + V((0, 0, -r))] + [c + V((math.cos(p) * math.cos(t), math.cos(p) * math.sin(t), math.sin(p))) * r for p in (np.arange(1, nv) / nv - .5) * math.pi for t in np.arange(nu) * 2 * math.pi / nu] + [c + V((0, 0, r))]; fs = [(0, 1 + (i + 1) % nu, 1 + i) for i in range(nu)] + [(1 + j * nu + i, 1 + j * nu + (i + 1) % nu, 1 + (j + 1) * nu + (i + 1) % nu, 1 + (j + 1) * nu + i) for j in range(nv - 2) for i in range(nu)] + [(len(vs) - 1, 1 + (nv - 2) * nu + i, 1 + (nv - 2) * nu + (i + 1) % nu) for i in range(nu)]; return make(name, vs, fs, col, 60)
def tube(name, pts, r, col, N=8, closed=False, up=V((0, -.3, 1))):
    L = []; k = len(pts)
    for i, p in enumerate(pts): t = ((pts[(i + 1) % k] if closed or i < k - 1 else p) - (pts[i - 1] if closed or i else p)).normalized(); a = t.cross(up).normalized(); b = a.cross(t); L.append([p + (a * math.cos(q) + b * math.sin(q)) * (r[i] if isinstance(r, list) else r) for q in np.arange(N) * 2 * math.pi / N])
    return loft(name, L, col, wrap=closed, smooth=60, hi="i")
def smooth(rows, m):      # a table of rows through a Catmull-Rom curve, m steps per span
    m = m * 3 if HI else m; r = np.array(rows, float); r = np.r_[[2 * r[0] - r[1]], r, [2 * r[-1] - r[-2]]]; out = []
    for i in range(1, len(r) - 2):
        for t in np.arange(m) / m: a, b, c, d = r[i - 1:i + 3]; out.append(.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t ** 3))
    return np.array(out + [r[-2]])
# 1 brow: u, lip v, lip depth, low-edge v, low-edge depth.  |u| outside 20..870 is off the film's 4:3 picture: invented, for the 16:9 view; past -170 and 1060 it runs on down until it leaves the picture, for wider screens
LIP = [(-330, 700, .50, 792, .475), (-250, 625, .54, 702, .52), (-170, 575, .60, 636, .585), (-90, 525, .66, 570, .65), (-30, 493, .74, 520, .735), (19, 474, .78, 488, .775), (62, 460, .80, 471, .79), (110, 450, .81, 465, .80), (150, 447, .815, 463, .80), (190, 451, .82, 468, .80), (226, 462, .83, 487, .80), (266, 478, .84, 512, .795), (314, 492, .85, 530, .79), (370, 499, .86, 541, .785), (430, 501, .86, 541, .785), (490, 499, .86, 541, .785), (542, 494, .85, 537, .785), (586, 482, .84, 522, .79), (626, 468, .81, 494, .785), (670, 456, .79, 469, .775), (706, 449, .782, 460, .772), (738, 446, .78, 457, .77), (778, 450, .778, 461, .768), (830, 462, .77, 475, .765), (870, 473, .76, 488, .755), (920, 491, .74, 518, .735), (980, 522, .66, 567, .65), (1060, 572, .60, 633, .585), (1140, 622, .54, 699, .52), (1220, 698, .50, 790, .475)]
brow = []; ends = {"L": [], "R": []}
for u, v, d, w, e in smooth(LIP, 3):
    h = min(w - v, 30.) / 30.; a, b = P(u, v, d), P(u, w, e); front = [P(u, v + (w - v) * t, d + (e - d) * t + o * (.45 + .55 * h)) for t, o in ((.05, -.007), (.14, -.0085), (.23, -.0055), (.30, .002), (.60, .003), (.68, -.003), (.78, -.0095), (.90, -.0085))]
    x = min(1., max(0., (abs(u - 750) - 115) / 60.)); k = .022 + .078 * x * x * (3 - 2 * x)      # thin where it passes in front of the ball, and at both far ends
    back = V((a.x * (1 + .4 * k), a.y + k, a.z - .6 * k)); low = V((b.x * (1 + .5 * k), a.y + k, b.z - .5 * k)); row = [a, *front, b, V((b.x, b.y + .2 * k, b.z - .12 * k)), low, back, V((a.x * (1 + .1 * k), a.y + .22 * k, a.z - .04 * k))]
    for q, own in ((brow, -170.01 < u < 1060.01), (ends["L"], u < -169.99), (ends["R"], u > 1059.99)):
        if own: q.append(row)
[loft("tip" + n, q, "bronze", smooth=60, hi="i") for n, q in ends.items()]; loft("brow", brow, "bronze", smooth=60, hi="i"); bvh = BVHTree.FromObject(PARTS["brow"], bpy.context.evaluated_depsgraph_get())
def seat(u, v, lift=0.): h = bvh.ray_cast(E0, ray(u, v).normalized()); assert h[0], ("no brow under", u, v); n = h[1] if h[1].dot(ray(u, v)) < 0 else -h[1]; return h[0] + n * lift
# 2 radar bowl: ring, wall, dish, hub in one closed skin
rn, rc = nrm(54, 12), P(148, 585, .66); dn, dc = nrm(74, 10), P(148, 552, .82); R = lambda g, o: ell(148, 585, 152 + g, 128 + g * .85, rc, rn, o); D = lambda a, b, o=0.: ell(147, 554, a, b, dc, dn, o)      # the film's dish is 126 x 78.4 at v 552; larger here, so the game's radar has more room
loft("radar_bowl", [D(129, 80, -.05), D(155, 100, -.03), R(9, -.045), R(10, -.006), R(5, -.004), R(0, -.003), R(-6, -.004), R(-10, -.008), R(-12, -.03), D(141, 88, .012), D(136, 84.6, 0)], "black", smooth=50)
loft("radar_ring", [R(11.5, -.012), R(11, .002), R(9, .0085), R(5.5, .0105), R(3, .0065), R(1.6, .0045), R(.4, .0075), R(-2, .0150), R(-5, .0165), R(-7.8, .0120), R(-9.2, .0)], "gold", wrap=True, smooth=70, hi="j")
loft("radar_dish", [D(135, 84, -.012), D(135, 84, .003), D(45, 28, .003), D(43.5, 27, .007), D(41, 25, .007), D(40, 24.4, .003)], "dish"); loft("radar_hub", [D(39.5, 24, .001), D(39.5, 24, .0045)], "blue")
for i in range(7):
    t = math.radians(248 + 360 / 7 * i); u, v = 145 + 59 * math.cos(t), 558.5 - 33 * math.sin(t); loft("radar_nub%d" % i, [ell(u, v, a, a * .62, dc, dn, o, 8) for a, o in ((10, -.004), (10, .006), (7, .011))], "black")
push(.75, "radar_")      # the whole bowl clear in front of the brow: they used to cut through each other along the ring
# 3 ball in a dark bay: no ring in the film, only a fin on its left. The four ports are ovals measured in the film (centre, half axes, lean in degrees) cast onto the ball
bc = P(737, 574, .93); br = 120.8 / F * .93 * .985      # 126 in the film; smaller by the height of a ring, so none shows over the lip when it rolls
pv = bc + V((0, .02, -br * .93)); loft("ball_pivot", [[pv + V((r_ * math.cos(t), r_ * math.sin(t), h)) for t in np.arange(12) * math.pi / 6] for r_, h in ((.075, -.09), (.075, -.05), (.05, -.03), (.05, .03))], "black")
FIN = [(616, 643, 478, .845), (611, 634, 491, .835), (602, 623, 511, .815), (592, 613, 545, .765), (588, 612, 579, .730), (590, 622, 618, .705), (594, 639, 652, .695), (601, 664, 700, .685)]      # left edge u, right edge u, v, depth; its top goes up behind the brow
fin = []
for a, b, v, d in smooth(FIN, 3): m = a * .38 + b * .62; fin.append([P(a + (b - a) * t, v, d + o) for t, o in ((0, .004), (.07, -.003), (.19, -.005), (.27, .001), (.34, -.0075), (.43, -.008), (.50, -.001), (.60, -.0085), (.80, -.0095), (.95, -.004), (1, .003))] + [P(b - 1.5, v, d + .016), P(m, v, d + .022), P(a + 1.5, v, d + .018)])
loft("ball_fin", fin, "bronze", smooth=60, hi="i")
ball("ball", bc, br, "ball", 40, 20); PORT = [(647.5, 487.6, 44.8, 25.6, 45), (788.3, 480.3, 44.8, 29., -35), (647.5, 600.7, 50.3, 26.5, -51.5), (778.4, 611.3, 50.3, 39.3, 38)]; pn = []
def hit(u, v, r):      # past the ball's outline it carries on around the back, so a ring never folds
    q = ray(u, v).normalized(); b = q.dot(bc); w = q * b - bc; p = w.length
    if p < r * .97: return q * (b - math.sqrt(r * r - p * p))
    t = math.asin(.97) + (p / r - .97) * 2.2; return bc + (w / p * math.sin(t) - q * math.cos(t)) * r
for i, (u, v, a, b, g) in enumerate(PORT):
    g = math.radians(g); E = lambda k, t: (u + k * (a * math.cos(t) * math.cos(g) - b * math.sin(t) * math.sin(g)), v - k * (a * math.cos(t) * math.sin(g) + b * math.sin(t) * math.cos(g))); T_ = np.arange(32) * math.pi / 16; pn.append((hit(u, v, br) - bc).normalized())
    if i == 0: E0_ = E; E = lambda k, t: (lambda q: (q[0], q[1] if q[1] > 464 else 464 + .2 * (q[1] - 464)))(E0_(k, t))      # stays under the lip
    ro = [[bc + (hit(*E(k, t), br) - bc).normalized() * (br + h) for t in T_] for k, h in ((1.045, -.004), (1.045, .002), (.955, .0075), (.875, .002), (.875, -.004))]; loft("port_ring%d" % i, ro, "cyan", wrap=True, smooth=70, hi="j")
    if i == 3: loft("port_lamp", [[bc + (hit(*E(k, t), br) - bc).normalized() * (br + h) for t in T_] for k, h in ((.87, -.004), (.87, .004), (.74, .012), (.5, .018), (.2, .021))], "white", smooth=60)
# 4 centre console: one flat face, three framed panes sunk in it
cn = nrm(18); cc = P(443, 590, .755); C = lambda q, o: [on(u, v, cc, cn) + cn * o for u, v in q]
grow = lambda q, g, h=0: [(u + g * (1 if u > sum(p[0] for p in q) / 4 else -1), v + (g + h) * (1 if v > sum(p[1] for p in q) / 4 else -1)) for u, v in q]
grow4 = grow
def grow(q, g, h=0):      # an outline with curved sides moves out square to its sides
    if len(q) == 4: return grow4(q, g, h)
    n = len(q); A = sum(q[i - 1][0] * q[i][1] - q[i][0] * q[i - 1][1] for i in range(n)); s = 1 if A > 0 else -1; r = []
    for i in range(n):
        (x0, y0), (x1, y1), (x2, y2) = q[i - 1], q[i], q[(i + 1) % n]; a, b = math.hypot(x1 - x0, y1 - y0), math.hypot(x2 - x1, y2 - y1)
        n1, n2 = (s * (y1 - y0) / a, -s * (x1 - x0) / a), (s * (y2 - y1) / b, -s * (x2 - x1) / b); k = g / max(1 + n1[0] * n2[0] + n1[1] * n2[1], .35); r.append((x1 + (n1[0] + n2[0]) * k, y1 + (n1[1] + n2[1]) * k))
    return r
# the bars' lit outlines, measured in the film to about half a pixel: the outer sides flare to the top, the top edges sag
HEAT = [(318.4, 541.9), (322.5, 543.2), (327, 544.6), (332, 546), (337, 547.1), (347, 548.5), (357, 549.6), (367.8, 550.3), (367.8, 590), (367.2, 627.6), (329.6, 627.6), (329.5, 611), (329.2, 600), (328.8, 590), (328, 583), (326.9, 576), (325.5, 569), (323.8, 562), (321.9, 555), (320.1, 548.5)]
COLD = [(520.4, 554.2), (527, 554.6), (535, 554.5), (541, 554.2), (547, 553.5), (552, 552.6), (558.4, 551), (557.6, 557), (556.7, 563), (555.2, 569), (553.8, 576), (552.8, 583), (552, 590), (551.2, 597), (550.6, 604), (550, 612), (549.4, 622.6), (521.6, 622.6), (521.3, 597), (520.6, 576)]
RIM = 3.
def pane(name, q, w, col, h=.009, t=0, gap=.4):
    mid = lambda x: grow(q, gap + (w - gap) * x, t * x); loft(name + "_frame", [C(mid(1), -.012), C(mid(1), h - .0045), C(mid(.90), h - .0012), C(mid(.72), h), C(mid(.55), h - .0012), C(mid(.47), h - .0036), C(mid(.12), h - .0050), C(mid(0), h - .0068), C(mid(0), -.012)], "bronze", wrap=True, smooth=35, hi="j"); loft(name, [C(grow(q, .6), -.010), C(grow(q, .6), .0)] + ([C(grow(q, .6 - RIM), .0)] if name != "screen" else []), col)      # the bars get a second outline inside the first: export.py writes the distance to the edge there, for the shader's soft edge
loft("console", [C([(278, 505), (325, 518), (372, 528), (514, 528), (560, 518), (604, 508), (612, 668), (278, 668)], o) for o in (-.075, -.004)], "bronze")
pane("screen", [(382, 551), (501, 551), (501, 623), (382, 623)], 7.2, "screen", t=7); pane("bar_heat", grow(HEAT, -.6), 6.2, "green", gap=1.8); pane("bar_cold", grow(COLD, -.6), 6.2, "white", gap=1.8)
loft("knee", [C([(292, 670), (612, 670), (640, 760), (280, 760)], o) for o in (-.11, -.035)], "black"); push(1.06, "console", "screen", "bar_", "knee")      # behind the brow's low edge all along
# two trims. The lower one lies on the brow's low edge and covers every joint under it: out from behind the radar ring, over the console, over the top of the fin, and thins out into the brow in front of the ball.
# The upper one runs together with it at the right. No end is in the open
S_ = smooth(LIP, 8); low = lambda u: (float(np.interp(u, S_[:, 0], S_[:, 3])), float(np.interp(u, S_[:, 0], S_[:, 4])))
def trim(name, rows, N=8): L = [V(q[0]) for q in rows]; tube(name, L, [q[1] for q in rows], "gold", N)
r1 = lambda u: .0036 - .0022 * min(1, max(0, (u - 585) / 75)); g1 = [*np.linspace(274, 640, 40), *np.linspace(646, 676, 6)]
trim("ledge1", [(P(u, low(u)[0] - .8 - 2.2 * max(0, (u - 655) / 21), low(u)[1] - .001 + .006 * max(0, (u - 655) / 21)), r1(u)) for u in g1])
UP = [(u, v) for u, v in smooth([(274, 507), (299, 520.5), (325, 528), (372, 535.5), (443, 537), (514, 535.5), (558, 528)], 4)[:-1]]; e0 = low(558)[0] - 528
UP += [(558 + 54 * t, low(558 + 54 * t)[0] - 1.2 - (e0 - 1.2) * (1 - t * t * (3 - 2 * t))) for t in np.linspace(0, 1, 16)]      # slides down into the lower trim and ends inside it
Q = [seat(u, v, .0012 - .002 * max(0, (u - 590) / 22)) for u, v in UP]
for _ in range(6): Q = [Q[0]] + [(a + b * 2 + c) / 4 for a, b, c in zip(Q, Q[1:], Q[2:])] + [Q[-1]]      # evens out the step where it crosses the brow's bead
trim("ledge0", [(q, .0036 - .0026 * min(1, max(0, (u - 566) / 46))) for q, (u, v) in zip(Q, UP)])
# 5 lamp channel: lamps, fuse block, the pair of red wires that climb over the lip
for i, u in enumerate((354, 371, 388, 405, 420)): ball("lamp%d" % i, seat(u, 513.5, .003), .0080, "green", 12, 7); c_ = seat(u, 513.5); n_ = (E0 - c_).normalized(); a_ = n_.cross(V((0, 0, 1))).normalized(); b_ = a_.cross(n_); loft("collar%d" % i, [[c_ + (a_ * math.cos(t) + b_ * math.sin(t)) * r_ + n_ * h_ for t in np.arange(16) * math.pi / 8] for r_, h_ in ((.0108, -.004), (.0108, .003), (.0098, .0045), (.0084, .0045), (.0076, .003), (.0076, -.004))], "bronze", wrap=True, smooth=40)
for j, (v, c) in enumerate(((505.5, "yellow"), (516, "red"))):
    for i in range(5): u = 427.5 + i * 7.6; m = seat(u, v); s = (.0042, .0055)[j]; loft("fuse%d%d" % (j, i), [[m + V((a * s, 0, b * s)) + V((0, .004, 0)) - V((0, o, 0)) for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1))] for o in (0, .013)], c)
fb = [seat(u, v) for u, v in ((424.3, 501.8), (461.6, 501.8), (461.6, 520.5), (424.3, 520.5))]; loft("fbase", [[p + V((0, .004 - o, 0)) for p in fb] for o in (0, .0085)], "black")
for k in (0, 1): w = [seat(u, v + 4 * k, .003) for u, v in ((459, 513), (485, 513), (512, 512), (530, 509))] + [P(u, v + 3 * k, d) for u, v, d in ((543, 502, .815), (553, 492, .825), (567, 483, .833), (583, 478.5, .835), (600, 477.5, .835), (613, 477, .845))]; tube("wire%d" % k, [V(p) for p in smooth(w, 2)], .0024, "red", 8)
# 6 outer wings (not in the film)
T = smooth(LIP, 2)
for n, rows in (("L", [q for q in T if -251 < q[0] <= 20]), ("R", [q for q in T if 904 <= q[0] < 1141])):      # hangs from the low edge of the brow
    q = []
    for u, v, d, w, e in rows: t, o = P(u, w - 3, e + .012), P(u, 800, e * .86); k = V((-.03 if n == 'L' else .03, .012, 0)); q.append([t, t.lerp(o, .5) + k * .4, o, o + k, t.lerp(o, .5) + k * 1.4, t + k])
    loft("wing" + n, q, "wing", smooth=50)
B_ = [(P(u, w - 1, 1.20), P(u, 830, 1.12)) for u, v, d, w, e in smooth([q for q in LIP if -40 < q[0] < 990], 1)]
if "nobulk" not in sys.argv: loft("bulkhead", [[a, b, b + V((0, .02, 0)), a + V((0, .02, 0))] for a, b in B_], "black")
if "plant" in sys.argv: bm = bmesh.new(); bm.from_mesh(PARTS["screen_frame"].data); bm.faces.ensure_lookup_table(); bmesh.ops.delete(bm, geom=[bm.faces[3]], context="FACES"); bm.to_mesh(PARTS["screen_frame"].data)
# checks
bad = {}; tris = 0
for n, o in PARTS.items():
    bm = bmesh.new(); bm.from_mesh(o.data); tris += sum(len(f.verts) - 2 for f in bm.faces); e = sum(len(x.link_faces) != 2 for x in bm.edges); z = sum(f.calc_area() < 1e-8 for f in bm.faces); l = sum(not v.link_faces for v in bm.verts); t = BVHTree.FromBMesh(bm); q = [0 for a, b in t.overlap(t) if a < b and not {v.index for v in bm.faces[a].verts} & {v.index for v in bm.faces[b].verts}] if not bm.faces.ensure_lookup_table() else []; vol = bm.calc_volume(signed=True)
    if e or z or l or q or vol <= 0: bad[n] = dict(open_edges=e, zero=z, loose=l, selfhit=len(q), vol=round(vol, 7))
tr = {n: BVHTree.FromObject(PARTS[n], bpy.context.evaluated_depsgraph_get()) for n in ("ball", "ball_fin", "ball_pivot", "radar_bowl", "radar_dish", "console", "brow", "knee")}
hits = {a + "/" + b: len(tr[a].overlap(tr[b])) for a, b in (("ball", "ball_fin"), ("ball_fin", "console"), ("ball", "brow"), ("ball", "console"), ("radar_bowl", "console"), ("radar_dish", "console"), ("radar_dish", "brow"))}; print("CROSS", {k: v for k, v in hits.items() if v} or "none")
allb = [BVHTree.FromObject(o, bpy.context.evaluated_depsgraph_get()) for o in PARTS.values()]; T = smooth(LIP, 2); see = back = rays = 0; where = []
for u in range(-118, 1009, 4):      # from the eye, every line below the lip must stop on a face turned to the pilot
    top = float(np.interp(u, T[:, 0], T[:, 1])) + 3
    for v in np.arange(top, 659, 4): q = ray(u, v).normalized(); h = [x for x in (t.ray_cast(E0, q) for t in allb) if x[0]]; rays += 1; n = min(h, key=lambda x: x[3])[1] if h else None; see += n is None; back += n is not None and n.dot(q) > 0; where += [(u, round(v))] if n is None or n.dot(q) > 0 else []
print("SIGHT rays", rays, "see-through", see, "back faces", back, where[:8])
d2 = lambda a, b: round(math.degrees(pn[a].angle(pn[b])), 1); print("PARTS", len(PARTS), "TRIS", tris, "BAD", json.dumps(bad)); print("ball r %.3f  port angles %s" % (br, [d2(0, 1), d2(0, 2), d2(1, 3), d2(2, 3), d2(0, 3), d2(1, 2)])); X = [o.matrix_world @ v.co for o in PARTS.values() for v in o.data.vertices]; print("size", [round(max(p[i] for p in X) - min(p[i] for p in X), 3) for i in range(3)])
if not {"plant", "nobulk"} & set(sys.argv): bpy.ops.wm.save_as_mainfile(filepath=__import__("os").path.join(__import__("os").path.dirname(__import__("os").path.abspath(__file__)), "dash%s.blend" % ("_hi" if HI else "")))
