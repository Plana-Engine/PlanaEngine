import subprocess,json,os,re,sys,shutil
T="engine/render/shaders/TaaResolve.slang"; K=open(T,encoding="utf8",newline="").read()
B="FILTER_CURRENT=false,COUNTED=false,DILATE=false"
V={"raw":("MAX_COUNT=0.0,FILTER_CURRENT=false",{}),"old":("TAPS=0,"+B,{}),"l3":(B,{}),"fsr":("",{"PLANA_FSR":"1"})}
SHOW="--schema" in sys.argv
os.makedirs("scratch/ghost",exist_ok=True)
def run(n,env):
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene","engine://local/scenes/tmp_gap/lookdev_day.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",env=dict(os.environ,**env)); N=[0]
  def call(m,a={},method=None):
    N[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N[0],"method":method or m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N[0]: return j
  try:
    if SHOW:
      t=call("tools/list"); 
      for x in t["result"]["tools"]:
        if x["name"] in("render_capture","entity_patch"): print(x["name"],json.dumps(x["inputSchema"]["properties"])[:900])
      print(json.dumps(call("entity_inspect",{"entity":"Character"}))[:500]); return
    q=call("world_query",{}); u=next(re.findall(r"[0-9a-f-]{36}",json.dumps(e))[0] for e in (lambda f:f(f,q))(lambda f,o:sum((f(f,v) for v in (o.values() if isinstance(o,dict) else o)),[o] if isinstance(o,dict) and o.get("name")=="Character" else []) if isinstance(o,(dict,list)) else [])); call("sim_step",{"frames":60})
    for f in range(41):
      x=-1.0+0.04*f
      r=call("entity_patch",{"uuid":u,"components":{"Transform":{"position":[x,0.0,5.0]}}}); assert "error" not in r,r
      call("sim_step",{"frames":1})
    r=call("render_capture",{"output_path":f"capture/ghost_{n}.png"}); print(n,json.dumps(r)[:200])
  finally: P.kill()
try:
  for n,(c,e) in V.items():
    s=K
    for kv in filter(None,c.split(",")): a,b=kv.split("="); s=re.sub(rf"(static const \w+ {a} = )[^;]+;",rf"\g<1>{b};",s)
    open(T,"w",encoding="utf8",newline="").write(s); run(n,e)
    if SHOW: break
finally: open(T,"w",encoding="utf8",newline="").write(K)
