# records name[:CONST=V,...][@ENV=V,...] on 6 short walks
import subprocess as _s; assert "bool PASS = true" in open("engine/render/shaders/PbrLit.slang",encoding="utf8").read() and "int RAYS = 1;" in open("engine/render/shaders/ScreenReflectionRays.slang",encoding="utf8").read(),"shaders are not at their base state"
import sys,re,subprocess,json,os,shutil
T="engine/render/shaders/ScreenReflectionRays.slang"; K=open(T,encoding="utf8",newline="").read()
try:
  for a in sys.argv[1:]:
    a,_,e=a.partition("@"); n,_,v=a.partition(":"); c=K; env=dict(os.environ,**dict(x.split("=") for x in e.split(",") if x))
    for kv in filter(None,v.split(",")):
      k,x=kv.split("="); c,q=re.subn(rf"(static const \w+ {k} = )[^;]+;",rf"\g<1>{x};",c); assert q==1,k
    open(T,"w",encoding="utf8",newline="").write(c)
    os.makedirs("content/config",exist_ok=True); json.dump({"schema_version":1,"values":{"screen_reflection_quality":"High"}},open("content/config/render.json","w"))
    def rec(c,n=n,env=env):
        o=f"scratch/segp/{n}/{c}"; shutil.rmtree(o,ignore_errors=True); os.makedirs(os.path.dirname(o),exist_ok=True)
        r=subprocess.run([os.path.abspath("build/windows-release/bin/plana.exe"),"--no-validation","--no-hot-reload","--content-root","content","--game-content-root","content","--scene",f"engine://local/scenes/tmp_seg/{c}.scene.json","--width","1920","--height","1080","--write-movie",o,"--frames","60"],capture_output=True,text=True,encoding="utf8",errors="replace",env=env)
        L=r.stdout+r.stderr; open(o+".log","w",encoding="utf8").write(L); assert "failed validation" not in L and "ERROR" not in L and "FATAL" not in L,(n,c)
    from concurrent.futures import ThreadPoolExecutor as TP
    with TP(3) as X: list(X.map(rec,os.environ.get("SEGS","day0,day1,day2,night0,night1,night2").split(",")))
    print("recorded",n,flush=True)
finally: open(T,"w",encoding="utf8",newline="").write(K); shutil.rmtree("content/config",ignore_errors=True)
