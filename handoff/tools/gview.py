import sys,numpy as np
from PIL import Image
d,v,M=sys.argv[1],sys.argv[2],sys.argv[3].split(","); b=tuple(map(int,sys.argv[4].split(","))); k=float(sys.argv[5])
g=lambda m:Image.fromarray((np.clip((np.asarray(Image.open(f'scratch/glass_{d}_{v}_{m}.png')).astype(float)/255)**k,0,1)*255).astype('u1')).crop(b).resize((1000,1000*(b[3]-b[1])//(b[2]-b[0])))
I=[np.asarray(g(m)) for m in M]
while len(I)%2: I.append(I[0]*0)
Image.fromarray(np.vstack([np.hstack(I[i:i+2]) for i in range(0,len(I),2)])).save("scratch/dif.png")
