"""python seqcap.py <tag> [day|night]: eight pictures of the still alley, seven frames apart, reflections High."""
import subprocess,json,os,sys,glob,numpy as np
from PIL import Image
W=os.getcwd().replace("\\","/"); t=sys.argv[1]; d=sys.argv[2] if len(sys.argv)>2 else "day"
P=subprocess.Popen([W+"/build/windows-release/bin/"+os.environ["EXE"],"--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/lookdev_{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=0
def call(m,a={}):
  global N; N+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline(); assert l,"ended"
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==N: assert "error" not in j,j; return j
try:
  call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); call("sim_step",{"frames":150}); F=[]
  for i in range(8):
    call("sim_step",{"frames":7}); call("render_capture",{"output_path":"capture/seq_tmp.png"})
    F.append(np.asarray(Image.open(max(glob.glob(W+"/scratch/**/seq_tmp.png",recursive=True),key=os.path.getmtime)).convert("RGB")))
  os.makedirs("scratch/seq",exist_ok=True); np.save(f"scratch/seq/{t}_{d}.npy",np.stack(F))
finally: P.kill()
