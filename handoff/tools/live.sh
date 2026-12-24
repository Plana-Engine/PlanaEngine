# live.sh tag scene frames keep: the mean and spread of the last frames of a plain run (plana_hi.exe, reflections High)
rm -rf scratch/lv; build/windows-release/bin/plana_hi.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/$2.scene.json --width 1920 --height 1080 --frames $3 --write-movie scratch/lv >/dev/null 2>&1
python - $1 $2 $4 <<'P'
import sys,glob,os,numpy as np
from PIL import Image
t,s,k=sys.argv[1:]; os.makedirs("scratch/live",exist_ok=True); F=sorted(glob.glob("scratch/lv/*.png"))[-int(k):]; print(t,len(F))
a=np.stack([np.asarray(Image.open(f).convert("RGB")) for f in F]).astype(np.float32)
np.savez(f"scratch/live/{t}_{s}.npz",mean=a.mean(0),std=a.std(0),last=a[-1])
P
rm -rf scratch/lv
