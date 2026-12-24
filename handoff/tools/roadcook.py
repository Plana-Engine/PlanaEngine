import sys,json,time; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f, city_alley_road as r
t=time.time(); P=r.write_images(f.TEXTURES_DIRECTORY); print("images %.1f s"%(time.time()-t))
for n,p in P.items(): f.cook(f.default_cooker(),p,f"{f.TEXTURES_KEY}/{n}","--compress-textures")
S="content/local/scenes/tmp_gap/"
for t in("day","night"):
  s=f.build_scene(t=="night"); sc=[e for e in s["entities"] if not e["name"].startswith("Shot_")]
  for v in("Hero","Wide","Ground","Behind","Medium"):
    shots=[e for e in json.load(open(S+f"rank_{t}_Shot_{v}.scene.json",encoding="utf8"))["entities"] if e["name"].startswith("Shot_")]
    json.dump({**s,"entities":shots+sc},open(S+f"road_{t}_{v}.scene.json","w",encoding="utf8"))
