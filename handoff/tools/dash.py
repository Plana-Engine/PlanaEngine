import sys,numpy as np
from PIL import Image
L=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(float)@[.2126,.7152,.0722]
R=L("scratch/shots/rest/still_day_240.png"); xs=np.arange(870,1100); y=[]; g=None
for x in xs:
  lo,hi=(150,240) if g is None else (g-2,g+3); g=int(lo+np.argmin(R[lo:hi,x])); y.append(g)
for n in sys.argv[1].split(","):
  a=L(f"scratch/walk_{n}/frame_000240.png"); w=np.array([a[k-1:k+2,x].mean() for x,k in zip(xs,y)]); print(n,"column change %.2f"%np.abs(np.diff(w)).mean())
