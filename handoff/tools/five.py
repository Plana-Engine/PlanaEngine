import glob,io,subprocess,numpy as np
from PIL import Image
N=glob.glob("scratch/g/c9cb994d*")[0]; O="scratch/g/7b8e9926b8d51f04be8cac9ba71140ac987bf716"
S=lambda ref,n:Image.open(io.BytesIO(subprocess.check_output(["git","show",f"{ref}:tests/golden/{n}_320x240.png"]))).convert("RGB")
L=lambda p:Image.open(p).convert("RGB"); a=lambda x:np.asarray(x).astype(int); rows=[]
for n in "lookdev_day_medium lookdev_day_medium_fxaa lookdev_day_medium_taa lookdev_night_face cli_point_shadow agent_scene horror_lobby_flashlight".split():
  try: new=L(f"{N}/golden_{n}_320x240.png")
  except FileNotFoundError: print(n,"not yet"); continue
  t=[S("ed4af1aee",n),S("origin/main",n)]
  try: t.append(L(f"{O}/golden_{n}_320x240.png"))
  except FileNotFoundError: t.append(None)
  for lab,x in zip(("main now","approved B"),t[1:]):
    if x is None: print(n,lab,"none"); continue
    d=np.abs(a(new)-a(x)).max(-1); ys,xs=np.where(d>8); print(f"{n:26s} {lab:11s} mean {d.mean():.3f} max {d.max()} >8 {(d>8).mean()*100:.3f}%",(xs.min(),ys.min(),xs.max(),ys.max()) if len(xs) else "")
  if n[:3] in("loo","cli"): rows.append((t[1],t[2],new))
r=Image.new("RGB",(3*646,5*486))
for i,t in enumerate(rows):
  for j,x in enumerate(t): r.paste(x.resize((640,480),0),(j*646,i*486))
r.save("scratch/rounds/rank/s.png")
