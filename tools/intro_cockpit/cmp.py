"""cmp.py LABEL [FRAME..] : film against game at fixed film points (sRGB, 7 px mean), plus a strip of the right half per frame -> out/<label>.png"""
import sys,glob,os,numpy as np; from PIL import Image,ImageDraw
D=os.environ["TEMP"]+"/bzr-hudplate/"+sys.argv[1]+"/"; f=sorted(glob.glob(D+"openshim_frame_*.png")); f=[x for x in f if len(sys.argv)<3 or x[-9:-4].lstrip("0") in sys.argv[2:]]
k=1.6003345*450/508.10622; film=np.median([np.array(Image.open(f"ref/m/s48_{i:02d}.png").convert("RGB"),float) for i in range(1,9)],0)
PT={"screen pink":(480,557),"screen dark":(395,610),"screen mid":(440,600),"brow L":(230,470),"brow mid":(300,500),"brow R":(620,480),"ball":(720,560),"ball dark":(840,560),"lamp":(778,611),"lamp glow":(730,640),"frame":(440,629),"console":(320,640),"bar green":(345,560),"bar white":(540,590)}
A=[np.array(Image.open(x).convert("RGB"),float) for x in f]
for n,(u,v) in PT.items():
    X=int(800+(u-445)*k); Y=int(450+(v-342.5)*k); g=lambda a,x,y,r:"%4d %4d %4d"%tuple(a[y-r:y+r+1,x-r:x+r+1].reshape(-1,3).mean(0).round())
    print("%-12s film %s | %s"%(n,g(film,u,v,2)," | ".join(g(a,X,Y,3) for a in A[-2:])))
s=Image.new("RGB",(1600,300*((len(f)+1)//2)))
for i,x in enumerate(f): a=Image.open(x).convert("RGB").crop((650,600,1450,900)); ImageDraw.Draw(a).text((5,5),x[-9:-4]); s.paste(a,((i%2)*800,(i//2)*300))
s.save("out/"+sys.argv[1]+".png")
