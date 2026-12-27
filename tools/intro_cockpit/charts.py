"""charts.py : which part sits where in the 4096x2048 atlas. Each group's chart is its picture from the pilot's eye, so texels lie where the pilot sees them.  blender -b dash.blend -P charts.py  -> out/atlas.json, sp/dash_low.fbx, sp/dash_high.fbx (parts of dash_hi.blend), sp/ids.npy (part seen in each texel)
Only faces the pilot can see go into the low file: hidden ones would share their texels."""
import bpy, math, json, numpy as np
from mathutils import Vector as V
from mathutils.bvhtree import BVHTree
import os; R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; F = 317.5 / math.tan(math.radians(32)); O = bpy.data.objects
GR = dict(brow=(["brow"], 3.2), ring=(["radar_ring"], 3.2), bowl=(["radar_bowl"], 1.5), dish=(["radar_dish", "radar_nub", "radar_hub"], 3.2), ball=(["ball"], 3.2), ports=(["port_ring", "port_lamp"], 3.2), fin=(["ball_fin"], 3.2), console=(["console"], 2.0), panes=(["screen_frame", "bar_heat_frame", "bar_cold_frame", "ledge"], 2.6), bits=(["lamp", "collar", "fuse", "fbase", "wire"], 5.), dark=(["knee", "bulkhead", "ball_pivot"], .6), wings=(["wing"], .88), tipl=(["tipL"], 2.4), tipr=(["tipR"], 2.4))
part = lambda n: next((g for g, q in GR.items() if any(n == k or (n.startswith(k) and n[len(k):].lstrip("LR0123456789") == "") for k in q[0])), None)
M = [o for o in O if o.type == "MESH"]; J = {}; uv = lambda p: (445 + F * p[..., 0] / p[..., 1], 342.5 - F * p[..., 2] / p[..., 1])
for o in M: assert part(o.name) or o.name in ("screen", "bar_heat", "bar_cold"), o.name
for g, (_, px) in GR.items():
    S = [o for o in M if part(o.name) == g]; q = np.stack(uv(np.array([v.co for o in S for v in o.data.vertices])), -1); a, z = np.maximum(q.min(0) - 3, (-345 if g in ("wings", "tipl") else -172, 430)), np.minimum(q.max(0) + 3, (1235 if g in ("wings", "tipr") else 1062, 700 if g in ("fin", "ball", "ring", "bowl") else 690)); W, H = np.ceil((z - a) * px).astype(int); J[g] = dict(u0=float(a[0]), v0=float(a[1]), px=px, w=int(W), h=int(H), parts=[o.name for o in S])
P = dict(brow=(0, 0)); y = J["brow"]["h"] + 8; x = 0
for g in ("ring", "ball", "ports", "fin"): P[g] = (x, y); x += J[g]["w"] + 8
P["panes"] = (x, y); P["console"] = (x, y + J["panes"]["h"] + 8); y += max(J[g]["h"] for g in ("ring", "ball")) + 8; x = 0
for g in ("dish", "bits", "bowl", "wings"): P[g] = (x, y); x += J[g]["w"] + 8
P["tipl"] = (P["wings"][0], y + J["wings"]["h"] + 8); P["tipr"] = (P["tipl"][0] + J["tipl"]["w"] + 8, P["tipl"][1]); P["dark"] = (P["bits"][0], y + J["bits"]["h"] + 8); used = np.zeros((2048, 4096), int)
for g, (x, y) in P.items(): q = J[g]; assert x + q["w"] <= 4096 and y + q["h"] <= 2048, (g, x + q["w"], y + q["h"]); used[y:y + q["h"], x:x + q["w"]] += 1; q.update(x=x, y=y)
assert used.max() == 1; json.dump(J, open(R + "out/atlas.json", "w"), indent=0); print("ATLAS fill %.2f" % (used > 0).mean(), {g: (q["w"], q["h"]) for g, q in J.items()})
one = bpy.data.materials.new("dash"); low = []; ids = np.full((2048, 4096), -1, "i2"); names = [o.name for o in M]; json.dump(names, open(R + "sp/ids.json", "w")); kept = tot = 0
for g, q in J.items():
    S = [O[n] for n in q["parts"]]; T = []
    for o in S: me = o.data; me.calc_loop_triangles(); T.append((np.array([v.co for v in me.vertices]), np.array([t.vertices for t in me.loop_triangles]), np.array([t.loops for t in me.loop_triangles]), np.array([c.vector for c in me.corner_normals])))
    off = np.cumsum([0] + [len(t[0]) for t in T]); bvh = BVHTree.FromPolygons([tuple(v) for t in T for v in t[0]], [tuple(f + k) for t, k in zip(T, off) for f in t[1]])
    for o, (vs, fs, ls, ns) in zip(S, T):
        keep = []
        for i, f in enumerate(fs):
            p = vs[f]; n = np.cross(p[1] - p[0], p[2] - p[0]); tot += 1
            if n @ p.mean(0) >= 0: continue      # turned away from the eye at the origin
            for w in ((.34, .33, .33), (.8, .1, .1), (.1, .8, .1), (.1, .1, .8)):
                c = np.array(w) @ p; h = bvh.ray_cast(V((0, 0, 0)), V(c).normalized())
                if h[0] is None or h[3] > np.linalg.norm(c) - 2e-4: keep.append(i); break
        kept += len(keep)
        if not keep: print("never seen:", o.name); continue
        f = fs[keep]; pv = vs[f].reshape(-1, 3); u, v = uv(pv); X = q["x"] + np.clip((u - q["u0"]) * q["px"], 1.5, q["w"] - 1.5); Y = q["y"] + np.clip((v - q["v0"]) * q["px"], 1.5, q["h"] - 1.5)
        me = bpy.data.meshes.new(o.name + "_low"); me.from_pydata(pv.tolist(), [], np.arange(len(pv)).reshape(-1, 3).tolist()); me.uv_layers.new(name="UVMap").data.foreach_set("uv", np.c_[X / 4096, 1 - Y / 2048].astype("f").ravel()); me.materials.append(one); me.polygons.foreach_set("use_smooth", [True] * len(f)); me.normals_split_custom_set(ns[ls[keep]].reshape(-1, 3).tolist()); n = bpy.data.objects.new(o.name + "_low", me); bpy.context.scene.collection.objects.link(n); low.append(n)
    # the part seen in each texel
    h, w = q["h"], q["w"]; st = 2 if g != "bits" else 1; uu, vv = np.meshgrid(q["u0"] + (np.arange(0, w, st) + .5) / q["px"], q["v0"] + (np.arange(0, h, st) + .5) / q["px"]); fo = np.concatenate([[names.index(o.name)] * len(t[1]) for o, t in zip(S, T)]); D = np.stack([(uu - 445) / F, np.ones_like(uu), (342.5 - vv) / F], -1); G_ = np.full(uu.shape, -1, "i2")
    for i in range(D.shape[0]):
        for j in range(D.shape[1]):
            k = bvh.ray_cast(V((0, 0, 0)), V(D[i, j]).normalized())[2]
            if k is not None: G_[i, j] = fo[k]
    ids[q["y"]:q["y"] + h, q["x"]:q["x"] + w] = np.repeat(np.repeat(G_, st, 0), st, 1)[:h, :w]
np.save(R + "sp/ids.npy", ids); print("LOW parts", len(low), "faces", kept, "of", tot)
def fbx(objs, path): bpy.ops.object.select_all(action="DESELECT"); [o.select_set(True) for o in objs]; bpy.context.view_layer.objects.active = objs[0]; bpy.ops.export_scene.fbx(filepath=R + path, use_selection=True, use_mesh_modifiers=True, mesh_smooth_type="OFF", object_types={"MESH"}, use_tspace=False, bake_anim=False)
fbx(low, "sp/dash_low.fbx")
for o in M: o.name = "old_" + o.name
with bpy.data.libraries.load(R + "dash_hi.blend") as (a, b): b.objects = [n for n in a.objects if n not in ("screen", "bar_heat", "bar_cold")]
hi = [o for o in b.objects if o and o.type == "MESH"]
for o in hi: bpy.context.scene.collection.objects.link(o); o.name = o.name.split(".")[0] + "_high"
bpy.context.view_layer.update(); dg = bpy.context.evaluated_depsgraph_get(); print("HIGH parts", len(hi), "faces", sum(len(o.evaluated_get(dg).data.polygons) for o in hi)); fbx(hi, "sp/dash_high.fbx")
