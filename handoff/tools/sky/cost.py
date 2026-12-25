# cost.py: GPU ms per pass at 1080p of scenes given as arguments, sun still; run alone on the GPU
import subprocess,json,sys,statistics as st
sys.path.insert(0,".."); from cachecost import passes
R="C:/PlanaEngine.worktrees/lightbase"
for sc in sys.argv[1:]:
  P=subprocess.Popen([R+"/build/windows-release/bin/plana.exe","--render","--no-validation","--no-hot-reload","--content-root",R+"/content","--scene",f"engine://local/scenes/tmp_gap/{sc}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",cwd=R); n=[0]
  def call(m,a):
    n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"ended"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n[0]: assert "error" not in j,str(j)[:300]; return j
  try:
    call("sim_step",{"frames":120}); X=[]
    for k in range(12): call("sim_step",{"frames":6}); X.append(passes(call("perf_inspect",{}),{}))
  finally: P.kill(); P.wait()
  m={q:st.median(x.get(q,0) for x in X) for q in X[-1]}; print(sc,"sum %.3f"%sum(m.values()),{k:round(v,3) for k,v in sorted(m.items(),key=lambda t:-t[1])[:9]},"fog apply %.3f"%m.get("FogApplyPass",0),flush=True)
