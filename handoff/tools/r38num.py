import numpy as np,sys; from PIL import Image
F=lambda s,t:np.asarray(Image.open(f"scratch/rounds/r38/{s}_{t}.png").convert("RGB")).astype(float)
for s in sys.argv[2:]:
  h=F(s,"oldhigh"); print("%-20s"%s,*["%s %.2f"%(t,((F(s,t+"off")-h)**2).mean()**.5) for t in sys.argv[1].split(",")],"| high moves",*["%s %.2f"%(t,((F(s,t+"high")-h)**2).mean()**.5) for t in sys.argv[1].split(",")])
