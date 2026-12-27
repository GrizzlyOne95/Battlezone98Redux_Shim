"""export.py : the painted dash as the game reads it.  blender -b dash.blend -P export.py  -> game/osh_film_dash.mesh.xml, out/mesh.npz (audit)
Blender (right, ahead, up) -> Ogre (-right, up, ahead): a pure turn, faces keep their winding."""
import bpy, json, math, numpy as np
import os; R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; F = 317.5 / math.tan(math.radians(32)); G = json.load(open(R + "out/atlas.json")); own = {p: g for g, q in G.items() for p in q["parts"]}
LIVE = {"screen": 3, "bar_heat": 4, "bar_cold": 5}; f = lambda v: f"{v:.6g}"; rows, faces, name = [], [], []; dg = bpy.context.evaluated_depsgraph_get()
for o in sorted((o for o in bpy.data.objects if o.type == "MESH"), key=lambda o: o.name):
    me = o.evaluated_get(dg).to_mesh(); me.calc_loop_triangles(); M = o.matrix_world; P = np.array([M @ v.co for v in me.vertices]); u = 445 + F * P[:, 0] / P[:, 1]; v = 342.5 - F * P[:, 2] / P[:, 1]
    if o.name in own: q = G[own[o.name]]; x = q["x"] + np.clip((u - q["u0"]) * q["px"], 1.5, q["w"] - 1.5); y = q["y"] + np.clip((v - q["v0"]) * q["px"], 1.5, q["h"] - 1.5); tag = 1 if o.name == "ball" else 2 if o.name.startswith("port_") else 0
    else:
        tag = LIVE[o.name]; x, y = np.full(len(P), 8.), np.full(len(P), 8.)
        if tag > 3:      # a bar's u = film pixels from its edge / 8: 0 on the outer outline, 3 on the inner one (dash.py RIM)
            k = len(P) // 3; assert len(P) == 3 * k; d = np.hypot(u[2 * k:, None] - u[None, k:2 * k], v[2 * k:, None] - v[None, k:2 * k]).min(1); assert (abs(d - 3) < 1.6).all(), d
            x = np.where(np.arange(len(P)) >= 2 * k, 3 / 8 * 4096, 0.)
    n = np.array([c.vector for c in me.corner_normals]); seen = {}
    for t in me.loop_triangles:
        c = []
        for vi, li in zip(t.vertices, t.loops):
            N = n[li]; k = (vi, *np.round(N, 3))
            if k not in seen: seen[k] = len(rows); p = P[vi]; rows.append((-p[0], p[2], p[1], -N[0], N[2], N[1], x[vi] / 4096, y[vi] / 2048, tag))
            c.append(seen[k])
        faces.append(c); name.append(o.name)
# the compass plates (plates3.py): an octagon with a bevelled rim, built at the origin facing the pilot; the shader puts each on its circle
W = .0349; o8 = np.array([(-1, -.52), (-.52, -1), (.52, -1), (1, -.52), (1, .52), (.52, 1), (-.52, 1), (-1, .52)])
for k in range(4):
    b0 = len(rows); R3 = [(.86, -.0030, None), (.86, -.0030, .7), (1., -.0008, .7), (1., -.0008, 1.), (1., .003, 1.)]      # size, depth, how far the normal leans out
    for s, z, lean in R3:
        for x_, y_ in o8:      # Ogre axes: x left, y up, z ahead
            h = np.hypot(x_, y_); N = (0, 0, -1) if lean is None else (x_ / h * lean, y_ / h * lean, -math.sqrt(max(1 - lean * lean, 0))); rows.append((x_ * s * W / 2, y_ * s * W / 2, z, *N, .5 - x_ * s / 2, .5 - y_ * s / 2, 6 + k))
    for i in range(1, 7): faces.append([b0, b0 + i, b0 + i + 1]); name.append("plate")
    for r in (1, 3):
        for i in range(8): j = (i + 1) % 8; a_, b_, c_, d_ = b0 + 8 * r + i, b0 + 8 * r + j, b0 + 8 * r + 8 + j, b0 + 8 * r + 8 + i; faces += [[a_, d_, c_], [a_, c_, b_]]; name += ["plate"] * 2
def out(t): p = np.array([rows[i][:3] for i in t]); return np.cross(p[1] - p[0], p[2] - p[0]) @ np.mean([rows[i][3:6] for i in t], 0)
faces = [t[::-1] if n == "plate" and out(t) < 0 else t for t, n in zip(faces, name)]; assert all(out(t) > 0 for t, n in zip(faces, name) if n == "plate"), [i for i, (t, n) in enumerate(zip(faces, name)) if n == "plate" and out(t) <= 0][:9]
A = np.array(rows); T = np.array(faces); assert len(A) < 65535 and np.isfinite(A).all(); np.savez(R + "out/mesh.npz", A=A, T=T, name=np.array(name))
X = ['<mesh><submeshes><submesh material="osh_film_dash" usesharedvertices="false" use32bitindexes="false" operationtype="triangle_list"><faces count="%d">' % len(T)] + [f'<face v1="{a}" v2="{b}" v3="{c}" />' for a, b, c in T]
X.append('</faces><geometry vertexcount="%d"><vertexbuffer positions="true" normals="true" texture_coord_dimensions_0="float2" texture_coord_dimensions_1="float4" texture_coords="2">' % len(A))
X += [f'<vertex><position x="{f(a[0])}" y="{f(a[1])}" z="{f(a[2])}" /><normal x="{f(a[3])}" y="{f(a[4])}" z="{f(a[5])}" /><texcoord u="{f(a[6])}" v="{f(a[7])}" /><texcoord u="{int(a[8])}" v="0" w="0" x="0" /></vertex>' for a in A]
X.append('</vertexbuffer></geometry></submesh></submeshes><submeshnames><submeshname name="dash" index="0" /></submeshnames><bounds minx="-20" miny="-20" minz="-20" maxx="20" maxy="20" maxz="20" /></mesh>'); open(R + "game/osh_film_dash.mesh.xml", "w").write("\n".join(X)); print("EXPORT", len(A), "corners", len(T), "tris")
