import sys,json; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
S="content/local/scenes/tmp_gap/"
for t in("day","night"):
  s=f.build_scene(t=="night"); sc=[e for e in s["entities"] if not e["name"].startswith("Shot_")]; print(t,len(sc))
  for v,pos,rot in (("Wide",None,None),("corner",None,None),("nearc",[2.4,1.65,19.0],[3,8,0])):
    shots=[e for e in json.load(open(S+f"g_{t}_{'corner' if v=='nearc' else v}.scene.json",encoding="utf8"))["entities"] if e["name"].startswith("Shot_")]
    for q in shots:
      if pos and q["name"]=="Shot_Wide": q["components"]["Transform"]={"position":pos,"rotation":rot}
    json.dump({**s,"entities":shots+sc},open(S+f"e_{t}_{v}.scene.json","w",encoding="utf8"))
