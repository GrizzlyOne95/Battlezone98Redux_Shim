"""rd16.py : Painter's 16-bit position bake as numbers -> sp/bake/pos.npy.  blender -b -P rd16.py"""
import bpy, os, numpy as np
R = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/"
i = bpy.data.images.load(R + "sp/bake/POS.png"); i.colorspace_settings.name = "Non-Color"; w, h = i.size; a = np.empty(w * h * 4, "f4"); i.pixels.foreach_get(a); np.save(R + "sp/bake/pos.npy", a.reshape(h, w, 4)[::-1, :, :3])
