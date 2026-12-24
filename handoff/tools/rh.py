# name:CONST=V,.. captures views; "ref" averages 48 suns over the real disc with the plain filter
import json,math,os,re,subprocess,sys
import numpy as np
from PIL import Image
P="engine/render/shaders/LocalLighting.slang"; K=open(P,encoding="utf8",newline="").read()
POS=[0,2.4,0]; VIEWS=["Floor"]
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
  E=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene","engine://local/scenes/tmp_rectsh/lookdev_day.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=[0]
  def call(m,a):
    N[0]+=1; E.stdin.write(json.dumps({"jsonrpc":"2.0","id":N[0],"method":m,"params":a})+"\n"); E.stdin.flush()
    while True:
      l=E.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N[0]: assert "error" not in j,j; return j
  try:
    q=call("world_query",{}); cam,sun=find(q,"Shot_Floor"),find(q,"Panel"); assert cam and sun
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High","tone_mapper":"Neutral","auto_exposure_enabled":False}})
    for v in VIEWS:
      call("sim_step",{"frames":100}); A=0; M=256 if ref else 1
      for k in range(M):
        if ref:
          h=lambda n,b:0 if n==0 else (n%b+h(n//b,b))/b
          call("entity_patch",{"uuid":sun,"components":{"Transform":{"position":[(h(k+1,2)-.5)*1.2,2.4,(h(k+1,3)-.5)*.8]},"RectLight":{"size_m":[.02,.02]}}}); call("sim_step",{"frames":8})
        call("render_capture",{"output_path":"capture/s.png"}); A=A+lin("scratch/captures/s.png")
      A/=M; np.save(f"scratch/rh/{n}_{v}.npy",A.astype("f4")); Image.fromarray((np.where(A<=.0031308,A*12.92,1.055*A**(1/2.4)-.055)*255+.5).astype("u1")).save(f"scratch/rh/{n}_{v}.png")
  finally: E.kill()
os.makedirs("scratch/rh",exist_ok=True)
if __name__=="__main__":
  try:
    for a in sys.argv[1:]:
      n,_,v=a.partition(":"); c=K
      for kv in filter(None,v.split(",")): x,y=kv.split("="); c,m=re.subn(rf"(static const \w+ {x} = )[^;]+;",rf"\g<1>{y};",c); assert m==1,x
      open(P,"w",encoding="utf8",newline="").write(c); run(n,n=="ref"); print("done",n,flush=True)
  finally: open(P,"w",encoding="utf8",newline="").write(K)
