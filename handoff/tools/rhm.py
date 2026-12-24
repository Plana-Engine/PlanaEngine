from PIL import Image
import numpy as np,sys
r=np.load("scratch/rh/ref_Floor.npy"); lp=lambda x:sum(np.roll(x,(i,j),(0,1)) for i in range(-2,3) for j in range(-2,3))/25
N=sys.argv[1:]; o=Image.new("RGB",(1920,540*((len(N)+1)//2)))
for i,n in enumerate(N):
  a=np.load(f"scratch/rh/{n}_Floor.npy"); d=a-r; print(f"{n:9s}","mean %.4f"%a.mean(),"err %.2f%%"%(100*abs(lp(a)-lp(r)).mean()/r.mean()),"noise %.2f%%"%(100*(d-lp(d)).std()/r.mean()))
  o.paste(Image.open(f"scratch/rh/{n}_Floor.png").resize((960,540),3),(i%2*960,i//2*540))
o.save("scratch/rect.png")
