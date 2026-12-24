"""python spk.py <round> ..: single pixels that stand out from all eight neighbours, on the plaster wall."""
import sys,numpy as np
from PIL import Image
for t in sys.argv[1:]:
  o=[]
  for n,(x,y,w,h) in (("walk_day",(592,350,60,60)),("walk_day",(200,420,220,200)),("walk_night",(200,420,220,200))):
    try: a=np.asarray(Image.open(f"scratch/rounds/{t}/{n}.png").convert("L")).astype(float)
    except FileNotFoundError: continue
    N=np.stack([np.roll(np.roll(a,i,0),j,1) for i in(-1,0,1) for j in(-1,0,1) if i or j]); d=np.maximum(N.min(0)-a,a-N.max(0))[y:y+h,x:x+w]
    o.append("%.2f%%"%((d>1.5).mean()*100))
  print(t,*o)
