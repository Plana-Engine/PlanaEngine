import subprocess,sys,re,os
R="C:/PlanaEngine.worktrees/rays/"; H=R+"engine/render/shaders/"
def stats(tag,files):
  keep={f:open(H+f,encoding="utf8",newline="").read() for f in files}
  try:
    for f,v in files.items(): open(H+f,"w",encoding="utf8",newline="").write(open(R+"scratch/"+v,encoding="utf8").read())
    r=subprocess.run([R+"build/windows-release/bin/plana.exe","--render","--frames","4","--capture","scratch/stat.png","--scene","engine://local/scenes/tmp_rect/lookdev_day.scene.json"],capture_output=True,text=True,errors="replace",stdin=subprocess.DEVNULL,cwd=R,timeout=120)
    o=r.stdout+r.stderr
    d={}
    for m in re.finditer(r"PIPESTAT (Pbr(?:WithoutToon)?SingleSidedPipeline) exe(\d+) (.*?) = (\d+)",o): d.setdefault((m[1],m[2]),{})[m[3]]=int(m[4])
    if not d: print(o[:600])
    for k,v in d.items():
      if k[1]!="0": print(tag,*k,{a:b for a,b in v.items() if b},flush=True)
  finally:
    for f,v in keep.items(): open(H+f,"w",encoding="utf8",newline="").write(v)
if __name__=="__main__":
  L="LocalLighting.slang"; A="AreaLights.slang"
  for t,f in[("now",{}),("noloop",{L:"s_LL_noloop.slang"}),("noloop_noleave",{L:"s_LL_noloop_noleave.slang"}),("shadowonly",{L:"s_LL_shadowonly.slang"}),("diffuse",{A:"s_AL_diffuse.slang"}),("nocoat",{A:"s_AL_nocoat.slang"})]: stats(t,f)
