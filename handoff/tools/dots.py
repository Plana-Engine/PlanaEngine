import sys; sys.path.insert(0,"scratch"); import numpy as np
from PIL import Image
src=open("scratch/glass.py").read(); 
src=src.replace('{"screen_reflection_quality":"High"}','TW').replace('V={"window"','V0={"window"').replace('def run(mode,d):','V={"oblique":V0["oblique"]}\ndef run(mode,d):')
exec(src.split('if __name__')[0]); out=[]
try:
  for n,TW in(("all",{"screen_reflection_quality":"High"}),("nosun",{"screen_reflection_quality":"High","ray_traced_sun_shadows":False}),("norefl",{"screen_reflection_quality":"Off"}),("low",{"screen_reflection_quality":"Low"})):
    run("now","night"); a=Image.open("scratch/glass_night_oblique_now.png").crop((40,90,340,290)); g=np.asarray(a.convert("L")).astype(float)
    m=(np.roll(g,1,0)+np.roll(g,-1,0)+np.roll(g,1,1)+np.roll(g,-1,1))/4; print(n,"dots",int(((g-m)[2:-2,2:-2]>14).sum())); out.append(np.asarray(a.resize((600,400),0)))
finally: open(F,"w",encoding="utf8",newline="").write(K)
Image.fromarray(np.vstack([np.hstack(out[:2]),np.hstack(out[2:])])).save("scratch/dif.png")
