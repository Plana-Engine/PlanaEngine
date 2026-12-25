# gibound.py: cost of the probe light lookup and the lamp shadow atlas at full and at half size of the picture
import subprocess,json,sys,statistics as st
sys.path.insert(0,"C:/PlanaEngine.worktrees/rays/scratch"); from cachecost import passes
R="C:/PlanaEngine.worktrees/lightbase"
for d in("night","day"):
  for w,h in((1920,1080),(960,540),(1920,1080)):
    P=subprocess.Popen([R+"/build/windows-release/bin/plana_keep.exe","--render","--no-validation","--no-hot-reload","--content-root",R+"/content","--scene",f"engine://local/scenes/city_alley/lookdev_{d}.scene.json","--width",str(w),"--height",str(h),"--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); n=[0]
    def call(m,a):
      n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline(); assert l
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==n[0]: assert "error" not in j; return j
    try:
      call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); call("sim_step",{"frames":100}); X=[]
      for k in range(10): call("sim_step",{"frames":5}); X.append(passes(call("perf_inspect",{}),{}))
    finally: P.kill(); P.wait()
    m={q:st.median(x.get(q,0) for x in X) for q in X[-1]}; print(d,w,h,"sum %.2f"%sum(m.values()),{q:round(v,3) for q,v in m.items() if "GiLookup" in q or "LocalShadow" in q},flush=True)
