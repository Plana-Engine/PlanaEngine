import sys,subprocess,json,os,statistics as st,numpy as np
sys.path.insert(0,"scratch"); import cachecost as c
from PIL import Image
rows=[]
for exe,sc in(("plana_third_person_sample.exe","game://scenes/"+sys.argv[1]),("plana_first_person_sample.exe","game://scenes/"+sys.argv[2]),("plana_horror_sample.exe","game://scenes/horror_sample.scene.json")):
  P=subprocess.Popen([os.path.abspath("build/windows-release/bin/"+exe),"--render","--no-validation","--no-hot-reload","--scene",sc,"--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); n=0
  def call(m,a):
    global n; n+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline()
      if not l: raise SystemExit(exe+open("scratch/err.log",encoding="utf8",errors="replace").read()[-700:])
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==n: return j
  try:
    im=[]; call("sim_step",{"frames":90})
    for rt in(False,True,False,True):
      call("tuning_patch",{"domain":"render","patch":{"ray_traced_sun_shadows":rt}}); call("sim_step",{"frames":60}); S=[]
      for _ in range(6): call("sim_step",{"frames":8}); S.append(c.passes(call("perf_inspect",{}),{}))
      print(exe,rt,"all %.2f"%st.median(sum(r.values()) for r in S),{q:round(v,3) for q,v in S[-1].items() if "Sun" in q or "RayScene" in q})
      if len(im)<2:
        r=call("render_capture",{"output_path":"capture/s.png"}); import glob
        f=max(glob.glob("**/captures/s.png",recursive=True),key=os.path.getmtime); im.append(np.asarray(Image.open(f).convert("RGB").resize((960,540))))
    rows.append(np.hstack(im))
  finally: P.kill()
Image.fromarray(np.vstack(rows)).save("scratch/dif.png")
