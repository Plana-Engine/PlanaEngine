import subprocess,os,sys,shutil,numpy as np,time
from PIL import Image
W=os.getcwd().replace("\\","/"); S="engine/render/shaders/TaaResolve.slang"
L=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(float)@[.2126,.7152,.0722]
lap=lambda x:np.abs(4*x[1:-1,1:-1]-x[:-2,1:-1]-x[2:,1:-1]-x[1:-1,:-2]-x[1:-1,2:]).mean()
def band(a,b):
  # residual after matching: error to the converged still, and shimmer proxy
  return np.abs(a-b).mean()
V={"base":[],
 "nomotion":[("saturate(MotionLength * 0.05) * Push.MotionCurrentWeight","0.0")],
 "noclamp":[("Push.HistoryClampScale;\n    float3 BoxMax","100.0;\n    float3 BoxMax"),("Mean + StdDev * Push.HistoryClampScale","Mean + StdDev * 100.0")],
 "both":[("saturate(MotionLength * 0.05) * Push.MotionCurrentWeight","0.0"),("Push.HistoryClampScale;\n    float3 BoxMax","100.0;\n    float3 BoxMax"),("Mean + StdDev * Push.HistoryClampScale","Mean + StdDev * 100.0")],
 "current":[("float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);","float3 Resolved = CurrentRgb;")]}
if os.path.exists("scratch/taav.py"): exec(open("scratch/taav.py").read())
keep=open(S,encoding="utf8",newline="").read(); N=[x for x in sys.argv[1].split(",")]; F=(120,240)
try:
  for n in N:
    t=keep.replace("\r\n","\n")
    for a,b in V[n]: assert t.count(a)==1,(n,a); t=t.replace(a,b)
    open(S,"w",encoding="utf8",newline="").write(t); D=f"scratch/walk_{n}"; shutil.rmtree(D,ignore_errors=True); T=time.time()
    r=subprocess.run([f"{W}/build/windows-release/bin/"+os.environ.get("EXE","plana_pc.exe"),"--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/tmp_gap/walk_day.scene.json","--width","1920","--height","1080","--frames","242","--write-movie",D],cwd=W,capture_output=True,text=True,encoding="utf8")
    o=[]
    for f in F:
      a,b=L(f"{D}/frame_{f:06d}.png"),L(f"scratch/shots/rest/still_day_{f}.png"); o.append("%d: sharp %.2f diff %.2f"%(f,lap(a)/lap(b),band(a,b)))
    for f in os.listdir(D):
      if f not in [f"frame_{x+k:06d}.png" for x in F for k in(-1,0,1)]: os.remove(f"{D}/{f}")
    print(n,*o,"%ds"%(time.time()-T),flush=True)
finally: open(S,"w",encoding="utf8",newline="").write(keep)
