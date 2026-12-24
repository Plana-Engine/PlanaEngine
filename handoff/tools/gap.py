"""Scenes for the gap page: the alley of the area light branch, with two close shots and a 10 s walk."""
import json,sys,pathlib,copy
R=pathlib.Path(r"C:\PlanaEngine.worktrees\rays"); sys.path.insert(0,str(R/"scripts/content")); import fetch_city_alley as f
# position, target, fov
EXTRA={"Plaster":([-1.9,1.6,3.0],[-2.9,1.5,2.7],50.0),"Hero":([0.0,1.5,-1.95],[0.33,1.35,0.0],40.0)}
WALK=[(0.0,[-0.55,1.65,10.5]),(10.0,[-0.55,1.65,-1.0])]
out=R/"content/local/scenes/tmp_gap"; out.mkdir(parents=True,exist_ok=True)
seq=out/"walk.sequence.json"; seq.write_text(json.dumps({"schema_version":1,"tracks":[{"name":"Camera","type":"Camera","keys":[{"time_sec":t,"position":p,"rotation":[-1.0,-3.0,0.0],"fov_y_deg":55.0} for t,p in WALK]}]},indent=2),encoding="utf8")
for night in(False,True):
  s=f.build_scene(night); n="night" if night else "day"; base=next(e for e in s["entities"] if e["name"]=="Shot_Wide")
  for name,(p,t,fov) in EXTRA.items():
    c=copy.deepcopy(base); c["name"]="Shot_"+name; k=c["components"]; k["Camera"]={"is_active":False}; k.pop("FreeFlyCamera",None); k["Projection"]["fov_y_deg"]=fov; k["Transform"]={"position":p,"rotation":f.look_rotation(p,t)}
    if not night and name=="Plaster": k["Exposure"]={"ev100":12.5}
    s["entities"].append(c)
  (out/f"lookdev_{n}.scene.json").write_text(json.dumps(s,indent=1),encoding="utf8")
  w=copy.deepcopy(s); w["entities"].append({"name":"Walk","components":{"Transform":{"position":[0.0,0.0,0.0]},"SequencePlayer":{"sequence":"engine://local/scenes/tmp_gap/walk.sequence.json","play_on_start":True,"bindings":{"Camera":"Shot_Wide"}}}})
  for e in w["entities"]:
    if e["name"]=="Shot_Wide": e["components"].pop("FreeFlyCamera",None)
  (out/f"walk_{n}.scene.json").write_text(json.dumps(w,indent=1),encoding="utf8")
