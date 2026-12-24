import subprocess,sys,os
from PIL import Image
import numpy as np
F="C:/PlanaEngine.worktrees/rays/engine/render/shaders/IblBake.slang"; s0=open(F,encoding="utf8",newline="").read()
a=s0.index("            float G = GeometrySmithIbl(N, V, L, Roughness);"); b=s0.index("            float Fc = pow",a)
s1=s0[:a]+'''            float A = max(Roughness, 0.02) * max(Roughness, 0.02); float A2 = A * A;
            float GVisibility = 2.0 * NdotL * NdotV / (NdotL * sqrt(NdotV * NdotV * (1.0 - A2) + A2) + NdotV * sqrt(NdotL * NdotL * (1.0 - A2) + A2)) * VdotH / max(NdotH * NdotV, 1e-5);
'''+s0[b:]
def cap(root,lab,extra):
  r=subprocess.run([sys.executable,"scripts/capture/lookdev_capture.py","--exe","C:/PlanaEngine.worktrees/rays/build/windows-release/bin/plana.exe","--label",lab,"--settle","120","--width","1280","--height","720",*extra],capture_output=True,text=True,stdin=subprocess.DEVNULL,cwd=root); print(lab,(r.stdout+r.stderr).strip()[-250:],flush=True)
C="C:/PlanaEngine.worktrees/city-alley"; Rr="C:/PlanaEngine.worktrees/rays"
try:
  for t,s in(("old",s0),("new",s1)):
    open(F,"w",encoding="utf8",newline="").write(s)
    cap(C,"lut_"+t,["--presets","day,night","--shots","wide,behind,medium","--scene-dir","engine://local/scenes/city_alley"])
    cap(Rr,"lut_"+t,[])
finally: open(F,"w",encoding="utf8",newline="").write(s0)
for root in(C,Rr):
  d=root+"/scratch/lookdev/lut_"
  for f in sorted(os.listdir(d+"old")):
    if f.endswith(".png"):
      x,y=[np.asarray(Image.open(d+t+"/"+f).convert("RGB")).astype(float) for t in("old","new")]; e=abs(x-y).max(2); print(f,"mean diff %.2f/255  px>4: %.1f%%  max %d  mean brightness %.1f->%.1f"%(e.mean(),100*(e>4).mean(),e.max(),x.mean(),y.mean()))
