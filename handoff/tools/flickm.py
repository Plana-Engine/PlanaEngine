import sys,numpy as np
from PIL import Image
O=sys.argv[1]; B=16
def load(n,k): return np.asarray(Image.open(f"scratch/rounds/{O}/{n}_{k:02d}.png").convert("L")).astype(np.float32)[:1072]
def ext(a,f):
  r=a.copy()
  for dy in (-1,0,1):
    for dx in (-1,0,1): r=f(r,np.roll(a,(dy,dx),(0,1)))
  return r
def match(a,b):
  H,W=a.shape; best=np.full((H//B,W//B),1e9,np.float32); lo=np.zeros_like(a); hi=np.zeros_like(a); L=ext(b,np.minimum); U=ext(b,np.maximum)
  for dy in range(-10,11):
    for dx in range(-22,23):
      s=np.roll(b,(dy,dx),(0,1)); e=np.abs(a[::2,::2]-s[::2,::2]).reshape(H//B,B//2,W//B,B//2).sum((1,3))+0.02*(abs(dx)+abs(dy)); m=e<best
      if m.any():
        best[m]=e[m]; M=np.repeat(np.repeat(m,B,0),B,1); lo[M]=np.roll(L,(dy,dx),(0,1))[M]; hi[M]=np.roll(U,(dy,dx),(0,1))[M]
  return np.maximum(a-hi,0)-np.maximum(lo-a,0)
for n in sys.argv[2].split(","):
  S=0; c=0
  for k in range(3,22,4):
    a=load(n,k); p=match(a,load(n,k-1)); q=match(a,load(n,k+1)); S=S+np.where(p*q>0,np.minimum(abs(p),abs(q)),0); c+=1
  M=S/c; print(n,"mean %.4f  >3: %.3f%%"%(M.mean(),(M>3).mean()*100)); Image.fromarray(np.clip(M*30,0,255).astype(np.uint8)).save(f"scratch/rounds/{O}/{n}_fm.png")
  R=M.reshape(1072//B,B,1920//B,B).mean((1,3)); I=np.argsort(-R.ravel())[:14]; print([(int(i%120*B),int(i//120*B),round(float(R.ravel()[i]),1)) for i in I])
