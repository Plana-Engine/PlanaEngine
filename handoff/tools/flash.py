# flash.py <scene:name>.. : 16 px blocks that jump out of the still picture for a moment
import sys; from PIL import Image; import numpy as np
for t in sys.argv[1:]:
  s,n=t.split(':'); a=np.stack([np.asarray(Image.open(f'scratch/rounds/th_{s}/{n}_{k:02d}.png').convert('L').resize((120,68),Image.BOX)).astype(float) for k in range(24)]); r=a.max(0)-np.median(a,0); i=np.argsort(-r.ravel())[:4]
  print(f'{n:10s}',[(int(j%120)*16,int(j//120)*16,round(float(r.ravel()[j]),1),'frame',int(a[:,j//120,j%120].argmax())) for j in i])
