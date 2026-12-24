import subprocess,re,sys
R="C:/PlanaEngine.worktrees/rays/"; H=R+"engine/render/shaders/"
rd=lambda f:open(H+f,encoding="utf8",newline="").read()
def wr(f,s): open(H+f,"w",encoding="utf8",newline="").write(s)
def run(tag,edits):
  keep={}
  try:
    for f,pairs in edits.items():
      s=keep[f]=rd(f)
      for a,b in pairs:
        assert s.count(a)>=1,(tag,a[:60]); s=s.replace(a,b,1)
      wr(f,s)
    r=subprocess.run([R+"build/windows-release/bin/plana.exe","--render","--frames","3","--capture","scratch/stat.png","--scene","engine://local/scenes/tmp_rect/lookdev_day.scene.json"],capture_output=True,text=True,errors="replace",stdin=subprocess.DEVNULL,cwd=R,timeout=200); o=r.stdout+r.stderr
    d={(m[1],m[2]):int(m[3]) for m in re.finditer(r"PIPESTAT (Pbr(?:WithoutToon)?SingleSidedPipeline) exe1 (Register Count|Binary Size) = (\d+)",o)}
    print("%-26s"%tag," ".join("%s %d/%dK"%(p[3:9],d.get((p,"Register Count"),-1),d.get((p,"Binary Size"),0)//1024) for p in("PbrWithoutToonSingleSidedPipeline","PbrSingleSidedPipeline")),"" if d else re.findall(r"error[^\n]*",o)[:3],flush=True)
  finally:
    for f,s in keep.items(): wr(f,s)
P="PbrLit.slang"
if __name__=="__main__":
  run("now",{})
  LL=("if (Globals.LocalLightCount > 0u) {\n            FinalHdr +=\n","if (false) {\n            FinalHdr +=\n")
  DE=("if (Globals.DecalCount > 0u) {","if (false) {")
  SH=("? EvaluateDirectionalShadow(Globals, Input.CameraRelativePosition, GeomN, L) * ScreenOcclusion.y","? ScreenOcclusion.y")
  GI=("BlendGiIrradiance(Globals, Input.CameraRelativePosition, N, V, Irradiance * IblIntensity)","(Irradiance * IblIntensity)")
  CC=("const bool HasClearcoat = Surface.ClearcoatFactor > 0.0;","const bool HasClearcoat = false;")
  VI=("uint Mode = Globals.VisualizationMode;","uint Mode = VisualizationModeLit;")
  for n,e in(("no local lights",[LL]),("no decals",[DE]),("no sun shadow",[SH]),("no gi",[GI]),("no clearcoat ambient",[CC]),("no debug views",[VI]),("no local,decals",[LL,DE]),("no local,sun",[LL,SH]),("no local,gi",[LL,GI]),("no local,decals,sun",[LL,DE,SH]),("no local,decals,gi",[LL,DE,GI]),("no local,decals,sun,gi",[LL,DE,SH,GI]),("none of all",[LL,DE,SH,GI,CC,VI])): run(n,{P:e})
