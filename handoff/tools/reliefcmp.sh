for a in "off 0.5" "on $1"; do python scratch/reliefcmp.py $a 2>&1 | grep -v "cook\|Cook" | tail -6; done
python - $1 <<'P'
import sys
from PIL import Image; import numpy as np
o="on"+str(float(sys.argv[1]))
for d in("day","night"):
  for v in("wall","walk","near"): print(d,v,*["%.2f"%np.asarray(Image.open(f"scratch/glass_{d}_{v}_{m}.png")).mean() for m in("off0.5",o)])
r=Image.new("RGB",(1932,2190))
for i,(d,v) in enumerate((("day","wall"),("day","near"),("day","walk"),("night","near"))):
  for j,m in enumerate(("off0.5",o)): r.paste(Image.open(f"scratch/glass_{d}_{v}_{m}.png").convert("RGB").resize((960,540),1),(j*972,i*550))
r.save("scratch/rounds/rank/s.png")
P
