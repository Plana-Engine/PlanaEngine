import subprocess,json,glob,os,numpy as np,re
from PIL import Image
W="C:/PlanaEngine.worktrees/rays"; src=open("scratch/allq.py",encoding="utf8").read()
def find(o,q):
  if isinstance(o,dict):
    if o.get("name")==q and "uuid" in o: return o["uuid"]
    o=list(o.values())
  if isinstance(o,str):
    try: return find(json.loads(o),q) if o[:1] in "[{" else None
    except ValueError: return None
  if isinstance(o,list):
    for x in o:
      r=find(x,q)
      if r: return r
def shot(n):
  P=subprocess.Popen([f"{W}/build/windows-release/bin/plana_all.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/city_alley/lookdev_night.scene.json","--width","1280","--height","720","--frames","0","--mcp"],cwd=W,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); k=0
  def call(m,a):
    nonlocal k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"closed"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==k: assert "error" not in j,j; return j
  try:
    cam=find(call("world_query",{}),"Shot_Wide"); call("entity_patch",{"uuid":cam,"components":{"Transform":{"position":[-0.55,1.35,-2.1],"rotation":[-5.797,-157.9638,0.0]},"Projection":{"fov_y_deg":38.0}}}); call("sim_step",{"frames":90}); call("render_capture",{"output_path":f"capture/tc_{n}.png"})
    return np.asarray(Image.open(max(glob.glob(f"{W}/**/tc_{n}.png",recursive=True),key=os.path.getmtime)).convert("RGB")).astype(float)
  finally: P.kill()
p="engine/render/shaders/ToonShading.slang"; new=open(p,"rb").read(); old=subprocess.run(["git","show","HEAD~1:"+p],capture_output=True).stdout
b=shot("new")
try: open(p,"wb").write(old); a=shot("old")
finally: open(p,"wb").write(new)
D=np.abs(a-b); print("mean",D.mean(),"max",D.max(),"pixels over 3:",(D.max(2)>3).sum())
Image.fromarray(np.vstack([np.hstack([a,b])]).astype(np.uint8)).save("scratch/tooncmp.png")
