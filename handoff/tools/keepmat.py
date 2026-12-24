# After recook.sh: puts back the materials fetch_city_alley.py cooks after the models, from scratch/cooked_old
import json
f="asset_manifest.json"; a=json.load(open("content/cooked/"+f,encoding="utf8")); b=json.load(open("scratch/cooked_old/"+f,encoding="utf8"))
for k,v in b["assets"].items():
  if isinstance(v,dict) and v["kind"]=="Material" and a["assets"].get(k)!=v: a["assets"][k]=v; print("restored",k)
open("content/cooked/"+f,"w",encoding="utf8",newline="\n").write(json.dumps(a,indent=2,ensure_ascii=False)+"\n")
