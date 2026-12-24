import sys,numpy as np
from PIL import Image
g=lambda f:(np.clip(np.load(f)*1.0,0,1)**(1/2.2)*255).astype("u1"); M=sys.argv[1].split(",")
R=[]
for v,b in(("oblique",(40,90,440,357)),("ground",(200,800,600,1067))): R.append(np.hstack([np.asarray(Image.fromarray(g(f"scratch/fly_day_{v}_{m}.npy")).crop(b).resize((800,534),0)) for m in M]))
Image.fromarray(np.vstack(R)).save("scratch/dif.png")
