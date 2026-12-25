# sunproto.py <day|night>: one shadow cascade, and glass / toon tracing their sun shadow in the lit pass instead of reading it
import sys; d=sys.argv[1]; src=open("C:/PlanaEngine.worktrees/rays/scratch/audit2.py").read(); src=src.replace("for v in o.values(): walk(v)","\n      if \"Camera\" in o.get(\"components\",{}): o[\"components\"][\"Camera\"][\"is_active\"]=o.get(\"name\")==CAM\n      for v in o.values(): walk(v)"); CAM=sys.argv[2]; exec(src[:src.index("OLD=")])
P="PbrLit.slang"
INC=[(P,'#include "ToonShading.slang"\n','#include "ToonShading.slang"\n[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];\n[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;\n#include "SceneRays.slang"\nfloat TraceSun(GpuSceneGlobals G, float3 P, float3 N, float3 L) {\n    if (dot(N, L) <= 0.0) { return 0.0; }\n    return TraceBlocker(G, P + N * (0.005 + 0.001 * length(P)), L, 1.0e4, RayMaskShadowCaster).hasValue ? 0.0 : 1.0;\n}\n')]
GL=[(P,"                            float3 GeomNormal, float3 LightDirection) {\n    if (Globals.SunVis","                            float3 GeomNormal, float3 LightDirection) {\n    if (ShadesGlass) { return TraceSun(Globals, CameraRelativePosition, GeomNormal, LightDirection); }\n    if (Globals.SunVis")]
TO=[(P,"Key.CastShadow = EvaluateDirectionalShadow(Globals, P, GeomN, Key.L, Character);","Key.CastShadow = TraceSun(Globals, P, GeomN, Key.L);")]
C={"shadow_cascade_count":1}
A=lambda f:np.asarray(Image.open(f).convert("RGB")).astype(float)
try:
  b=None
  for n,s,e in [("c base",None,()),("p cascade1",C,()),("p glass",C,INC+GL),("p cascade2",{"shadow_cascade_count":2},())]:
    m,f=run(n+" "+CAM,{},s,e); t=sum(m.values())
    if b is None: b,bf=m,f
    x=abs(A(f)-A(bf)); print("%-14s sum %.2f (%+.2f) px>8 %.2f%% "%(n,t,t-sum(b.values()),(x.max(2)>8).mean()*100)," ".join("%s %+.2f"%(q,m.get(q,0)-b.get(q,0)) for q in sorted(set(m)|set(b)) if abs(m.get(q,0)-b.get(q,0))>.01),flush=True)
finally: os.path.exists(tmp) and os.remove(tmp)
