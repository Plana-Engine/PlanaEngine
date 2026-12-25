# audit2.py <day|night> : cheaper settings and shader variants: cost and picture difference, base next to each
import sys,json,re,statistics as st,subprocess,os; from PIL import Image; import numpy as np
sys.path.insert(0,"C:/PlanaEngine.worktrees/rays/scratch"); from cachecost import passes
R="C:/PlanaEngine.worktrees/lightbase"; os.chdir(R); d=sys.argv[1]; O="C:/PlanaEngine.worktrees/rays/scratch/audit/"; os.makedirs(O,exist_ok=True)
src=f"content/local/scenes/city_alley/lookdev_{d}.scene.json"; tmp=f"content/local/scenes/city_alley/tmp_audit_{d}.scene.json"
def run(name,p,scene=None,edits=(),pic=True):
  s=json.load(open(src,encoding="utf8"))
  def walk(o):
    if isinstance(o,dict):
      if scene and "DirectionalLight" in o: o["DirectionalLight"].update(scene)
      for v in o.values(): walk(v)
    elif isinstance(o,list):
      for v in o: walk(v)
  walk(s); json.dump(s,open(tmp,"w",encoding="utf8"))
  keep={}
  try:
    for g,a,b in edits:
      f="engine/render/shaders/"+g; keep.setdefault(f,open(f,"rb").read()); t=open(f,"rb").read().decode(); assert t.count(a)==1,(f,a,t.count(a)); open(f,"wb").write(t.replace(a,b).encode())
    P=subprocess.Popen([R+"/build/windows-release/bin/plana.exe","--render","--no-validation","--no-hot-reload","--content-root",R+"/content","--capture-dir",O,"--scene",tmp.replace("content/","engine://",1),"--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); n=[0]
    def call(m,a):
      n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline()
        if not l: raise SystemExit(name+" ended")
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==n[0]:
          if "error" in j: print("ERR",m,str(j)[:200])
          return j
    try:
      call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High",**p}}); call("sim_step",{"frames":100}); S=[]
      for k in range(8): call("sim_step",{"frames":6}); S.append(passes(call("perf_inspect",{}),{}))
      f=f"{O}{d}_{name}.png".replace(" ","_")
      if os.path.exists(f): os.remove(f)
      r=call("render_capture",{"path":"capture/"+os.path.basename(f)})
      if not os.path.exists(f): print("no picture",str(r)[:300])
    finally: P.kill(); P.wait()
  finally:
    for g,t in keep.items(): open(g,"wb").write(t)
  return {q:st.median(x.get(q,0) for x in S) for q in S[-1]},f
OLD=subprocess.run(["git","show","e79bc449a:engine/render/shaders/TaaResolve.slang"],capture_output=True).stdout.decode(); NEW=open("engine/render/shaders/TaaResolve.slang","rb").read().decode()
AO="uint SliceCount = max(Push.AoSliceCount, 1u);"; SH="SharedRayRoughness = 0.4"
V=[("ao 2",{},None,[("ScreenOcclusion.slang",AO,"uint SliceCount = 2u;")]),("ao 3",{},None,[("ScreenOcclusion.slang",AO,"uint SliceCount = 3u;")]),
 ("shared rays 0.2",{},None,[("ScreenReflections.slang",SH,"SharedRayRoughness = 0.2")]),("shared rays 0.1",{},None,[("ScreenReflections.slang",SH,"SharedRayRoughness = 0.1")]),
 ("taa before",{},None,[("TaaResolve.slang",NEW,OLD)]),("cascades 1",{},{"shadow_cascade_count":1},())]
if len(sys.argv)>2: V=[v for v in V if v[0] in sys.argv[2:]]
A=lambda f:np.asarray(Image.open(f).convert("RGB")).astype(float)
try:
  b,bf=run("base",{}); b2,bf2=run("base2",{}); print(d,"base %.2f %.2f"%(sum(b.values()),sum(b2.values())),"same-setting rmse %.4f"%(np.sqrt(((A(bf)-A(bf2))**2).mean())/255),flush=True)
  for name,p,sc,e in V:
    m,f=run(name,p,sc,e); D=sorted(((m.get(q,0)-b.get(q,0),q) for q in set(m)|set(b)),key=lambda t:-abs(t[0]))[:5]; x=abs(A(f)-A(bf))
    print("%-20s %+.2f ms rmse %.4f px>8: %.1f%%  "%(name,sum(m.values())-sum(b.values()),np.sqrt((x**2).mean())/255,(x.max(2)>8).mean()*100)," ".join("%s %+.2f"%(q,v) for v,q in D if abs(v)>0.02),flush=True)
finally: os.remove(tmp)
