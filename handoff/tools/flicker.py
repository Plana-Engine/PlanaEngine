import subprocess,json,os,glob
from PIL import Image
W=os.getcwd().replace("\\","/")
import sys
t=sys.argv[1]; O=f"scratch/rounds/{t}"; os.makedirs(O,exist_ok=True)
S={"walk_day":("engine://local/scenes/tmp_gap/walk_day.scene.json",242),"walk_night":("engine://local/scenes/tmp_gap/walk_night.scene.json",242),"face":("engine://local/scenes/tmp_gap/face.scene.json",122),"indoor":("engine://scenes/lookdev_indoor.scene.json",152),"lookday":("engine://scenes/lookdev_day.scene.json",92),"looknight":("engine://scenes/lookdev_night.scene.json",92)}
if len(sys.argv)>2: S={k:S[k] for k in sys.argv[2].split(",")}
for n,(s,F) in S.items():
  P=subprocess.Popen([W+"/build/windows-release/bin/plana_kn.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",s,"--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=0
  def call(m,a={}):
    global N; N+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"ended"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N: assert "error" not in j,j; return j
  try:
    call("tuning_patch",{"domain":"render","patch":json.loads(os.environ.get("PATCH",'{"screen_reflection_quality":"High"}'))})
    call("sim_step",{"frames":F-20})
    for k in range(24):
      call("sim_step",{"frames":1}); call("render_capture",{"output_path":f"capture/fl_{k:02d}.png"})
      Image.open(max(glob.glob(W+f"/scratch/**/fl_{k:02d}.png",recursive=True),key=os.path.getmtime)).convert("RGB").save(f"{O}/{n}_{k:02d}.png")
  finally: P.kill()

import numpy as np
from PIL import ImageFilter
for n in S:
  A=np.stack([np.asarray(Image.open(f"{O}/{n}_{k:02d}.png").convert("L")).astype(np.float32) for k in range(24)])
  D=np.abs(A[:-2]-2*A[1:-1]+A[2:])
  # flicker: a pixel jumps out and back; smooth passing edges have a first difference as well
  B=np.minimum(np.abs(A[1:-1]-A[:-2]),np.abs(A[1:-1]-A[2:]))*((A[1:-1]-A[:-2])*(A[1:-1]-A[2:])>0)
  M=B.mean(0); print(n,"mean flicker",round(float(M.mean()),4),"share >3:",round(float((M>3).mean()*100),3),"%")
  Image.fromarray(np.clip(M*25,0,255).astype(np.uint8)).save(f"{O}/{n}_flicker.png")
