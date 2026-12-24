"""Rebuilds the alley kit from the maps that are already here, then the test scenes."""
import json,pathlib,sys
R=pathlib.Path(r"C:\PlanaEngine.worktrees\rays"); sys.path.insert(0,str(R/"scripts/content")); import fetch_city_alley as f
D=f.MODELS_DIRECTORY/"city_alley_kit"; g=json.load(open(R/"scratch/rooms_before/city_alley_kit.gltf",encoding="utf8")); sets={}
for m in g["materials"]:
  if "normalTexture" in m:
    u=lambda t:g["images"][g["textures"][t["index"]]["source"]]["uri"]; p=m["pbrMetallicRoughness"]
    sets[m["name"]]=[u(p["baseColorTexture"]),u(m["normalTexture"]),u(p["metallicRoughnessTexture"])]
print(sets); f.cook(f.default_cooker(),f.kit.write_kit(D,sets),"engine://models/city_alley_kit","--compress-textures")
