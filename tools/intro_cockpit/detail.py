"""detail.py : each part group alone from the pilot's eye, in its Painter paint under the film's own lamps: the crisp forms and wear the film is too small to show.  blender -b dash.blend -P detail.py   -> out/d_<group>.exr + out/groups.json"""
import bpy, math, json, numpy as np
from mathutils import Vector as V
import os; R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; sc = bpy.context.scene; O = bpy.data.objects; CU, CV = 445., 342.5; F = 317.5 / math.tan(math.radians(32))
# group: parts, pixels per film pixel, roughness, grain
G = dict(brow=(["brow"], 3.2, .38, .5), ring=(["radar_ring"], 3.2, .3, .35), bowl=(["radar_bowl"], 1.5, .6, .3), dish=(["radar_dish", "radar_nub", "radar_hub"], 3.2, .5, .4), ball=(["ball"], 3.2, .5, .6), ports=(["port_ring", "port_lamp"], 3.2, .4, .1), fin=(["ball_fin"], 3.2, .42, .5), console=(["console"], 2.0, .5, .5), panes=(["screen_frame", "bar_heat_frame", "bar_cold_frame", "ledge"], 2.6, .35, .4), bits=(["lamp", "collar", "fuse", "fbase", "wire"], 5., .2, .1), dark=(["knee", "bulkhead", "ball_pivot"], .6, .7, .3), wings=(["wing"], .88, .5, .4), tipl=(["tipL"], 2.4, .38, .5), tipr=(["tipR"], 2.4, .38, .5))
M = [o for o in O if o.type == "MESH"]; part = lambda o: next((g for g, q in G.items() if any(o.name == n or (o.name.startswith(n) and o.name[len(n):].lstrip("LR0123456789") == "") for n in q[0])), None)
for o in M: assert part(o) or o.name in ("screen", "bar_heat", "bar_cold"), o.name
# the painted look: Painter's colour, roughness and metal, the baked and drawn normals, on the atlas' own coordinates
A = json.load(open(R + "out/atlas.json")); own = {p: g for g, q in A.items() for p in q["parts"]}; m = bpy.data.materials.new("painted"); m.use_nodes = True; t = m.node_tree; b = t.nodes["Principled BSDF"]; L = t.links.new
def tex(f, cs): n = t.nodes.new("ShaderNodeTexImage"); n.image = bpy.data.images.load(R + f); n.image.colorspace_settings.name = cs; n.interpolation = "Linear"; return n
sp_ = t.nodes.new("ShaderNodeSeparateColor"); nm = t.nodes.new("ShaderNodeNormalMap"); nm.uv_map = "atlas"; L(tex("sp/ex/BASE.png", "sRGB").outputs[0], b.inputs["Base Color"]); L(tex("sp/ex/ORM.png", "Non-Color").outputs[0], sp_.inputs[0]); L(sp_.outputs[1], b.inputs["Roughness"]); L(sp_.outputs[2], b.inputs["Metallic"]); L(tex("tex/dash_n_gl.png", "Non-Color").outputs[0], nm.inputs["Color"]); L(nm.outputs[0], b.inputs["Normal"])
black = bpy.data.materials.new("black"); black.use_nodes = True; black.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (.02, .02, .02, 1)
for o in M:
    me = o.data; me.materials.clear(); me.materials.append(m if o.name in own else black)
    if o.name not in own: continue
    q = A[own[o.name]]; P = np.array([o.matrix_world @ v.co for v in me.vertices]); u = CU + F * P[:, 0] / P[:, 1]; v = CV - F * P[:, 2] / P[:, 1]; X = q["x"] + np.clip((u - q["u0"]) * q["px"], 1.5, q["w"] - 1.5); Y = q["y"] + np.clip((v - q["v0"]) * q["px"], 1.5, q["h"] - 1.5); l = np.empty(len(me.loops), "i4"); me.loops.foreach_get("vertex_index", l); y = me.uv_layers.get("atlas") or me.uv_layers.new(name="atlas"); y.data.foreach_set("uv", np.c_[X / 4096, 1 - Y / 2048][l].astype("f").ravel()); me.uv_layers.active = y; y.active_render = True
w = sc.world or bpy.data.worlds.new("w"); sc.world = w; w.use_nodes = True; w.node_tree.nodes["Background"].inputs[0].default_value = (.09, .09, .09, 1); w.node_tree.nodes["Background"].inputs[1].default_value = 1
Pt = lambda u, v, d: V(((u - CU) / F, 1., (CV - v) / F)) * d
for l in json.load(open(R + "look.json"))["lights"]:
    if l.get("group") == "glow": continue
    d = bpy.data.lights.new("k", "AREA"); d.energy = l["w"]; d.shape = "DISK"; d.size = l["size"]; o = O.new("k", d); sc.collection.objects.link(o); o.location = V(l["xyz"]); o.rotation_euler = (Pt(*l["to"]) - o.location).to_track_quat("-Z", "Y").to_euler(); o.visible_camera = False
c = bpy.data.cameras.new("eye"); co = O.new("eye", c); sc.collection.objects.link(co); co.rotation_euler = (math.pi / 2, 0, 0); c.sensor_fit = "HORIZONTAL"; c.clip_start = .01; sc.camera = co
sc.render.engine = "CYCLES"; sc.cycles.samples = 96; sc.cycles.use_denoising = True; sc.render.film_transparent = True; sc.render.image_settings.file_format = "OPEN_EXR"; sc.render.image_settings.color_mode = "RGBA"; sc.view_settings.view_transform = "Standard"
p = bpy.context.preferences.addons["cycles"].preferences
for k in ("OPTIX", "CUDA", "HIP"):
    try: p.compute_device_type = k; p.get_devices(); [setattr(d, "use", True) for d in p.devices]; sc.cycles.device = "GPU"; break
    except Exception: pass
J = {}
for g, (names, px, ro, gr) in G.items():
    S = [o for o in M if part(o) == g]; q = A[g]; a = (q["u0"], q["v0"]); W, H = q["w"], q["h"]; assert set(q["parts"]) == {o.name for o in S}, g
    for o in M: o.visible_camera = o in S; o.hide_render = g in ("ball", "ports") and part(o) not in ("ball", "ports")      # the ball turns: no shadow of the rest on it
    sc.render.resolution_x, sc.render.resolution_y = W, H; uw = W / px; c.angle = 2 * math.atan(uw / 2 / F); c.shift_x = (a[0] + uw / 2 - CU) / uw; c.shift_y = -(a[1] + H / px / 2 - CV) / uw
    sc.render.filepath = R + f"out/d_{g}.exr"; bpy.ops.render.render(write_still=True); i = bpy.data.images.load(sc.render.filepath); np.save(R + f"out/d_{g}.npy", np.array(i.pixels[:], "f4").reshape(H, W, 4)[::-1].astype("f2")); J[g] = (W, H)
print("GROUPS", J)
