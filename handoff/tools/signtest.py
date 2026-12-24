import sys; sys.path.insert(0,"../city-alley/scratch"); from worm import cap; from PIL import Image; import numpy as np
for k,p,s in(("s_night","night","tmp_gapref"),("s_daynight","day,night","tmp_gapref"),("s_nightday","night,day","tmp_gapref")):
  cap(k,{},preset=p,scene=s,shots="r480")
  a=np.asarray(Image.open(f"scratch/lookdev/worm_{k}/night_r480.png").convert("RGB")).astype(float); print(k,"wall by the sign",a[200:320,1780:1900].mean((0,1)).round(1))
