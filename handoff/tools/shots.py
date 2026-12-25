# shots.py <name> [exe]: the five cameras of the alley, day and night, reflections High, in rounds/s_<name>
import json,subprocess,os,sys
W="C:/PlanaEngine.worktrees/lightbase"; O="C:/PlanaEngine.worktrees/rays/scratch/rounds/s_"+sys.argv[1]; os.makedirs(O,exist_ok=True); exe=sys.argv[2] if len(sys.argv)>2 else "plana.exe"
D=W+"/content/local/scenes/"; J=[]
def flush():
  for n,p in J:
    o=p.communicate(timeout=250)[0]; print(n,p.returncode,"" if p.returncode==0 else o[-300:],flush=True)
  J.clear()
for d in("day","night"):
  for s in("Wide","Behind","Medium","Wall","Ground"):
    t=json.load(open(D+f"city_alley/lookdev_{d}.scene.json",encoding="utf8")); f=False
    for e in t["entities"]:
      c=e.get("components",{}).get("Camera")
      if c is not None: c["is_active"]=e["name"]=="Shot_"+s; f|=c["is_active"]
    assert f; json.dump(t,open(D+f"tmp_gap/s_{d}_{s}.scene.json","w",encoding="utf8"))
    J.append((d+s,subprocess.Popen([W+"/build/windows-release/bin/"+exe,"--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/s_{d}_{s}.scene.json","--width","1920","--height","1080","--rpc",'{"jsonrpc":"2.0","id":1,"method":"tuning_patch","params":{"domain":"render","patch":{"screen_reflection_quality":"High"}}}',"--frames","150","--capture",f"{O}/{d}_{s}.png"],stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding="utf8",errors="replace",cwd=W)))
    if len(J)==3: flush()
flush()
