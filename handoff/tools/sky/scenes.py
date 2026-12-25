# scenes.py: writes tmp_gap/sky_{before,after}_{noon,low,sunset,dusk} (open field, built-in shapes only) and sky_after_alley
import json,random,math
W="C:/PlanaEngine.worktrees/lightbase/content/local/scenes/"
SUNS={'noon':(60,14.5),'low':(12,13.3),'sunset':(1.5,10.5),'dusk':(-5,4.5)}
def shape(n,p,s,m,c): return {"name":n,"components":{"MaterialOverride":{"material_asset_path":"engine://materials/checker" if 0 else "engine://materials/grid","tint_color":c},"Mesh":{"mesh_asset_path":"engine://primitives/"+m},"Transform":{"position":p,"scale":s}}}
def field():
  r=random.Random(4); o=[shape("Ground",[0,0,0],[12000,1,12000],"plane",[.35,.36,.3,1])]
  for i in range(110):
    d=25*(200**(i/109)); a=math.radians(r.uniform(-48,48)); h=d*r.uniform(.03,.12); w=d*r.uniform(.04,.13)
    o.append(shape(f"Block_{i}",[round(d*math.sin(a),2),round(h/2,2),round(-d*math.cos(a),2)],[round(w,2),round(h,2),round(w,2)],"box",[.45,.42,.38,1]))
  o.append(shape("Ball",[-1.6,1,-6],[2,2,2],"sphere",[.6,.6,.6,1])); return o
for k,(h,ev) in SUNS.items():
  for v in('before','after'):
    c={"Transform":{"rotation":[-h,155,0]},"DirectionalLight":{"illuminance_lux":100000.0 if v=='before' else 128000.0},"Environment":{}}
    if v=='after': c["SkyAtmosphere"]={}
    cam={"name":"Cam","components":{"Camera":{"is_active":True},"Exposure":{"ev100":ev},"PostProcess":{"bloom_enabled":True,"bloom_intensity_scale":.05},"Projection":{"far_plane_m":8000.0,"fov_y_deg":55.0,"near_plane_m":.1},"Transform":{"position":[0,1.7,0],"rotation":[4,0,0]}}}
    json.dump({"schema_version":5,"scene_name":f"sky_{v}_{k}","entities":[cam,{"name":"SunAndSky","components":c}]+field()},open(W+f"tmp_gap/sky_{v}_{k}.scene.json","w"))
d=json.load(open(W+"tmp_gap/s_day_Wide.scene.json",encoding="utf8"))
for e in d["entities"]:
  c=e["components"]
  if e["name"]=="SunAndSky": c["SkyAtmosphere"]={}; c["DirectionalLight"].update(color=[1,1,1],illuminance_lux=128000.0); c["Environment"]={}
json.dump(d,open(W+"tmp_gap/sky_after_alley.scene.json","w",encoding="utf8"))
