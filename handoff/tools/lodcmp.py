from PIL import Image; import numpy as np
P=lambda n: Image.open(f"scratch/rounds/rank/sh_{n}.png").convert("RGB"); L=lambda n: np.asarray(P(n)).astype(int)
for d in("night","day"):
  o=L(f"{d}_lod0")
  for k in("base","px05","px1","px2"): D=abs(L(f"{d}_{k}")-o); print(d,k,"rmse %.2f"%np.sqrt((D**2).mean()),"share>16 %.4f"%(D.max(2)>16).mean())
r=Image.new("RGB",(1932,1638)); o=L("day_lod0")
for i,k in enumerate(("base","px1")): D=abs(L("day_"+k)-o).max(2); r.paste(Image.fromarray(np.clip(D*6,0,255).astype("uint8")).resize((960,540),2),(i*972,0))
H=D[:1080,:].reshape(18,60,32,60).mean((1,3)); y,x=np.unravel_index(H.argmax(),H.shape); print("worst",x*60,y*60)
b=(max(0,min(1600,x*60-130)),max(0,min(900,y*60-60))); b=(*b,b[0]+320,b[1]+180)
for i,k in enumerate(("day_lod0","day_px1")): r.paste(P(k).crop(b).resize((960,540),0),(i*972,546)); r.paste(P(k).crop((1370,750,1690,930)).resize((960,540),0),(i*972,1092))
r.save("scratch/rounds/rank/s.png")
