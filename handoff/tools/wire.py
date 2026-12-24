# wire.py names: walk (or hold_ prefixed) variants of the TAA, brightness along the wire
import subprocess,os,sys,shutil,numpy as np,time
from PIL import Image
W=os.getcwd().replace("\\","/"); S="engine/render/shaders/TaaResolve.slang"; T="engine/render/shaders/ToneMap.slang"
L=lambda p:np.asarray(Image.open(p).convert("RGB")).astype(float)@[.2126,.7152,.0722]
exec(open("scratch/taav.py").read().replace("V={","V0={") if False else "V={}\n"+open("scratch/taasweep.py").read().split('V={')[1].join(["V={",""]).split("if os.path")[0]); exec(open("scratch/taav.py").read())
AL=[("clamp(Push.BlendFactor + saturate(MotionLength * 0.05) * Push.MotionCurrentWeight, 0.05, 0.5)","0.03")]
V["slow"]=AL; V["noclamp_slow"]=V["noclamp"]+AL
V["flat"]=V["noclamp_slow"]+[("float WCurrent = 1.0 / (1.0 + max(dot(CurrentRgb, float3(0.2126, 0.7152, 0.0722)), 0.0));","float WCurrent = 1.0;"),("float WHist = 1.0 / (1.0 + max(dot(ClampedHistory, float3(0.2126, 0.7152, 0.0722)), 0.0));","float WHist = 1.0;")]
G="float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);\n    return float4(Resolved, 1.0);"
V["rejected"]=[(G,G.replace("Resolved, 1.0","Resolved, saturate(length(HistoryRgb - ClampedHistory) / max(length(HistoryRgb), 1e-5))"))]
def trace():
  R=L("scratch/shots/rest/still_day_240.png"); y=[]; g=None
  for x in xs:
    lo,hi=(150,240) if g is None else (g-2,g+3); g=int(lo+np.argmin(R[lo:hi,x])); y.append(g)
  return y
xs=np.arange(870,1100); ys=trace()
def line(a): return np.array([a[k-1:k+2,x].mean() for x,k in zip(xs,ys)])
if __name__=="__main__":
  ks,kt=[open(p,encoding="utf8",newline="").read() for p in (S,T)]
  try:
    for n in sys.argv[1].split(","):
      hold=n.startswith("hold_"); v=n.removeprefix("hold_"); k=1
      if v.startswith("4k_"): k=2; v=v[3:]
      t=ks.replace("\r\n","\n")
      for a,b in V[v]: assert t.count(a)==1,(n,a); t=t.replace(a,b)
      open(S,"w",encoding="utf8",newline="").write(t); u=kt.replace("\r\n","\n")
      if v.startswith("rejected"):
        a="return float4(Srgb, 1.0);"; assert u.count(a)==1; u=u.replace(a,"return float4(BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Input.Uv, 0.0).aaa, 1.0);")
      open(T,"w",encoding="utf8",newline="").write(u); D=f"scratch/wire_{n}"; shutil.rmtree(D,ignore_errors=True); b=time.time()
      subprocess.run([f"{W}/build/windows-release/bin/plana_ms.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/{'hold' if hold else 'walk'}_day.scene.json","--width",str(1920*k),"--height",str(1080*k),"--frames","242","--write-movie",D],cwd=W,capture_output=True)
      for f in os.listdir(D):
        if not f.startswith("frame_0002") or int(f[6:12])<232: os.remove(f"{D}/{f}")
      I=Image.open(f"{D}/frame_000240.png").convert("RGB"); I=I.resize((1920,1080),Image.BOX) if k>1 else I; I.save(f"scratch/shots/wire_{n}.png"); w=line(L(f"scratch/shots/wire_{n}.png"))
      print(n,"change %.2f mean %.1f min %.0f max %.0f"%(np.abs(np.diff(w)).mean(),w.mean(),w.min(),w.max()),"%ds"%(time.time()-b),flush=True)
  finally:
    open(S,"w",encoding="utf8",newline="").write(ks); open(T,"w",encoding="utf8",newline="").write(kt)
