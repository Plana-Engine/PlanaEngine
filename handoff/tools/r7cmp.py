import sys
from PIL import Image
import numpy as np
L=lambda d,n:np.asarray(Image.open(f"scratch/rounds/{d}/{n}.png").convert("RGB")).astype(float)[:1080,:1920].reshape(135,8,240,8,3).mean((1,3))
for n in("walk_day","face","walk_night"):
  ref=L("r7ref",n)
  for t in sys.argv[1:]:
    e=L(t,n)-ref; print(f"{n:11}{t:7} mean {e.mean():+.2f} abs {abs(e).mean():.2f} rmse {np.sqrt((e**2).mean()):.2f} >8: {(abs(e).max(2)>8).mean()*100:.1f}%")
