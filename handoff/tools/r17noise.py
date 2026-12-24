# r17noise.py pair..: reflection noise by region, from two films with different random sequences
import sys,numpy as np
from PIL import Image
L=lambda t,s,k:np.asarray(Image.open(f"scratch/rounds/mv_{t}/{s}_{k:02d}.png").convert("RGB")).astype(float)
W={"road":("walk_night",(700,860,1200,1060)),"puddle":("walk_night",(860,640,1080,760)),"wet spot":("walk_night",(980,780,1030,830)),"road day":("walk_day",(400,860,900,1060)),"grille":("walk_day",(110,60,280,250)),"plaster":("walk_day",(250,300,560,520)),"balcony":("walk_day",(520,180,780,350))}
P=[p.split(",") for p in sys.argv[1:]]
print("%-9s"%"",*["%18s"%p[0] for p in P],"  (noise rms / mean level)")
import os
for n,(s,(x,y,X,Y)) in [q for q in W.items() if q[1][0]==os.environ.get("S",q[1][0])]:
  o=[]
  for a,b in P:
    D=[(L(a,s,k)-L(b,s,k)).mean(-1)[y:Y,x:X] for k in range(4,24,3)]; m=np.mean([L(a,s,k)[y:Y,x:X].mean() for k in range(4,24,3)]); o.append("%8.2f / %6.1f"%(np.sqrt(np.mean(np.square(D))),m))
  print("%-9s"%n,*["%18s"%v for v in o])
