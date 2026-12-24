# fly.py day,night mode..: firefly treatments of the reflection filter against "truth" (256 unfiltered frames averaged)
import sys,json,subprocess,os,glob,statistics as st,numpy as np
sys.path.insert(0,"scratch"); import cachecost as c
from PIL import Image
F="engine/render/shaders/ScreenReflections.slang"; K=open(F,encoding="utf8",newline="").read()
A=K.index("float4 FilterTrace("); B=K.index("// Filters the noisy trace over its neighbours and over the frames.")
WIDE='''float4 FilterTrace(float2 Uv, float CenterZ, float4 CenterNormalRoughness, float Spread) {
    const float DepthTolerance = max(CenterZ * 0.03, 0.01);
    const float Alpha = CenterNormalRoughness.a * CenterNormalRoughness.a;
    const float Hit = LoadReflection(Push.HitDistanceBindless, Uv).r;
    // The lobe's footprint on the surface, in pixels.
    const float PixelsPerRadian = 0.5 / (Push.OutputInverseResolution.y * TANHALF);
    const float Radius = clamp(Alpha * RSCALE * PixelsPerRadian * Hit / (Hit + CenterZ), 1.0, RMAX);
    const float Turn = 2.0 * Pi * InterleavedGradientNoise(floor(Uv / Push.OutputInverseResolution) + 5.588 * float(Push.NoiseFrame % 64u));
    float4 Taps[TAPS + 1];
    float Weights[TAPS + 1];
    Taps[0] = LoadReflection(Push.SourceBindless, Uv);
    Weights[0] = 1.0;
    float LumaSum = 0.0; float Count = 1e-4;
    for (uint Tap = 0u; Tap < TAPS; ++Tap) {
        const float Angle = Turn + float(Tap) * 2.39996323;
        const float2 Pixel = float2(cos(Angle), sin(Angle)) * sqrt((float(Tap) + 0.5) / float(TAPS)) * Radius;
        const float2 TapUv = (floor(Uv / Push.OutputInverseResolution + Pixel) + 0.5) * Push.OutputInverseResolution;
        const float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapUv));
        const float4 TapNormal = SampleNormalRoughness(TapUv);
        Taps[Tap + 1] = LoadReflection(Push.SourceBindless, TapUv);
        Weights[Tap + 1] = Spread * saturate(1.0 - abs(TapZ - CenterZ) / DepthTolerance) *
            saturate(dot(TapNormal.xyz, CenterNormalRoughness.xyz) * 4.0 - 3.0) * saturate(1.0 - abs(TapNormal.a - CenterNormalRoughness.a) * 4.0);
    }
    float4 Sum = 0.0; float WeightSum = 0.0;
    for (uint I = 0u; I <= TAPS; ++I) {
        LIMIT
        Sum += Taps[I] * Weights[I];
        WeightSum += Weights[I];
    }
    return Sum / WeightSum;
}

'''
def wide(r,m,t,lim=""): return WIDE.replace("TANHALF","Push.HalfSlopeY").replace("RSCALE",str(r)).replace("RMAX",str(m)).replace("TAPS",f"{t}u").replace("LIMIT",lim)
# each tap is held to LIM times the mean of the others
def lim(k): return ("float Others = 0.0; float OthersWeight = 1e-4; for (uint J = 0u; J <= TAPSu; ++J) { if (J != I) { Others += dot(Taps[J].rgb, float3(0.2126, 0.7152, 0.0722)) * Weights[J]; OthersWeight += Weights[J]; } }"
  f" const float Own = dot(Taps[I].rgb, float3(0.2126, 0.7152, 0.0722)); const float Most = {k} * Others / OthersWeight + 0.02; if (Spread >= 1.0 && Own > Most) {{ Taps[I].rgb *= Most / Own; }}")
MODES={"impl":lambda:K,"off":lambda:K.replace("static const float AccumulatedShare = 0.93;","static const float AccumulatedShare = 0.0;").replace("    const float4 Current = FilterTrace(Uv, CenterZ, CenterNormalRoughness, Spread);","    const float4 Current = LoadReflection(Push.SourceBindless, Uv);")}
def mk(r,m,t,k=None):
  body=wide(r,m,t,lim(k).replace("TAPSu",f"{t}u") if k else ""); s=K[:A]+body+K[B:]
  return s
def truth():
  s=K.replace("    const float4 Current = FilterTrace(Uv, CenterZ, CenterNormalRoughness, Spread);","    const float4 Current = LoadReflection(Push.SourceBindless, Uv);")
  a="    History.rgb = clamp(History.rgb, Mean - Range, Mean + Range);\n"; assert a in s
  return s.replace(a,"").replace("AccumulatedShare = 0.93","AccumulatedShare = 0.97")
MODES["truth"]=truth
MODES.update({"w8":lambda:mk(1.0,12.0,8),"w8l":lambda:mk(1.0,12.0,8,8.0),"w8m":lambda:mk(2.0,24.0,8,8.0),"w12l":lambda:mk(2.0,24.0,12,4.0)})
V={"oblique":((-1.2,1.6,13.2),(0.0,28.0,0.0)),"ground":((0.6,0.3,2.6),(4.2,9.6,0.0))}

R="engine/render/shaders/RayHitShading.slang"; KR=open(R,encoding="utf8",newline="").read()
import atexit
Y="engine/render/shaders/ScreenReflectionRays.slang"; KY=open(Y,encoding="utf8",newline="").read()
def putr(m):
  t=KR
  if m.startswith("e"):
    a="    if (Material.ShadingModel == ShadingModelUnlit) {"; assert t.count(a)==1
    t=t.replace(a,"    if (KillBright && dot(Emissive, float3(0.2126, 0.7152, 0.0722)) > %s) { Emissive = float3(0.0, 0.0, 0.0); }\n"%m[1:]+a)
    t=t.replace('#include "SceneRays.slang"','#include "SceneRays.slang"\nstatic bool KillBright = false;')
  open(R,"w",encoding="utf8",newline="").write(t)
  y=KY
  if m.startswith("e"):
    a="    bool BackFace;\n    ReflectionOutput Out;"; assert y.count(a)==1; y=y.replace(a,"    KillBright = Reflection.Roughness > 0.15;\n"+a)
  open(Y,"w",encoding="utf8",newline="").write(y)
atexit.register(lambda:putr("x"))
MODES.update({"w32":lambda:mk(1.0,32.0,8),"w32t":lambda:mk(1.0,32.0,16),"w32l":lambda:mk(1.0,32.0,8,16.0)})
def rec(k,step,first=1.5,long=1.0):
  t=K
  def r(a,b):
    nonlocal t; assert t.count(a)==1,a; t=t.replace(a,b)
  r("const float Radius = 1.0 + Spread;","const float Radius = %s;"%first)
  r("float2(float(Dx), float(Dy)) * 2.0 * Push.OutputInverseResolution","float2(float(Dx), float(Dy)) * %s * Push.OutputInverseResolution"%step)
  r("    Out.Color = lerp(Current, History, AccumulatedShare * HistoryShare);","    const float Blur = %s * Spread;\n"%k+("    History.rgb = lerp(History.rgb, Mean, Blur * %s);\n"%long if long else "")+"    Out.Color = lerp(Current, History, AccumulatedShare * HistoryShare);")
  r("lerp(Current.rgb, PreviousRecent.rgb, RecentShare * HistoryShare)","lerp(Current.rgb, lerp(PreviousRecent.rgb, Mean, Blur), RecentShare * HistoryShare)")
  return t
MODES.update({"rec0":lambda:rec(0.0,1.5),"rec5":lambda:rec(0.5,1.5,long=0.2),"rec10":lambda:rec(1.0,1.5,long=0.2),"rec10l":lambda:rec(1.0,1.5,long=1.0)})
MODES["new"]=lambda:open("scratch/impl.slang",encoding="utf8",newline="").read()
MODES["old"]=lambda:open("scratch/old.slang",encoding="utf8",newline="").read()
def disc(taps,rmax):
  t=open("scratch/impl.slang",encoding="utf8",newline="").read()
  a=t.index("    for (int Dy = -2; Dy <= 2; ++Dy) {"); b=t.index("    const float3 Mean = Sum / WeightSum;")
  t=t[:a]+"""    const float LobeRadius = LobeRadiusPixels(CenterNormalRoughness.a, CenterZ, HitDistance);
    const float DiscRadius = clamp(LobeRadius, 3.0, %s);
    const float Turn = 2.0 * Pi * frac(InterleavedGradientNoise(Input.Position.xy) + float(Push.NoiseFrame) * 0.61803399);
    for (uint TapIndex = 0u; TapIndex < %du; ++TapIndex) {
        const float Angle = Turn + float(TapIndex) * 2.39996323;
        const float2 Offset = float2(cos(Angle), sin(Angle)) * sqrt((float(TapIndex) + 0.5) / %d.0) * DiscRadius * Push.OutputInverseResolution;
        const float4 Tap = LoadReflection(Push.RecentBindless, HistoryUv + Offset);
        const float Weight = SamePlaneShare(ViewPositionFromUv(Uv + Offset, Tap.a), RecentPosition, ViewNormal) *
                             SameLobeShare(SampleNormalRoughness(Uv + Offset), CenterNormalRoughness);
        Sum += Tap.rgb * Weight;
        SquareSum += Tap.rgb * Tap.rgb * Weight;
        WeightSum += Weight;
    }
"""%(rmax,taps,taps)+t[b:]
  return t
for q in((8,8),(8,16),(12,16),(8,32)): MODES["d%d_%d"%q]=lambda q=q:disc(q[0],float(q[1]))
FT=lambda t:t.replace("frac(InterleavedGradientNoise(Input.Position.xy) + float(Push.NoiseFrame) * 0.61803399)","frac(float(Push.NoiseFrame) * 0.61803399)")
for q in((8,8),(8,16),(8,32)): MODES["f%d_%d"%q]=lambda q=q:FT(disc(q[0],float(q[1])))
for x in ("e0.0","e10.0","e40.0","e200.0"): MODES[x]=lambda:K
BOX={"oblique":(90,140,170,290),"wide":(200,700,700,1000),"ground":(100,600,250,700)}
lin=lambda f:(lambda a:np.where(a<=.04045,a/12.92,((a+.055)/1.055)**2.4))(np.asarray(Image.open(f).convert("RGB")).astype(float)/255)
def run(d,modes):
  for m in modes:
    open(F,"w",encoding="utf8",newline="").write(MODES[m]()); putr(m)
    P=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana"+os.environ.get("X","")+".exe"),"--render","--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/tmp_sun/{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/err.log","w"),text=True,encoding="utf8"); n=[0]
    def call(q,a):
      n[0]+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n[0],"method":q,"params":a})+"\n"); P.stdin.flush()
      while True:
        l=P.stdout.readline()
        if not l: raise SystemExit(open("scratch/err.log",encoding="utf8",errors="replace").read()[-1500:])
        try: j=json.loads(l)
        except ValueError: continue
        if j.get("id")==n[0]: assert "error" not in j,j; return j
    try:
      call("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High","auto_exposure_enabled":False}}); cam=find(call("world_query",{}),"Shot_Wide")
      for v,(p,r) in V.items():
        call("entity_patch",{"uuid":cam,"components":{"Transform":{"position":p,"rotation":r}}}); call("sim_step",{"frames":60}); S=[]
        for _ in range(4): call("sim_step",{"frames":8}); S.append(c.passes(call("perf_inspect",{}),{}))
        acc=0; N=12 if m=="truth" else 1
        for _ in range(N): call("render_capture",{"output_path":"capture/s.png"}); acc=acc+lin(max(glob.glob("**/captures/s.png",recursive=True),key=os.path.getmtime))/N
        np.save(f"scratch/fly_{d}_{v}_{m}.npy",acc.astype("f4")); g=lambda a:np.clip(a,0,1)**(1/2.2)*255
        a=g(acc).mean(2); hp=a-sum(np.roll(a,(i,j),(0,1)) for i in range(-3,4) for j in range(-3,4))/49; x0,y0,x1,y1=BOX[v]
        print(d,v,m,"refl %.3f ms"%st.median(sum(t for q,t in x.items() if "eflection" in q) for x in S),"energy vs now %.4f"%(acc.mean()/np.load(f"scratch/fly_{d}_{v}_old.npy").mean()),"box mean %.2f grain %.2f"%(a[y0:y1,x0:x1].mean(),hp[y0:y1,x0:x1].std()),flush=True)
    finally: P.kill()
def find(o,q):
  if isinstance(o,dict):
    if o.get("name")==q and "uuid" in o: return o["uuid"]
    o=list(o.values())
  if isinstance(o,list):
    for v in o:
      r=find(v,q)
      if r: return r
try:
  for d in sys.argv[1].split(","): run(d,sys.argv[2:])
finally: open(F,"w",encoding="utf8",newline="").write(K)
