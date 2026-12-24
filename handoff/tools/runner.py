# the character runs across the view; same frame with the old and the new history weight
import subprocess,json,os,re,glob
from PIL import Image
T="engine/render/shaders/TaaResolve.slang"; K=open(T,"rb").read(); W=os.getcwd()
def find(o,n):
  if isinstance(o,dict):
    if o.get("name")==n and "uuid" in o: return o["uuid"]
    o=list(o.values())
  if isinstance(o,list):
    for v in o:
      r=find(v,n)
      if r: return r
try:
  for n,b in (("old",subprocess.check_output(["git","show","HEAD~1:"+T])),("new",K)):
    open(T,"wb").write(b)
    P=subprocess.Popen([W+"/build/windows-release/bin/plana_ms.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/tmp_gap/lookdev_day.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=0
    def call(m,a={}):
      global N; N+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N,"method":m,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline(); assert l,"ended"
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==N: assert "error" not in j,j; return j
    try:
      u=find(call("world_query"),"Character"); call("sim_step",{"frames":60})
      for f in range(41):
        call("entity_patch",{"uuid":u,"components":{"Transform":{"position":[-1.0+0.04*f,0.0,5.0]}}}); call("sim_step",{"frames":1})
      call("render_capture",{"output_path":"capture/run_tmp.png"}); Image.open(max(glob.glob(W+"/scratch/**/run_tmp.png",recursive=True),key=os.path.getmtime)).convert("RGB").save(f"scratch/shots/run_{n}.png")
    finally: P.kill()
finally: open(T,"wb").write(K)
