import numpy as np
from PIL import Image
L=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(np.float32); g=lambda x:x.mean(2)
lap=lambda x:np.abs(4*x[1:-1,1:-1]-x[:-2,1:-1]-x[2:,1:-1]-x[1:-1,:-2]-x[1:-1,2:]).mean()
for d in("day","night"):
  for f in(120,240,360,480):
    r=L(f"scratch/lookdev/gapref/{d}_r{f}.png"); m=L(f"scratch/walk_{d}/frame_{f:06d}.png"); D=abs(g(m)-g(r)); print(d,f,"diff %.2f >16 %.2f%% sharp %.2f bright %.3f"%(D.mean(),(D>16).mean()*100,lap(g(m))/lap(g(r)),g(m).mean()/g(r).mean()))
r=L("scratch/lookdev/gapref/day_r480.png")
for a in("None","Fxaa"): print(a,"sharp vs still TAA %.2f"%(lap(g(L(f"scratch/lookdev/gapref_{a}/day_r480.png")))/lap(g(r))))
