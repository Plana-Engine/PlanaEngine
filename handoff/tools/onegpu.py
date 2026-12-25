# onegpu.py <worktree of the exe> <content root> : pass sums of the alley, day and night, reflections High, measured twice
import sys,subprocess,os,json,statistics as st; sys.path.insert(0,"C:/PlanaEngine.worktrees/rays/scratch"); import cachecost as c
R,C=sys.argv[1:3]; exe=os.path.abspath(R+"/build/windows-release/bin/plana.exe"); os.chdir(R)
for rep in range(2):
  for d in ("day","night"):
    sc=f"engine://local/scenes/city_alley/lookdev_{d}.scene.json"
    if rep==0:
      k=subprocess.run([exe,"--render","--frames","3","--width","320","--height","180","--content-root",C,"--scene",sc],capture_output=True,text=True,encoding="utf8",errors="replace",timeout=90); o=k.stdout+k.stderr
      assert k.returncode==0 and "validation=true" in o and "[ERROR]" not in o,o[-1500:]
    S,_=c.run("plana.exe",sc,{},("--content-root",C)); m={q:st.median(x.get(q,0) for x in S) for q in S[-1]}
    print(d,"sum %.2f"%st.median(sum(x.values()) for x in S)," ".join("%s %.2f"%(q,v) for q,v in sorted(m.items(),key=lambda t:-t[1])[:8]),flush=True)
