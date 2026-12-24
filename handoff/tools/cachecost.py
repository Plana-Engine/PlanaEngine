import subprocess,json,os,statistics as st,sys
def passes(d,o):
  if isinstance(d,dict):
    if "name" in d and "duration_ms" in d: o[d["name"]]=d["duration_ms"]
    for v in d.values(): passes(v,o)
  elif isinstance(d,list):
    for v in d: passes(v,o)
  return o
def run(exe,scene,env,extra=()):
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/"+exe),"--render","--no-validation","--no-hot-reload","--scene",scene,"--width","1920","--height","1080","--frames","0","--mcp",*extra],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",env=dict(os.environ,**env))
  def call(n,m,a):
    P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n: return j
  try:
    call(1,"tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); call(2,"sim_step",{"frames":100}); S=[]; raw=None
    for k in range(8): call(50+k,"sim_step",{"frames":8}); raw=call(10+k,"perf_inspect",{}); S.append(passes(raw,{}))
    return S,raw
  finally: P.kill()
if __name__=="__main__":
  for exe,sc,ex in(("plana.exe","engine://local/scenes/tmp_gap/lookdev_night.scene.json",("--content-root","content")),("plana_horror_sample.exe",sys.argv[1],())):
    R={}
    for rep in range(2):
      for n,e in(("cache",{}),("nocache",{"NOCACHE":"1"})):
        S,raw=run(exe,sc,e,ex); R.setdefault(n,[]).extend(S)
    for n,S in R.items():
      m=lambda f:st.median(sum(v for q,v in r.items() if f(q)) for r in S)
      print(sc.split("/")[-1],n,"all %.2f"%m(lambda q:True),"local shadow %.3f"%m(lambda q:"LocalShadow" in q),"cull %.3f"%m(lambda q:"Cull" in q),"sun %.3f"%m(lambda q:"CsmShadow" in q),flush=True)
