import numpy as np,sys
L=lambda n:np.load(f"scratch/rs/{n}_Floor.npy").mean(2); lp=lambda x:sum(np.roll(x,(i,j),(0,1)) for i in range(-2,3) for j in range(-2,3))/25
rs=lp(L("ref")); hs=lp(L("hard")); m=(abs(hs-rs)>.08*np.maximum(rs,.01))&(np.arange(1080)[:,None]>380)
for n in sys.argv[1:]: a=L(n); d=a-L("ref"); print(n,"err %.1f noise %.1f"%(100*abs(lp(a)-rs)[m].mean()/rs[m].mean(),100*(d-lp(d))[m].std()/rs[m].mean()))
