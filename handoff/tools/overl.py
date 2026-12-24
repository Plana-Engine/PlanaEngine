import sys; sys.path.insert(0,"scratch"); from over import *
for tag,f in(("walk",430),("pan",110)):
  for d in("day","night"):
    ref=g(f"scratch/lookdev/truth/{d}_r{f}.png"); e={o:np.abs(g(f"scratch/captures/{tag}_{d}_raw_{o}.png")-ref).mean() for o in range(-2,3)}; o=min(e,key=e.get); ok=near(g(f"scratch/captures/{tag}_{d}_raw_{o}.png"),ref); print(tag,d,"best offset",o,{k:round(v,2) for k,v in e.items()})
    for n in("old","new","dering","fsr"): print("  %-7s darker %.2f%% by %.1f, brighter %.2f%% by %.1f"%(n,*over(g(f"scratch/captures/{tag}_{d}_{n}_{o}.png"),ref,ok)),flush=True)
