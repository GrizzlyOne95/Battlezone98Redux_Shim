"""light.py : film-matched materials and lamps on dash.blend (Cycles), seen from the pilot's eye.  blender -b dash.blend -P light.py -- [out.png] [scale]   saves lit.blend"""
import bpy, math, sys, json
from mathutils import Vector as V
A = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []; out = A[0] if A else "renders/lit.png"; S = float(A[1]) if len(A) > 1 else 1
import os; ROOT = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; sc = bpy.context.scene; O = bpy.data.objects
CU, CV = 445., 342.5; F = 317.5 / math.tan(math.radians(32)); P = lambda u, v, d: V(((u - CU) / F, 1., (CV - v) / F)) * d
lin = lambda c: [((x / 255 + .055) / 1.055) ** 2.4 if x > 10 else x / 255 / 12.92 for x in c]
def mat(name, col, rough=.4, metal=0., emit=None, power=0., bump=0., grime=.35, spec=.5, ramp=None, edge=None, spot=None):
    m = bpy.data.materials.get("L_" + name) or bpy.data.materials.new("L_" + name); m.use_nodes = True; t = m.node_tree; t.nodes.clear(); N = lambda k, **a: ([setattr(n, x, y) for x, y in a.items()], n)[1] if (n := t.nodes.new(k)) else None; L = t.links.new
    b = N("ShaderNodeBsdfPrincipled"); o = N("ShaderNodeOutputMaterial"); L(b.outputs[0], o.inputs[0]); b.inputs["Roughness"].default_value = rough; b.inputs["Metallic"].default_value = metal; b.inputs["Specular IOR Level"].default_value = spec
    g = N("ShaderNodeTexCoord"); n1 = N("ShaderNodeTexNoise"); n1.inputs["Scale"].default_value = 14; n1.inputs["Detail"].default_value = 8; L(g.outputs["Object"], n1.inputs["Vector"]); r = N("ShaderNodeMapRange"); r.inputs[1].default_value = .35; r.inputs[2].default_value = .7; r.inputs[3].default_value = 1 - grime; r.inputs[4].default_value = 1.1; L(n1.outputs["Fac"], r.inputs[0])
    x = N("ShaderNodeVectorMath", operation="SCALE"); x.inputs[0].default_value = col; L(r.outputs[0], x.inputs["Scale"]); L(x.outputs[0], b.inputs["Base Color"])
    if bump: n2 = N("ShaderNodeTexNoise"); n2.inputs["Scale"].default_value = 420; n2.inputs["Detail"].default_value = 3; L(g.outputs["Object"], n2.inputs["Vector"]); p = N("ShaderNodeBump"); p.inputs["Strength"].default_value = bump; p.inputs["Distance"].default_value = .0006; L(n2.outputs["Fac"], p.inputs["Height"]); L(p.outputs[0], b.inputs["Normal"])
    if emit: b.inputs["Emission Color"].default_value = (*emit, 1); b.inputs["Emission Strength"].default_value = power
    if ramp or edge or spot:
        s_ = N("ShaderNodeSeparateXYZ"); L(g.outputs["Object"], s_.inputs[0]); M = lambda op, a, c: ([L(q, n.inputs[i]) if hasattr(q, "links") else setattr(n.inputs[i], "default_value", q) for i, q in enumerate((a, c))], n.outputs[0])[1] if (n := N("ShaderNodeMath", operation=op)) else None
        fu = M("ADD", M("MULTIPLY", M("DIVIDE", s_.outputs[0], s_.outputs[1]), F), CU); fv = M("SUBTRACT", CV, M("MULTIPLY", M("DIVIDE", s_.outputs[2], s_.outputs[1]), F)); q = N("ShaderNodeValToRGB"); e = q.color_ramp.elements
        if ramp: a, z, st = ramp; L(M("DIVIDE", M("SUBTRACT", fv, a), z - a), q.inputs[0])
        elif spot: (su, sv, sr), st = spot; L(M("DIVIDE", M("SQRT", M("ADD", M("POWER", M("SUBTRACT", fu, su), 2.), M("POWER", M("SUBTRACT", fv, sv), 2.)), 0.), sr), q.inputs[0])
        else: st = edge; y = N("ShaderNodeLayerWeight"); y.inputs[0].default_value = .5; L(y.outputs["Facing"], q.inputs[0])
        while len(e) < len(st): e.new(.5)
        for k, (at, c) in enumerate(st): e[k].position = at; e[k].color = (*lin(c), 1)
        L(q.outputs[0], b.inputs["Emission Color"]); b.inputs["Emission Strength"].default_value = power or 1
    return m
G = json.load(open(ROOT + "look.json"))
for n, o in list(O.items()):
    if o.type != "MESH": continue
    k = next((q for q in sorted(G["parts"], key=len, reverse=True) if n.startswith(q)), None); assert k, n
    m = mat(k, **G["parts"][k]); o.data.materials.clear(); o.data.materials.append(m)
for q in list(O):
    if q.type in ("LIGHT", "CAMERA"): O.remove(q)
for i, l in enumerate(G["lights"]):
    d = bpy.data.lights.new("lamp_%d" % i, "AREA" if "size" in l else "POINT"); d.energy = l["w"]; d.color = l["col"]
    if "size" in l: d.shape = "DISK"; d.size = l["size"]
    else: d.shadow_soft_size = l.get("soft", .02)
    o = O.new("lamp_%d" % i, d); sc.collection.objects.link(o); o.location = P(*l["at"]) if "at" in l else V(l["xyz"]); t = P(*l["to"]) if "to" in l else V((0, .8, -.3)); o.rotation_euler = (t - o.location).to_track_quat("-Z", "Y").to_euler(); o["group"] = l.get("group", "key"); o.visible_camera = False
w = sc.world or bpy.data.worlds.new("w"); sc.world = w; w.use_nodes = True; w.node_tree.nodes["Background"].inputs[0].default_value = (*G["world"], 1); w.node_tree.nodes["Background"].inputs[1].default_value = 1
c = bpy.data.cameras.new("eye"); co = O.new("eye", c); sc.collection.objects.link(co); co.rotation_euler = (math.pi / 2, 0, 0); c.sensor_fit = "HORIZONTAL"; c.clip_start = .01; W, H = 850, 225; c.angle = 2 * math.atan(W / 2 / F); c.shift_x = 0; c.shift_y = -(660 - H / 2 - CV) / W; sc.camera = co      # the strip u 20..870, v 435..660
sc.render.engine = "CYCLES"; sc.cycles.samples = G.get("spp", 64); sc.cycles.use_denoising = True; sc.view_settings.view_transform = "Standard"; sc.render.resolution_x, sc.render.resolution_y = int(W * S), int(H * S); sc.render.film_transparent = False
try:
    p = bpy.context.preferences.addons["cycles"].preferences
    for k in ("OPTIX", "CUDA", "HIP"):
        try: p.compute_device_type = k; p.get_devices(); [setattr(d, "use", True) for d in p.devices]; sc.cycles.device = "GPU"; break
        except Exception: pass
except KeyError: pass
bpy.ops.wm.save_as_mainfile(filepath=ROOT + "lit.blend"); sc.render.filepath = ROOT + out; bpy.ops.render.render(write_still=True)
