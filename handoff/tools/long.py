# steady walk of 430 frames and slow pan of 400 frames, both ending on a reference pose; name[:CONST=V,..][@ENV=V]
import json,os,re,subprocess,sys,copy
from pathlib import Path
R=Path("content/local/scenes"); q=json.load(open(R/"tmp_gap/walk.sequence.json",encoding="utf8"))
s=copy.deepcopy(q); k=s["tracks"][0]["keys"]; z=10.5-11.5*110/600
for key,yaw in zip(k,(-3-6.0,-3-6.0+0.9*10)): key["position"]=[-0.55,1.65,z]; key["rotation"]=[-1.0,yaw,0.0]
json.dump(s,open(R/"tmp_seg/pan.sequence.json","w",encoding="utf8"))   # 0.9 deg/s: 0.3 px a frame, at yaw -3 on frame 400
for d in("day","night"):
  w=json.load(open(R/f"tmp_gap/walk_{d}.scene.json",encoding="utf8"))
  for e in w["entities"]:
    if "SequencePlayer" in e["components"]: e["components"]["SequencePlayer"]["sequence"]="engine://local/scenes/tmp_seg/pan.sequence.json"
  json.dump(w,open(R/f"tmp_seg/pan_{d}.scene.json","w",encoding="utf8"))
T="engine/render/shaders/TaaResolve.slang"; K=open(T,encoding="utf8",newline="").read()
def run(n,env,d,scene,end,tag):
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene",scene,"--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8",env=dict(os.environ,**env)); N=[0]
  def call(m,a):
    N[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N[0],"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit("ended")
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N[0]: assert "error" not in j,j; return j
  try:
    call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}); call("sim_step",{"frames":end-2})
    for o in range(-2,3):
      call("render_capture",{"output_path":f"capture/{tag}_{d}_{n}_{o}.png"}); call("sim_step",{"frames":1})
  finally: P.kill()
try:
  for a in sys.argv[1:]:
    a,_,e=a.partition("@"); n,_,v=a.partition(":"); c=K; env=dict(x.split("=") for x in e.split(",") if x)
    for kv in filter(None,v.split(",")): x,y=kv.split("="); c,m=re.subn(rf"(static const \w+ {x} = )[^;]+;",rf"\g<1>{y};",c); assert m==1
    open(T,"w",encoding="utf8",newline="").write(c)
    for d in("day","night"): run(n,env,d,f"engine://local/scenes/tmp_gap/walk_{d}.scene.json",430,"walk"); run(n,env,d,f"engine://local/scenes/tmp_seg/pan_{d}.scene.json",400,"pan")
    print("done",n,flush=True)
finally: open(T,"w",encoding="utf8",newline="").write(K)
