import sys,glob,numpy as np
from PIL import Image
L=lambda n:Image.open(f"scratch/rounds/mv/{n}.png").convert("RGB")
def fl(tag,scene,b):
  F=[np.asarray(Image.open(p).convert("L")).astype(np.float32)[b[1]:b[3],b[0]:b[2]] for p in sorted(glob.glob(f"scratch/rounds/mv_{tag}/{scene}_*.png"))]
  D=np.mean([np.abs(F[i-1]-2*F[i]+F[i+1]) for i in range(1,len(F)-1)],0); return D.mean(),np.percentile(D,99.5)
t=sys.argv[1]; R=np.asarray(L("ref")).astype(int)[680:890,790:1200]
for n in("c_day",t): d=np.abs(np.asarray(L(n)).astype(int)[680:890,790:1200]-R).max(-1); print(n,"vs no history: mean %.2f >15: %d"%(d.mean(),(d>15).sum()),"flicker %.2f %.2f"%fl(n,"walk_day",(790,680,1200,890)))
for n in("c_night",t+"n"): print(n,"flicker %.3f %.2f"%fl(n,"walk_night",(820,680,1240,890)))
o=Image.new("RGB",(1700,850))
for i,n in enumerate(("c_night",t+"n")): o.paste(L(n).crop((820,680,1240,890)).resize((840,420)),(i*850,0))
for i,n in enumerate(("c_day",t,"ref")): o.paste(L(n).crop((800,760,970,890)).resize((560,420),Image.NEAREST),(i*566,425))
o.save(f"scratch/rounds/rim_{t}.png")
