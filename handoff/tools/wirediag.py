import subprocess,os,shutil
from PIL import Image,ImageDraw
W=os.getcwd().replace("\\","/"); P="engine/render/shaders/PbrLit.slang"; T="engine/render/shaders/TaaResolve.slang"
k=open(P,encoding="utf8",newline="").read(); t=open(T,encoding="utf8",newline="").read()
A="    float3 AmbientSpecular = PrefilteredSpecular * SpecularWeight * HorizonOcclusion;"; D="        float3 DirectLighting = EvaluatePbrDirectLight(Surface, L, SunRadiance * Shadow);"
assert k.count(A)==1 and k.count(D)==1 and t.count("float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);")==1
V={"all":[],"no_ambient_spec":[(A,A.replace("HorizonOcclusion;","HorizonOcclusion * 0.0;"))],"no_sun":[(D,D.replace("* Shadow)","* Shadow * 0.0)"))],"sun_diffuse_only":[(D,"        Surface.F0 = float3(0.0); Surface.F90 = float3(0.0);\n"+D)]}
o=Image.new("RGB",(1640,1240)); d=ImageDraw.Draw(o)
try:
  open(T,"w",encoding="utf8",newline="").write(t.replace("float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);","float3 Resolved = CurrentRgb;"))
  for i,(n,rs) in enumerate(V.items()):
    s=k
    for a,b in rs: s=s.replace(a,b)
    open(P,"w",encoding="utf8",newline="").write(s); shutil.rmtree("scratch/wd",ignore_errors=True)
    r=subprocess.run([f"{W}/build/windows-release/bin/plana_pc.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/tmp_gap/walk_day.scene.json","--width","1920","--height","1080","--frames","242","--write-movie","scratch/wd"],cwd=W,capture_output=True,text=True,encoding="utf8")
    if not os.path.exists("scratch/wd/frame_000240.png"): print(n,r.stdout[-300:],r.stderr[-300:]); continue
    o.paste(Image.open("scratch/wd/frame_000240.png").convert("RGB").crop((760,150,1060,370)).resize((816,600),0),(i%2*824,i//2*620)); d.text((i%2*824+5,i//2*620+5),n,fill=(255,255,0))
finally: open(P,"w",encoding="utf8",newline="").write(k); open(T,"w",encoding="utf8",newline="").write(t)
o.save("scratch/shots/wire.png")
