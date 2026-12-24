# allp.py day|night [view..]: every pass at night with everything on, median of 6
import sys,os; os.environ.setdefault("NOP","1")
import numpy as np
sys.path.insert(0,"scratch"); src=open("scratch/glass.py",encoding="utf8").read() if "def call(m,a)" in open("scratch/glass.py",encoding="utf8").read() else open("scratch/glasscost.py",encoding="utf8").read()
if os.environ.get("MR"): src=src.replace("\"screen_reflection_quality\":\"High\"","\"screen_reflection_quality\":\"High\",\"screen_reflection_max_roughness\":"+os.environ["MR"])
src=src.replace("scenes/tmp_sun/{d}","scenes/tmp_gap/lookdev_{d}"); src=src.split('if __name__==')[0].replace("plana_sw.exe",os.environ.get("EXE","plana0.exe")).replace("bin/plana.exe","bin/"+os.environ.get("EXE","plana0.exe")).replace("for _ in range(4)","for _ in range(6)")
i=src.index("      call(\"render_capture\""); j=src.index("  finally: P.kill()")
src=src[:i]+'''      R[v]={k:st.median(x.get(k,0) for x in S) for k in S[0]}; R[v]["ALL"]=st.median(sum(x.values()) for x in S)
'''+src[j:]
R={}; exec(src); run("impl",sys.argv[1])
vs=list(R); print("%-34s"%"pass",*["%8s"%v for v in vs])
for k in sorted(R[vs[0]],key=lambda k:-max(R[v].get(k,0) for v in vs))[:60]: print("%-34s"%k,*["%8.3f"%R[v].get(k,0) for v in vs])
