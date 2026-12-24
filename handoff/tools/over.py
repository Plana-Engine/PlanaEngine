import sys,numpy as np
from PIL import Image
def g(p): return np.asarray(Image.open(p).convert("RGB")).astype(float)@[.2126,.7152,.0722]
def nb(a,f): return f([np.roll(a,(i,j),(0,1)) for i in(-1,0,1) for j in(-1,0,1)],0)
def over(im,ref,near=None,T=6):
  lo,hi=nb(ref,np.min),nb(ref,np.max); m=np.zeros(ref.shape,bool); m[8:-8,8:-8]=1
  if near is not None: m&=near
  d,u=(lo-im)[m],(im-hi)[m]; return 100*(d>T).mean(),d[d>T].mean() if (d>T).any() else 0,100*(u>T).mean(),u[u>T].mean() if (u>T).any() else 0
# pixels where the scene itself matches the reference: smooth difference small
def near(im,ref): 
  lp=lambda x:sum(np.roll(x,(i,j),(0,1)) for i in range(-3,4) for j in range(-3,4))/49
  return np.abs(lp(im)-lp(ref))<6
if __name__=="__main__":
  for n in sys.argv[1:]:
    R=[]
    for d in("day","night"):
      A=[]
      for i,f in enumerate((110,230,430)):
        ref=g(f"scratch/lookdev/truth/{d}_r{f}.png"); raw=g(f"scratch/seg/raw/{d}{i}/frame_000050.png"); A.append(over(g(f"scratch/seg/{n}/{d}{i}/frame_000050.png"),ref,near(raw,ref)))
      R.append(np.mean(A,0))
    print(f"{n:8s}"," | ".join(f"{d} darker %.2f%% by %.1f, brighter %.2f%% by %.1f"%tuple(r) for d,r in zip(("day","night"),R)),flush=True)
