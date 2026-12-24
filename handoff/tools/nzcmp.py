# nzcmp.py <tag>.. : flicker (std over 4 frames) and local grain of the dark room, plus zoomed crops
import sys; from PIL import Image; import numpy as np
T=sys.argv[1:]; r=Image.new("RGB",(966*len(T),543*2))
for i,t in enumerate(T):
  I=[Image.open(f"scratch/rounds/r35/nz_{t}_{n}.png").convert("RGB") for n in(240,241,242,243)]; A=np.stack([np.asarray(x).astype(float).mean(2) for x in I])
  g=A[0]; hp=g[1:-1,1:-1]-(g[:-2,1:-1]+g[2:,1:-1]+g[1:-1,:-2]+g[1:-1,2:])/4
  print(t,"flicker mean %.3f p99.9 %.2f"%(A.std(0).mean(),np.percentile(A.std(0),99.9)),"grain %.3f p99.9 %.2f"%(np.abs(hp).mean(),np.percentile(np.abs(hp),99.9)))
  r.paste(I[0].crop((300,100,780,370)).resize((960,540),0),(i*966,0)); r.paste(I[0].resize((960,540),3),(i*966,543))
r.save("scratch/rounds/rank/s.png")
