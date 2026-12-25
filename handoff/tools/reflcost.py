# reflcost.py <day|night> <variants>: GPU ms of the reflection and fog passes with sr_<variant>.slang
s=open('C:/PlanaEngine.worktrees/rays/scratch/rulecost.py').read(); i=s.index('\nfor n,e in V.items()'); import sys; vs=sys.argv[2:]; sys.argv=[sys.argv[0],sys.argv[1],'refl']; exec(s[:i])
F=R+"/engine/render/shaders/ScreenReflections.slang"; H="C:/PlanaEngine.worktrees/rays/scratch/hk/sr_%s.slang"; old=open(F,"rb").read()
try:
  for v in vs: open(F,"wb").write(open(H%v,"rb").read()); m=one(v,[]); print(v,"sum %.2f"%sum(m.values()),{k:round(x,3) for k,x in m.items() if "Reflection" in k or "FogInject" in k},flush=True)
finally: open(F,"wb").write(old)
