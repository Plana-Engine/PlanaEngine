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
def shot(n,D=None,X="plana_all.exe"):
  D=D or W
  P=subprocess.Popen([f"{D}/build/windows-release/bin/{X}","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/city_alley/lookdev_night.scene.json","--width","1280","--height","720","--frames","0","--mcp"],cwd=D,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); k=0
  def call(m,a):
    nonlocal k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"closed"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==k: assert "error" not in j,j; return j
  try:
    cam=find(call("world_query",{}),"Shot_Wide"); call("entity_patch",{"uuid":cam,"components":{"Transform":{"position":[-0.55,1.35,-2.1],"rotation":[-5.797,-157.9638,0.0]},"Projection":{"fov_y_deg":38.0}}}); call("sim_step",{"frames":90}); call("render_capture",{"output_path":f"capture/tc_{n}.png"})
    return np.asarray(Image.open(max(glob.glob(f"{D}/**/tc_{n}.png",recursive=True),key=os.path.getmtime)).convert("RGB")).astype(float)
  finally: P.kill()
a=shot("new"); b=shot("proto","C:/PlanaEngine.worktrees/reflections","plana_color.exe")
c=np.s_[290:560,540:695]; D=np.abs(a-b); print("whole",D.mean(),"clothes",D[c].mean(),D[c].max(),"brightness",a[c].mean((0,1)),b[c].mean((0,1)))
Image.fromarray(np.vstack([np.hstack([a[c],b[c],np.clip(D[c]*8,0,255)])]).astype(np.uint8)).resize((1395,810)).save("scratch/toonproto.png")
