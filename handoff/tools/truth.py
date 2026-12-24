import json,copy
from pathlib import Path
R=Path("content/local/scenes"); (R/"tmp_truth").mkdir(exist_ok=True)
for n in("day","night"):
  s=json.load(open(R/f"tmp_gap/lookdev_{n}.scene.json",encoding="utf8")); base=next(e for e in s["entities"] if e["name"]=="Shot_Wide"); s["entities"]=[e for e in s["entities"] if not e["name"].startswith("Shot_")]
  for i,f in enumerate((120,121,240,241)):
    c=copy.deepcopy(base); c["name"]=f"Shot_R{f}"; k=c["components"]; k.pop("FreeFlyCamera",None); k["Camera"]={} if i==0 else {"is_active":False}; k["Projection"]["fov_y_deg"]=55.0; k["Transform"]={"position":[-0.55,1.65,10.5-11.5*f/600],"rotation":[-1.0,-3.0,0.0]}; s["entities"].append(c)
  json.dump(s,open(R/f"tmp_truth/lookdev_{n}.scene.json","w",encoding="utf8"))
