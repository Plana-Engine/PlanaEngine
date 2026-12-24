import subprocess,json,os,glob
from PIL import Image
W=os.getcwd().replace("\\","/")
S={"indoor":"engine://scenes/lookdev_indoor.scene.json","looknight":"engine://scenes/lookdev_night.scene.json","alley":"engine://local/scenes/tmp_gap/lookdev_night.scene.json"}
for n,s in S.items():
  P=subprocess.Popen([W+"/build/windows-release/bin/plana_kn.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",s,"--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=0
  def call(m,a={}):
    global N; N+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N,"method":m,"params":a})+"\n"); P.stdin.flush()
    while True:
      l=P.stdout.readline(); assert l,"ended"
      try: j=json.loads(l)
      except ValueError: continue
      if j.get("id")==N: assert "error" not in j,j; return j
  try:
    for r in (2048,4096,8192):
      call("tuning_patch",{"domain":"render","patch":{"local_shadow_atlas_resolution":r}}); call("sim_step",{"frames":90}); call("render_capture",{"output_path":"capture/atlas_tmp.png"})
      Image.open(max(glob.glob(W+"/scratch/**/atlas_tmp.png",recursive=True),key=os.path.getmtime)).convert("RGB").save(f"scratch/shots/atlas_{n}_{r}.png")
  finally: P.kill()
import numpy as np
o=Image.new("RGB",(1660,1420)); B={"indoor":(400,740,1000,1080),"looknight":(860,840,1560,1080),"alley":(0,300,1920,1080)}
for k,(n,b) in enumerate(B.items()):
  for i,r in enumerate((2048,4096,8192)):
    a=Image.open(f"scratch/shots/atlas_{n}_{r}.png"); o.paste(a.crop(b).resize((550,470)),(i*555,k*475))
  d=np.abs(np.asarray(Image.open(f"scratch/shots/atlas_{n}_2048.png")).astype(int)-np.asarray(Image.open(f"scratch/shots/atlas_{n}_4096.png"))).max(2); print(n,"moved >16:",(d>16).mean()*100,"%")
o.save("scratch/shots/atlas.png")
