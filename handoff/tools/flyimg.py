import sys,numpy as np
from PIL import Image
g=lambda f:(np.clip(np.load(f)*2.5,0,1)**(1/2.2)*255).astype("u1"); D,M=sys.argv[1],sys.argv[2].split(",")
I=[np.asarray(Image.fromarray(g(f"scratch/fly_{D}_oblique_{m}.npy")).crop((40,90,440,357)).resize((800,534),0)) for m in M]
while len(I)%3: I.append(I[0]*0)
Image.fromarray(np.vstack([np.hstack(I[i:i+3]) for i in range(0,len(I),3)])).save("scratch/dif.png")
