# move.py day|night: ghosting and grain of the reflections while the camera walks, against the same pose held still
import sys,json,subprocess,os,glob,numpy as np
from PIL import Image
F="engine/render/shaders/ScreenReflections.slang"; d=sys.argv[1]
PATHS={"walk":((-1.2,1.6,14.6),(0.0,28.0,0.0),(0,0,-0.03)),"puddle":((0.3,1.2,4.4),(-14.0,9.6,0.0),(0,0,-0.03)),"strafe":((-1.6,1.5,9.0),(-8.0,-20.0,0.0),(0.03,0,0))}
g=lambda f:np.asarray(Image.open(f).convert("RGB")).astype(float)
def find(o,q):
  if isinstance(o,dict):
    if o.get("name")==q and "uuid" in o: return o["uuid"]
    o=list(o.values())
  if isinstance(o,list):
    for v in o:
      r=find(v,q)
      if r: return r
def blocks(a,n=8): h,w=a.shape[0]//n*n,a.shape[1]//n*n; return a[:h,:w].reshape(h//n,n,w//n,n,3).mean((1,3))
def grain(a): a=a.mean(2); return np.abs(a-sum(np.roll(a,(i,j),(0,1)) for i in(-2,-1,0,1,2) for j in(-2,-1,0,1,2))/25)
IM={}
try:
  for m in ("old","impl","off"):
    open(F,"w",encoding="utf8",newline="").write(open(f"scratch/{'old' if m=='off' else m}.slang",encoding="utf8",newline="").read())
    P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana0.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/tmp_sun/{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); k=[0]
    def call(q,a):
      k[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k[0],"method":q,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline()
        if not l: raise SystemExit(open("scratch/err.log",encoding="utf8",errors="replace").read()[-1200:])
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==k[0]: assert "error" not in j,j; return j
    def shot(n): call("render_capture",{"output_path":"capture/m.png"}); a=g(max(glob.glob("**/captures/m.png",recursive=True),key=os.path.getmtime)); Image.fromarray(a.astype("u1")).save(f"scratch/move_{d}_{n}.png"); return a
    try:
      call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"Off" if m=="off" else "High","auto_exposure_enabled":False}}); cam=find(call("world_query",{}),"Shot_Wide")
      for v,(p,r,s) in PATHS.items():
        for f in range(50):
          call("entity_patch",{"uuid":cam,"components":{"Transform":{"position":[p[i]+s[i]*f for i in range(3)],"rotation":r}}}); call("sim_step",{"frames":1 if f else 30})
          if f==48: IM[m,v,"prev"]=shot(f"{v}_{m}_prev")
        IM[m,v,"move"]=shot(f"{v}_{m}_move"); call("sim_step",{"frames":60}); IM[m,v,"still"]=shot(f"{v}_{m}_still")
    finally: P.kill()
finally: open(F,"w",encoding="utf8",newline="").write(open("scratch/old.slang",encoding="utf8",newline="").read())
for v in PATHS:
  for m in ("old","impl","off"):
    a,b=IM[m,v,"move"],IM[m,v,"still"]; e=np.abs(blocks(a)-blocks(b)).mean(2)
    print(d,v,m,"moving vs held: mean %.3f p99 %.2f"%(e.mean(),np.percentile(e,99)),"grain moving %.3f held %.3f"%(grain(a).mean(),grain(b).mean()),flush=True)
