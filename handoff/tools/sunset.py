"""python sunset.py: the figure of lookdev_day with the sun from the front, the side and behind."""
import json,copy
base=json.load(open("content/scenes/lookdev_day.scene.json",encoding="utf8"))
for n,a in (("front",25),("side",85),("back",150)):
  d=copy.deepcopy(base)
  for e in d["entities"]:
    if e["name"]=="SunAndSky": e["components"]["Transform"]["rotation"]=[-35.0,-180.0+a,0.0]
  d["scene_name"]=f"sun_{n}"
  json.dump(d,open(f"content/local/scenes/tmp_gap/sun_{n}.scene.json","w",encoding="utf8"))
