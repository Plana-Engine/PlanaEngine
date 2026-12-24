import subprocess,json,os,glob
from PIL import Image
W=os.getcwd().replace("\\","/")
import sys
t=sys.argv[1]; O=f"scratch/rounds/{t}"; os.makedirs(O,exist_ok=True)
S={"sun_front":("engine://local/scenes/tmp_gap/sun_front.scene.json",92),"sun_side":("engine://local/scenes/tmp_gap/sun_side.scene.json",92),"sun_back":("engine://local/scenes/tmp_gap/sun_back.scene.json",92),"walk_day":("engine://local/scenes/tmp_gap/walk_day.scene.json",242),"walk_night":("engine://local/scenes/tmp_gap/walk_night.scene.json",242),"face":("engine://local/scenes/tmp_gap/face.scene.json",122),"indoor":("engine://scenes/lookdev_indoor.scene.json",152),"lookday":("engine://scenes/lookdev_day.scene.json",92),"looknight":("engine://scenes/lookdev_night.scene.json",92)}
if len(sys.argv)>2: S={k:S[k] for k in sys.argv[2].split(",")}
for n,(s,F) in S.items():
  P=subprocess.Popen([W+"/build/windows-release/bin/"+os.environ.get("EXE","plana_ms2.exe")+"","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",s,"--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=0
  def call(m,a={}):
    global N; N+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"ended"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N: assert "error" not in j,j; return j
  try:
    call("tuning_patch",{"domain":"render","patch":json.loads(os.environ.get("PATCH",'{"screen_reflection_quality":"High"}'))})
    call("sim_step",{"frames":F}); call("render_capture",{"output_path":"capture/atlas_tmp.png"})
    Image.open(max(glob.glob(W+"/scratch/**/atlas_tmp.png",recursive=True),key=os.path.getmtime)).convert("RGB").save(f"{O}/{n}.png"); print(n,flush=True)
  finally: P.kill()
