import subprocess,json,os,re,shutil
def go(scene,cfg,patch):
  shutil.rmtree("content/config",ignore_errors=True)
  if cfg: os.makedirs("content/config"); json.dump({"schema_version":1,"values":{"screen_reflection_quality":"High"}},open("content/config/render.json","w"))
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/{scene}.scene.json","--width","640","--height","360","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding="utf8"); L=[]
  def call(n,m,a):
    P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: L.append(l); continue
      if j.get("id")==n: return j
  if patch: print(str(call(1,"tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}))[:300])
  for w in(3,30):
    call(5,"sim_step",{"frames":w}); s=json.dumps(call(2,"perf_inspect",{})); print(scene,"cfg",cfg,"patch",patch,"after",w,sorted(set(re.findall(r"(ScreenReflection\w+|LightVis\w+|RayScene\w+)",s))),flush=True)
  P.kill(); shutil.rmtree("content/config",ignore_errors=True); print([x for x in L if "WARN" in x or "ERROR" in x])
go("tmp_seg/day0",True,False); go("tmp_seg/day0",False,True); go("tmp_gap/lookdev_day",True,False)
