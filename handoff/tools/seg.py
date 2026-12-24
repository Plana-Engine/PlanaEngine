# records name[:CONST=V,...][@ENV=V,...] on 6 short walks
import sys,re,subprocess,json,os,shutil
T="engine/render/shaders/TaaResolve.slang"; K=open(T,encoding="utf8",newline="").read()
try:
  for a in sys.argv[1:]:
    a,_,e=a.partition("@"); n,_,v=a.partition(":"); c=K; env=dict(os.environ,**dict(x.split("=") for x in e.split(",") if x))
    for kv in filter(None,v.split(",")):
      k,x=kv.split("="); c,q=re.subn(rf"(static const \w+ {k} = )[^;]+;",rf"\g<1>{x};",c); assert q==1,k
    open(T,"w",encoding="utf8",newline="").write(c)
    os.makedirs("content/config",exist_ok=True); json.dump({"schema_version":1,"values":{"screen_reflection_quality":"High"}},open("content/config/render.json","w"))
    for d in("day","night"):
      for i in range(3):
        o=f"scratch/seg/{n}/{d}{i}"; shutil.rmtree(o,ignore_errors=True); os.makedirs(os.path.dirname(o),exist_ok=True)
        r=subprocess.run([os.path.abspath("build/windows-release/bin/plana.exe"),"--no-validation","--no-hot-reload","--content-root","content","--scene",f"engine://local/scenes/tmp_seg/{d}{i}.scene.json","--width","1920","--height","1080","--write-movie",o,"--frames","52"],capture_output=True,text=True,encoding="utf8",errors="replace",env=env)
        L=r.stdout+r.stderr; open(o+".log","w",encoding="utf8").write(L); assert "failed validation" not in L and "ERROR" not in L and "FATAL" not in L,(n,d,i)
    print("recorded",n,flush=True)
finally: open(T,"w",encoding="utf8",newline="").write(K); shutil.rmtree("content/config",ignore_errors=True)
