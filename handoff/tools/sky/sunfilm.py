# sunfilm.py <name> <scene> <from deg> <to deg> <frames> <ev from> <ev to>: turns the sun a little every frame, keeps 640x360 captures, prints how evenly the light changes
import sys,json,os,subprocess,numpy as np; from PIL import Image
R="C:/PlanaEngine.worktrees/lightbase"; name,scene=sys.argv[1:3]; A,B=map(float,sys.argv[3:5]); N=int(sys.argv[5]); E0,E1=map(float,sys.argv[6:8]); O=f"C:/PlanaEngine.worktrees/rays/scratch/sky/film_{name}/"; os.makedirs(O,exist_ok=True)
P=subprocess.Popen([R+"/build/windows-release/bin/plana.exe","--render","--no-hot-reload","--content-root",R+"/content","--capture-dir",O,"--scene",f"engine://local/scenes/tmp_gap/{scene}.scene.json","--width","640","--height","360","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open(O+"err.log","w"),text=True,encoding="utf8",cwd=R); n=[0]
def call(m,a):
  n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline(); assert l,"ended"
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==n[0]: assert "error" not in j,str(j)[:400]; return j["result"]
try:
  q=call("world_query",{}); open(O+"q.json","w").write(json.dumps(q))
  def uuid(name):
    st=[q]
    while st:
      x=st.pop()
      if isinstance(x,dict):
        if x.get("name")==name and "uuid" in x: return x["uuid"]
        st+=list(x.values())
      elif isinstance(x,list): st+=x
      elif isinstance(x,str) and x.startswith("{"): st.append(json.loads(x))
    raise SystemExit("no "+name)
  sun,cam=uuid("SunAndSky"),uuid("Cam"); assert sun!=cam
  def put(h,ev): call("entity_patch",{"uuid":sun,"components":{"Transform":{"rotation":[-h,155,0]}}}); call("entity_patch",{"uuid":cam,"components":{"Exposure":{"ev100":ev}}})
  put(A,E0); call("sim_step",{"frames":60}); L=[]
  for i in range(N):
    t=i/(N-1); h=A+(B-A)*t; put(h,float(np.interp(h,[-10,-7,-4,-1,1,5,12,25,60],[-3,0,4.2,8,10,12,13.3,14,14.5])) if E0==E1==0 else E0+(E1-E0)*t); call("sim_step",{"frames":1}); call("render_capture",{"path":f"capture/f{i:04}.png"})
finally: P.kill(); P.wait()

import glob; F=sorted(glob.glob(O+"**/f*.png",recursive=True))[-N:]
def lin(p): a=np.asarray(Image.open(p).convert("RGB"),float)/255; return a
X=[lin(p) for p in F]; H=X[0].shape[0]
for part,s in(("sky",slice(0,120)),("ground",slice(240,H))):
  m=np.array([x[s].mean() for x in X])*255; d=np.diff(m); j=np.abs(np.diff(d)); print(f"{name} {part}: level {m[0]:.1f} -> {m[-1]:.1f}, step median {np.median(np.abs(d)):.3f} max {np.abs(d).max():.3f} at {np.abs(d).argmax()}, change of step max {j.max():.3f}")
D=[np.abs(X[i+1]-X[i]).max(-1)*255 for i in range(len(X)-1)]; k=int(np.argmax([np.percentile(q,99) for q in D])); print(f"{name} frame to frame p99 worst {np.percentile(D[k],99):.2f} at {k}, median {np.median([np.percentile(q,99) for q in D]):.2f}")
W=[Image.open(F[int(i)]).convert("RGB") for i in np.linspace(0,len(F)-1,9)]; s=Image.new("RGB",(1920,1080))
for i,w in enumerate(W): s.paste(w,(i%3*640,i//3*360))
s.save(name+".jpg",quality=88)
