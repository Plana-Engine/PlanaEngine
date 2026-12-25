# dots1.py <folder> <name...>: small bright spots that show for one frame only, ground half of the picture
import numpy as np,sys; from PIL import Image
def go(D,n):
  F=[np.asarray(Image.open(f'scratch/rounds/{D}/{n}_{k:02d}.png').convert('L')).astype(np.float32)[560:] for k in range(24)]
  def ext(a):
    for ax in(0,1): a=np.max([np.roll(a,i,ax) for i in range(-5,6)],0)
    return a
  E=[ext(f) for f in F]; o=[]
  for k in range(1,23):
    m=F[k]-np.maximum(E[k-1],E[k+1]); ys,xs=np.where(m>10); o.append(len(xs)); 
    if len(xs)>20: print('  frame',k,len(xs),'px around',int(np.median(xs)),int(np.median(ys))+560,'max %.0f'%m.max())
  print(n,'one-frame bright pixels per frame',sum(o)/len(o),flush=True)
for n in sys.argv[2:]: go(sys.argv[1],n)
