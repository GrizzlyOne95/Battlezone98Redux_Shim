"""shots.py : pictures of dash.blend. eye = the film's own picture (850x635), wide = the game's 16:9, plus outside views"""
import bpy, math, sys
from mathutils import Vector as V, Matrix
import os; O = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/") + "/" + "renders/"; s = bpy.context.scene; r = s.render; r.engine = "BLENDER_WORKBENCH"; sh = s.display.shading; sh.light = "STUDIO"; sh.show_cavity = True; sh.cavity_type = "BOTH"; sh.show_shadows = False; s.display.render_aa = "8"; s.view_settings.view_transform = "Standard"
s.world = s.world or bpy.data.worlds.new("w"); s.world.color = (.42, .42, .48)
c = bpy.data.objects.new("cam", bpy.data.cameras.new("cam")); s.collection.objects.link(c); s.camera = c; c.data.sensor_fit = "VERTICAL"; c.data.clip_start = .02
def shot(n, w, h, eye, to, fov, col="OBJECT", wire=False):
    sh.color_type = col; sh.single_color = (.55, .55, .55); r.resolution_x, r.resolution_y, r.resolution_percentage = w, h, 100; c.data.angle_y = math.radians(fov); c.location = eye; c.rotation_euler = (V(to) - V(eye)).to_track_quat("-Z", "Y").to_euler(); r.filepath = O + n; bpy.ops.render.render(write_still=True)
shot("eye.png", 1700, 1270, (0, 0, 0), (0, 1, 0), 64); shot("eye_grey.png", 1700, 1270, (0, 0, 0), (0, 1, 0), 64, "SINGLE"); shot("wide.png", 1600, 900, (0, 0, 0), (0, 1, 0), 64)
shot("down.png", 1000, 700, (0, 0, 0), (0, .8, -.55), 64); shot("q_left.png", 1000, 700, (-.75, -.35, .45), (0, .75, -.3), 45); shot("q_right.png", 1000, 700, (.8, -.3, .4), (0, .75, -.3), 45); shot("back.png", 1000, 700, (.5, 2.1, .45), (0, .8, -.3), 45); shot("top.png", 1000, 700, (0, .72, 1.6), (0, .7201, -.3), 45); shot("under.png", 1000, 700, (-.3, .0, -1.2), (0, .75, -.3), 45)
