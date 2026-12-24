import sys,time; sys.path.insert(0,"scripts/content"); import numpy as np, fit_area_light_table as F
t=time.time(); m,e=F.fit_roughness(30/63); print(round(time.time()-t))
np.set_printoptions(suppress=True,precision=3,linewidth=150); print(np.c_[np.arange(48,64),m[48:],e[48:]])
