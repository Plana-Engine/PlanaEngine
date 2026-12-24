# portcmp.py: the port against the prototype, same scene, same frames
import subprocess,json,os,glob,sys,numpy as np
from PIL import Image
RUN=[("port","C:/PlanaEngine.worktrees/rays","plana_all.exe"),("proto","C:/PlanaEngine.worktrees/reflections","plana_color.exe")]
SC=sys.argv[1:] or ["city_alley/lookdev_night","tmp_rect3/live"]
for s in SC:
  I={}
  for n,d,e in RUN:
    P=subprocess.Popen([f"{d}/build/windows-release/bin/{e}","--render","--no-validation","--no-hot-reload","--content-root","C:/PlanaEngine.worktrees/rays/content","--scene",f"engine://local/scenes/{s}.scene.json","--width","1280","--height","720","--frames","0","--mcp"],cwd=d,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); k=0
    def call(m,a):
      global k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline(); assert l,"engine closed"
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==k: assert "error" not in j,j; return j
    try:
      call("tuning_patch",{"domain":"render","patch":{"auto_exposure_enabled":False}}) if "rect3" in s else None
      call("sim_step",{"frames":90}); call("render_capture",{"output_path":f"capture/pc_{n}.png"})
      f=max(glob.glob(f"{d}/**/pc_{n}.png",recursive=True),key=os.path.getmtime); I[n]=np.asarray(Image.open(f).convert("RGB")).astype(float)
    finally: P.kill()
  D=np.abs(I["port"]-I["proto"]); B=D[:720,:1280].reshape(90,8,160,8,3).mean((1,3)); print(s,"mean %.3f  99%% of 8x8 blocks %.2f"%(D.mean(),np.percentile(B,99)),"mean brightness %.2f %.2f"%(I["port"].mean(),I["proto"].mean()),flush=True)
  Image.fromarray(np.vstack([I["port"],I["proto"],np.clip(D*8,0,255)]).astype(np.uint8)).save(f"scratch/portcmp_{s.replace('/','_')}.png")
