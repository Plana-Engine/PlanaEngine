import subprocess,os,sys,shutil,json,numpy as np
from PIL import Image
W=os.getcwd().replace("\\","/"); L=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(float).mean(2); lap=lambda x:np.abs(4*x[1:-1,1:-1]-x[:-2,1:-1]-x[2:,1:-1]-x[1:-1,:-2]-x[1:-1,2:]).mean()
for d in("day","night"):
  shutil.rmtree(f"scratch/walk_{d}",ignore_errors=True); r=subprocess.run([f"{W}/build/windows-release/bin/plana_all.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/walk_{d}.scene.json","--width","1920","--height","1080","--frames","482",*sys.argv[1:],"--write-movie",f"scratch/walk_{d}"],cwd=W,capture_output=True,text=True,encoding="utf8"); fs=sorted(os.listdir(f"scratch/walk_{d}")) if os.path.isdir(f"scratch/walk_{d}") else []; print(d,r.returncode,len(fs),r.stderr[-200:] if not fs else fs[-1])
  for f in(120,240,360,480):
    p=f"scratch/walk_{d}/frame_{f:06d}.png"
    if os.path.exists(p): a,b=L(p),L(f"scratch/shots/rest/still_{d}_{f}.png"); print(d,f,"diff %.2f sharp %.2f"%(np.abs(a-b).mean(),lap(a)/lap(b)))
