import sys; sys.path.insert(0,"scratch"); import cachecost as c,statistics as st,json,subprocess
def run(d,refl,rt):
  import os
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/tmp_sun/{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8")
  def call(n,m,a):
    P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n: return j
  try:
    r=call(1,"tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":refl,"ray_traced_sun_shadows":rt}}); assert "error" not in r and not r["result"].get("isError"),r
    call(2,"sim_step",{"frames":100}); S=[]
    for k in range(8): call(50+k,"sim_step",{"frames":8}); S.append(c.passes(call(10+k,"perf_inspect",{}),{}))
    return S
  finally: P.kill()
R={}
for rep in range(2):
  for refl in("High","Off"):
    for rt in(False,True):
      for d in("day","night"): R.setdefault((refl,d,rt),[]).extend(run(d,refl,rt))
for k,S in sorted(R.items()): print(k,"all %.2f"%st.median(sum(r.values()) for r in S),{q:round(st.median(r.get(q,0) for r in S),3) for q in S[0] if "Sun" in q or "RayScene" in q or "HdrPbr" in q})
