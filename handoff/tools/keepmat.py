# After recook.sh: puts back the materials fetch_city_alley.py cooks after the models, from scratch/cooked_old
import json
f="asset_manifest.json"; a=json.load(open("content/cooked/"+f,encoding="utf8")); b=json.load(open("scratch/cooked_old/"+f,encoding="utf8"))
K=next(k for k,v in b["assets"][0].items() if str(v).startswith("engine://") or str(v).startswith("game://")); old={e[K]:e for e in b["assets"]}
for i,e in enumerate(a["assets"]):
  if e["kind"]=="Material" and old.get(e[K],e)!=e: a["assets"][i]=old[e[K]]; print("restored",e[K])
open("content/cooked/"+f,"w",encoding="utf8",newline="\n").write(json.dumps(a,indent=2,ensure_ascii=False)+"\n")
