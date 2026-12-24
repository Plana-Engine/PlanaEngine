import subprocess,os,shutil,numpy as np
from PIL import Image
W=os.getcwd().replace("\\","/")
import sys
for n in sys.argv[1:]:
  D=f"scratch/walkn_{n}"; shutil.rmtree(D,ignore_errors=True)
  r=subprocess.run([f"{W}/build/windows-release/bin/plana_{n}.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/tmp_gap/walk_night.scene.json","--width","1920","--height","1080","--frames","242","--write-movie",D],cwd=W,capture_output=True,text=True,encoding="utf8"); print(n,r.returncode,len(os.listdir(D)),flush=True)
  for f in os.listdir(D):
    if int(f[6:12]) not in list(range(119,122))+list(range(232,242)): os.remove(f"{D}/{f}")
