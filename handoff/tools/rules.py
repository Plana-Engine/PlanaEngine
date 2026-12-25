# rules.py <day|night> <set taa|refl> [variant,...]: GPU ms at the end of the walk, then its last 24 frames, per switched-off shader rule. Frames in rounds/rw_<d>
import sys,json,os,time,subprocess,statistics as st
sys.path.insert(0,"C:/PlanaEngine.worktrees/rays/scratch"); from cachecost import passes
R="C:/PlanaEngine.worktrees/lightbase"; os.chdir(R); d,which=sys.argv[1:3]; O=f"C:/PlanaEngine.worktrees/rays/scratch/rounds/rw_{d}/"; os.makedirs(O,exist_ok=True)
S="ScreenReflections.slang"; ns={}
src=open("C:/PlanaEngine.worktrees/rays/scratch/taarules.py").read(); exec(src[src.index("V={"):src.index("\ntry:")],{"T":"TaaResolve.slang"},ns); TAA=ns["V"]
REFL={"no neighbour search":[(S,"const float2 HistoryUv = FindSurfaceInHistory(SeenUv, CenterZ);","const float2 HistoryUv = SeenUv;")],
"no shore":[(S,"if (Spread < 1.0 && FindPreviousUv(Globals, P, SurfaceUv)) {","if (false) {")],
"no lobe cut":[(S,"SampledLobeShare = 0.9;","SampledLobeShare = 1.0;")],
"no thin keep":[(S,"const bool KeepsHistory = Sparse && !HasRay;","const bool KeepsHistory = false;")],
"no history light":[(S,"HistoryShare *= saturate(History.a / max(Current.a, 1e-4));","")],
"no shared rays":[(S,"SharedRayRoughness = 0.4;","SharedRayRoughness = 2.0;")]}
V={"base":[],**(TAA if which=="taa" else REFL),"base2":[]}
if len(sys.argv)>3: V={k:V[k] for k in sys.argv[3].split(",")}
def one(name,edits):
  keep={}
  try:
    for g,a,b in edits:
      f="engine/render/shaders/"+g; keep.setdefault(f,open(f,"rb").read()); t=open(f,"rb").read().decode(); assert t.count(a)==1,(name,a,t.count(a)); open(f,"wb").write(t.replace(a,b).encode())
    P=subprocess.Popen([R+"/build/windows-release/bin/plana.exe","--render","--no-validation","--no-hot-reload","--content-root",R+"/content","--capture-dir",O,"--scene",f"engine://local/scenes/tmp_gap/walkc_{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); n=[0]
    def call(m,a):
      n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline(); assert l,name+" ended"
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==n[0]: assert "error" not in j,str(j)[:300]; return j
    try:
      call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); call("sim_step",{"frames":100}); X=[]
      for k in range(6): call("sim_step",{"frames":5}); X.append(passes(call("perf_inspect",{}),{}))
      for k in range(24):
        f=f"{name.replace(' ','_')}_{k:02d}.png"
        if os.path.exists(O+f): os.remove(O+f)
        call("sim_step",{"frames":1}); call("render_capture",{"path":"capture/"+f}); assert os.path.exists(O+f),f
    finally: P.kill(); P.wait()
  finally:
    for f,t in keep.items(): open(f,"wb").write(t)
  return {q:st.median(x.get(q,0) for x in X) for q in X[-1]}
for n,e in V.items():
  t=time.time(); m=one(n,e); print("%-20s sum %.2f  TAA %.3f  refl trace %.3f resolve %.3f  (%.0f s)"%(n,sum(m.values()),m.get("TaaResolvePass",0),m.get("ScreenReflectionTracePass",0),m.get("ScreenReflectionResolvePass",0),time.time()-t),flush=True)
