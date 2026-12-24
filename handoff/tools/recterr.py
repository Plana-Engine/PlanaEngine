import numpy as np,sys
from PIL import Image
src=open("scratch/rect2.py",encoding="utf8").read(); exec(src[src.index("def lin(f)"):src.index("def shot")])
for n in("up","tilt"):
  for s in("floor","low"):
    F=[f"scratch/lookdev/rect_{n}_{t}/day_{s}.png" for t in("ltc","ref")]; a,b=map(lin,F); c=np.asarray(Image.open(F[1]).convert("RGB")).astype(int); g=(c.max(2)-c.min(2))<=3; m=g&(b>.01)&(b<.8); q=a[m]/b[m]
    print(n,s,"px",m.sum(),"mean abs err/mean %.1f%%"%(100*abs(a-b)[m].mean()/b[m].mean()),"ratio p5 %.3f med %.3f p95 %.3f"%tuple(np.percentile(q,[5,50,95])),"total %+.1f%%"%(100*(a[m].sum()/b[m].sum()-1)),flush=True)
