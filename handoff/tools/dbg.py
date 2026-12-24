import sys; sys.path.insert(0,"scratch"); import statistics as st,subprocess,json,os,cachecost as c
F="engine/render/shaders/PbrLit.slang"; K=open(F,encoding="utf8",newline="").read(); a="return HasDebugViews ? Globals.VisualizationMode : VisualizationModeLit;"; assert K.count(a)==1
src=open("scratch/suncost.py").read().split("R={}")[0]; exec(src)
R={}
try:
  for rep in range(2):
    for n,t in(("after",a),("before","return Globals.VisualizationMode;")):
      open(F,"w",encoding="utf8",newline="").write(K.replace(a,t))
      for d in("day","night"): R.setdefault((n,d),[]).extend(run(d,"High",False))
finally: open(F,"w",encoding="utf8",newline="").write(K)
for k,S in sorted(R.items()): print(*k,"all %.2f"%st.median(sum(r.values()) for r in S),"surfaces %.3f"%st.median(r["HdrPbrAndSkyboxPass"] for r in S))
