# shots.py tag scene-dir [views]: every view of the alley, day and night, reflections High
import subprocess,json,glob,os,sys
from PIL import Image
W=os.getcwd().replace("\\","/"); tag,sd=sys.argv[1:3]; EXE=os.environ.get("EXE","plana_all.exe")
VIEWS=sys.argv[3].split(",") if len(sys.argv)>3 else ["Wide","Behind","Medium","Wall","Ground","Plaster","Hero"]
exec("def find"+open("scratch/tooncmp.py").read().split("def find")[1].split("def shot")[0])
os.makedirs(f"scratch/shots/{tag}",exist_ok=True)
for d in os.environ.get("TIMES","day,night").split(","):
  P=subprocess.Popen([f"{W}/build/windows-release/bin/{EXE}","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/{sd}/lookdev_{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],cwd=W,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open(f"scratch/shots/{tag}/{d}.log","w"),text=True,encoding="utf8"); k=0
  def call(m,a):
    global k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"closed"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==k: assert "error" not in j,j; return j
  try:
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); q=call("world_query",{}); ids={v:find(q,"Shot_"+v) for v in ["Wide","Behind","Medium","Wall","Ground","Plaster","Hero"]}
    for v in VIEWS:
      for n,u in ids.items():
        if u: call("entity_patch",{"uuid":u,"components":{"Camera":{"is_active":n==v}}})
      call("sim_step",{"frames":int(os.environ.get("WARM","150"))}); call("render_capture",{"output_path":"capture/shot_tmp.png"})
      f=max(glob.glob(f"{W}/scratch/**/shot_tmp.png",recursive=True),key=os.path.getmtime); Image.open(f).convert("RGB").save(f"scratch/shots/{tag}/{d}_{v}.png")
  finally: P.kill()
