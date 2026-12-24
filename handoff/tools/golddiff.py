import pathlib,sys,numpy as np
from PIL import Image
G={g.stem:g for g in pathlib.Path("tests").rglob("*.png")}
for n,g in sorted(G.items()):
  y=np.asarray(Image.open(g).convert("RGB")).astype(int); o=[]
  for h in sys.argv[1:]:
    p=next((q for q in (pathlib.Path("scratch/g")/h).glob("*.png") if q.stem in(n,"golden_"+n)),None); d=np.abs(np.asarray(Image.open(p).convert("RGB")).astype(int)-y).max(-1); o.append(f"mean {d.mean():6.3f} max {d.max():3d} >8 {(d>8).mean()*100:5.2f}%")
  print(f"{n:36s}"," | ".join(o))
