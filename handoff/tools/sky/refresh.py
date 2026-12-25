# refresh.py <scene>: wall ms per frame when the whole sky light is redrawn every frame, against a still sky (alternating blocks)
import subprocess,json,sys,time,statistics as st
R="C:/PlanaEngine.worktrees/lightbase"
for sc in sys.argv[1:]:
  P=subprocess.Popen([R+"/build/windows-release/bin/plana.exe","--render","--no-validation","--no-hot-reload","--content-root",R+"/content","--scene",f"engine://local/scenes/tmp_gap/{sc}.scene.json","--width","5120","--height","2880","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",cwd=R); n=[0]
  def call(m,a):
    n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"ended"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n[0]: assert "error" not in j,str(j)[:300]; return j
  try:
    call("sim_step",{"frames":100}); S={0:[],1:[]}
    for b in range(10):
      for on in(0,1):
        t=time.perf_counter()
        for k in range(30): call("tuning_patch",{"domain":"render","patch":{"advanced_sky_light_sample_count":64+(k%2)*on}}); call("sim_step",{"frames":1})
        S[on].append((time.perf_counter()-t)/30*1000)
  finally: P.kill(); P.wait()
  print(sc,"still %.3f"%st.median(S[0]),"redrawn whole %.3f"%st.median(S[1]),"difference %.3f ms, per frame over 7: %.3f"%(st.median(S[1])-st.median(S[0]),(st.median(S[1])-st.median(S[0]))/7),"spread",round(st.pstdev(S[0]),3),round(st.pstdev(S[1]),3))
