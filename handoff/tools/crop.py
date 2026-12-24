import sys,numpy as np
from PIL import Image
g=lambda n,c,k:np.asarray(Image.open(f"scratch/segp/{n}/{c}/frame_{k:06d}.png").convert("RGB")).astype(int)
N=sys.argv[2:]; o=[]
for c in sys.argv[1].split(","):
  a={n:g(n,c,55) for n in N+["m32"]}; b={n:g(n,c,54) for n in N+["m32"]}
  d=np.abs((a[N[-1]]-a["m32"])-(b[N[-1]]-b["m32"])).mean(2); C=np.pad(d.cumsum(0).cumsum(1),((1,0),(1,0))); s=C[240:,400:]-C[:-240,400:]-C[240:,:-400]+C[:-240,:-400]
  y,x=np.unravel_index(s.argmax(),s.shape); print(c,x,y,"mean there",s.max()/96000)
  o.append(np.hstack([a[n][y:y+240,x:x+400] for n in N+["m32"]]+[np.repeat(np.clip(d[y:y+240,x:x+400]*4,0,255)[...,None],3,2)]))
Image.fromarray(np.vstack(o).astype("u1")).resize((1920,len(o)*288*4//(len(N)+2)),0).save("scratch/dif.png")
