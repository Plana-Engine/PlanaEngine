import sys; sys.argv=["x","night","none"]
src=open("C:/PlanaEngine.worktrees/rays/scratch/audit2.py").read(); exec(src[:src.index("V=[(")] if "OLD=" not in src else src[:src.index("OLD=")])
T="TaaResolve.slang"
V={"no wire":[(T,"LineMemory = IsThinWire(Pixel) ? WireMemory : max(","LineMemory = max(")],
"no highlight":[(T,": IsThinHighlight(Pixel)                    ? HighlightMemory",": false ? HighlightMemory")],
"no memory":[(T,"if (MovesTogether(Pixel, Velocity)) {","if (false) {")],
"no thin surface":[(T,"IsThinSurface(NearestSurface) ? ThinSurfaceCurrentWeight : max(Push.BlendFactor, 0.05)","max(Push.BlendFactor, 0.05)")],
"none of them":[(T,"if (MovesTogether(Pixel, Velocity)) {","if (false) {"),(T,"IsThinSurface(NearestSurface) ? ThinSurfaceCurrentWeight : max(Push.BlendFactor, 0.05)","max(Push.BlendFactor, 0.05)")]}
try:
  for n,e in [("base",())]+list(V.items())+[("base2",())]:
    m,_=run("taa_"+n,{},None,e); print("%-16s TaaResolvePass %.3f  sum %.2f"%(n,m["TaaResolvePass"],sum(m.values())),flush=True)
finally: os.path.exists(tmp) and os.remove(tmp)
