# shadowcost.py <exe> <day|night> : cost of the shadow maps under several tunings, in one engine, measured twice each
import sys,json,subprocess,os,glob,statistics as st; sys.path.insert(0,"scratch"); import cachecost as c; from PIL import Image
exe,d,R,T=sys.argv[1:5]; VAR={"base":{}}
BASE={"sun_shadow_map_resolution":2048,"local_shadow_atlas_resolution":4096,"force_mesh_lod":-1}
# A mismatch between the executable and its shader folder hangs the GPU, and --no-validation hides it: check it first.
_k=subprocess.run([os.path.abspath(f"{R}/build/windows-release/bin/{exe}.exe"),"--render","--frames","3","--width","320","--height","180","--scene",f"engine://local/scenes/city_alley/lookdev_{d}.scene.json"],cwd=R,capture_output=True,text=True,encoding="utf8",errors="replace",timeout=90)
_o=_k.stdout+_k.stderr; assert _k.returncode==0 and "validation=true" in _o and "[ERROR]" not in _o,_o[-1500:]
P=subprocess.Popen([os.path.abspath(f"{R}/build/windows-release/bin/{exe}.exe"),"--render","--no-validation","--no-hot-reload","--scene",f"engine://local/scenes/city_alley/lookdev_{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],cwd=R,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); n=0
def call(m,a):
  global n; n+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    j=P.stdout.readline(); assert j,open("scratch/err.log",encoding="utf8",errors="replace").read()[-1500:]
    try: j=json.loads(j)
    except ValueError: continue
    if j.get("id")==n: assert "error" not in j,j; return j
try:
  for k in list(VAR)*2:
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High",**BASE,**VAR[k]}}); call("sim_step",{"frames":90}); S=[]
    for _ in range(12): call("sim_step",{"frames":8}); S.append(c.passes(call("perf_inspect",{}),{}))
    m={q:st.median(x.get(q,0) for x in S) for q in S[-1]}
    call("render_capture",{("output_path" if "bundle" in exe else "path"):"capture/s.png"}); f=max(glob.glob(R+"/**/captures/s.png",recursive=True),key=os.path.getmtime); Image.open(f).convert("RGB").save(f"scratch/rounds/rank/{T}_{d}.png")
    [print("%-42s %.3f"%(q,x)) for q,x in sorted(m.items(),key=lambda t:-t[1])[:34]] if k in VAR else 0
    print(d,k,"all %.2f csm %.3f local %.3f prepass %.3f lit %.3f trace %.3f resolve %.3f gilookup %.3f"%(sum(m.values()),sum(x for q,x in m.items() if q.startswith("Csm")),m.get("LocalShadowAtlasPass",0),m.get("DepthStencilPrepass",0),m.get("HdrPbrAndSkyboxPass",0),m.get("ScreenReflectionTracePass",0),m.get("ScreenReflectionResolvePass",0),m.get("GiLookupPass",0)),flush=True)
finally: P.kill()
