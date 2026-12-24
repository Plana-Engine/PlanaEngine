cd /c/PlanaEngine.worktrees/rays
cmd //c "start /belownormal /b /wait powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-release -SkipTests" > scratch/b.log 2>&1
if grep -E "error C|error LNK|build stopped" scratch/b.log; then exit 1; fi
cp build/windows-release/bin/plana.exe build/windows-release/bin/plana_ms2.exe
bash scratch/kit.sh ms2 plana_ms2 & bash scratch/mvcap.sh sbday plana_ms2 & wait
bash scratch/mvcap.sh sbnight plana_ms2 walk_night
python -B scratch/flickm.py mv_sbday walk_day | head -1; python -B scratch/flickm.py mv_sbnight walk_night | head -1
python -B scratch/detail.py scratch/rounds/mv/lock3.png scratch/rounds/mv/sbday.png scratch/rounds/mv/nlock3.png scratch/rounds/mv/sbnight.png
python - <<'P'
from PIL import Image
import numpy as np
for k in("kn","mp","ms2"):
  a=np.asarray(Image.open(f"scratch/shots/kit_{k}.png").convert("RGB")).astype(float)
  print(k,*["/".join("%.1f"%c for c in a[y0:y1,x0:x1].mean((0,1))) for x0,y0,x1,y1 in((360,280,460,310),(353,385,365,398),(355,190,400,230),(20,220,120,300))])
P
build/windows-release/bin/plana_tests.exe "[antialiasing],[shadow],[lights],[shader],[guardrails]" 2>&1 | tail -30
