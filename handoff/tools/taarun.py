# name[:KEY=VALUE,...] ... ; edits the constants, records the day walk to frame 121, restores the shaders
import sys,re,subprocess,json,os,shutil
DAY=os.environ.get('DAY','day'); FRAMES=os.environ.get('FRAMES','122')
T="engine/render/shaders/TaaResolve.slang";M="engine/render/shaders/ToneMap.slang"; K={f:open(f,encoding="utf8",newline="").read() for f in(T,M)}
N=[]
try:
  for a in sys.argv[1:]:
    n,_,v=a.partition(":"); c=dict(K); N.append(n)
    for kv in filter(None,v.split(",")):
      k,x=kv.split("="); f=M if k=="SHARPNESS" else T; c[f],q=re.subn(rf"(static const \w+ {k} = )[^;]+;",rf"\g<1>{x};",c[f]); assert q==1,k
    for f in c: open(f,"w",encoding="utf8",newline="").write(c[f])
    shutil.rmtree(f"scratch/taa/{n}",ignore_errors=True); os.makedirs("content/config",exist_ok=True)
    json.dump({"schema_version":1,"values":{"screen_reflection_quality":"High"}},open("content/config/render.json","w"))
    r=subprocess.run([os.path.abspath("build/windows-release/bin/plana.exe"),"--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/tmp_gap/walk_{DAY}.scene.json","--width","1920","--height","1080","--write-movie",f"scratch/taa/{n}","--frames",FRAMES],capture_output=True,text=True,encoding="utf8",errors="replace")
    log=r.stdout+r.stderr; open(f"scratch/taa/{n}.log","w",encoding="utf8").write(log)
    assert "failed validation" not in log and True,n
finally:
  shutil.rmtree('content/config',ignore_errors=True)
  for f in K: open(f,"w",encoding="utf8",newline="").write(K[f])
subprocess.run([sys.executable,'scratch/taam.py',*N]) if N else None
