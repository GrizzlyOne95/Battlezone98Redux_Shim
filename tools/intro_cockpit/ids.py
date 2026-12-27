"""ids.py : which part each film pixel shows.  blender -b dash.blend -P ids.py  -> out/ids.npy (225 x 850: v 435..660, u 20..870), out/ids.json"""
import bpy, math, json, numpy as np
import os; R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"; sc = bpy.context.scene; F = 317.5 / math.tan(math.radians(32)); names = []
for o in bpy.data.objects:
    if o.type != "MESH": continue
    names.append(o.name); m = bpy.data.materials.new("i"); m.use_nodes = True; t = m.node_tree; t.nodes.clear(); e = t.nodes.new("ShaderNodeEmission"); e.inputs[0].default_value = (len(names), 0, 0, 1); q = t.nodes.new("ShaderNodeOutputMaterial"); t.links.new(e.outputs[0], q.inputs[0]); o.data.materials.clear(); o.data.materials.append(m)
c = bpy.data.cameras.new("e"); co = bpy.data.objects.new("e", c); sc.collection.objects.link(co); co.rotation_euler = (math.pi / 2, 0, 0); c.sensor_fit = "HORIZONTAL"; c.clip_start = .01; c.angle = 2 * math.atan(425 / F); c.shift_y = -(660 - 112.5 - 342.5) / 850; sc.camera = co
sc.world = None; sc.render.engine = "CYCLES"; sc.cycles.samples = 1; sc.cycles.use_denoising = False; sc.cycles.pixel_filter_type = "BOX"; sc.cycles.filter_width = .01; sc.render.resolution_x, sc.render.resolution_y = 850, 225; sc.render.image_settings.file_format = "OPEN_EXR"; sc.render.image_settings.color_depth = "32"; sc.render.filepath = R + "out/_i.exr"; bpy.ops.render.render(write_still=True)
i = bpy.data.images.load(sc.render.filepath); np.save(R + "out/ids.npy", np.round(np.array(i.pixels[:]).reshape(225, 850, 4)[::-1, :, 0]).astype("i2")); json.dump(names, open(R + "out/ids.json", "w")); print("IDS", len(names))
