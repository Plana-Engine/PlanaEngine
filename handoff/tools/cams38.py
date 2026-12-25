# cams38.py : the current alley, seen by the cameras of the old q_ scenes; also gives v38_now / v38_one13
import json,sys; sys.path.insert(0,"scratch"); from vol38b import one
D="content/local/scenes/"
cam=lambda t:next(e["components"]["Transform"] for e in t["entities"] if "Camera" in e.get("components",{}) and e["components"]["Camera"].get("is_active",True))
L=lambda p:json.load(open(D+p,encoding="utf8"))
for d in ("day","night"):
    for c in ("walk","endN","endS","wall"):
        src=cam(L(f"tmp_gap/q_{d}_{c}.scene.json"))
        for k,f in {"now":None,"one13":one(1.3)}.items():
            t=L(f"city_alley/lookdev_{d}.scene.json"); T=cam(t); T["position"],T["rotation"]=src["position"],src["rotation"]
            if f: f(t["entities"],[e for e in t["entities"] if "GiVolume" in e.get("components",{})])
            json.dump(t,open(D+f"tmp_gap/v38_{d}_{c}_{k}.scene.json","w",encoding="utf8"))
