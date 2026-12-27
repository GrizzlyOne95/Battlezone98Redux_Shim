"""proof.py : the painted dash from the pilot's eye, flat and unlit, as the game will show it.  blender -b dash.blend -P proof.py -- out.png scale [wide]   saves painted.blend"""
import bpy, json, math, sys, numpy as np
import os; R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; A = sys.argv[sys.argv.index("--") + 1:]; S = float(A[1]); wide = "wide" in A; sc = bpy.context.scene; F = 317.5 / math.tan(math.radians(32)); G = json.load(open(R + "out/atlas.json")); own = {n: g for g, q in G.items() for n in q["parts"]}
def flat(name, build):
    m = bpy.data.materials.new(name); m.use_nodes = True; t = m.node_tree; t.nodes.clear(); e = t.nodes.new("ShaderNodeEmission"); o = t.nodes.new("ShaderNodeOutputMaterial"); t.links.new(e.outputs[0], o.inputs[0]); build(t, e); return m
def tex(p):
    def b(t, e): i = t.nodes.new("ShaderNodeTexImage"); i.image = bpy.data.images.load(R + p); i.extension = "EXTEND"; t.links.new(i.outputs[0], e.inputs[0])
    return b
M = flat("dash", tex("tex/dash_d.png")); Lv = flat("live", tex("tex/live.png"))
import os; LV = {"screen": (382, 551, 501, 623), "bar_heat": (318, 541, 369, 629), "bar_cold": (519, 550, 559, 623)}; cells = {"screen": (0, 0, 595, 360), "bar_heat": (600, 0, 840, 400), "bar_cold": (850, 0, 1060, 390)}
for o in bpy.data.objects:
    if o.type != "MESH": continue
    me = o.data; me.materials.clear(); L = me.uv_layers.new(name="uv") if not me.uv_layers else me.uv_layers[0]; vs = np.array([v.co for v in me.vertices]); u = 445 + F * vs[:, 0] / vs[:, 1]; v = 342.5 - F * vs[:, 2] / vs[:, 1]
    if o.name in own: q = G[own[o.name]]; x = q["x"] + np.clip((u - q["u0"]) * q["px"], 1.5, q["w"] - 1.5); y = q["y"] + np.clip((v - q["v0"]) * q["px"], 1.5, q["h"] - 1.5); W, H = 4096, 2048; me.materials.append(M)
    else: a = LV[o.name]; c = cells[o.name]; x = c[0] + (u - a[0]) / (a[2] - a[0]) * (c[2] - c[0]); y = c[1] + (v - a[1]) / (a[3] - a[1]) * (c[3] - c[1]); W, H = 1060, 400; me.materials.append(Lv)
    k = np.array([l.vertex_index for l in me.loops]); L.data.foreach_set("uv", np.stack([x[k] / W, 1 - y[k] / H], -1).ravel())
bpy.ops.wm.save_as_mainfile(filepath=R + "painted.blend"); c = bpy.data.cameras.new("eye"); co = bpy.data.objects.new("eye", c); sc.collection.objects.link(co); co.rotation_euler = (math.pi / 2, 0, 0); c.sensor_fit = "HORIZONTAL"; c.clip_start = .01; sc.camera = co
if wide: W, H = 1504. if "ultra" in A else 1128.9, 635.; c.angle = 2 * math.atan(W / 2 / F)
else: W, H = 850, 225; c.angle = 2 * math.atan(W / 2 / F); c.shift_y = -(660 - H / 2 - 342.5) / W
w = sc.world or bpy.data.worlds.new("w"); sc.world = w; w.use_nodes = True; w.node_tree.nodes["Background"].inputs[0].default_value = (.03, .034, .045, 1)
sc.render.engine = "CYCLES"; sc.cycles.samples = 12; sc.cycles.use_denoising = False; sc.cycles.max_bounces = 0; sc.view_settings.view_transform = "Standard"; sc.render.resolution_x, sc.render.resolution_y = int(W * S), int(H * S); sc.render.filepath = R + A[0]; bpy.ops.render.render(write_still=True)
