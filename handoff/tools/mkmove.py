import json
D="content/local/scenes/tmp_seg/"; CL=__import__("sys").argv[1]
p=json.load(open("content/prefabs/lookdev_day/character.prefab.json",encoding="utf8"))["entities"][0]["components"]
for d in("day","night"):
  s=json.load(open(D+d+"2.scene.json",encoding="utf8"))
  for e in s["entities"]:
    if e["name"]=="Character":
      c=json.loads(json.dumps(p)); c["AnimationClipPlayer"]["clip_asset_path"]=CL; c["Transform"]={"position":[0.75,0.0,0.6],"rotation":[0.0,-60.0,0.0]}; e["components"]=c
    if e["name"]=="Walk": e["components"].pop("SequencePlayer")
    if e["name"]=="Shot_Wide": e["components"]["Transform"]={"position":[0.6,1.6,3.6],"rotation":[-16.0,0.0,0.0]}
  json.dump(s,open(D+"move_"+d+".scene.json","w",encoding="utf8"))
