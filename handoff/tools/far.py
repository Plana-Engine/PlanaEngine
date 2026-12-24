import json,subprocess,os
from PIL import Image
import numpy as np
sc={"entities":[],"version":None}
src=json.load(open("content/local/scenes/tmp_sun/day.scene.json",encoding="utf8"))
E=[e for e in src["entities"] if "DirectionalLight" in e["components"] or "Environment" in e["components"]]
cam=next(e for e in src["entities"] if "Camera" in e["components"])
E=[json.loads(json.dumps(e)) for e in E]
for e in E:
  if "DirectionalLight" in e["components"]: e["components"]["Transform"]["rotation"]=[-12.0,60.0,0.0]; e.pop("parent",None)
cam=json.loads(json.dumps(cam)); cam["components"]["Transform"]={"position":[0,3,0],"rotation":[-4,0,0]}; cam["components"]["Camera"]={"is_active":True}; cam["components"].pop("CameraSequence",None)
E.append(cam)
box=lambda i,p,s:{"uuid":f"00000000-0000-4000-8000-{i:012d}","name":f"B{i}","components":{"Transform":{"position":p,"scale":s},"Mesh":{"mesh_asset_path":"engine://primitives/box"}}}
E.append(box(1,[0,-0.5,0],[3000,1,3000]))
for i,z in enumerate((15,50,120,300,700)): E.append(box(i+2,[-z*.1,z*.05,-z],[z*.04,z*.1,z*.04]))
src["entities"]=E; json.dump(src,open("content/local/scenes/tmp_sun/far.scene.json","w"),indent=1)
O=[]
P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene","engine://local/scenes/tmp_sun/far.scene.json","--width","1280","--height","720","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); n=0
def call(m,a):
  global n; n+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline()
    if not l: raise SystemExit(open("scratch/err.log",encoding="utf8",errors="replace").read()[-900:])
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==n: return j
try:
  for rt in(False,True):
    call("tuning_patch",{"domain":"render","patch":{"ray_traced_sun_shadows":rt}}); call("sim_step",{"frames":100}); call("render_capture",{"output_path":"capture/s.png"}); O.append(np.asarray(Image.open("scratch/captures/s.png").convert("RGB")))
finally: P.kill()
Image.fromarray(np.vstack(O)).save("scratch/dif.png")
