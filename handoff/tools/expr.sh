cd /c/PlanaEngine.worktrees/rays; python - <<'P'
import json
c=json.load(open("content/prefabs/lookdev_day/character.prefab.json"))["entities"][0]; c["components"]["Expression"]={"auto_blink_enabled":False,"happy_weight":1.0,"aa_weight":0.8}
for d in(3,6,10):
  s=json.load(open("content/scenes/lookdev_day.scene.json",encoding="utf8")); s["entities"]=[e for e in s["entities"] if e["name"]!="Character"]+[c]
  for e in s["entities"]:
   if e["name"].startswith("Shot_"): e["components"]["Transform"]={"position":[0.0,1.38,-d],"rotation":[0.0,180.0,0.0]}
  json.dump(s,open(f"scratch/scenes/expr_{d}.scene.json","w"),indent=1)
P
R=scratch/rounds/r34; for d in 3 6 10; do for e in g lod; do timeout 60 build/windows-release/bin/plana_$e.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene $(cygpath -w $PWD/scratch/scenes/expr_$d.scene.json) --width 1920 --height 1080 --frames 120 --capture $(cygpath -w $PWD/$R/x${d}_$e.png) >scratch/err.log 2>&1 || tail -3 scratch/err.log; done; done
python - <<'P'
from PIL import Image; import numpy as np
r=Image.new("RGB",(1932,1638))
for j,d in enumerate((3,6,10)):
  A,B=(Image.open(f"scratch/rounds/r34/x{d}_{e}.png").convert("RGB") for e in("g","lod")); D=abs(np.asarray(A).astype(int)-np.asarray(B)).max(2); print(d,"share>16 %.5f"%(D>16).mean())
  w=int(990/d); c=(960,540); b=(c[0]-w,c[1]-int(w*.5625),c[0]+w,c[1]+int(w*.5625))
  for i,x in enumerate((A,B)): r.paste(x.crop(b).resize((960,540),0),(i*972,j*546))
r.save("scratch/rounds/rank/s.png")
P
