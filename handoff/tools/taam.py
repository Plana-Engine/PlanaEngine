import sys,os,numpy as np
from PIL import Image
D=os.environ.get("DAY","day"); C=(905.6,521.9)
g=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(np.float32).mean(2)
hp=lambda x:4*x-np.roll(x,1,0)-np.roll(x,-1,0)-np.roll(x,1,1)-np.roll(x,-1,1)
Y,X=np.mgrid[0:1080,0:1920].astype(np.float32)
def bil(im,x,y):
  x=np.clip(x,0,1918.99); y=np.clip(y,0,1078.99); i=x.astype(int); j=y.astype(int); a=x-i; b=y-j
  return (im[j,i]*(1-a)+im[j,i+1]*a)*(1-b)+(im[j+1,i]*(1-a)+im[j+1,i+1]*a)*b
def cub(im,x,y):
  i=np.floor(x).astype(int); j=np.floor(y).astype(int); a=x-i; b=y-j; o=0
  w=lambda f,k:{-1:-.5*f**3+f*f-.5*f,0:1.5*f**3-2.5*f*f+1,1:-1.5*f**3+2*f*f+.5*f,2:.5*f**3-.5*f*f}[k]
  for n in(-1,0,1,2):
    r=0
    for m in(-1,0,1,2): r=r+w(a,m)*im[np.clip(j+n,0,1079),np.clip(i+m,0,1919)]
    o=o+w(b,n)*r
  return o
def box(e,r=6):
  c=np.pad(np.cumsum(np.cumsum(e,0),1),((1,0),(1,0))); y0=np.clip(np.arange(1080)-r,0,1080); y1=np.clip(np.arange(1080)+r+1,0,1080); x0=np.clip(np.arange(1920)-r,0,1920); x1=np.clip(np.arange(1920)+r+1,0,1920)
  return c[y1][:,x1]-c[y0][:,x1]-c[y1][:,x0]+c[y0][:,x0]
def flow(f,a,b):
  p=f"scratch/taa/flow_{D}_{f}.npy"
  if os.path.exists(p): return np.load(p)
  best=np.full((1080,1920),1e18); S=np.zeros((1080,1920),np.float32)
  for s in np.concatenate([[0],np.geomspace(2e-4,2e-2,48)]):
    e=box(np.abs(bil(b,X+(X-C[0])*s,Y+(Y-C[1])*s)-a).astype(np.float64)); m=e<best; best[m]=e[m]; S[m]=s
  np.save(p,S); return S
def main(names,frames):
  for f in frames:
    r0,r1=(g(f"scratch/lookdev/truth/{D}_r{k}.png") for k in(f,f+1)); S=flow(f,r0,r1); x=X+(X-C[0])*S; y=Y+(Y-C[1])*S
    ok=(np.abs(cub(r1,x,y)-r0)<6)&(x<1900)&(y<1060)&(X>20)&(Y>20); ch=lambda a,b:np.abs(cub(b,x,y)-a)[ok].mean()
    print(f"-- {D} frame {f}: usable {ok.mean():.2f}, truth's own change {ch(r0,r1):.2f}")
    for n in names:
      m0,m1=(g(f"scratch/taa/{n}/frame_{k:06d}.png") for k in(f,f+1)); a,b=hp(m0)[ok],hp(r0)[ok]; k=float(a@b/(b@b)); q=float(np.sqrt(((a-k*b)**2).mean()/(b**2).mean()))
      print(f"{n:12s} true detail {k:.2f}  false {q:.2f}  error {np.abs(m0-r0)[ok].mean():.2f}  shimmer {ch(m0,m1):.2f}",flush=True)
if __name__=="__main__": main(sys.argv[1:],[int(v) for v in os.environ.get("AT","120").split(",")])
