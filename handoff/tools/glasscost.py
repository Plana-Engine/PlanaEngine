# glass.py mode.. : window glass prototype. now | alpha (specular not scaled by opacity) | rays (that plus a mirror ray)
import sys,json,subprocess,os,glob,statistics as st,numpy as np
sys.path.insert(0,"scratch"); import cachecost as c
from PIL import Image
F="engine/render/shaders/PbrLit.slang"; K=open(F,encoding="utf8",newline="").read()
def patched(mode): return K
V={"window":((0.7,1.6,8.6),(0.0,90.0,0.0)),"oblique":((-1.2,1.6,13.2),(0.0,28.0,0.0)),"factory":((-1.5,1.6,15.5),(4.0,-58.0,0.0)),"wide":((-0.9,1.7,11.4),(1.19,-4.57,0.0)),"close":((-1.6,1.7,12.3),(0.0,50.0,0.0))}
def run(mode,d):
  open(F,"w",encoding="utf8",newline="").write(patched(mode))
  os.path.exists('scratch/noglass') and os.remove('scratch/noglass')
  if mode.startswith('off'): open('scratch/noglass','w').close()
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana_sw.exe"),"--render","--no-validation","--no-hot-reload","--content-root","../rays/content","--scene",f"engine://local/scenes/tmp_sun/{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); n=0
  def call(m,a):
    nonlocal n; n+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit(open("scratch/err.log",encoding="utf8",errors="replace").read()[-1500:])
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n: assert "error" not in j,j; return j
  def find(o,q):
    if isinstance(o,dict):
      if o.get("name")==q and "uuid" in o: return o["uuid"]
      o=list(o.values())
    if isinstance(o,list):
      for v in o:
        r=find(v,q)
        if r: return r
    if isinstance(o,str) and q in o and o[:1] in "{[": return find(json.loads(o),q)
  try:
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); cam=find(call("world_query",{}),"Shot_Wide"); assert cam
    for v,(p,r) in ((k,q) for k,q in V.items() if not os.environ.get('ONLY') or k in os.environ['ONLY'].split(',')):
      call("entity_patch",{"uuid":cam,"components":{"Transform":{"position":p,"rotation":r}}}); call("sim_step",{"frames":70}); S=[]
      for _ in range(4): call("sim_step",{"frames":8}); S.append(c.passes(call("perf_inspect",{}),{}))
      call("render_capture",{"output_path":"capture/s.png"}); f=max(glob.glob("**/captures/s.png",recursive=True),key=os.path.getmtime)
      Image.open(f).convert("RGB").save(f"scratch/glass_{d}_{v}_{mode}.png")
      N=("DepthStencilPrepass","ReflectionDepthCopyPass","GlassNormalRoughnessPass","ScreenReflectionTracePass","ScreenReflectionResolvePass","HdrOpaquePbrPass","HdrTransparentPbrPass"); print(mode,d,v,"all %.2f"%st.median(sum(x.values()) for x in S)," ".join("%s %.3f"%(k[:16],st.median(x.get(k,0) for x in S)) for k in N),flush=True)
  finally: P.kill()
if __name__=="__main__":
  M=sys.argv[1].split(","); D=sys.argv[2].split(",")
  try:
    for d in D:
      for m in M: run(m,d)
      if not os.environ.get("ONLY"): Image.fromarray(np.vstack([np.hstack([np.asarray(Image.open(f"scratch/glass_{d}_{v}_{m}.png").resize((800,450))) for m in M]) for v in V])).save(f"scratch/glass_{d}.png")
  finally: open(F,"w",encoding="utf8",newline="").write(K)
