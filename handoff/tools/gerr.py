import sys,numpy as np
from PIL import Image
d=sys.argv[1]
for v in sys.argv[2].split(","):
  L=lambda m:np.asarray(Image.open(f"scratch/glass_{d}_{v}_{m}.png")).astype(float)
  T=L("truth"); mask=np.abs(L("rough")-T).max(2)>6; ys,xs=np.nonzero(mask)
  for m in sys.argv[3].split(","):
    e=(L(m)-T)[mask]; g=lambda a:np.abs(np.diff(a.mean(2),axis=0))[mask[1:]&mask[:-1]].mean()
    print(d,v,m,"glass px",mask.sum(),"mean abs %.2f"%np.abs(e).mean(),"bias %.2f"%e.mean(),"detail %.2f (ref %.2f)"%(g(L(m)),g(T)))
