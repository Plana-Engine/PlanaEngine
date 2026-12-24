# name:CONST=V,.. captures views; "ref" averages 48 suns over the real disc with the plain filter
import json,math,os,re,subprocess,sys
import numpy as np
from PIL import Image
P="engine/render/shaders/LocalLighting.slang"; K=open(P,encoding="utf8",newline="").read()
SC=json.load(open("content/local/scenes/tmp_gap/lookdev_night.scene.json",encoding="utf8"))
SUN=next(e for e in SC["entities"] if e["name"]=="SignLight"); POS=SUN["components"]["Transform"]["position"]; KEEP=["StreetLamp","StreetLamp_2","WallLamp","WallLamp_2","WallLamp_3","WallLamp_4","AwningLight","CrossStreetLamp","CrossStreetLamp_2"]; print(SUN)
CAM=next(e for e in SC["entities"] if e["name"]=="Shot_Wide")
VIEWS={v:next(e for e in SC["entities"] if e["name"]=="Shot_"+v)["components"]["Transform"] for v in("Behind","Ground","Wide")}
VIEWS={}; VIEWS["Close"]={"position":[-1.2,1.6,3.0],"rotation":[-22.0,-14.0,0.0]}
def lin(p): return np.where((a:=np.asarray(Image.open(p).convert("RGB")).astype(float)/255)<=.04045,a/12.92,((a+.055)/1.055)**2.4)
def find(o,n):
  if isinstance(o,dict):
    if o.get("name")==n and "uuid" in o: return o["uuid"]
    o=list(o.values())
  if isinstance(o,list):
    for v in o:
      r=find(v,n)
      if r: return r
def run(n,ref):
  E=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene","engine://local/scenes/tmp_gap/lookdev_night.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=[0]
  def call(m,a):
    N[0]+=1; E.stdin.write(json.dumps({"jsonrpc":"2.0","id":N[0],"method":m,"params":a})+"\n"); E.stdin.flush()
    while True:
      l=E.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N[0]: assert "error" not in j,j; return j
  try:
    q=call("world_query",{}); cam,sun=find(q,"Shot_Wide"),find(q,SUN["name"]); assert cam and sun
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"Off","tone_mapper":"Neutral","auto_exposure_enabled":False}}); call("entity_patch",{"uuid":cam,"components":{"Exposure":{"ev100":4.0}}})
    for l in KEEP: call("entity_patch",{"uuid":find(q,l),"components":{("SpotLight" if "Street" in l and "Cross" not in l else "PointLight"):{"enabled":False}}})
    for v,t in VIEWS.items():
      call("entity_patch",{"uuid":cam,"components":{"Transform":t}}); call("sim_step",{"frames":100}); A=0; M=48 if ref else 1
      for k in range(M):
        if ref:
          h=lambda b,n:(lambda f:f(f,n,1/b))(lambda f,n,w:0 if n==0 else (n%b)*w+f(f,n//b,w/b)); call("entity_patch",{"uuid":sun,"components":{"Transform":{"position":[POS[0]+AX[0]*(h(2,k+1)-.5)*.54,POS[1]+(h(3,k+1)-.5)*.84,POS[2]+AX[2]*(h(2,k+1)-.5)*.54]},"RectLight":{"size_m":[0.02,0.02]}}}); call("sim_step",{"frames":10})
        call("render_capture",{"output_path":"capture/s.png"}); A=A+lin("scratch/captures/s.png")
      A/=M; np.save(f"scratch/rectsh/{n}_{v}.npy",A.astype("f4")); Image.fromarray((np.where(A<=.0031308,A*12.92,1.055*A**(1/2.4)-.055)*255+.5).astype("u1")).save(f"scratch/rectsh/{n}_{v}.png")
      if ref: call("entity_patch",{"uuid":sun,"components":{"Transform":{"position":POS},"RectLight":{"size_m":[0.54,0.84]}}})
  finally: E.kill()
AX=(1,0,0)
os.makedirs("scratch/rectsh",exist_ok=True)
if __name__=="__main__":
  try:
    for a in sys.argv[1:]:
      n,_,v=a.partition(":"); c=K
      for kv in filter(None,v.split(",")): x,y=kv.split("="); c,m=re.subn(rf"(static const \w+ {x} = )[^;]+;",rf"\g<1>{y};",c); assert m==1,x
      open(P,"w",encoding="utf8",newline="").write(c); run(n,n=="ref"); print("done",n,flush=True)
  finally: open(P,"w",encoding="utf8",newline="").write(K)
