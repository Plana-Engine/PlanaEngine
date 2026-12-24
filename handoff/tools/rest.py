import subprocess,json,glob,os,sys,numpy as np
from PIL import Image
W=os.getcwd().replace("\\","/"); exec("def find"+open("scratch/tooncmp.py").read().split("def find")[1].split("def shot")[0]); os.makedirs("scratch/shots/rest",exist_ok=True)
class E:
  def __init__(s,sc):
    s.P=subprocess.Popen([f"{W}/build/windows-release/bin/plana_all.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/{sc}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],cwd=W,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); s.k=0
    s.T(screen_reflection_quality="High",auto_exposure_enabled=False)
  def c(s,m,**a):
    s.k+=1; s.P.stdin.write(json.dumps({"jsonrpc":"2.0","id":s.k,"method":m,"params":a})+"\n"); s.P.stdin.flush()
    while True:
      l=s.P.stdout.readline(); assert l,"closed"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==s.k: assert "error" not in j,j; return j
  def T(s,**p): s.c("tuning_patch",domain="render",patch=p)
  def shot(s,n,w):
    if w: s.c("sim_step",frames=w)
    s.c("render_capture",output_path="capture/rest.png"); im=Image.open(max(glob.glob(f"{W}/scratch/**/rest.png",recursive=True),key=os.path.getmtime)).convert("RGB"); im.save(f"scratch/shots/rest/{n}.png"); return np.asarray(im).astype(float)@[.2126,.7152,.0722]
  def cam(s,v,vs):
    q=s.c("world_query")
    for x in vs: s.c("entity_patch",uuid=find(q,"Shot_"+x),components={"Camera":{"is_active":x==v}})
def lap(a): return np.abs(4*a[1:-1,1:-1]-a[:-2,1:-1]-a[2:,1:-1]-a[1:-1,:-2]-a[1:-1,2:]).mean()
def med(r,n):
  p=np.pad(r,n//2,mode='edge'); return np.median(np.lib.stride_tricks.sliding_window_view(p,(n,n)),axis=(2,3))
def broad(r):
  h,w=r.shape; b=r[:h//48*48,:w//48*48].reshape(h//48,48,w//48,48).mean((1,3)); return b.std()/b.mean()*100
for d in("day","night"):
  S="scratch/shots/now/"; L=lambda n:np.asarray(Image.open(f"{S}{d}_{n}.png").convert("RGB")).astype(float)@[.2126,.7152,.0722]
  g=L("Ground")[820:1080,0:900]; m=med(g,7); print(d,"ground pixels > 2x surroundings %.2f%%"%((g>2*m+3).mean()*100)); print(d,"plaster broad variation %.1f%%"%broad(L("Plaster")[0:760,100:1800]),"brick %.1f%%"%broad(L("Medium")[260:700,0:300]))
  if d=="day": print("far wall broad %.1f%%"%broad(L("Wide")[425:445,850:1030][:, :]) if 0 else "")
  e=E(f"tmp_gap/walk_{d}"); mv={}
  try:
    done=0
    for f in(120,240,360,480): mv[f]=e.shot(f"walk_{d}_{f}",f-done); done=f
  finally: e.P.kill()
  e=E(f"tmp_gapref/lookdev_{d}"); R=[f"R{f}" for f in mv]
  try:
    for f in mv: e.cam(f"R{f}",R); s=e.shot(f"still_{d}_{f}",150); print(d,f,"detail while walking %.0f%% of still"%(100*lap(mv[f])/lap(s)),flush=True)
  finally: e.P.kill()
e=E("tmp_gap/lookdev_night")
try:
  V=["Wide","Wall"]; e.cam("Wall",V); e.shot("wall_a",150)
  r=e.c("tuning_patch",domain="render",patch={}); v=r["result"]["values"]; print({k:v[k] for k in v if "local_shadow" in k})
finally: e.P.kill()
