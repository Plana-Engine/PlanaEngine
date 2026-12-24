import subprocess,json,os,re,statistics as st
T="engine/render/shaders/PbrLit.slang"; K=open(T,encoding="utf8",newline="").read()
OLD_="TAPS=0,FILTER_CURRENT=false,COUNTED=false,DILATE=false"
V={"hard":("PASS=false",{"R":""}),"pass":("",{"R":""})}
T2="engine/render/shaders/LocalLighting.slang"; K2=open(T2,encoding="utf8",newline="").read()
def passes(d,o):
  if isinstance(d,dict):
    if "name" in d and "duration_ms" in d: o[d["name"]]=d["duration_ms"]
    for v in d.values(): passes(v,o)
  elif isinstance(d,list):
    for v in d: passes(v,o)
  return o
def run(d,env):
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/tmp_gap/lookdev_{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",env=dict(os.environ,**env))
  def call(n,m,a):
    P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("engine ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n: return j
  try:
    call(1,"tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); call(2,"sim_step",{"frames":120}); S=[]
    for k in range(8): call(50+k,"sim_step",{"frames":10}); S.append(passes(call(10+k,"perf_inspect",{}),{}))
    return S
  finally: P.kill()
A={}
try:
  for rep in range(2):
    for n,(c,e) in V.items():
      s=K
      for kv in filter(None,c.split(",")): a,b=kv.split("="); s=re.sub(rf"(static const \w+ {a} = )[^;]+;",rf"\g<1>{b};",s)
      open(T,"w",encoding="utf8",newline="").write(s)
      s2=K2
      for kv in filter(None,e["R"].split(",")): a,b=kv.split("="); s2,m=re.subn(rf"(static const \w+ {a} = )[^;]+;",rf"\g<1>{b};",s2); assert m==1
      open(T2,"w",encoding="utf8",newline="").write(s2)
      for d in("day","night"): A.setdefault((n,d),[]).extend(run(d,e))
finally: open(T,"w",encoding="utf8",newline="").write(K); open(T2,"w",encoding="utf8",newline="").write(K2)
for k,R in A.items():
  print(*k,"frame %.2f"%st.median(sum(r.values()) for r in R),{q:round(st.median(r.get(q,0) for r in R),3) for q in R[0] if R[0][q]>.15 and "Hdr" in q},{q:round(st.median(r.get(q,0) for r in R),3) for q in R[0] if "Vis" in q})
