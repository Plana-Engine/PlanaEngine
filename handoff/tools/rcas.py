# AMD RCAS (FSR1), on the tonemapped frame, offline
import numpy as np
from PIL import Image
exec(open("scratch/rim.py").read().split("T={}")[0].replace("import sys,",""  ).replace("import numpy","import numpy") if 0 else "\n".join(l for l in open("scratch/rim.py").read().split("T={}")[0].splitlines()))
def rcas(c,k):
  p=np.pad(c,((1,1),(1,1),(0,0)),mode="edge"); b,d,f,h=p[:-2,1:-1],p[1:-1,:-2],p[1:-1,2:],p[2:,1:-1]
  mn=np.minimum(np.minimum(b,d),np.minimum(f,h)); mx=np.maximum(np.maximum(b,d),np.maximum(f,h)); hmin=np.minimum(mn,c)/np.maximum(4*mx,1e-5); hmax=(1-np.maximum(mx,c))/np.minimum(4*mn-4,-1e-5)
  l=np.maximum(-.1875,np.minimum(np.maximum(-hmin,hmax).max(2,keepdims=True),0))*k; return np.clip((l*(b+d+f+h)+c)/(4*l+1),0,1)
Y=lambda a:a*255@np.array([.2126,.7152,.0722])
I=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(float)/255
for k in(0,.2,.35,.5,1):
  s=[]
  for f in(120,240):
    R=Y(I(f"scratch/shots/rest/still_day_{f}.png")); a=Y(rcas(I(f"scratch/walk_wide/frame_{f:06d}.png"),k)); lo,hi=mm(R,np.min),mm(R,np.max); o=np.maximum(np.maximum(lo-a,a-hi),0); s.append((lap(a)/lap(R),np.abs(a-R).mean(),(o>4).mean()*100,(o>12).mean()*100))
  print("rcas %.2f  sharp %.3f diff %.3f rims>4 %.2f%% >12 %.3f%%"%((k,)+tuple(np.mean(s,0))))
