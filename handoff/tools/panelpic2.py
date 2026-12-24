import subprocess,json,glob,os,numpy as np
from PIL import Image
W="C:/PlanaEngine.worktrees/rays"; exec(open("scratch/tooncmp.py").read().split("def shot")[0].split("def find")[1].join(["def find",""]) if 0 else "def find"+open("scratch/tooncmp.py").read().split("def find")[1].split("def shot")[0])
V={"board":None}
P=subprocess.Popen([f"{W}/build/windows-release/bin/plana_all.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/tmp_rect3/color.scene.json","--width","1600","--height","900","--frames","0","--mcp"],cwd=W,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); k=0
def call(m,a):
  global k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline(); assert l,"closed"
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==k: assert "error" not in j,j; return j
try:
  call("tuning_patch",{"domain":"render","patch":{"auto_exposure_enabled":False}})
  for v,_ in V.items():
    I=[]
    for on in (False,True):
      print(json.dumps(call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High","ray_traced_shadows":on}}))[:160]) 
      call("sim_step",{"frames":90}); call("render_capture",{"output_path":f"capture/pp_{v}_{int(on)}.png"})
      I.append(Image.open(max(glob.glob(f"{W}/**/pp_{v}_{int(on)}.png",recursive=True),key=os.path.getmtime)).convert("RGB"))
    a,b=[np.asarray(i).astype(float) for i in I]; print(v,np.abs(a-b).mean())
    I[0].save(f"scratch/pp_{v}_0.png"); I[1].save(f"scratch/pp_{v}_1.png")
finally: P.kill()
o=Image.new("RGB",(1600,450))
for y,v in enumerate(V):
  for x in (0,1): o.paste(Image.open(f"scratch/pp_{v}_{x}.png").resize((800,450)),(x*800,y*450))
o.save("scratch/pp.png")
