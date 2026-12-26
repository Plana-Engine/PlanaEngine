# perftable.py [worktree] [scene:reflection ...]: GPU ms of every pass and CPU ms of every stage, 1920x1080, Release, no window.
# scene is a path below engine://local/scenes, reflection is Off, Low, Medium or High. Run with nothing else on the GPU.
import subprocess,json,sys,statistics as st,os
R=sys.argv[1] if len(sys.argv)>1 else "C:/PlanaEngine.worktrees/lightbase"
S=sys.argv[2:] or ["tmp_gap/perf_empty:Off","tmp_gap/perf_box:Off","city_alley/lookdev_day:Off","city_alley/lookdev_day:High","city_alley/lookdev_night:Off","city_alley/lookdev_night:High"]
def run(s):
  sc,q=s.split(":")
  P=subprocess.Popen([R+"/build/windows-release/bin/plana.exe","--render","--no-validation","--no-hot-reload","--content-root",R+"/content","--scene",f"engine://local/scenes/{sc}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",cwd=R); n=[0]
  def call(m,a):
    n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"ended"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n[0]: assert "error" not in j,str(j)[:300]; return j["result"]
  try:
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":q}}); call("sim_step",{"frames":200}); G=[]; C=[]; W=[]; F=[]
    for k in range(20):
      call("sim_step",{"frames":15}); r=call("perf_inspect",{}); g={}
      for p in r["gpu"]["passes"]: g[p["name"]]=g.get(p["name"],0)+p["duration_ms"]
      G.append(g); C.append({k:v["last_ms"] for k,v in r["cpu_stages_ms"].items()}); W.append(r["frame_wall_time_ms"]["recent_p50_ms"]); F.append(r["gpu"]["frame_time_ms"])
    med=lambda X:{q:st.median(x.get(q,0) for x in X) for q in X[-1]}
    return {"gpu_frame":st.median(F),"wall_p50":W[-1],"gpu":med(G),"cpu":med(C),"draw_calls":r["gpu"]["draw_calls"],"triangles":r["gpu"]["triangles_submitted"]}
  finally: P.kill(); P.wait()
A=[{s:run(s) for s in S},{s:run(s) for s in reversed(S)}]
out=os.path.join(os.path.dirname(os.path.abspath(__file__)),"perftable.json"); json.dump(A,open(out,"w"),indent=1)
m=lambda s,f:(f(A[0][s])+f(A[1][s]))/2
print("setup".ljust(32),*[s.split("/")[-1].rjust(18) for s in S]); row=lambda n,f:print(n.ljust(32),*[("%.3f"%m(s,f)).rjust(18) for s in S])
row("GPU frame",lambda r:r["gpu_frame"]); print("  two rounds".ljust(32),*[("%.3f/%.3f"%(A[0][s]["gpu_frame"],A[1][s]["gpu_frame"])).rjust(18) for s in S]); row("frame wall p50",lambda r:r["wall_p50"])
N=sorted({p for a in A for r in a.values() for p in r["gpu"]},key=lambda p:-max(m(s,lambda r:r["gpu"].get(p,0)) for s in S))
for p in N: 
  if max(m(s,lambda r:r["gpu"].get(p,0)) for s in S)>=.05: row("gpu "+p,lambda r:r["gpu"].get(p,0))
row("gpu passes under 0.05, summed",lambda r:sum(r["gpu"].get(p,0) for p in N if max(m(s,lambda q:q["gpu"].get(p,0)) for s in S)<.05))
for c in ("Input","Gameplay","Physics","Animation","Extract","Render"): row("cpu "+c,lambda r:r["cpu"].get(c,0))
print("draws/triangles".ljust(32),*[f"{A[0][s]['draw_calls']}/{A[0][s]['triangles']}".rjust(18) for s in S])
