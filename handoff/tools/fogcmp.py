# fogcmp.py <names>: glow under the lamp of the night walk: worst and mean flicker (second difference of 16-pixel blocks)
import sys; from PIL import Image; import numpy as np
for n in sys.argv[1:]:
  F=[Image.open(f'scratch/rounds/th_night/{n}_{k:02d}.png').convert('RGB') for k in range(24)]; a=np.stack([np.asarray(f.convert('L').resize((120,68),Image.BOX)).astype(float) for f in F]); d=np.abs(a[2:]-2*a[1:-1]+a[:-2]).mean(0)
  g=d[16:19,47:53]; far=d[14:27,46:60]; print(f'{n:10s} lamp worst {g.max():5.1f} mean {g.mean():5.2f}  glow {far.mean():.2f}  picture {d.mean():.3f}  brightness {np.mean([np.asarray(f).mean() for f in F[::6]]):.3f}')
