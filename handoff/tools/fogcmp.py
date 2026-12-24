from PIL import Image; import numpy as np
L=lambda t,k,s:np.mean([np.asarray(Image.open(f"scratch/rounds/fog_{t}_{k}_{s}_{i}.png")).astype(float) for i in range(4)],0)
for k in(0,1):
  r=L("new",k,256); r2=L("old",k,256)
  for t,s in(("old",64),("new",48),("new",40),("new",32)):
    d=L(t,k,s)-r; e=L(t,k,s)-r2; print("thick" if k else "scene",t,s,"mean %.3f | vs new256 rmse %.3f bias %.3f max %.1f | vs old256 rmse %.3f bias %.3f"%(L(t,k,s).mean(),(d**2).mean()**.5,d.mean(),abs(d).max(),(e**2).mean()**.5,e.mean()))
