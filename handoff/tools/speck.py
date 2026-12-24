import subprocess,json,glob,os,sys,numpy as np
from PIL import Image
def median_filter(r,n):
  p=np.pad(r,n//2,mode='edge'); return np.median(np.lib.stride_tricks.sliding_window_view(p,(n,n)),axis=(2,3))
W=os.getcwd().replace("\\","/"); sd="tmp_gap"
exec("def find"+open("scratch/tooncmp.py").read().split("def find")[1].split("def shot")[0])
S=json.load(open(f"content/local/scenes/{sd}/lookdev_night.scene.json",encoding="utf8"))
L=[(e["name"],k) for e in S["entities"] for k in e["components"] if k.endswith("Light")]; print(L)
P=subprocess.Popen([f"{W}/build/windows-release/bin/plana_all.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/{sd}/lookdev_night.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],cwd=W,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); k=0
def call(m,a):
  global k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline(); assert l,"closed"
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==k: assert "error" not in j,j; return j
def shot(n,w=70):
  call("sim_step",{"frames":w}); call("render_capture",{"output_path":"capture/speck.png"})
  im=Image.open(max(glob.glob(f"{W}/scratch/**/speck.png",recursive=True),key=os.path.getmtime)).convert("RGB"); os.makedirs("scratch/shots/speck",exist_ok=True); im.save(f"scratch/shots/speck/{n}.png")
  a=np.asarray(im).astype(float)@[.2126,.7152,.0722]; r=a[30:240,840:922]; m=median_filter(r,7); print("%-34s specks %.2f%%  mean %.1f"%(n,(r>m*1.6+8).mean()*100,r.mean()),flush=True)
T=lambda **p: call("tuning_patch",{"domain":"render","patch":p})
try:
  T(screen_reflection_quality="High",auto_exposure_enabled=False); q=call("world_query",{})
  for v in ["Wide","Hero"]: call("entity_patch",{"uuid":find(q,"Shot_"+v),"components":{"Camera":{"is_active":v=="Hero"}}})
  shot("base",150)
  T(screen_reflection_quality="Off"); shot("no reflections"); T(screen_reflection_quality="High")
  T(ray_traced_shadows=False); shot("shadow maps"); T(ray_traced_shadows=True)
  for n,c in L:
    u=find(q,n)
    if not u: print("no",n); continue
    try: call("entity_patch",{"uuid":u,"components":{c:{"enabled":False}}})
    except AssertionError as e: print(n,str(e)[:120]); continue
    shot("off "+n); call("entity_patch",{"uuid":u,"components":{c:{"enabled":True}}})
finally: P.kill()
