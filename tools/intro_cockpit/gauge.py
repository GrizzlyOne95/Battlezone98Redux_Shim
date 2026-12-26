# gauge.py : 1) which part hides which, and by how much, wherever two parts meet on screen; 2) how far ball and rings rise over the lip in every allowed turn
import bpy, math, numpy as np, itertools
from mathutils import Vector as V
from mathutils.bvhtree import BVHTree
F=317.5/math.tan(math.radians(32)); O=[o for o in bpy.data.objects if o.type=="MESH"]; dg=bpy.context.evaluated_depsgraph_get()
T={o.name:BVHTree.FromObject(o,dg) for o in O}; ray=lambda u,v:V(((u-445)/F,1,(342.5-v)/F))
def dep(n,u,v): h=T[n].ray_cast(V((0,0,0)),ray(u,v).normalized()); return h[0].y if h[0] else None
pairs=[("radar_ring","brow"),("radar_bowl","brow"),("radar_ring","console"),("radar_bowl","console"),("radar_dish","brow"),("ball_fin","brow"),("ball_fin","console"),("brow","console"),("ball","brow"),("ball","ball_fin"),("screen_frame","brow"),("bar_heat_frame","brow"),("bar_cold_frame","brow"),("ledge0","brow"),("ledge1","brow"),("ledge1","console"),("wingL","radar_ring"),("wingL","radar_bowl")]
for a,b in pairs:
    d=[]
    for u in np.arange(-20,900,3):
        for v in np.arange(440,660,2):
            x=dep(a,u,v)
            if x is None: continue
            y=dep(b,u,v)
            if y is not None: d.append((y-x,u,v))
    if d: d.sort(); print("%-26s n %4d  behind-minus-front %.3f..%.3f  negatives %d  at min %s max %s"%(a+"/"+b,len(d),d[0][0],d[-1][0],sum(q[0]<0 for q in d),d[0][1:],d[-1][1:]))
S=open(__import__("os").path.dirname(__import__("os").path.abspath(__file__))+"/dash.py",encoding="utf8").read(); LIP=eval(S[S.index("LIP = [")+6:].split("\n")[0]); g=np.arange(600,880); lip=np.interp(g,[r[0] for r in LIP],[r[1] for r in LIP])
bc=np.array(ray(737,574)*.93); L=.19
def rot(ro,pi): # mesh axes x left,y up,z ahead -> quaternion about x (pitch), z (roll); here x=-X
    x,z=math.sin(pi/2),math.sin(ro/2); return np.array([x,0,z]),math.sqrt(1-x*x-z*z)
to=lambda p:np.stack([-p[:,0],p[:,2],p[:,1]],-1)
for n in ["ball"]+["port_ring%d"%i for i in range(4)]:
    p=to(np.array([w.co for w in bpy.data.objects[n].data.vertices])-bc); worst=(9,)
    for ro,pi in itertools.product(np.linspace(-L,L,13),repeat=2):
        q,w=rot(ro,pi); r=p+2*np.cross(q,np.cross(q,p)+w*p); X=-r[:,0]+bc[0]; Z=r[:,1]+bc[2]; Y=r[:,2]+bc[1]; U=445+F*X/Y; W=342.5-F*Z/Y; k=(U>600)&(U<879); m=W[k]-lip[(U[k]-600).astype(int)]; j=m.argmin(); worst=min(worst,(round(m[j],1),round(U[k][j]),round(ro,2),round(pi,2)))
    print("LIP margin px (negative = shows over the lip)",n,worst)
