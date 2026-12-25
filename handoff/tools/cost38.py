# whole frame and the passes that changed, old (m) and new (n) shaders by turns, reflections Off and High
import re,shutil,subprocess,sys
src=open("scratch/passlist.py",encoding="utf8").read()
src=re.sub(r'm\["(\w+)"\]',r'm.get("\1",0)',src)
i=src.index('resolve %.3f'); src=src.replace('resolve %.3f','resolve %.3f gilookup %.3f',1)
a='m.get("ScreenReflectionResolvePass",0)'; assert src.count(a)==1,src.count(a)
src=src.replace(a,a+',m.get("GiLookupPass",0)')
def use(v):
    for f in ("PbrLit","ProbeGi","GiLookup"): shutil.copyfile(f"scratch/v38{v}/{f}.slang",f"engine/render/shaders/{f}.slang")
try:
    for q in ("Off","High"):
        open(f"scratch/pl_{q}.py","w",encoding="utf8").write(src.replace('"screen_reflection_quality":"High"',f'"screen_reflection_quality":"{q}"'))
        for r in range(2):
            for v in "mn":
                use(v)
                for d in ("night","day"):
                    o=subprocess.run([sys.executable,f"scratch/pl_{q}.py","plana",d],capture_output=True,text=True)
                    print(q,v,([l for l in o.stdout.splitlines() if " base all" in l] or [o.stderr[-300:]])[-1],flush=True)
finally: use("n")
