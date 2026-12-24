# fogref.py <out tag> <slices...>: the settled night alley with a thick haze per slice count
import subprocess,json,sys,os,glob
from PIL import Image
tag=sys.argv[1]
P=subprocess.Popen([os.path.abspath("build/windows-release/bin/%s.exe"%os.environ.get("EXE","plana")+""),"--render","--no-validation","--no-hot-reload","--content-root","../rays/content","--scene","engine://local/scenes/city_alley/lookdev_night.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); n=0
def call(m,a):
  global n; n+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    j=P.stdout.readline(); assert j,open("scratch/err.log",encoding="utf8",errors="replace").read()[-1500:]
    try: j=json.loads(j)
    except ValueError: continue
    if j.get("id")==n: assert "error" not in j,j; return j["result"]
try:
  r=call("world_query",{"with_components":["Fog"]}); print(json.dumps(r)[:300])
  call("tuning_patch",{"domain":"render","patch":{"auto_exposure_enabled":False,"screen_reflection_quality":"High"}})
  for thick in (0,1):
    for s in sys.argv[2:]:
      ent=[x for x in (r.get("entities") or r.get("results"))][0]
      i=ent["uuid"]
      f={"fog_froxel_slices":int(s)}
      if thick: f|={"fog_density_per_m":0.05,"fog_height_density_per_m":0.1}
      call("entity_patch",{"uuid":i,"components":{"Fog":f}}); call("sim_step",{"frames":240}); 
      ims=[]
      for k in range(4):
        call("sim_step",{"frames":4}); call("render_capture",{"path":f"capture/s.png"}); p=max(glob.glob("**/captures/s.png",recursive=True),key=os.path.getmtime); Image.open(p).convert("RGB").save(f"scratch/rounds/fog_{tag}_{thick}_{s}_{k}.png")
finally: P.kill()
