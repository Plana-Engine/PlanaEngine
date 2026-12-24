import sys,numpy as np
from PIL import Image
L=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(float)@[.2126,.7152,.0722]
def mm(a,f): return f(np.lib.stride_tricks.sliding_window_view(np.pad(a,2,mode="edge"),(5,5)),axis=(2,3))
lap=lambda x:np.abs(4*x[1:-1,1:-1]-x[:-2,1:-1]-x[2:,1:-1]-x[1:-1,:-2]-x[1:-1,2:]).mean()
T={}
for n in sys.argv[1].split(","):
  s=[]
  for f in(120,240):
    if f not in T: R=L(f"scratch/shots/rest/still_day_{f}.png"); T[f]=(R,mm(R,np.min),mm(R,np.max),lap(R))
    R,lo,hi,l=T[f]; a=L(f"scratch/walk_{n}/frame_{f:06d}.png"); o=np.maximum(np.maximum(lo-a,a-hi),0); s.append((lap(a)/l,np.abs(a-R).mean(),(o>4).mean()*100,(o>12).mean()*100))
  print("%-16s sharp %.3f diff %.2f rims>4 %.2f%% >12 %.3f%%"%((n,)+tuple(np.mean(s,0))))
