# shade.py -- BLEND OUT : grey clay close-ups from the eye, and from 5 cm offsets, of the four joins
import bpy, math, sys
from mathutils import Vector as V
out=sys.argv[sys.argv.index("--")+1]; F=317.5/math.tan(math.radians(32)); sc=bpy.context.scene
c=bpy.data.cameras.new("e"); co=bpy.data.objects.new("e",c); sc.collection.objects.link(co); co.rotation_euler=(math.pi/2,0,0); c.sensor_fit="HORIZONTAL"; c.clip_start=.01; sc.camera=co
sc.render.engine="BLENDER_WORKBENCH"; s=sc.display.shading; s.light="STUDIO"; s.color_type="OBJECT"; s.show_cavity=True; s.show_shadows=False
sc.render.resolution_x,sc.render.resolution_y=640,480
for n,(u,v,w) in dict(a=(255,485,110),b=(335,545,80),c=(560,540,80),d=(600,495,110)).items():
    c.angle=2*math.atan(w/2/F); c.shift_x=(u-445)/w; c.shift_y=(342.5-v)/w
    sc.render.filepath=out+n+".png"; bpy.ops.render.render(write_still=True)
