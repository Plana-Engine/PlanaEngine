import sys,numpy as np
from PIL import Image
g=lambda n,c,k:np.asarray(Image.open(f"scratch/segp/{n}/{c}/frame_{k:06d}.png").convert("RGB")).astype(np.float32).mean(2)
bx=lambda x:sum(np.roll(x,(i,j),(0,1)) for i in range(-3,4) for j in range(-3,4))/49
names=sys.argv[1:]
for c in __import__("os").environ.get("SEGS","day0,day1,day2,night0,night1,night2").split(","):
  T=[g("m32",c,k) for k in range(48,60)]; H=[g("hard",c,k) for k in range(48,60)]
  m=np.mean([np.abs(bx(a-b)) for a,b in zip(T,H)],0)>2   # where soft shadows change the picture
  own=np.mean([np.abs(b-a)[m].mean() for a,b in zip(T,T[1:])])
  o=[f"{c:7s} area {100*m.mean():4.1f}%  32 rays' own change {own:.2f}"]
  for n in names:
    D=[g(n,c,k)-t for k,t in zip(range(48,60),T)]; o.append(f"{n}: flicker {np.mean([np.abs(b-a)[m].mean() for a,b in zip(D,D[1:])]):.2f} (p99 {np.percentile(np.abs(D[-1]-D[-2])[m],99):.1f})")
  print(" | ".join(o))
