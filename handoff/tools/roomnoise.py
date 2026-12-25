# roomnoise.py <view> <names>: flicker (std over 24 still frames) and grain of the settled dark room
import sys; from PIL import Image; import numpy as np
for n in sys.argv[2:]:
  A=np.stack([np.asarray(Image.open(f"scratch/rounds/th_{sys.argv[1]}/{n}_{k:02d}.png").convert("RGB")).astype(float).mean(2) for k in range(24)]); g=A[0]; hp=g[1:-1,1:-1]-(g[:-2,1:-1]+g[2:,1:-1]+g[1:-1,:-2]+g[1:-1,2:])/4; S=A.std(0)
  print(f"{sys.argv[1]} {n:6s} mean {A.mean():.2f} flicker {S.mean():.3f} p99.9 {np.percentile(S,99.9):.2f} grain {np.abs(hp).mean():.3f}")
