# shoot.py <folder> <scene...>: 1080p captures of tmp_gap scenes, three at a time, with validation
import subprocess,sys,os
W="C:/PlanaEngine.worktrees/lightbase"; O="C:/PlanaEngine.worktrees/rays/scratch/sky/"+sys.argv[1]; os.makedirs(O,exist_ok=True); L=sys.argv[2:]
for i in range(0,len(L),3):
  J=[(s,subprocess.Popen([W+"/build/windows-release/bin/plana.exe","--render","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/{s}.scene.json","--width","1920","--height","1080","--frames","120","--capture",f"{O}/{s}.png"],stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding="utf8",errors="replace",cwd=W)) for s in L[i:i+3]]
  for s,p in J:
    o=p.communicate(timeout=120)[0]; bad=[l for l in o.splitlines() if '[ERROR]' in l or '[WARN' in l or 'VUID' in l]; print(s,p.returncode,*bad[:4],sep='\n  ' if bad else ' ',flush=True)
