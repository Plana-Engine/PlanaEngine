# cost of mesh particles in the ray scene: N showcase debris effects (160 mesh slots each) added to the day alley
import sys,json,subprocess,os,glob,shutil,statistics as st
sys.path.insert(0,"scratch"); import cachecost as c
S=json.load(open("content/local/scenes/tmp_sun/day.scene.json",encoding="utf8")); base=len(S["entities"])
R={}
def one(n,traced):
  s=json.loads(json.dumps(S))
  for i in range(n): s["entities"].append({"name":f"debris{i}","components":{"ParticleEffect":{"effect_path":"engine://particles/showcase/mesh_debris.particle.json"},"Transform":{"position":[-2.5+(i%5)*1.1,0.35,6.0-(i//5)*1.2],"rotation":[90.0,0.0,0.0]}}})
  json.dump(s,open("content/local/scenes/tmp_sun/part.scene.json","w",encoding="utf8"))
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene","engine://local/scenes/tmp_sun/part.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); k=[0]
  def call(m,a):
    k[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k[0],"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==k[0]: assert "error" not in j,j; return j
  try:
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High","ray_traced_sun_shadows":traced}}); call("sim_step",{"frames":170}); X=[]
    for _ in range(12): call("sim_step",{"frames":5}); X.append(c.passes(call("perf_inspect",{}),{}))
    call("render_capture",{"output_path":f"capture/part_{n}_{int(traced)}.png"}); shutil.copy(max(glob.glob("**/captures/part_*.png",recursive=True),key=os.path.getmtime),f"scratch/part_{n}_{int(traced)}.png")
    return X
  finally: P.kill(); P.wait()
for rep in range(2):
  for n in (0,1,50):
    for tr in (True,False): R.setdefault((n,tr),[]).extend(one(n,tr))
names=sorted({q for X in R.values() for x in X for q in x})
med=lambda X,q:st.median(x.get(q,0) for x in X)
print("%-34s"%"pass",*("%d/%s"%(n,"ray" if t else "map") for n,t in R),sep="\t")
print("%-34s"%"TOTAL",*("%.3f"%st.median(sum(x.values()) for x in X) for X in R.values()),sep="\t")
for q in names:
  v=[med(X,q) for X in R.values()]
  if max(v)-min(v)>0.01: print("%-34s"%q,*("%.3f"%a for a in v),sep="\t")
os.remove("content/local/scenes/tmp_sun/part.scene.json")
