"""lightbank.py : one small picture per candidate lamp, for solve.py.  blender -b lit.blend -P lightbank.py   -> out/bank.npz"""
import bpy, math, numpy as np, os
from mathutils import Vector as V
import os; R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; sc = bpy.context.scene; O = bpy.data.objects; W, H = 425, 112
CU, CV = 445., 342.5; F = 317.5 / math.tan(math.radians(32)); P = lambda u, v, d: V(((u - CU) / F, 1., (CV - v) / F)) * d
for o in list(O):
    if o.type == "LIGHT": O.remove(o)
sc.world.node_tree.nodes["Background"].inputs[1].default_value = 0
for m in bpy.data.materials:
    if m.use_nodes and (b := next((n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)): b.inputs["Emission Strength"].default_value = 0
C = []      # position, aim, size (0 = point)
for x in (-.75, -.4, 0, .4, .75):
    for y, z in ((.05, .55), (.45, .65), (.95, .45), (1.3, .25)): C.append(((x, y, z), (x * .5, .8, -.25), .22))
for x in (-.6, -.3, 0, .3, .6): C += [((x, .1, .05), (x, .8, -.3), .18), ((x, .25, -.45), (x, .8, -.3), .14)]
C += [((-.9, .5, -.2), (-.3, .8, -.35), .2), ((.9, .5, -.2), (.3, .8, -.35), .2), ((-.05, .45, -.12), (.33, .85, -.25), .1), ((.1, .5, .0), (.3, .85, -.2), .1), ((-.42, .42, -.18), tuple(P(70, 640, .75)), .12), ((-.2, .45, -.1), tuple(P(250, 480, .8)), .1)]
for u, v, d in ((768, 597, .62), (750, 585, .60), (790, 585, .62), (735, 610, .60), (800, 625, .60), (690, 500, .68), (640, 560, .66), (395, 505, .72), (455, 507, .72), (520, 505, .76), (443, 655, .70), (330, 640, .72), (560, 640, .72), (147, 540, .74), (60, 620, .62), (296, 600, .66)): C.append((tuple(P(u, v, d)), None, 0))
sc.render.resolution_x, sc.render.resolution_y = W, H; sc.cycles.samples = 24; sc.render.use_persistent_data = True; sc.render.image_settings.file_format = "OPEN_EXR"; sc.render.image_settings.color_depth = "32"
def shot():
    sc.render.filepath = R + "out/_b.exr"; bpy.ops.render.render(write_still=True); i = bpy.data.images.load(sc.render.filepath, check_existing=False); a = np.array(i.pixels[:], "f4").reshape(H, W, -1)[::-1, :, :3].copy(); bpy.data.images.remove(i); return a
B = []
for i, (p, t, s) in enumerate(C):
    d = bpy.data.lights.new("c", "AREA" if s else "POINT"); d.energy = 1
    if s: d.shape = "DISK"; d.size = s
    else: d.shadow_soft_size = .025
    o = O.new("c", d); o.visible_camera = False; sc.collection.objects.link(o); o.location = p
    if t: o.rotation_euler = (V(t) - o.location).to_track_quat("-Z", "Y").to_euler()
    bpy.context.view_layer.update(); B.append(shot()); O.remove(o)
# which material each pixel shows: every material a flat number, no light
names = []
for o in O:
    if o.type == "MESH": k = o.data.materials[0].name; names += [k] if k not in names else []
for k in names:
    m = bpy.data.materials[k]; t = m.node_tree; t.nodes.clear(); e = t.nodes.new("ShaderNodeEmission"); e.inputs[0].default_value = (names.index(k) + 1, 0, 0, 1); q = t.nodes.new("ShaderNodeOutputMaterial"); t.links.new(e.outputs[0], q.inputs[0])
sc.cycles.samples = 1; sc.cycles.use_denoising = False; ids = np.round(shot()[..., 0]).astype(int)
np.savez_compressed(R + "out/bank.npz", B=np.array(B, "f2"), ids=ids, names=names, C=np.array([(*p, *(t or (0, 0, 0)), s) for p, t, s in C])); print("BANK", len(B), names)
