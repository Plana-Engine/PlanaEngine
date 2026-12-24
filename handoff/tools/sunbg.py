import sys,numpy as np
from PIL import Image
# only pixels where the shadow differs between the plain filter and the reference, and on static surfaces
V=("Behind","Ground","Wide","Close"); L=lambda n,v:np.load(f"scratch/pg/{n}_{v}.npy")@np.array([.2126,.7152,.0722]); lp=lambda x:sum(np.roll(x,(i,j),(0,1)) for i in range(-2,3) for j in range(-2,3))/25
for n in sys.argv[1:]:
  R=[]
  for v in V:
    r,h,a=L("truth",v)**.4545,L("ref",v)*0+L("hard",v)**.4545,L(n,v)**.4545; m=(np.abs(lp(h)-lp(r))>4/255)&(np.abs(L("passb",v)**.4545-L("passc",v)**.4545)<3/255); R.append((255*np.abs(lp(a)-lp(r))[m].mean(),255*(a-lp(a)-r+lp(r))[m].std()))
  print(f"{n:10s} smooth error "+" ".join(f"{x[0]:5.2f}" for x in R)+" | noise "+" ".join(f"{x[1]:5.2f}" for x in R))
