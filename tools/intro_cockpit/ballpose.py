"""ballpose.py LABEL : the ball's turn (roll, pitch in rad, as intro_cockpit_policy.h) in each captured 1600x900 frame, solved from the centre of the lit lamp."""
import numpy as np, sys, glob, os; from PIL import Image
F=508.10622; B=np.array([-.5344552,-.4237205,.93]); r=126/F*.93*.985; K=1.6003345*450/F
def px(p): return np.array([800-F*p[0]/p[2]*K, 450-F*p[1]/p[2]*K])
def turn(q,p): return p+2*np.cross(q[:3],np.cross(q[:3],p)+q[3]*p)
def cast(u,v):
    d=np.array([-(u-445)/F,-(v-342.5)/F,1]); a=d@d; b=-2*d@B; c=B@B-r*r; D=b*b-4*a*c; return d*((-b-np.sqrt(max(D,0)))/(2*a))-B
L=cast(778.4,611.3); R=px(B+L)
def pose(ro,pi): x,z=np.sin(pi/2),np.sin(ro/2); return px(B+turn(np.array([x,0,z,np.sqrt(1-x*x-z*z)]),L))
if __name__=="__main__":
    print("rest",R.round(1)); [print(n,(pose(*q)-R).round(1)) for n,q in (("roll +.1",(.1,0)),("pitch +.1",(0,.1)))]
    g=[(a,b) for a in np.linspace(-.25,.25,101) for b in np.linspace(-.25,.25,101)]; P=np.array([pose(*q) for q in g])
    for f in sorted(glob.glob(os.path.expandvars("$TEMP/bzr-hudplate/")+sys.argv[1]+"/openshim_frame_*.png")):
        a=np.asarray(Image.open(f).convert("RGB")).astype(int)[600:,1150:1360]; y,x=np.nonzero(a.min(-1)>175); o=np.array([x.mean()+1150.5,y.mean()+600.5]); i=((P-o)**2).sum(1).argmin(); print(f[-9:-4],"game s %.1f"%(int(f[-9:-4])*.033),o.round(1),"roll %+.3f pitch %+.3f"%g[i])
